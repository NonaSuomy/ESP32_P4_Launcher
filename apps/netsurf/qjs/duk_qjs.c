/*
 * Duktape 2 C API on QuickJS (quickjs-ng): see duk_qjs.h for the model.
 *
 * Things that differ from a plain mapping:
 * - hidden keys ("\xFF..." strings, Duktape's internal properties) are symbols, one per
 *   name (table below); they inherit like any property, as Duktape's do;
 * - objects made by duk_push_object are of the class "DukObject": it carries the C
 *   finalizer (duk_set_finalizer, found through the prototype chain when the prototype is
 *   set, as Duktape inherits it) and a copy of the private pointer
 *   ("\xFF\xFFNETSURF_DUKTAPE_PRIVATE"): QuickJS frees an object's properties before its
 *   finalizer runs, and the bindings' destructors read that pointer;
 * - finalizers run on a separate value stack (they can run inside any JS_FreeValue);
 * - a duk "thread" (duk_push_thread) is a new QuickJS context in the same runtime; until
 *   duk_set_global_object its global is the heap's (shared, as Duktape's); then obj
 *   becomes the prototype of that context's own global object
 *   (QuickJS can't replace it): NetSurf's Window object answers every global lookup, and
 *   its getters find their private data through the prototype chain;
 * - compiled eval code (duk_pcompile*) is a QuickJS bytecode function, run with
 *   JS_EvalFunction; promise jobs run after the outermost call returns.
 */
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"
#include "duk_qjs.h"

extern duk_bool_t dukky_check_timeout(void *udata);    /* dukky.c: 10 s per script */
void papp_log(const char *fmt, ...);

#define PRIVATE_NAME "\xFF\xFFNETSURF_DUKTAPE_PRIVATE"
#define HIDDEN_BUCKETS 512
#define DEFER_STRINGS 64
#define JS_STACK_LIMIT (192 * 1024)     /* of the app's 256 KB main stack (main_papp.c) */

struct catchpoint {
	jmp_buf jb;
	struct catchpoint *prev;
};

struct hidden {
	struct hidden *next;
	JSAtom atom;
	size_t len;
	char name[];
};

typedef struct duk_heap {
	JSRuntime *rt;
	void *udata;
	duk_context *main;
	duk_context *fin;               /* finalizers' value stack */
	duk_context *threads;           /* duk_push_thread contexts */
	JSClassID cls_obj, cls_thread;
	JSAtom priv_atom;
	struct hidden *hidden[HIDDEN_BUCKETS];
	const char *deferred[DEFER_STRINGS];
	unsigned deferred_pos;
	void *last_cfn_obj;             /* the function duk_push_c_function made last */
	duk_c_function last_cfn;
	int depth;                      /* JS calls in progress (promise jobs run at 0) */
} duk_heap;

struct duk_hthread {
	duk_heap *heap;
	JSContext *jc;
	JSValue *vals;
	const char **cs;                /* C string made from vals[i] (freed later) */
	int cap, top, bottom;
	JSValue this_val;               /* the C call's this (borrowed) */
	JSValue global;                 /* duk's global: the heap's until duk_set_global_object */
	struct catchpoint *catch;
	void *fin_obj;                  /* the object being finalized (fin context) */
	void *fin_priv;
	bool dead;
	duk_context *next;
};

struct dobj {                           /* a DukObject's C data */
	void *priv;
	duk_c_function fin;
};

/* ---- helpers ------------------------------------------------------------------- */

static void fatal(duk_context *ctx, const char *msg)
{
	papp_log("duk_qjs: fatal: %s\n", msg);
	abort();
}

static void defer_cstring(duk_heap *h, const char *s)
{
	unsigned i = h->deferred_pos++ % DEFER_STRINGS;
	if (h->deferred[i] != NULL)
		JS_FreeCStringRT(h->rt, h->deferred[i]);
	h->deferred[i] = s;
}

static void slot_clear(duk_context *ctx, int i)
{
	JS_FreeValueRT(ctx->heap->rt, ctx->vals[i]);
	ctx->vals[i] = JS_UNDEFINED;
	if (ctx->cs[i] != NULL) {
		defer_cstring(ctx->heap, ctx->cs[i]);
		ctx->cs[i] = NULL;
	}
}

static void slot_set(duk_context *ctx, int i, JSValue v)     /* takes v */
{
	slot_clear(ctx, i);
	ctx->vals[i] = v;
}

static void grow(duk_context *ctx, int need)
{
	if (ctx->top + need <= ctx->cap)
		return;
	int cap = ctx->cap ? ctx->cap * 2 : 64;
	while (cap < ctx->top + need)
		cap *= 2;
	JSValue *v = realloc(ctx->vals, cap * sizeof(*v));
	const char **c = realloc(ctx->cs, cap * sizeof(*c));
	if (v == NULL || c == NULL)
		fatal(ctx, "value stack: no memory");
	ctx->vals = v;
	ctx->cs = c;
	ctx->cap = cap;
}

static duk_idx_t push(duk_context *ctx, JSValue v)               /* takes v */
{
	grow(ctx, 1);
	ctx->vals[ctx->top] = v;
	ctx->cs[ctx->top] = NULL;
	return ctx->top++ - ctx->bottom;
}

static void settop_abs(duk_context *ctx, int abs_top)
{
	while (ctx->top > abs_top)
		slot_clear(ctx, --ctx->top);
	while (ctx->top < abs_top)
		push(ctx, JS_UNDEFINED);
}

/* absolute slot of idx, or -1 */
static int slot_of(duk_context *ctx, duk_idx_t idx)
{
	int a = idx < 0 ? ctx->top + idx : ctx->bottom + idx;
	return (a >= ctx->bottom && a < ctx->top) ? a : -1;
}

static int slot_req(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_of(ctx, idx);
	if (a < 0)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "invalid stack index %d", idx);
	return a;
}

static JSValue val(duk_context *ctx, duk_idx_t idx)              /* borrowed; undefined if none */
{
	int a = slot_of(ctx, idx);
	return a < 0 ? JS_UNDEFINED : ctx->vals[a];
}

/* the exception QuickJS has pending: rethrow it to the innermost C catchpoint */
static void rethrow(duk_context *ctx)
{
	if (ctx->catch == NULL) {
		JSValue e = JS_GetException(ctx->jc);
		const char *s = JS_ToCString(ctx->jc, e);
		papp_log("duk_qjs: uncaught error outside a call: %s\n", s ? s : "?");
		if (s) JS_FreeCString(ctx->jc, s);
		JS_FreeValue(ctx->jc, e);
		abort();
	}
	longjmp(ctx->catch->jb, 1);
}

static JSValue check(duk_context *ctx, JSValue v)
{
	if (JS_IsException(v))
		rethrow(ctx);
	return v;
}

static void check_int(duk_context *ctx, int r)
{
	if (r < 0)
		rethrow(ctx);
}

/* ---- hidden keys ------------------------------------------------------------------ */

static bool is_hidden(const char *s, size_t len)
{
	return len > 0 && (unsigned char)s[0] == 0xFF;
}

