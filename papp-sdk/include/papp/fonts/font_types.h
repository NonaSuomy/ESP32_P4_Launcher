/* The bitmap-font format shared by the kit's faces and the clock's digit faces.
 *
 * Kept apart from ui_fonts.h so that a header carrying a large face (ui_fonts_latin1.h)
 * can include the types without also pulling in the 58 KB of ASCII glyphs.
 */
#pragma once
#include <stdint.h>

typedef struct { uint8_t ch, w, h; int8_t x; int16_t y; uint8_t adv; uint32_t off; } cf_glyph_t;
typedef struct { const cf_glyph_t *g; int n; const uint8_t *px; int ascent, height; } cf_font_t;
/* y = top of the glyph below the top of the line; px = 4-bit alpha, two pixels a byte, rows padded */
