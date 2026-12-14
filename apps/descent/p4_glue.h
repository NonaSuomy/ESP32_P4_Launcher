/* Shared declarations of the ESP32-P4 glue for ChocolateDescent. */
#pragma once

#define P4_DATA_DIR "/sd/roms/descent"

#ifdef __cplusplus
extern "C" {
#endif

void p4_shutdown(void);          /* stop the sound thread, free the surface */
void p4_poll_input(void);        /* keyboard + gamepad -> Descent key events */
void p4_check_exit(void);        /* HOME / DevLink stop: leave right away    */
void p4_sound_shutdown(void);
void p4_video_shutdown(void);

extern int p4_menu_depth;        /* > 0 while a newmenu is on screen          */

#ifdef __cplusplus
}
#endif