static struct hidden *hidden_get(duk_context *ctx, const char *s, size_t len)
{
	duk_heap *h = ctx->heap;
	uint32_t hash = 2166136261u;
	for (size_t i = 0; i < len; i++)
		hash = (hash ^ (unsigned char)s[i]) * 16777619u;
	struct hidden **b = &h->hidden[hash % HIDDEN_BUCKETS];
	for (struct hidden *e = *b; e != NULL; e = e->next)
		if (e->len == len && memcmp(e->name, s, len) == 0)
			return e;
	struct hidden *e = malloc(sizeof(*e) + len + 1);
	if (e == NULL)
		fatal(ctx, "hidden key: no memory");
	memcpy(e->name, s, len);
	e->name[len] = 0;
	e->len = len;
	size_t skip = 0;
	while (skip < len && (unsigned char)s[skip] == 0xFF)
		skip++;
	JSValue sym = JS_NewSymbol(h->main->jc, e->name + skip, false);
	e->atom = JS_ValueToAtom(h->main->jc, sym);
	JS_FreeValue(h->main->jc, sym);
	e->next = *b;
	*b = e;
	return e;
}

static JSAtom key_atom(duk_context *ctx, const char *key)        /* free with JS_FreeAtom */
{
	size_t len = strlen(key);
	if (is_hidden(key, len))
		return JS_DupAtom(ctx->jc, hidden_get(ctx, key, len)->atom);
	JSAtom a = JS_NewAtomLen(ctx->jc, key, len);
	if (a == JS_ATOM_NULL)
		rethrow(ctx);
	return a;
}

static JSAtom val_atom(duk_context *ctx, JSValue key)
{
	JSAtom a = JS_ValueToAtom(ctx->jc, key);
	if (a == JS_ATOM_NULL)
		rethrow(ctx);
	return a;
}

/* the name of a hidden symbol (for duk_get_string on one), or NULL */
static const char *hidden_name(duk_context *ctx, JSValue v)
{
	if (!JS_IsSymbol(v))
		return NULL;
	JSAtom a = JS_ValueToAtom(ctx->jc, v);
	const char *r = NULL;
	for (int b = 0; b < HIDDEN_BUCKETS && r == NULL; b++)
		for (struct hidden *e = ctx->heap->hidden[b]; e != NULL; e = e->next)
			if (e->atom == a) { r = e->name; break; }
	JS_FreeAtom(ctx->jc, a);
	return r;
}

/* ---- DukObject class -------------------------------------------------------------- */

static struct dobj *dobj_of(duk_heap *h, JSValue v, bool create)
{
	if (!JS_IsObject(v))
		return NULL;
	if (JS_GetClassID(v) != h->cls_obj)
		return NULL;
	struct dobj *o = JS_GetOpaque(v, h->cls_obj);
	if (o == NULL && create) {
		o = calloc(1, sizeof(*o));
		if (o != NULL)
			JS_SetOpaque(v, o);
	}
	return o;
}

static void dobj_finalizer(JSRuntime *rt, JSValueConst v)
{
	duk_heap *h = JS_GetRuntimeOpaque(rt);
	struct dobj *o = JS_GetOpaque(v, h->cls_obj);
	if (o == NULL)
		return;
	if (o->fin != NULL) {
		duk_context *f = h->fin;
		int base = f->top;
		void *old_obj = f->fin_obj, *old_priv = f->fin_priv;
		int old_bottom = f->bottom;
		f->bottom = base;
		grow(f, 1);
		f->vals[f->top] = v;            /* borrowed: dropped below without a free */
		f->cs[f->top++] = NULL;
		f->fin_obj = JS_VALUE_GET_PTR(v);
		f->fin_priv = o->priv;
		o->fin(f);
		settop_abs(f, base + 1);
		f->vals[base] = JS_UNDEFINED;
		f->top = base;
		f->bottom = old_bottom;
		f->fin_obj = old_obj;
		f->fin_priv = old_priv;
	}
	free(o);
}

static void thread_finalizer(JSRuntime *rt, JSValueConst v)
{
	duk_heap *h = JS_GetRuntimeOpaque(rt);
	duk_context *t = JS_GetOpaque(v, h->cls_thread);
	if (t != NULL)
		t->dead = true;                 /* freed by the next duk_gc / duk_destroy_heap */
}

/* ---- C functions ------------------------------------------------------------------- */

static JSValue trampoline(JSContext *jc, JSValueConst this_val, int argc, JSValueConst *argv,
			  int magic, JSValueConst *data)
{
	duk_context *ctx = JS_GetContextOpaque(jc);
	double d, na;
	JS_ToFloat64(jc, &d, data[0]);
	JS_ToFloat64(jc, &na, data[1]);         /* not in magic: QuickJS keeps that as 16 bits unsigned */
	duk_c_function fn = (duk_c_function)(uintptr_t)d;
	int nargs = (int)na, n = nargs < 0 ? argc : nargs;
	int old_bottom = ctx->bottom;
	JSValue old_this = ctx->this_val;
	int base = ctx->top;
	struct catchpoint cp;
	JSValue ret;

	grow(ctx, n);
	for (int i = 0; i < n; i++)
		push(ctx, i < argc ? JS_DupValue(jc, argv[i]) : JS_UNDEFINED);
	ctx->bottom = base;
	ctx->this_val = this_val;
	cp.prev = ctx->catch;
	ctx->catch = &cp;
	ctx->heap->depth++;
	if (setjmp(cp.jb) == 0) {
		duk_ret_t rc = fn(ctx);
		if (rc > 0)
			ret = ctx->top > ctx->bottom ? JS_DupValue(jc, ctx->vals[ctx->top - 1]) : JS_UNDEFINED;
		else if (rc == 0)
			ret = JS_UNDEFINED;
		else {
			switch (-rc) {
			case DUK_ERR_TYPE_ERROR: ret = JS_ThrowTypeError(jc, "type error"); break;
			case DUK_ERR_RANGE_ERROR: ret = JS_ThrowRangeError(jc, "range error"); break;
			case DUK_ERR_REFERENCE_ERROR: ret = JS_ThrowReferenceError(jc, "reference error"); break;
			case DUK_ERR_SYNTAX_ERROR: ret = JS_ThrowSyntaxError(jc, "syntax error"); break;
			default: ret = JS_ThrowInternalError(jc, "error"); break;
			}
		}
	} else {
		ret = JS_EXCEPTION;
	}
	ctx = JS_GetContextOpaque(jc);
	ctx->heap->depth--;
	ctx->catch = cp.prev;
	settop_abs(ctx, base);
	ctx->bottom = old_bottom;
	ctx->this_val = old_this;
	return ret;
}

duk_idx_t duk_push_c_function(duk_context *ctx, duk_c_function func, duk_idx_t nargs)
{
	JSValue data[2] = { JS_NewFloat64(ctx->jc, (double)(uintptr_t)func), JS_NewInt32(ctx->jc, nargs) };
	JSValue f = check(ctx, JS_NewCFunctionData(ctx->jc, trampoline, nargs < 0 ? 0 : nargs,
						   0, 2, data));
	ctx->heap->last_cfn_obj = JS_VALUE_GET_PTR(f);
	ctx->heap->last_cfn = func;
	return push(ctx, f);
}

/* ---- heap and threads --------------------------------------------------------------- */

static int interrupt(JSContext *jc, void *opaque)
{
	duk_heap *h = opaque;
	return dukky_check_timeout(h->udata) ? 1 : 0;
}

static duk_context *ctx_new(duk_heap *h, JSContext *jc)
{
	duk_context *ctx = calloc(1, sizeof(*ctx));
	if (ctx == NULL)
		return NULL;
	ctx->heap = h;
	ctx->jc = jc;
	ctx->this_val = JS_UNDEFINED;
	ctx->global = JS_UNDEFINED;
	if (jc != NULL) {
		JS_SetContextOpaque(jc, ctx);
		ctx->global = (h->main != NULL) ? JS_DupValue(jc, h->main->global) : JS_GetGlobalObject(jc);
		/* DukObjects inherit Object.prototype */
		JSValue o = JS_NewObject(jc);
		JS_SetClassProto(jc, h->cls_obj, JS_GetPrototype(jc, o));
		JS_FreeValue(jc, o);
	}
	return ctx;
}

