/* libnsfb surface on the launcher's display: what gui.c uses from it. */
#ifndef NSFB_PAPP_H
#define NSFB_PAPP_H

enum nsfb_papp_action {
    NSFB_PAPP_BACK, NSFB_PAPP_FORWARD, NSFB_PAPP_RELOAD, NSFB_PAPP_ADDRESS,
    NSFB_PAPP_KEYBOARD, NSFB_PAPP_MENU,
};
typedef void (*nsfb_papp_hook_t)(enum nsfb_papp_action action);

extern int nsfb_papp_scroll_px;          /* pixels for the next MOUSE_4/5 (0 = 100) */
extern int nsfb_papp_hscroll_px;         /* != 0: that MOUSE_4/5 scrolls sideways   */
extern nsfb_papp_hook_t nsfb_papp_hook;

#endif
