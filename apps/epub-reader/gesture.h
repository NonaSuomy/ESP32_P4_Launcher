/*
 * gesture.h — what a touch that just lifted meant.
 *
 * One function, no state: the reader keeps the start and end points, this says which action they
 * describe. Thresholds are in page pixels — the panel is 800x480 in landscape and 480x800 turned,
 * so a drag of 60 px is about a finger's width either way.
 */
#ifndef GESTURE_H
#define GESTURE_H

typedef enum {
    GESTURE_NONE,
    GESTURE_TAP,        /* still: act where it started               */
    GESTURE_LEFT,       /* dragged left: the next page               */
    GESTURE_RIGHT,      /* dragged right: the page before            */
    GESTURE_UP,         /* dragged up: further down the list         */
    GESTURE_DOWN        /* dragged down: further up the list         */
} gesture_t;

gesture_t gesture_classify(int dx, int dy);

#endif