static void ctx_free_values(duk_context *ctx)
{
	settop_abs(ctx, 0);
	ctx->bottom = 0;
	JS_FreeValueRT(ctx->heap->rt, ctx->global);
	ctx->global = JS_UNDEFINED;
}

duk_context *duk_create_heap(duk_alloc_function alloc_func, duk_realloc_function realloc_func,
			     duk_free_function free_func, void *heap_udata, duk_fatal_function fatal_handler)
{
	duk_heap *h = calloc(1, sizeof(*h));
	if (h == NULL)
		return NULL;
	h->udata = heap_udata;
	h->rt = JS_NewRuntime();
	if (h->rt == NULL) {
		free(h);
		return NULL;
	}
	JS_SetRuntimeOpaque(h->rt, h);
	JS_SetMaxStackSize(h->rt, JS_STACK_LIMIT);
	JS_SetInterruptHandler(h->rt, interrupt, h);
	JSClassDef od = { .class_name = "Object", .finalizer = dobj_finalizer };
	JSClassDef td = { .class_name = "DukThread", .finalizer = thread_finalizer };
	JS_NewClassID(h->rt, &h->cls_obj);
	JS_NewClassID(h->rt, &h->cls_thread);
	JS_NewClass(h->rt, h->cls_obj, &od);
	JS_NewClass(h->rt, h->cls_thread, &td);
	JSContext *jc = JS_NewContext(h->rt);
	if (jc == NULL) {
		JS_FreeRuntime(h->rt);
		free(h);
		return NULL;
	}
	h->main = ctx_new(h, jc);
	h->fin = ctx_new(h, NULL);
	h->fin->jc = jc;                        /* numbers only: no allocation */
	h->priv_atom = hidden_get(h->main, PRIVATE_NAME, strlen(PRIVATE_NAME))->atom;
	return h->main;
}

static void sweep_threads(duk_heap *h, bool all)
{
	duk_context **pp = &h->threads;
	while (*pp != NULL) {
		duk_context *t = *pp;
		if (t->dead || all) {
			*pp = t->next;
			ctx_free_values(t);
			JS_FreeContext(t->jc);
			free(t->vals);
			free(t->cs);
			if (all) {
				t->jc = NULL;           /* struct freed after the runtime (finalizer) */
				t->next = NULL;
				t->dead = true;
				free(t);                /* thread objects' finalizer: t is no longer looked up */
			} else {
				free(t);
			}
		} else {
			pp = &t->next;
		}
	}
}

void duk_destroy_heap(duk_context *ctx)
{
	duk_heap *h = ctx->heap;
	/* thread objects must not reach a freed thread in their finalizer */
	for (duk_context *t = h->threads; t != NULL; t = t->next) {
		ctx_free_values(t);
	}
	ctx_free_values(h->main);
	/* clear the opaque of the thread objects is not possible from here: their finalizer
	 * only sets a flag, so keep the structs until the runtime is gone */
	duk_context *keep = h->threads;
	h->threads = NULL;
	for (duk_context *t = keep; t != NULL; t = t->next)
		JS_FreeContext(t->jc);
	JS_FreeContext(h->main->jc);
	for (int b = 0; b < HIDDEN_BUCKETS; b++) {
		struct hidden *e = h->hidden[b];
		while (e != NULL) {
			struct hidden *n = e->next;
			JS_FreeAtomRT(h->rt, e->atom);
			free(e);
			e = n;
		}
		h->hidden[b] = NULL;
	}
	JS_RunGC(h->rt);
	JS_FreeRuntime(h->rt);
	for (unsigned i = 0; i < DEFER_STRINGS; i++)
		h->deferred[i] = NULL;          /* their memory went with the runtime */
	while (keep != NULL) {
		duk_context *n = keep->next;
		free(keep->vals);
		free(keep->cs);
		free(keep);
		keep = n;
	}
	free(h->main->vals);
	free(h->main->cs);
	free(h->main);
	free(h->fin->vals);
	free(h->fin->cs);
	free(h->fin);
	free(h);
}

void duk_get_memory_functions(duk_context *ctx, duk_memory_functions *out)
{
	memset(out, 0, sizeof(*out));
	out->udata = ctx->heap->udata;
}

void duk_gc(duk_context *ctx, duk_uint_t flags)
{
	duk_heap *h = ctx->heap;
	JS_RunGC(h->rt);
	if (h->depth == 0)
		sweep_threads(h, false);
}

duk_idx_t duk_push_thread(duk_context *ctx)
{
	duk_heap *h = ctx->heap;
	JSContext *jc = JS_NewContext(h->rt);
	if (jc == NULL)
		duk_error(ctx, DUK_ERR_ERROR, "no memory for a context");
	duk_context *t = ctx_new(h, jc);
	if (t == NULL) {
		JS_FreeContext(jc);
		duk_error(ctx, DUK_ERR_ERROR, "no memory for a context");
	}
	t->next = h->threads;
	h->threads = t;
	JSValue o = check(ctx, JS_NewObjectClass(ctx->jc, h->cls_thread));
	JS_SetOpaque(o, t);
	return push(ctx, o);
}

duk_context *duk_require_context(duk_context *ctx, duk_idx_t idx)
{
	duk_context *t = JS_GetOpaque(val(ctx, idx), ctx->heap->cls_thread);
	if (t == NULL)
		duk_error(ctx, DUK_ERR_TYPE_ERROR, "not a thread");
	return t;
}

void duk_set_global_object(duk_context *ctx)
{
	int a = slot_req(ctx, -1);
	JSValue g = JS_GetGlobalObject(ctx->jc);
	int r = JS_SetPrototype(ctx->jc, g, ctx->vals[a]);
	if (r < 0) {
		JS_FreeValue(ctx->jc, g);
		rethrow(ctx);
	}
	JS_FreeValue(ctx->jc, ctx->global);
	ctx->global = g;
	duk_pop(ctx);
}

const char *duk_qjs_version(void)
{
	return JS_GetVersion();
}

/* ---- stack -------------------------------------------------------------------------- */

duk_idx_t duk_get_top(duk_context *ctx)
{
	return ctx->top - ctx->bottom;
}

void duk_set_top(duk_context *ctx, duk_idx_t idx)
{
	int a = idx < 0 ? ctx->top + idx : ctx->bottom + idx;
	if (a < ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "invalid stack top %d", idx);
	settop_abs(ctx, a);
}

duk_idx_t duk_normalize_index(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_of(ctx, idx);
	return a < 0 ? DUK_INVALID_INDEX : a - ctx->bottom;
}

void duk_pop_n(duk_context *ctx, duk_idx_t count)
{
	if (count > ctx->top - ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "pop: stack too small");
	settop_abs(ctx, ctx->top - count);
}

void duk_pop(duk_context *ctx) { duk_pop_n(ctx, 1); }
void duk_pop_2(duk_context *ctx) { duk_pop_n(ctx, 2); }
void duk_pop_3(duk_context *ctx) { duk_pop_n(ctx, 3); }

void duk_dup(duk_context *ctx, duk_idx_t from_idx)
{
	int a = slot_req(ctx, from_idx);
	push(ctx, JS_DupValue(ctx->jc, ctx->vals[a]));
}

void duk_dup_top(duk_context *ctx)
{
	duk_dup(ctx, -1);
}

