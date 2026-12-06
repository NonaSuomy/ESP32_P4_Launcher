/* Path plotting for the framebuffer frontend (fb_path.c). */
#ifndef NETSURF_PAPP_FB_PATH_H
#define NETSURF_PAPP_FB_PATH_H
#include <libnsfb.h>
#include "utils/errors.h"
#include "netsurf/plot_style.h"
nserror fb_plot_path(nsfb_t *nsfb, const plot_style_t *pstyle, const float *p, unsigned int n,
                     const float transform[6]);
#endif
