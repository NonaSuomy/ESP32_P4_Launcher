/* App path aliases. */
#include <stdlib.h>
#include <string.h>
#include "lx_common.h"

char *lx_path_usb0(const char *path)
{
    if (!path || strncmp(path, "/usb0", 5) || (path[5] && path[5] != '/')) return NULL;
    size_t n = strlen(path);                    /* the copy is one byte shorter, NUL included */
    char *out = malloc(n);
    if (!out) return NULL;
    memcpy(out, "/usb", 4);
    memcpy(out + 4, path + 5, n - 4);
    return out;
}
