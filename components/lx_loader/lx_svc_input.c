/*
 * INPT interface: gamepads, keyboard state and the event queue (lx_input).
 * The queue is flushed when an app starts, so it only sees its own events.
 */
#include "lx_services.h"
#include "lx_input.h"

static bool inpt_gamepad(int player, papp_gamepad_t *out)
{
    SVC_ENTER();
    bool c = lx_input_gamepad(player, out);
    SVC_LEAVE();
    return c;
}

static bool inpt_key_down(uint16_t usage)
{
    return lx_input_key_down(usage);
}

static uint16_t inpt_modifiers(void)
{
    return lx_input_modifiers();
}

static bool inpt_poll_event(papp_input_event_t *out)
{
    SVC_ENTER();
    bool r = lx_input_poll_event(out);
    SVC_LEAVE();
    return r;
}

static void inpt_flush(void)
{
    SVC_ENTER();
    lx_input_flush();
    SVC_LEAVE();
}

static bool inpt_keyboard(void)
{
    return lx_input_keyboard_attached();
}

static int inpt_analog(int ch)
{
    return lx_input_analog(ch);
}

static bool inpt_joystick(int player, papp_joystick_t *out)
{
    SVC_ENTER();
    bool c = lx_input_joystick(player, out);
    SVC_LEAVE();
    return c;
}

static bool inpt_motion(int player, papp_motion_t *out)
{
    SVC_ENTER();
    bool c = lx_input_motion(player, out);
    SVC_LEAVE();
    return c;
}

/* The lx_padout task sends it; motors stop at teardown (lx_svc_end_run) */
static bool inpt_rumble(int player, uint16_t strong, uint16_t weak, uint32_t ms)
{
    SVC_ENTER();
    bool c = lx_input_rumble(player, strong, weak, ms);
    SVC_LEAVE();
    return c;
}

/* v5: back to the user's settings at teardown (lx_input_rumble_stop) */
static bool inpt_wheel_range(int player, uint16_t degrees)
{
    SVC_ENTER();
    bool c = lx_input_wheel_range(player, degrees);
    SVC_LEAVE();
    return c;
}

static bool inpt_force(int player, int16_t force)
{
    SVC_ENTER();
    bool c = lx_input_force(player, force);
    SVC_LEAVE();
    return c;
}

static bool inpt_spring(int player, int32_t strength)
{
    SVC_ENTER();
    bool c = lx_input_spring(player, strength);
    SVC_LEAVE();
    return c;
}

/* v6: what came before the app's run is dropped at its start (lx_svc_begin_run) */
static bool inpt_mouse(papp_mouse_t *out)
{
    SVC_ENTER();
    bool c = lx_input_mouse(out);
    SVC_LEAVE();
    return c;
}

const papp_if_inpt_t lx_if_inpt = {
    .hdr = { PAPP_IF_INPT, PAPP_IF_INPT_VER, sizeof(papp_if_inpt_t) },
    .gamepad    = inpt_gamepad,
    .key_down   = inpt_key_down,
    .modifiers  = inpt_modifiers,
    .poll_event = inpt_poll_event,
    .flush      = inpt_flush,
    .analog     = inpt_analog,
    .keyboard   = inpt_keyboard,
    .joystick   = inpt_joystick,
    .motion     = inpt_motion,
    .rumble     = inpt_rumble,
    .wheel_range = inpt_wheel_range,
    .force      = inpt_force,
    .spring     = inpt_spring,
    .mouse      = inpt_mouse,
};