void duk_insert(duk_context *ctx, duk_idx_t to_idx)
{
	int a = slot_req(ctx, to_idx), t = ctx->top - 1;
	JSValue v = ctx->vals[t];
	const char *c = ctx->cs[t];
	memmove(&ctx->vals[a + 1], &ctx->vals[a], (t - a) * sizeof(JSValue));
	memmove(&ctx->cs[a + 1], &ctx->cs[a], (t - a) * sizeof(char *));
	ctx->vals[a] = v;
	ctx->cs[a] = c;
}

void duk_replace(duk_context *ctx, duk_idx_t to_idx)
{
	int a = slot_req(ctx, to_idx), t = ctx->top - 1;
	if (a == t)
		return;
	slot_clear(ctx, a);
	ctx->vals[a] = ctx->vals[t];
	ctx->cs[a] = ctx->cs[t];
	ctx->vals[t] = JS_UNDEFINED;
	ctx->cs[t] = NULL;
	ctx->top--;
}

void duk_remove(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx), t = ctx->top - 1;
	slot_clear(ctx, a);
	memmove(&ctx->vals[a], &ctx->vals[a + 1], (t - a) * sizeof(JSValue));
	memmove(&ctx->cs[a], &ctx->cs[a + 1], (t - a) * sizeof(char *));
	ctx->vals[t] = JS_UNDEFINED;
	ctx->cs[t] = NULL;
	ctx->top--;
}

/* ---- push --------------------------------------------------------------------------- */

void duk_push_undefined(duk_context *ctx) { push(ctx, JS_UNDEFINED); }
void duk_push_null(duk_context *ctx) { push(ctx, JS_NULL); }
void duk_push_boolean(duk_context *ctx, duk_bool_t v) { push(ctx, JS_NewBool(ctx->jc, v != 0)); }
void duk_push_int(duk_context *ctx, duk_int_t v) { push(ctx, JS_NewInt32(ctx->jc, v)); }
void duk_push_uint(duk_context *ctx, duk_uint_t v) { push(ctx, JS_NewUint32(ctx->jc, v)); }
void duk_push_number(duk_context *ctx, duk_double_t v) { push(ctx, JS_NewFloat64(ctx->jc, v)); }

void duk_push_pointer(duk_context *ctx, void *p)
{
	push(ctx, JS_NewFloat64(ctx->jc, (double)(uintptr_t)p));
}

const char *duk_push_lstring(duk_context *ctx, const char *str, duk_size_t len)
{
	if (str == NULL)
		len = 0;
	if (is_hidden(str, len)) {
		struct hidden *e = hidden_get(ctx, str, len);
		push(ctx, JS_AtomToValue(ctx->jc, e->atom));
		return e->name;
	}
	push(ctx, check(ctx, JS_NewStringLen(ctx->jc, str ? str : "", len)));
	return str;
}

const char *duk_push_string(duk_context *ctx, const char *str)
{
	if (str == NULL) {
		push(ctx, JS_NULL);
		return NULL;
	}
	return duk_push_lstring(ctx, str, strlen(str));
}

const char *duk_push_sprintf(duk_context *ctx, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	duk_push_string(ctx, buf);
	return duk_get_string(ctx, -1);
}

void duk_push_this(duk_context *ctx)
{
	push(ctx, JS_DupValue(ctx->jc, ctx->this_val));
}

void duk_push_global_object(duk_context *ctx)
{
	push(ctx, JS_DupValue(ctx->jc, ctx->global));
}

duk_idx_t duk_push_object(duk_context *ctx)
{
	return push(ctx, check(ctx, JS_NewObjectClass(ctx->jc, ctx->heap->cls_obj)));
}

duk_idx_t duk_push_array(duk_context *ctx)
{
	return push(ctx, check(ctx, JS_NewArray(ctx->jc)));
}

void *duk_push_buffer(duk_context *ctx, duk_size_t size, duk_bool_t dynamic)
{
	uint8_t *z = calloc(1, size ? size : 1);
	if (z == NULL)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "buffer: no memory");
	JSValue ab = JS_NewArrayBufferCopy(ctx->jc, z, size);
	free(z);
	push(ctx, check(ctx, ab));
	size_t len;
	return JS_GetArrayBuffer(ctx->jc, &len, ab);
}

void duk_push_buffer_object(duk_context *ctx, duk_idx_t idx_buffer, duk_size_t byte_offset,
			    duk_size_t byte_length, duk_uint_t flags)
{
	JSValue args[3] = { val(ctx, idx_buffer), JS_NewUint32(ctx->jc, byte_offset),
			    JS_NewUint32(ctx->jc, byte_length) };
	push(ctx, check(ctx, JS_NewTypedArray(ctx->jc, 3, args, JS_TYPED_ARRAY_UINT8C)));
}

static JSValue make_error(duk_context *ctx, duk_errcode_t code, const char *msg)
{
	JSValue e;
	switch (code) {
	case DUK_ERR_TYPE_ERROR: JS_ThrowTypeError(ctx->jc, "%s", msg); break;
	case DUK_ERR_RANGE_ERROR: JS_ThrowRangeError(ctx->jc, "%s", msg); break;
	case DUK_ERR_REFERENCE_ERROR: JS_ThrowReferenceError(ctx->jc, "%s", msg); break;
	case DUK_ERR_SYNTAX_ERROR: JS_ThrowSyntaxError(ctx->jc, "%s", msg); break;
	default:
		e = JS_NewError(ctx->jc);
		JS_SetPropertyStr(ctx->jc, e, "message", JS_NewString(ctx->jc, msg));
		return e;
	}
	return JS_GetException(ctx->jc);
}

duk_idx_t duk_push_error_object(duk_context *ctx, duk_errcode_t err_code, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return push(ctx, make_error(ctx, err_code, buf));
}

void duk_push_context_dump(duk_context *ctx)
{
	duk_push_sprintf(ctx, "ctx: top=%d", duk_get_top(ctx));
}

/* ---- types -------------------------------------------------------------------------- */

duk_int_t duk_get_type(duk_context *ctx, duk_idx_t idx)
{
	if (slot_of(ctx, idx) < 0)
		return DUK_TYPE_NONE;
	JSValue v = val(ctx, idx);
	switch (JS_VALUE_GET_NORM_TAG(v)) {
	case JS_TAG_UNDEFINED: return DUK_TYPE_UNDEFINED;
	case JS_TAG_NULL: return DUK_TYPE_NULL;
	case JS_TAG_BOOL: return DUK_TYPE_BOOLEAN;
	case JS_TAG_INT: case JS_TAG_FLOAT64: case JS_TAG_SHORT_BIG_INT: case JS_TAG_BIG_INT:
		return DUK_TYPE_NUMBER;
	case JS_TAG_STRING: case JS_TAG_SYMBOL: return DUK_TYPE_STRING;
	default: return DUK_TYPE_OBJECT;
	}
}

duk_bool_t duk_check_type(duk_context *ctx, duk_idx_t idx, duk_int_t type)
{
	return duk_get_type(ctx, idx) == type;
}

duk_bool_t duk_is_undefined(duk_context *ctx, duk_idx_t idx) { return JS_IsUndefined(val(ctx, idx)); }
duk_bool_t duk_is_null(duk_context *ctx, duk_idx_t idx) { return slot_of(ctx, idx) >= 0 && JS_IsNull(val(ctx, idx)); }
duk_bool_t duk_is_boolean(duk_context *ctx, duk_idx_t idx) { return JS_IsBool(val(ctx, idx)); }
duk_bool_t duk_is_number(duk_context *ctx, duk_idx_t idx) { return JS_IsNumber(val(ctx, idx)); }
duk_bool_t duk_is_string(duk_context *ctx, duk_idx_t idx) { return JS_IsString(val(ctx, idx)); }
duk_bool_t duk_is_function(duk_context *ctx, duk_idx_t idx) { return JS_IsFunction(ctx->jc, val(ctx, idx)); }

