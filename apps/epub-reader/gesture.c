/*
 * gesture.c — the thresholds for a tap, a sideways drag and a vertical drag.
 *
 * A tap is small in both axes. A drag has to beat the other axis, so a slightly diagonal swipe
 * still turns the page rather than scrolling the list. Anything between the two — a slow, short
 * movement — is nothing, which is what a finger resting on the panel does.
 */
#include "gesture.h"

#define TAP_PX      14
#define DRAG_X_PX  60
#define DRAG_Y_PX  40

static int iabs(int v) { return v < 0 ? -v : v; }

gesture_t gesture_classify(int dx, int dy)
{
    int ax = iabs(dx), ay = iabs(dy);

    if (ax < TAP_PX && ay < TAP_PX) return GESTURE_TAP;
    if (ax >= DRAG_X_PX && ax > ay) return dx < 0 ? GESTURE_LEFT : GESTURE_RIGHT;
    if (ay >= DRAG_Y_PX && ay > ax) return dy < 0 ? GESTURE_UP : GESTURE_DOWN;
    return GESTURE_NONE;
}
