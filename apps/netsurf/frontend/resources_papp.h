/* NetSurf resources built into the app (gen/netsurf/resources.c, made by tools/embed.py). */
#ifndef RESOURCES_PAPP_H
#define RESOURCES_PAPP_H
#include <stddef.h>
struct papp_resource {
    const char *name;
    const unsigned char *data;
    size_t len;
};
extern const struct papp_resource papp_resources[];

static inline const struct papp_resource *papp_resource_find(const char *name)
{
    for (const struct papp_resource *r = papp_resources; r->name; r++) {
        const char *a = r->name, *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b) return r;
    }
    return NULL;
}
#endif
