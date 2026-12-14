/*
 * state.h — the reading position, kept across launches.
 *
 * The page is stored with the page count it belonged to, so a later layout (another text size or
 * orientation) can put the reader at the same fraction of the chapter.
 */
#ifndef STATE_H
#define STATE_H

/* Returns 1 and fills whatever the caller asked for when the path has a saved place. */
int  state_get(const char *path, int *chapter, int *page, int *pages, int *font, int *rot);
void state_put(const char *path, int chapter, int page, int pages, int font, int rot);

#endif