/* ---- get ---------------------------------------------------------------------------- */

static double num_of(duk_context *ctx, JSValue v, bool *ok)
{
	(void)ctx;
	switch (JS_VALUE_GET_NORM_TAG(v)) {
	case JS_TAG_INT: *ok = true; return JS_VALUE_GET_INT(v);
	case JS_TAG_FLOAT64: *ok = true; return JS_VALUE_GET_FLOAT64(v);
	default: *ok = false; return 0;
	}
}

static duk_int_t clamp_int(double d)
{
	if (d != d) return 0;
	if (d >= 2147483647.0) return 2147483647;
	if (d <= -2147483648.0) return (duk_int_t)0x80000000;
	return (duk_int_t)d;
}

static duk_uint_t clamp_uint(double d)
{
	if (d != d || d <= 0) return 0;
	if (d >= 4294967295.0) return 0xffffffffu;
	return (duk_uint_t)d;
}

duk_bool_t duk_get_boolean(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val(ctx, idx);
	return JS_IsBool(v) ? JS_VALUE_GET_BOOL(v) : 0;
}

duk_int_t duk_get_int(duk_context *ctx, duk_idx_t idx)
{
	bool ok;
	double d = num_of(ctx, val(ctx, idx), &ok);
	return ok ? clamp_int(d) : 0;
}

duk_uint_t duk_get_uint(duk_context *ctx, duk_idx_t idx)
{
	bool ok;
	double d = num_of(ctx, val(ctx, idx), &ok);
	return ok ? clamp_uint(d) : 0;
}

duk_double_t duk_get_number(duk_context *ctx, duk_idx_t idx)
{
	bool ok;
	double d = num_of(ctx, val(ctx, idx), &ok);
	return ok ? d : __builtin_nan("");
}

void *duk_get_pointer(duk_context *ctx, duk_idx_t idx)
{
	duk_context *f = ctx;
	bool ok;
	double d = num_of(f, val(ctx, idx), &ok);
	return ok ? (void *)(uintptr_t)d : NULL;
}

/* the C string of a string slot (made once, kept with the slot) */
static const char *slot_cstring(duk_context *ctx, int a, duk_size_t *out_len)
{
	JSValue v = ctx->vals[a];
	if (JS_IsSymbol(v)) {
		const char *n = hidden_name(ctx, v);
		if (out_len) *out_len = n ? strlen(n) : 0;
		return n;
	}
	if (!JS_IsString(v)) {
		if (out_len) *out_len = 0;
		return NULL;
	}
	if (ctx->cs[a] == NULL) {
		ctx->cs[a] = JS_ToCString(ctx->jc, v);
		if (ctx->cs[a] == NULL)
			rethrow(ctx);
	}
	if (out_len) *out_len = strlen(ctx->cs[a]);    /* a NUL inside ends it */
	return ctx->cs[a];
}

const char *duk_get_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	int a = slot_of(ctx, idx);
	if (a < 0) {
		if (out_len) *out_len = 0;
		return NULL;
	}
	return slot_cstring(ctx, a, out_len);
}

const char *duk_get_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_get_lstring(ctx, idx, NULL);
}

duk_size_t duk_get_length(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val(ctx, idx);
	if (!JS_IsObject(v) && !JS_IsString(v))
		return 0;
	JSValue l = JS_GetPropertyStr(ctx->jc, v, "length");
	if (JS_IsException(l)) {
		JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
		return 0;
	}
	double d = 0;
	JS_ToFloat64(ctx->jc, &d, l);
	JS_FreeValue(ctx->jc, l);
	return clamp_uint(d);
}

duk_bool_t duk_opt_boolean(duk_context *ctx, duk_idx_t idx, duk_bool_t def_value)
{
	JSValue v = val(ctx, idx);
	if (JS_IsUndefined(v))
		return def_value;
	return duk_require_boolean(ctx, idx);
}

/* ---- require ------------------------------------------------------------------------- */

duk_bool_t duk_require_boolean(duk_context *ctx, duk_idx_t idx)
{
	JSValue v = val(ctx, idx);
	if (!JS_IsBool(v))
		duk_error(ctx, DUK_ERR_TYPE_ERROR, "boolean required");
	return JS_VALUE_GET_BOOL(v);
}

duk_double_t duk_require_number(duk_context *ctx, duk_idx_t idx)
{
	bool ok;
	double d = num_of(ctx, val(ctx, idx), &ok);
	if (!ok)
		duk_error(ctx, DUK_ERR_TYPE_ERROR, "number required");
	return d;
}

duk_int_t duk_require_int(duk_context *ctx, duk_idx_t idx)
{
	return clamp_int(duk_require_number(ctx, idx));
}

const char *duk_require_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	int a = slot_of(ctx, idx);
	if (a < 0 || !JS_IsString(ctx->vals[a]))
		duk_error(ctx, DUK_ERR_TYPE_ERROR, "string required");
	return slot_cstring(ctx, a, out_len);
}

const char *duk_require_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_require_lstring(ctx, idx, NULL);
}

/* ---- coercion --------------------------------------------------------------------------- */

duk_bool_t duk_to_boolean(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx);
	int b = JS_ToBool(ctx->jc, ctx->vals[a]);
	if (b < 0)
		rethrow(ctx);
	slot_set(ctx, a, JS_NewBool(ctx->jc, b));
	return b;
}

static double to_number(duk_context *ctx, int a)
{
	double d;
	if (JS_ToFloat64(ctx->jc, &d, ctx->vals[a]) < 0)
		rethrow(ctx);
	return d;
}

duk_int_t duk_to_int(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx);
	duk_int_t r = clamp_int(to_number(ctx, a));
	slot_set(ctx, a, JS_NewInt32(ctx->jc, r));
	return r;
}

duk_uint_t duk_to_uint(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx);
	duk_uint_t r = clamp_uint(to_number(ctx, a));
	slot_set(ctx, a, JS_NewUint32(ctx->jc, r));
	return r;
}

duk_uint32_t duk_to_uint32(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx);
	int32_t r;
	if (JS_ToInt32(ctx->jc, &r, ctx->vals[a]) < 0)
		rethrow(ctx);
	slot_set(ctx, a, JS_NewUint32(ctx->jc, (uint32_t)r));
	return (uint32_t)r;
}

static void to_string_slot(duk_context *ctx, int a, bool safe)
{
	JSValue v = ctx->vals[a];
	if (JS_IsString(v))
		return;
	const char *hn = hidden_name(ctx, v);
	JSValue s;
	if (hn != NULL) {
		s = JS_NewString(ctx->jc, hn);
	} else if (JS_IsSymbol(v)) {
		s = JS_NewString(ctx->jc, "Symbol()");
	} else {
		s = JS_ToString(ctx->jc, v);
		if (JS_IsException(s)) {
			if (!safe)
				rethrow(ctx);
			JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
			s = JS_NewString(ctx->jc, "Error");
		}
	}
	slot_set(ctx, a, s);
}

const char *duk_to_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	int a = slot_req(ctx, idx);
	to_string_slot(ctx, a, false);
	return slot_cstring(ctx, a, out_len);
}

const char *duk_to_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_to_lstring(ctx, idx, NULL);
}

const char *duk_safe_to_lstring(duk_context *ctx, duk_idx_t idx, duk_size_t *out_len)
{
	int a = slot_req(ctx, idx);
	to_string_slot(ctx, a, true);
	return slot_cstring(ctx, a, out_len);
}

