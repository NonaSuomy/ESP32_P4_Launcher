/*
 * edu_kit.h: what the education apps (and calc, camera, controller_test, player, speedtest) use
 * on top of the SDK's UI kit, papp/ui.h: the kit's colours under their old short names, and the
 * remote's shared state with its Control screen (BLE Remote, Wi-Fi Remote, ESP-NOW Remote).
 * Apps include it through edu_ui.h; edubuild.py links edu_kit.c into every education app.
 */
#pragma once
#include "papp/ui.h"

/* The colours' old names (papp/ui.h calls them UI_C_*) */
#define C_BG      UI_C_BG
#define C_PANEL   UI_C_PANEL
#define C_RAISED  UI_C_RAISED
#define C_BORDER  UI_C_BORDER
#define C_BLUE    UI_C_BLUE
#define C_TEXT    UI_C_TEXT
#define C_DIM     UI_C_DIM
#define C_FAINT   UI_C_FAINT
#define C_GREEN   UI_C_GREEN
#define C_ORANGE  UI_C_ORANGE
#define C_RED     UI_C_RED
#define C_IN      UI_C_IN
#define C_OUT     UI_C_OUT

/* ── The remote's state and its Control screen (y 112..464) ── */
#define REMOTE_MSG_MAX 32
typedef struct {
    uint8_t mode;                            /* 0 Idle, 1 Run, 2 Test */
    uint8_t level;                           /* 0..100 */
    uint8_t led;                             /* 0 / 1 */
    char    msg[REMOTE_MSG_MAX + 1];
    char    source[48];                      /* "Last change: ..." */
    uint32_t rev;                            /* +1 on every change */
} remote_t;
extern remote_t remote;
extern const char *const remote_mode_name[3];
enum { REMOTE_MODE = 1, REMOTE_LEVEL = 2, REMOTE_LED = 4, REMOTE_MSG = 8 };   /* what changed */

void remote_changed(int what, const char *who);   /* rev++, "Last change: who" */
void remote_draw(const char *hint);               /* hint: the line under the controls */
int  remote_act(int id, int x);                   /* touch: what changed (0: not a remote id) */
int  remote_pad(uint32_t press);                  /* UP/DOWN mode, LEFT/RIGHT level, A LED */
