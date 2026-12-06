/*
 * PNG and JPEG images for NetSurf, decoded by stb_image (public domain) instead of
 * libpng / libjpeg. Same shape as content/handlers/image/jpeg.c: the size is read
 * when the data is complete, the picture is decoded by the image cache when shown.
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void)0)
#include "stb_image.h"

#include "utils/utils.h"
#include "utils/messages.h"
#include "utils/log.h"
#include "netsurf/bitmap.h"
#include "content/llcache.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/gui_internal.h"
#include "desktop/bitmap.h"

#include "image/image_cache.h"

#include "stbimage.h"

#include <papp/papp.h>

static nserror nsstb_create(const content_handler *handler, lwc_string *imime_type,
                            const struct http_parameter *params, llcache_handle *llcache,
                            const char *fallback_charset, bool quirks, struct content **c)
{
    struct content *img = calloc(1, sizeof(struct content));
    if (img == NULL)
        return NSERROR_NOMEM;
    nserror error = content__init(img, handler, imime_type, params, llcache, fallback_charset, quirks);
    if (error != NSERROR_OK) {
        free(img);
        return error;
    }
    *c = img;
    return NSERROR_OK;
}

static struct bitmap *nsstb_cache_convert(struct content *c)
{
    size_t size;
    const uint8_t *data = content__get_source_data(c, &size);
    int w, h, n;
    if (data == NULL || size == 0)
        return NULL;
    uint8_t *rgba = stbi_load_from_memory(data, (int)size, &w, &h, &n, 4);
    if (rgba == NULL) {
        papp_log("netsurf: image %u bytes not decoded: %s\n", (unsigned)size, stbi_failure_reason());
        return NULL;
    }
    struct bitmap *bitmap = guit->bitmap->create(w, h, n == 4 || n == 2 ? BITMAP_NONE : BITMAP_OPAQUE);
    uint8_t *pixels = bitmap ? guit->bitmap->get_buffer(bitmap) : NULL;
    if (pixels == NULL) {
        papp_log("netsurf: no memory for a %dx%d image\n", w, h);
        if (bitmap) guit->bitmap->destroy(bitmap);
        stbi_image_free(rgba);
        return NULL;
    }
    size_t stride = guit->bitmap->get_rowstride(bitmap);
    for (int y = 0; y < h; y++)
        memcpy(pixels + stride * y, rgba + (size_t)w * 4 * y, (size_t)w * 4);
    stbi_image_free(rgba);

    bool opaque = (n == 4 || n == 2) ? bitmap_test_opaque((void *)bitmap) : true;
    guit->bitmap->set_opaque(bitmap, opaque);
    bitmap_format_to_client(bitmap, &(bitmap_fmt_t) {
        .layout = BITMAP_LAYOUT_R8G8B8A8,
        .pma = false,
    });
    guit->bitmap->modified(bitmap);
    return bitmap;
}

static bool nsstb_convert(struct content *c)
{
    size_t size;
    const uint8_t *data = content__get_source_data(c, &size);
    int w, h, n;
    union content_msg_data msg_data;

    if (data == NULL || !stbi_info_from_memory(data, (int)size, &w, &h, &n)) {
        msg_data.errordata.errorcode = NSERROR_UNKNOWN;
        msg_data.errordata.errormsg = "Unsupported or broken image";
        content_broadcast(c, CONTENT_MSG_ERROR, &msg_data);
        return false;
    }
    c->width = w;
    c->height = h;
    c->size = (size_t)w * h * 4;
    image_cache_add(c, NULL, nsstb_cache_convert);

    char *title = messages_get_buff(size > 1 && data[0] == 0x89 && data[1] == 'P' ? "PNGTitle" : "JPEGTitle",
                                    nsurl_access_leaf(llcache_handle_get_url(c->llcache)), c->width, c->height);
    if (title != NULL) {
        content__set_title(c, title);
        free(title);
    }
    content_set_ready(c);
    content_set_done(c);
    content_set_status(c, "");
    return true;
}

static nserror nsstb_clone(const struct content *old, struct content **newc)
{
    struct content *img = calloc(1, sizeof(struct content));
    if (img == NULL)
        return NSERROR_NOMEM;
    nserror error = content__clone(old, img);
    if (error != NSERROR_OK) {
        content_destroy(img);
        return error;
    }
    if ((old->status == CONTENT_STATUS_READY || old->status == CONTENT_STATUS_DONE) && !nsstb_convert(img)) {
        content_destroy(img);
        return NSERROR_CLONE_FAILED;
    }
    *newc = img;
    return NSERROR_OK;
}

static const content_handler nsstb_content_handler = {
    .create = nsstb_create,
    .data_complete = nsstb_convert,
    .destroy = image_cache_destroy,
    .redraw = image_cache_redraw,
    .clone = nsstb_clone,
    .get_internal = image_cache_get_internal,
    .type = image_cache_content_type,
    .is_opaque = image_cache_is_opaque,
    .no_share = false,
};

static const char *nsstb_types[] = {
    "image/png", "image/x-png", "image/jpeg", "image/jpg", "image/pjpeg",
};

CONTENT_FACTORY_REGISTER_TYPES(nsstb, nsstb_types, nsstb_content_handler);