const char *duk_safe_to_string(duk_context *ctx, duk_idx_t idx)
{
	return duk_safe_to_lstring(ctx, idx, NULL);
}

const char *duk_safe_to_stacktrace(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx);
	JSValue v = ctx->vals[a];
	if (JS_IsError(v)) {
		JSValue st = JS_GetPropertyStr(ctx->jc, v, "stack");
		JSValue msg = JS_ToString(ctx->jc, v);
		const char *m = JS_IsException(msg) ? NULL : JS_ToCString(ctx->jc, msg);
		const char *s = JS_IsString(st) ? JS_ToCString(ctx->jc, st) : NULL;
		char *buf = malloc((m ? strlen(m) : 5) + (s ? strlen(s) : 0) + 2);
		if (buf != NULL) {
			sprintf(buf, "%s%s%s", m ? m : "Error", s ? "\n" : "", s ? s : "");
			slot_set(ctx, a, JS_NewString(ctx->jc, buf));
			free(buf);
		}
		if (m) JS_FreeCString(ctx->jc, m);
		if (s) JS_FreeCString(ctx->jc, s);
		if (JS_IsException(msg)) JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
		else JS_FreeValue(ctx->jc, msg);
		if (JS_IsException(st)) JS_FreeValue(ctx->jc, JS_GetException(ctx->jc));
		else JS_FreeValue(ctx->jc, st);
	}
	return duk_safe_to_string(ctx, idx);
}

void duk_concat(duk_context *ctx, duk_idx_t count)
{
	if (count <= 0) {
		duk_push_lstring(ctx, "", 0);
		return;
	}
	int first = ctx->top - count;
	if (first < ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "concat: stack too small");
	size_t total = 0;
	for (int i = first; i < ctx->top; i++) {
		size_t l;
		to_string_slot(ctx, i, false);
		slot_cstring(ctx, i, &l);
		total += l;
	}
	char *buf = malloc(total + 1), *o = buf;
	if (buf == NULL)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "concat: no memory");
	for (int i = first; i < ctx->top; i++) {
		size_t l;
		const char *c = slot_cstring(ctx, i, &l);
		memcpy(o, c, l);
		o += l;
	}
	JSValue r = JS_NewStringLen(ctx->jc, buf, total);
	free(buf);
	settop_abs(ctx, first);
	push(ctx, check(ctx, r));
}

duk_bool_t duk_strict_equals(duk_context *ctx, duk_idx_t idx1, duk_idx_t idx2)
{
	if (slot_of(ctx, idx1) < 0 || slot_of(ctx, idx2) < 0)
		return 0;
	return JS_IsStrictEqual(ctx->jc, val(ctx, idx1), val(ctx, idx2));
}

/* ---- properties ------------------------------------------------------------------------ */

static JSValue obj_at(duk_context *ctx, int a)
{
	JSValue o = ctx->vals[a];
	if (JS_IsUndefined(o) || JS_IsNull(o))
		duk_error(ctx, DUK_ERR_TYPE_ERROR, "cannot read property of %s",
			  JS_IsNull(o) ? "null" : "undefined");
	return o;
}

/* a finalizer's read of the private pointer (the object's properties are gone; by
 * name, no atoms: the runtime may be going away) */
static bool fin_read(duk_context *ctx, int a, const char *key)
{
	if (ctx->fin_obj == NULL || !JS_IsObject(ctx->vals[a]) ||
	    JS_VALUE_GET_PTR(ctx->vals[a]) != ctx->fin_obj)
		return false;
	if (key != NULL && strcmp(key, PRIVATE_NAME) == 0)
		push(ctx, JS_NewFloat64(ctx->jc, (double)(uintptr_t)ctx->fin_priv));
	else
		push(ctx, JS_UNDEFINED);
	return true;
}

static duk_bool_t get_atom(duk_context *ctx, int a, JSAtom atom)     /* pushes */
{
	JSValue v = check(ctx, JS_GetProperty(ctx->jc, obj_at(ctx, a), atom));
	push(ctx, v);
	return !JS_IsUndefined(v);
}

duk_bool_t duk_get_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int a = slot_req(ctx, obj_idx);
	int k = slot_req(ctx, -1);
	if (fin_read(ctx, a, NULL)) {
		duk_replace(ctx, -2);
		return 0;
	}
	JSAtom atom = val_atom(ctx, ctx->vals[k]);
	duk_bool_t r = get_atom(ctx, a, atom);
	JS_FreeAtom(ctx->jc, atom);
	duk_replace(ctx, -2);                   /* value over the key */
	return r;
}

duk_bool_t duk_get_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	int a = slot_req(ctx, obj_idx);
	if (fin_read(ctx, a, key))
		return !JS_IsUndefined(ctx->vals[ctx->top - 1]);
	JSAtom atom = key_atom(ctx, key);
	duk_bool_t r = get_atom(ctx, a, atom);
	JS_FreeAtom(ctx->jc, atom);
	return r;
}

duk_bool_t duk_get_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t arr_idx)
{
	int a = slot_req(ctx, obj_idx);
	JSValue v = check(ctx, JS_GetPropertyUint32(ctx->jc, obj_at(ctx, a), arr_idx));
	push(ctx, v);
	return !JS_IsUndefined(v);
}

duk_bool_t duk_get_global_string(duk_context *ctx, const char *key)
{
	JSAtom atom = key_atom(ctx, key);
	JSValue v = JS_GetProperty(ctx->jc, ctx->global, atom);
	JS_FreeAtom(ctx->jc, atom);
	push(ctx, check(ctx, v));
	return !JS_IsUndefined(v);
}

static void put_atom(duk_context *ctx, int a, JSAtom atom, JSValue v)   /* takes v */
{
	JSValue o = obj_at(ctx, a);
	if (atom == ctx->heap->priv_atom) {
		struct dobj *d = dobj_of(ctx->heap, o, true);
		if (d != NULL) {
			bool ok;
			double p = num_of(ctx, v, &ok);
			d->priv = ok ? (void *)(uintptr_t)p : NULL;
		}
	}
	check_int(ctx, JS_SetProperty(ctx->jc, o, atom, v));
}

duk_bool_t duk_put_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int a = slot_req(ctx, obj_idx);
	int k = slot_req(ctx, -2), vi = slot_req(ctx, -1);
	JSAtom atom = val_atom(ctx, ctx->vals[k]);
	put_atom(ctx, a, atom, JS_DupValue(ctx->jc, ctx->vals[vi]));
	JS_FreeAtom(ctx->jc, atom);
	duk_pop_2(ctx);
	return 1;
}

duk_bool_t duk_put_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	int a = slot_req(ctx, obj_idx);
	int vi = slot_req(ctx, -1);
	JSAtom atom = key_atom(ctx, key);
	put_atom(ctx, a, atom, JS_DupValue(ctx->jc, ctx->vals[vi]));
	JS_FreeAtom(ctx->jc, atom);
	duk_pop(ctx);
	return 1;
}

duk_bool_t duk_put_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t arr_idx)
{
	int a = slot_req(ctx, obj_idx);
	int vi = slot_req(ctx, -1);
	check_int(ctx, JS_SetPropertyUint32(ctx->jc, obj_at(ctx, a), arr_idx,
					    JS_DupValue(ctx->jc, ctx->vals[vi])));
	duk_pop(ctx);
	return 1;
}

duk_bool_t duk_put_global_string(duk_context *ctx, const char *key)
{
	int vi = slot_req(ctx, -1);
	JSAtom atom = key_atom(ctx, key);
	int r = JS_SetProperty(ctx->jc, ctx->global, atom, JS_DupValue(ctx->jc, ctx->vals[vi]));
	JS_FreeAtom(ctx->jc, atom);
	check_int(ctx, r);
	duk_pop(ctx);
	return 1;
}

