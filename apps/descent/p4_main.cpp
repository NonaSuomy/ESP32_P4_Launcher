/*
 * Descent (ChocolateDescent) on the ESP32-P4 Launcher: entry point.
 * Game data (registered Descent 1.4 / 1.5): /sd/roms/descent/descent.hog + descent.pig.
 * Pilots, saves, config and scores are written beside them.
 * MIT License (this file); the engine is under the Parallax source license (chocolate/copying.txt).
 */
#include <stdio.h>
#include <string.h>
#include "papp/papp.h"
#include "p4_glue.h"

/* C linkage: a C++ const global is internal and the packer would not find the manifest */
extern "C" const papp_manifest_t __papp_manifest;
PAPP_MANIFEST(.id = "game.descent", .name = "Descent", .version = PAPP_APP_VERSION,
              .main_stack = 262144, .flags = PAPP_MF_STACK_PSRAM);

extern int D_DescentMain(int argc, const char **argv);

static bool have(const char *name)
{
    char path[96];
    snprintf(path, sizeof(path), "%s/%s", P4_DATA_DIR, name);
    return papp_fs() && papp_fs()->size(path) > 0;
}

int main(int argc, char **argv)
{
    if (!have("descent.hog") || !have("descent.pig")) {
        papp_ui_message("Descent",
                        "Game data not found.\n\n"
                        "Copy DESCENT.HOG and DESCENT.PIG from Descent 1\n"
                        "(PC version 1.4 or 1.5) to\n" P4_DATA_DIR "/");
        return 1;
    }
    papp_log("Descent: data in %s, free PSRAM %u KB, internal %u KB\n", P4_DATA_DIR,
             (unsigned)(papp_mem_free_size(PAPP_MEM_LARGE) / 1024),
             (unsigned)(papp_mem_free_size(PAPP_MEM_FAST) / 1024));

    /* the launcher's arguments after the app name go to the engine (e.g. -nosound) */
    static const char *args[16];
    int n = 0;
    args[n++] = "descent";
    for (int i = 1; i < argc && n < 15; i++) args[n++] = argv[i];
    args[n] = NULL;
    int rc = D_DescentMain(n, args);
    p4_shutdown();
    return rc;
}
