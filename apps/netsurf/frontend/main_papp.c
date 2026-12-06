/*
 * NetSurf for the ESP32-P4 Launcher: app entry.
 *   no args        the start page (about:welcome, or homepage_url in /sd/netsurf/Choices)
 *   -- <url>       open that address
 * Settings, cookies and the cache live in /sd/netsurf. The network is the launcher's
 * saved one; without one the launcher's Wi-Fi picker comes up first.
 * Part of the NetSurf port for the ESP32-P4 Launcher. GPL-2.0, like NetSurf.
 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <papp/papp.h>

PAPP_MANIFEST(.id = "netsurf.browser", .name = "NetSurf", .version = PAPP_APP_VERSION, .main_stack = 262144);   /* QuickJS recurses on the C stack (duk_qjs.c: 192 KB for scripts) */

int netsurf_fb_main(int argc, char **argv);    /* frontends/framebuffer/gui.c's main */

int main(int argc, char **argv)
{
    mkdir(NETSURF_PAPP_DIR, 0777);

    const papp_if_net_t *net = papp_net();
    if (net && net->up(8000) != PAPP_E_OK)
        papp_ui_wifi();                         /* no network yet: let the user pick one */

    const char *url = NULL;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-') url = argv[i];

    /* the whole display in RGB565 (the surface's format) */
    papp_disp_info_t di = { .width = 800, .height = 480 };
    papp_disp_info(&di);
    static char w[8], h[8];
    snprintf(w, sizeof(w), "%u", di.width);
    snprintf(h, sizeof(h), "%u", di.height);

    char *nargv[12];
    int nargc = 0;
    nargv[nargc++] = "netsurf";
    nargv[nargc++] = "-f";
    nargv[nargc++] = "papp";
    nargv[nargc++] = "-b";
    nargv[nargc++] = "16";
    nargv[nargc++] = "-w";
    nargv[nargc++] = w;
    nargv[nargc++] = "-h";
    nargv[nargc++] = h;
    if (url) nargv[nargc++] = (char *)url;
    nargv[nargc] = NULL;
    papp_log("NetSurf %s starting%s%s\n", PAPP_APP_VERSION, url ? ": " : "", url ? url : "");
    return netsurf_fb_main(nargc, nargv);
}