static duk_bool_t del_atom(duk_context *ctx, int a, JSAtom atom)
{
	int r = JS_DeleteProperty(ctx->jc, obj_at(ctx, a), atom, 0);
	check_int(ctx, r);
	return r != 0;
}

duk_bool_t duk_del_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int a = slot_req(ctx, obj_idx);
	int k = slot_req(ctx, -1);
	JSAtom atom = val_atom(ctx, ctx->vals[k]);
	duk_bool_t r = del_atom(ctx, a, atom);
	JS_FreeAtom(ctx->jc, atom);
	duk_pop(ctx);
	return r;
}

duk_bool_t duk_del_prop_string(duk_context *ctx, duk_idx_t obj_idx, const char *key)
{
	int a = slot_req(ctx, obj_idx);
	JSAtom atom = key_atom(ctx, key);
	duk_bool_t r = del_atom(ctx, a, atom);
	JS_FreeAtom(ctx->jc, atom);
	return r;
}

duk_bool_t duk_del_prop_index(duk_context *ctx, duk_idx_t obj_idx, duk_uarridx_t arr_idx)
{
	int a = slot_req(ctx, obj_idx);
	JSAtom atom = JS_NewAtomUInt32(ctx->jc, arr_idx);
	duk_bool_t r = del_atom(ctx, a, atom);
	JS_FreeAtom(ctx->jc, atom);
	return r;
}

duk_bool_t duk_has_prop(duk_context *ctx, duk_idx_t obj_idx)
{
	int a = slot_req(ctx, obj_idx);
	int k = slot_req(ctx, -1);
	JSAtom atom = val_atom(ctx, ctx->vals[k]);
	int r = JS_HasProperty(ctx->jc, obj_at(ctx, a), atom);
	JS_FreeAtom(ctx->jc, atom);
	check_int(ctx, r);
	duk_pop(ctx);
	return r != 0;
}

void duk_def_prop(duk_context *ctx, duk_idx_t obj_idx, duk_uint_t flags)
{
	int a = slot_req(ctx, obj_idx);
	int n = 1 + !!(flags & DUK_DEFPROP_HAVE_VALUE) + !!(flags & DUK_DEFPROP_HAVE_GETTER) +
		!!(flags & DUK_DEFPROP_HAVE_SETTER);
	int k = ctx->top - n;
	if (k < ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "def_prop: stack too small");
	int i = k + 1;
	JSValue value = JS_UNDEFINED, getter = JS_UNDEFINED, setter = JS_UNDEFINED;
	int qf = JS_PROP_THROW;
	if (flags & DUK_DEFPROP_HAVE_VALUE) { value = ctx->vals[i++]; qf |= JS_PROP_HAS_VALUE; }
	if (flags & DUK_DEFPROP_HAVE_GETTER) { getter = ctx->vals[i++]; qf |= JS_PROP_HAS_GET; }
	if (flags & DUK_DEFPROP_HAVE_SETTER) { setter = ctx->vals[i++]; qf |= JS_PROP_HAS_SET; }
	if (flags & DUK_DEFPROP_HAVE_WRITABLE)
		qf |= JS_PROP_HAS_WRITABLE | ((flags & DUK_DEFPROP_WRITABLE) ? JS_PROP_WRITABLE : 0);
	if (flags & DUK_DEFPROP_HAVE_ENUMERABLE)
		qf |= JS_PROP_HAS_ENUMERABLE | ((flags & DUK_DEFPROP_ENUMERABLE) ? JS_PROP_ENUMERABLE : 0);
	/* Always configurable: the only callers are NetSurf's generated DOM bindings, which ask for
	 * non-configurable methods and attributes, where WebIDL makes them configurable; polyfill.js
	 * replaces the ones the bindings leave empty (querySelector, matches, tagName ...). */
	if (flags & DUK_DEFPROP_HAVE_CONFIGURABLE)
		qf |= JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE;
	JSAtom atom = val_atom(ctx, ctx->vals[k]);
	int r = JS_DefineProperty(ctx->jc, obj_at(ctx, a), atom, value, getter, setter, qf);
	JS_FreeAtom(ctx->jc, atom);
	check_int(ctx, r);
	settop_abs(ctx, k);
}

void duk_get_prototype(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx);
	JSValue p = check(ctx, JS_GetPrototype(ctx->jc, ctx->vals[a]));
	push(ctx, JS_IsNull(p) ? JS_UNDEFINED : p);
}

void duk_set_prototype(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx), pi = slot_req(ctx, -1);
	JSValue o = ctx->vals[a], proto = ctx->vals[pi];
	check_int(ctx, JS_SetPrototype(ctx->jc, o, JS_IsUndefined(proto) ? JS_NULL : proto));
	/* the finalizer comes with the prototype (Duktape inherits it) */
	struct dobj *d = dobj_of(ctx->heap, o, false);
	if (JS_GetClassID(o) == ctx->heap->cls_obj && (d == NULL || d->fin == NULL)) {
		JSValue p = JS_DupValue(ctx->jc, proto);
		while (JS_IsObject(p)) {
			struct dobj *pd = dobj_of(ctx->heap, p, false);
			if (pd != NULL && pd->fin != NULL) {
				d = dobj_of(ctx->heap, o, true);
				if (d != NULL)
					d->fin = pd->fin;
				break;
			}
			JSValue n = JS_GetPrototype(ctx->jc, p);
			JS_FreeValue(ctx->jc, p);
			p = n;
		}
		JS_FreeValue(ctx->jc, p);
	}
	duk_pop(ctx);
}

void duk_set_finalizer(duk_context *ctx, duk_idx_t idx)
{
	int a = slot_req(ctx, idx), fi = slot_req(ctx, -1);
	JSValue f = ctx->vals[fi];
	duk_c_function fn = NULL;
	if (JS_IsObject(f) && JS_VALUE_GET_PTR(f) == ctx->heap->last_cfn_obj)
		fn = ctx->heap->last_cfn;
	struct dobj *d = dobj_of(ctx->heap, ctx->vals[a], fn != NULL);
	if (d != NULL)
		d->fin = fn;
	duk_pop(ctx);
}

/* ---- calls ------------------------------------------------------------------------------ */

static void run_jobs(duk_context *ctx)
{
	JSContext *jc;
	if (ctx->heap->depth != 0)
		return;
	for (int n = 0; n < 10000; n++) {
		int r = JS_ExecutePendingJob(ctx->heap->rt, &jc);
		if (r <= 0) {
			if (r < 0) {
				JSValue e = JS_GetException(jc);
				const char *s = JS_ToCString(jc, e);
				papp_log("js error: (promise job) %s\n", s ? s : "?");
				if (s) JS_FreeCString(jc, s);
				JS_FreeValue(jc, e);
				continue;
			}
			break;
		}
	}
}

/* calls the function at func_abs (this at func_abs + 1 when method): the result or the
 * exception (QuickJS keeps it pending) */
static JSValue call_at(duk_context *ctx, int func_abs, bool method, int nargs)
{
	JSValue func = ctx->vals[func_abs];
	JSValue this_val = method ? ctx->vals[func_abs + 1] : JS_UNDEFINED;
	int first = func_abs + (method ? 2 : 1);
	JSValue *argv = NULL, r;
	if (nargs > 0) {
		argv = malloc(nargs * sizeof(JSValue));       /* the stack may move during the call */
		if (argv == NULL)
			return JS_ThrowOutOfMemory(ctx->jc);
		for (int i = 0; i < nargs; i++)
			argv[i] = JS_DupValue(ctx->jc, ctx->vals[first + i]);
	}
	func = JS_DupValue(ctx->jc, func);
	this_val = JS_DupValue(ctx->jc, this_val);
	ctx->heap->depth++;
	if (JS_VALUE_GET_TAG(func) == JS_TAG_FUNCTION_BYTECODE)
		r = JS_EvalFunction(ctx->jc, func);              /* takes func */
	else {
		r = JS_Call(ctx->jc, func, this_val, nargs, argv);
		JS_FreeValue(ctx->jc, func);
	}
	ctx->heap->depth--;
	JS_FreeValue(ctx->jc, this_val);
	for (int i = 0; i < nargs; i++)
		JS_FreeValue(ctx->jc, argv[i]);
	free(argv);
	return r;
}

static duk_int_t pcall_common(duk_context *ctx, duk_idx_t nargs, bool method)
{
	int func_abs = ctx->top - nargs - (method ? 2 : 1);
	if (nargs < 0 || func_abs < ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "pcall: stack too small");
	JSValue r = call_at(ctx, func_abs, method, nargs);
	duk_int_t rc = DUK_EXEC_SUCCESS;
	if (JS_IsException(r)) {
		r = JS_GetException(ctx->jc);
		rc = DUK_EXEC_ERROR;
	}
	settop_abs(ctx, func_abs);
	push(ctx, r);
	run_jobs(ctx);
	return rc;
}

duk_int_t duk_pcall(duk_context *ctx, duk_idx_t nargs)
{
	return pcall_common(ctx, nargs, false);
}

duk_int_t duk_pcall_method(duk_context *ctx, duk_idx_t nargs)
{
	return pcall_common(ctx, nargs, true);
}

void duk_call(duk_context *ctx, duk_idx_t nargs)
{
	int func_abs = ctx->top - nargs - 1;
	if (nargs < 0 || func_abs < ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "call: stack too small");
	JSValue r = call_at(ctx, func_abs, false, nargs);
	settop_abs(ctx, func_abs);
	if (JS_IsException(r))
		rethrow(ctx);
	push(ctx, r);
}

duk_int_t duk_safe_call(duk_context *ctx, duk_safe_call_function func, void *udata,
			duk_idx_t nargs, duk_idx_t nrets)
{
	int base = ctx->top - nargs;
	if (nargs < 0 || base < ctx->bottom)
		duk_error(ctx, DUK_ERR_RANGE_ERROR, "safe_call: stack too small");
	int old_bottom = ctx->bottom;
	JSValue old_this = ctx->this_val;
	struct catchpoint cp;
	volatile duk_int_t rc = DUK_EXEC_SUCCESS;
	JSValue *rets = NULL;
	int nr = 0;

	ctx->bottom = base;
	ctx->this_val = JS_UNDEFINED;
	cp.prev = ctx->catch;
	ctx->catch = &cp;
	if (setjmp(cp.jb) == 0) {
		duk_ret_t n = func(ctx, udata);
		if (n < 0)
			duk_error(ctx, -n, "error");
		if (n > ctx->top - ctx->bottom)
			n = ctx->top - ctx->bottom;
		nr = n;
		if (nr > 0) {
			rets = malloc(nr * sizeof(JSValue));
			if (rets == NULL)
				nr = 0;
			for (int i = 0; i < nr; i++)
				rets[i] = JS_DupValue(ctx->jc, ctx->vals[ctx->top - n + i]);
		}
	} else {
		rc = DUK_EXEC_ERROR;
	}
	ctx->catch = cp.prev;
	settop_abs(ctx, base);
	ctx->bottom = old_bottom;
	ctx->this_val = old_this;
	if (rc == DUK_EXEC_ERROR) {
		push(ctx, JS_GetException(ctx->jc));
		for (int i = 1; i < nrets; i++)
			push(ctx, JS_UNDEFINED);
	} else {
		for (int i = 0; i < nrets; i++)
			push(ctx, i < nr ? rets[i] : JS_UNDEFINED);
		for (int i = nrets; i < nr; i++)
			JS_FreeValue(ctx->jc, rets[i]);
		free(rets);
	}
	run_jobs(ctx);
	return rc;
}

/* ---- compiling ----------------------------------------------------------------------- */

static JSValue compile(duk_context *ctx, duk_uint_t flags, const char *src, size_t len,
		       const char *filename)
{
	bool fn = (flags & DUK_COMPILE_FUNCTION) != 0;
	char *buf = malloc(len + 4);
	if (buf == NULL)
		return JS_ThrowOutOfMemory(ctx->jc);
	size_t n = 0;
	if (fn) buf[n++] = '(';
	memcpy(buf + n, src, len);
	n += len;
	if (fn) { buf[n++] = '\n'; buf[n++] = ')'; }
	buf[n] = 0;                             /* QuickJS wants the input NUL-terminated */
	int ef = JS_EVAL_TYPE_GLOBAL | ((flags & DUK_COMPILE_STRICT) ? JS_EVAL_FLAG_STRICT : 0);
	JSValue r;
	if (fn) {
		r = JS_Eval(ctx->jc, buf, n, filename ? filename : "function", ef);
	} else {
		r = JS_Eval(ctx->jc, buf, n, filename ? filename : "eval", ef | JS_EVAL_FLAG_COMPILE_ONLY);
	}
	free(buf);
	return r;
}

/* ... filename -> ... function (or the error) */
duk_int_t duk_pcompile_lstring_filename(duk_context *ctx, duk_uint_t flags, const char *src,
					duk_size_t len)
{
	int fa = slot_req(ctx, -1);
	const char *fname = slot_cstring(ctx, fa, NULL);
	JSValue r = compile(ctx, flags, src, len, fname);
	duk_int_t rc = DUK_EXEC_SUCCESS;
	if (JS_IsException(r)) {
		r = JS_GetException(ctx->jc);
		rc = DUK_EXEC_ERROR;
	}
	slot_set(ctx, fa, r);
	return rc;
}

/* ... source filename -> ... function (or the error) */
duk_int_t duk_pcompile(duk_context *ctx, duk_uint_t flags)
{
	int sa = slot_req(ctx, -2), fa = slot_req(ctx, -1);
	size_t len;
	to_string_slot(ctx, sa, true);
	const char *src = slot_cstring(ctx, sa, &len);
	const char *fname = slot_cstring(ctx, fa, NULL);
	JSValue r = compile(ctx, flags, src ? src : "", src ? len : 0, fname);
	duk_int_t rc = DUK_EXEC_SUCCESS;
	if (JS_IsException(r)) {
		r = JS_GetException(ctx->jc);
		rc = DUK_EXEC_ERROR;
	}
	duk_pop_2(ctx);
	push(ctx, r);
	return rc;
}

/* ---- errors ------------------------------------------------------------------------------ */

static void throw_now(duk_context *ctx, duk_errcode_t code, const char *fmt, va_list ap)
	__attribute__((noreturn));
static void throw_now(duk_context *ctx, duk_errcode_t code, const char *fmt, va_list ap)
{
	char buf[512];
	vsnprintf(buf, sizeof(buf), fmt ? fmt : "error", ap);
	JS_Throw(ctx->jc, make_error(ctx, code, buf));
	rethrow(ctx);
	abort();
}

duk_ret_t duk_error(duk_context *ctx, duk_errcode_t err_code, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	throw_now(ctx, err_code, fmt, ap);
}

duk_ret_t duk_generic_error(duk_context *ctx, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	throw_now(ctx, DUK_ERR_ERROR, fmt, ap);
}
