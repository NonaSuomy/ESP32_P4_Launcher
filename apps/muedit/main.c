/*
 * μedit, a native PAPP2 text editor for P4 Launcher.
 *
 * It uses P4 Launcher services for display, input, and SD-card files.
 * Licensed under GPL-3.0-or-later; see LICENSE.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>

#include "papp/papp.h"
#include "lvgl.h"
#include "src/misc/lv_text.h"

PAPP_MANIFEST(.id = "tool.muedit", .name = "muEdit", .version = PAPP_APP_VERSION,
              .main_stack = 32768);

#define TEXT_LIMIT (512u * 1024u)
#define PATH_CAP 512
#define KEY_QUEUE_CAP 24
#define UNDO_LIMIT 24
#define UNDO_BYTES_LIMIT (1024u * 1024u)
#define LINE_NUMBER_TEXT_LIMIT (128u * 1024u)
#define TOOLBAR_BUTTON_COUNT 15
#define EDITOR_FONT (&lv_font_unscii_16)

static papp_surface_t *s_surface;
static lv_display_t *s_display;
static lv_indev_t *s_touch;
static lv_indev_t *s_mouse_indev;
static lv_indev_t *s_keypad;
static lv_group_t *s_main_group;
static lv_obj_t *s_toolbar_buttons[TOOLBAR_BUTTON_COUNT];
static unsigned s_toolbar_button_count;
static lv_font_t s_title_font;
static lv_group_t *s_save_group;
static lv_group_t *s_overwrite_group;
static lv_obj_t *s_main_root;
static lv_obj_t *s_save_root;
static lv_obj_t *s_textarea;
static lv_obj_t *s_editor_row;
static lv_obj_t *s_line_gutter;
static lv_obj_t *s_line_numbers;
static lv_obj_t *s_keyboard;
static lv_obj_t *s_save_path;
static lv_obj_t *s_save_keyboard;
static lv_obj_t *s_overwrite_dialog;
static lv_obj_t *s_overwrite_path_label;
static lv_obj_t *s_path_label;
static lv_obj_t *s_app_label;
static lv_obj_t *s_status_label;
static lv_obj_t *s_mouse_cursor;
static lv_obj_t *s_position_label;
static lv_obj_t *s_insert_button;
static lv_obj_t *s_insert_text;
static lv_obj_t *s_find_root;
static lv_obj_t *s_find_text;
static lv_obj_t *s_find_keyboard;
static lv_group_t *s_find_group;
static const papp_if_fs_t *s_fs;
static int s_width = 800;
static int s_height = 480;
static int s_stride;
static bool s_quit;
static bool s_dirty;
static bool s_suppress_change;
static bool s_pad_mouse_click_pending;
static bool s_mouse_click_pending;
static bool s_mouse_left_down;
static bool s_line_numbers_dirty;
static int s_mouse_x, s_mouse_y;
static char s_path[PATH_CAP];
static char s_overwrite_path[PATH_CAP];
static uint32_t s_keys[KEY_QUEUE_CAP];
static int s_key_count;
static uint32_t s_last_key;
static bool s_key_down;
static uint32_t s_previous_buttons;
static uint32_t s_repeat_button;
static int64_t s_repeat_at;
static uint32_t s_pad_pointer_at;
static uint32_t s_pad_pointer_tick;
static int32_t s_pad_pointer_remainder_x;
static int32_t s_pad_pointer_remainder_y;
static uint32_t s_cursor_active_at;
static uint32_t s_line_numbers_update_at;
static int s_mouse_debug_connected = -1;
static uint32_t s_mouse_debug_log_at;
static char *s_undo[UNDO_LIMIT];
static size_t s_undo_len[UNDO_LIMIT];
static size_t s_undo_bytes;
static int s_undo_count;
static int s_undo_pos;
static char *s_clipboard;
static size_t s_clipboard_len;
static bool s_insert_mode = true;
static char s_search[128];
static bool s_selecting;
static uint32_t s_selection_anchor;

typedef enum { ACT_NONE, ACT_OPEN, ACT_NEW, ACT_EXIT } pending_action_t;
static pending_action_t s_pending_action;

static uint32_t tick_ms(void) { return (uint32_t)(papp_time_us() / 1000u); }

/* The pinned Montserrat font omits Greek mu. Reuse its lowercase-u glyph for
 * the title's mu codepoint so the intended symbol never becomes a tofu box. */
static bool title_font_get_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *dsc,
                                     uint32_t letter, uint32_t letter_next)
{
    (void)font;
    if (letter != 0x03BC) return false;
    return lv_font_montserrat_20.get_glyph_dsc(&lv_font_montserrat_20, dsc, 'u', letter_next);
}

static const void *title_font_get_glyph_bitmap(lv_font_glyph_dsc_t *dsc, lv_draw_buf_t *draw_buf)
{
    return lv_font_montserrat_20.get_glyph_bitmap(dsc, draw_buf);
}

static void init_title_font(void)
{
    s_title_font = lv_font_montserrat_20;
    s_title_font.get_glyph_dsc = title_font_get_glyph_dsc;
    s_title_font.get_glyph_bitmap = title_font_get_glyph_bitmap;
    s_title_font.fallback = &lv_font_montserrat_20;
}

static void flush_display(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    if (lv_display_flush_is_last(display)) (void)papp_disp_present(s_surface);
    lv_display_flush_ready(display);
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    papp_touch_point_t point;
    if (papp_disp_touch(s_surface, &point, 1) > 0) {
        data->point.x = point.x;
        data->point.y = point.y;
        data->state = LV_INDEV_STATE_PRESSED;
        return;
    }
    data->state = LV_INDEV_STATE_RELEASED;
}

static void mouse_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    if (s_cursor_active_at && tick_ms() - s_cursor_active_at > 1500)
        lv_obj_add_flag(s_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
    data->point.x = s_mouse_x;
    data->point.y = s_mouse_y;
    data->state = (s_mouse_left_down || s_mouse_click_pending || s_pad_mouse_click_pending)
                      ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->continue_reading = false;
    s_mouse_click_pending = false;
    s_pad_mouse_click_pending = false;
}

/* Poll from the app loop, like NetSurf, so LVGL's timer cannot consume mouse
 * reports too sparsely and lose the K400R's small relative touchpad deltas. */
static void process_mouse(void)
{
    papp_mouse_t mouse = {0};
    bool available = papp_input_mouse(&mouse) && mouse.connected;
    if ((int)available != s_mouse_debug_connected) {
        s_mouse_debug_connected = available;
        papp_log("μedit: USB mouse/touchpad %s\n", available ? "connected" : "not connected");
    }
    s_mouse_left_down = available && (mouse.buttons & PAPP_MOUSE_LEFT) != 0;
    if (!available) return;

    if (mouse.dx || mouse.dy) {
        /* K400R touchpads report small relative counts; match launcher gain. */
        int64_t next_x = (int64_t)s_mouse_x + (int64_t)mouse.dx * 2;
        int64_t next_y = (int64_t)s_mouse_y + (int64_t)mouse.dy * 2;
        s_mouse_x = (int)(next_x < 0 ? 0 : next_x >= s_width ? s_width - 1 : next_x);
        s_mouse_y = (int)(next_y < 0 ? 0 : next_y >= s_height ? s_height - 1 : next_y);
        lv_obj_clear_flag(s_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
        s_cursor_active_at = tick_ms();
        lv_obj_set_pos(s_mouse_cursor, s_mouse_x, s_mouse_y);
        lv_obj_move_foreground(s_mouse_cursor);
        uint32_t now = tick_ms();
        if (now - s_mouse_debug_log_at >= 250) {
            papp_log("μedit: mouse delta %ld,%ld cursor %d,%d\n",
                     (long)mouse.dx, (long)mouse.dy, s_mouse_x, s_mouse_y);
            s_mouse_debug_log_at = now;
        }
    }
    if (s_mouse_left_down || (mouse.clicks & PAPP_MOUSE_LEFT)) {
        lv_obj_clear_flag(s_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
        s_cursor_active_at = tick_ms();
    }
    if (mouse.clicks & PAPP_MOUSE_LEFT) s_mouse_click_pending = true;
}

static void key_push(uint32_t key)
{
    if (s_key_count < KEY_QUEUE_CAP) s_keys[s_key_count++] = key;
}

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    if (s_key_down) {
        s_key_down = false;
        data->state = LV_INDEV_STATE_RELEASED;
    } else if (s_key_count > 0) {
        s_last_key = s_keys[0];
        memmove(s_keys, s_keys + 1, (size_t)--s_key_count * sizeof(s_keys[0]));
        s_key_down = true;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    data->key = s_last_key;
    data->continue_reading = s_key_down || s_key_count > 0;
}

static void set_status(const char *message)
{
    if (s_status_label) lv_label_set_text(s_status_label, message ? message : "");
}

static void set_path(const char *path)
{
    if (!path) path = "Untitled";
    snprintf(s_path, sizeof(s_path), "%s", path);
    if (s_path_label) lv_label_set_text(s_path_label, s_path);
}

static size_t utf8_chars(const char *text)
{
    size_t count = 0;
    for (const unsigned char *p = (const unsigned char *)text; p && *p; ++p)
        if ((*p & 0xC0) != 0x80) ++count;
    return count;
}

static size_t utf8_offset(const char *text, size_t char_index)
{
    size_t chars = 0, bytes = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (p && p[bytes] && chars < char_index) {
        unsigned char c = p[bytes];
        size_t step = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 :
                      (c & 0xF8) == 0xF0 ? 4 : 1;
        bytes += step;
        ++chars;
    }
    return bytes;
}

static void undo_reset(const char *text)
{
    for (int i = 0; i < s_undo_count; ++i) free(s_undo[i]);
    s_undo_count = 0;
    s_undo_pos = -1;
    s_undo_bytes = 0;
    size_t n = text ? strlen(text) : 0;
    if (n + 1 > UNDO_BYTES_LIMIT) return;
    s_undo[0] = strdup(text ? text : "");
    if (!s_undo[0]) return;
    s_undo_len[0] = n;
    s_undo_count = 1;
    s_undo_pos = 0;
    s_undo_bytes = n + 1;
}

static void undo_record(const char *text)
{
    size_t n = strlen(text);
    if (n + 1 > UNDO_BYTES_LIMIT) return;
    if (s_undo_pos >= 0 && s_undo_pos < s_undo_count &&
        s_undo_len[s_undo_pos] == n && !memcmp(s_undo[s_undo_pos], text, n + 1)) return;
    while (s_undo_count > s_undo_pos + 1) {
        --s_undo_count;
        s_undo_bytes -= s_undo_len[s_undo_count] + 1;
        free(s_undo[s_undo_count]);
    }
    while (s_undo_count >= UNDO_LIMIT || s_undo_bytes + n + 1 > UNDO_BYTES_LIMIT) {
        if (s_undo_count <= 1) break;
        s_undo_bytes -= s_undo_len[0] + 1;
        free(s_undo[0]);
        memmove(s_undo, s_undo + 1, (size_t)(s_undo_count - 1) * sizeof(s_undo[0]));
        memmove(s_undo_len, s_undo_len + 1, (size_t)(s_undo_count - 1) * sizeof(s_undo_len[0]));
        --s_undo_count;
        --s_undo_pos;
    }
    if (s_undo_count >= UNDO_LIMIT || s_undo_bytes + n + 1 > UNDO_BYTES_LIMIT) return;
    char *copy = strdup(text);
    if (!copy) return;
    s_undo[s_undo_count] = copy;
    s_undo_len[s_undo_count] = n;
    s_undo_bytes += n + 1;
    s_undo_pos = s_undo_count++;
}

static void update_position(void)
{
    if (!s_position_label || !s_textarea) return;
    const char *text = lv_textarea_get_text(s_textarea);
    uint32_t cursor = lv_textarea_get_cursor_pos(s_textarea);
    uint32_t line = 1, column = 1;
    size_t bytes = 0;
    for (uint32_t i = 0; text[bytes] && i < cursor; ++i) {
        unsigned char c = (unsigned char)text[bytes];
        size_t step = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 :
                      (c & 0xF8) == 0xF0 ? 4 : 1;
        if (c == '\n') { ++line; column = 1; }
        else ++column;
        bytes += step;
    }
    char buf[96];
    snprintf(buf, sizeof(buf), "Ln %u, Col %u  |  %u chars  |  %s",
             (unsigned)line, (unsigned)column, (unsigned)strlen(text), s_dirty ? "Modified" : "Saved");
    lv_label_set_text(s_position_label, buf);
}

static void sync_line_number_scroll(void)
{
    if (!s_textarea || !s_line_gutter) return;
    lv_obj_scroll_to_y(s_line_gutter, lv_obj_get_scroll_y(s_textarea), LV_ANIM_OFF);
}

static void update_line_numbers(void)
{
    if (!s_textarea || !s_line_numbers || !s_editor_row) return;

    const char *text = lv_textarea_get_text(s_textarea);
    size_t logical_lines = 1;
    for (const char *p = text; *p; ++p) if (*p == '\n') ++logical_lines;

    unsigned digits = 1;
    for (size_t n = logical_lines; n >= 10; n /= 10) ++digits;
    if (digits < 2) digits = 2;
    int32_t digit_width = lv_font_get_glyph_width(EDITOR_FONT, '0', '0');
    if (digit_width < 1) digit_width = 8;
    lv_obj_set_width(s_line_gutter, digits * digit_width + 18);
    lv_obj_update_layout(s_editor_row);

    int32_t text_width = lv_obj_get_content_width(s_textarea);
    if (text_width < 40) text_width = 40;
    int32_t line_height = lv_font_get_line_height(EDITOR_FONT);
    if (line_height < 1) line_height = 1;
    int32_t line_space = lv_obj_get_style_text_line_space(s_textarea, LV_PART_MAIN);
    int32_t row_stride = line_height + line_space;
    if (row_stride < 1) row_stride = 1;
    lv_obj_set_style_text_line_space(s_line_numbers, line_space, 0);

    char *numbers = malloc(LINE_NUMBER_TEXT_LIMIT);
    if (!numbers) {
        lv_label_set_text(s_line_numbers, "");
        s_line_numbers_dirty = false;
        return;
    }
    size_t used = 0;
    size_t line_number = 1;
    const char *line = text;
    bool truncated = false;
    for (;;) {
        const char *end = strchr(line, '\n');
        size_t bytes = end ? (size_t)(end - line) : strlen(line);
        char *line_text = malloc(bytes + 1);
        if (!line_text) break;
        memcpy(line_text, line, bytes);
        line_text[bytes] = '\0';

        lv_point_t measured = {0};
        if (bytes)
            lv_text_get_size(&measured, line_text, EDITOR_FONT, 0, line_space,
                             text_width, LV_TEXT_FLAG_NONE);
        free(line_text);
        size_t visual_rows = bytes && measured.y > 0
            ? (size_t)(measured.y + line_space + row_stride - 1) / (size_t)row_stride : 1;
        if (!visual_rows) visual_rows = 1;

        for (size_t row = 0; row < visual_rows; ++row) {
            int written = row == 0
                ? snprintf(numbers + used, LINE_NUMBER_TEXT_LIMIT - used, "%0*zu\n",
                           (int)digits, line_number)
                : snprintf(numbers + used, LINE_NUMBER_TEXT_LIMIT - used, "\n");
            if (written < 0 || (size_t)written >= LINE_NUMBER_TEXT_LIMIT - used) {
                truncated = true;
                break;
            }
            used += (size_t)written;
        }
        if (truncated || !end) break;
        ++line_number;
        line = end + 1;
    }
    if (truncated && used + 5 < LINE_NUMBER_TEXT_LIMIT) {
        memcpy(numbers + used, "...\n", 5);
        used += 4;
    }
    numbers[used] = '\0';
    lv_label_set_text(s_line_numbers, numbers);
    free(numbers);
    s_line_numbers_dirty = false;
    sync_line_number_scroll();
}

static void schedule_line_numbers(void)
{
    s_line_numbers_dirty = true;
    s_line_numbers_update_at = tick_ms() + 180;
}

static void editor_scroll_event(lv_event_t *event)
{
    (void)event;
    sync_line_number_scroll();
}

static void apply_history(int position)
{
    if (position < 0 || position >= s_undo_count || position == s_undo_pos) return;
    s_undo_pos = position;
    s_suppress_change = true;
    lv_textarea_set_text(s_textarea, s_undo[position]);
    uint32_t cursor = lv_textarea_get_cursor_pos(s_textarea);
    uint32_t len = (uint32_t)utf8_chars(s_undo[position]);
    lv_textarea_set_cursor_pos(s_textarea, cursor > len ? (int32_t)len : (int32_t)cursor);
    s_suppress_change = false;
    schedule_line_numbers();
    s_dirty = true;
    set_status(position < s_undo_count - 1 ? "Undo/Redo changes are not saved" : "Modified");
    update_position();
}

static void selection_update(void)
{
    if (!s_textarea || !s_selecting) return;
    lv_obj_t *label = lv_textarea_get_label(s_textarea);
    uint32_t cursor = lv_textarea_get_cursor_pos(s_textarea);
    lv_label_set_text_selection_start(label, s_selection_anchor < cursor ? s_selection_anchor : cursor);
    lv_label_set_text_selection_end(label, s_selection_anchor < cursor ? cursor : s_selection_anchor);
}

static void copy_selection(void)
{
    lv_obj_t *label = lv_textarea_get_label(s_textarea);
    uint32_t a = lv_label_get_text_selection_start(label);
    uint32_t b = lv_label_get_text_selection_end(label);
    const char *text = lv_textarea_get_text(s_textarea);
    size_t char_len = utf8_chars(text);
    if (a == LV_DRAW_LABEL_NO_TXT_SEL || b == LV_DRAW_LABEL_NO_TXT_SEL || a == b || a > char_len || b > char_len) {
        set_status("Select text before copying");
        return;
    }
    if (a > b) { uint32_t t = a; a = b; b = t; }
    size_t byte_a = utf8_offset(text, a), byte_b = utf8_offset(text, b);
    char *copy = malloc(byte_b - byte_a + 1);
    if (!copy) { set_status("Not enough memory for clipboard"); return; }
    memcpy(copy, text + byte_a, byte_b - byte_a);
    copy[byte_b - byte_a] = '\0';
    free(s_clipboard);
    s_clipboard = copy;
    s_clipboard_len = byte_b - byte_a;
    set_status("Selection copied");
}

static bool has_selection(void)
{
    if (!s_textarea) return false;
    lv_obj_t *label = lv_textarea_get_label(s_textarea);
    uint32_t a = lv_label_get_text_selection_start(label);
    uint32_t b = lv_label_get_text_selection_end(label);
    return a != LV_LABEL_TEXT_SELECTION_OFF && b != LV_LABEL_TEXT_SELECTION_OFF && a != b;
}

static void paste_clipboard(void)
{
    if (!s_clipboard || !s_clipboard_len) { set_status("Clipboard is empty"); return; }
    lv_textarea_add_text(s_textarea, s_clipboard);
}

static void select_all_text(void)
{
    if (!s_textarea) return;
    s_selection_anchor = 0;
    s_selecting = true;
    lv_textarea_set_text_selection(s_textarea, true);
    lv_label_set_text_selection_start(lv_textarea_get_label(s_textarea), 0);
    lv_label_set_text_selection_end(lv_textarea_get_label(s_textarea),
                                    (uint32_t)utf8_chars(lv_textarea_get_text(s_textarea)));
    set_status("All text selected");
}

static void type_character(uint32_t ch)
{
    if (!s_textarea || ch < 32) return;
    if (s_selecting) {
        uint32_t a = lv_label_get_text_selection_start(lv_textarea_get_label(s_textarea));
        uint32_t b = lv_label_get_text_selection_end(lv_textarea_get_label(s_textarea));
        const char *src = lv_textarea_get_text(s_textarea);
        size_t char_len = utf8_chars(src);
        if (a != LV_LABEL_TEXT_SELECTION_OFF && b != LV_LABEL_TEXT_SELECTION_OFF && a <= char_len && b <= char_len) {
            if (a > b) { uint32_t t = a; a = b; b = t; }
            size_t byte_a = utf8_offset(src, a), byte_b = utf8_offset(src, b);
            char encoded[5] = {0};
            size_t enc = ch < 0x80 ? (encoded[0] = (char)ch, 1) :
                         ch < 0x800 ? (encoded[0] = (char)(0xC0 | (ch >> 6)), encoded[1] = (char)(0x80 | (ch & 0x3F)), 2) :
                         ch < 0x10000 ? (encoded[0] = (char)(0xE0 | (ch >> 12)), encoded[1] = (char)(0x80 | ((ch >> 6) & 0x3F)), encoded[2] = (char)(0x80 | (ch & 0x3F)), 3) :
                         (encoded[0] = (char)(0xF0 | (ch >> 18)), encoded[1] = (char)(0x80 | ((ch >> 12) & 0x3F)), encoded[2] = (char)(0x80 | ((ch >> 6) & 0x3F)), encoded[3] = (char)(0x80 | (ch & 0x3F)), 4);
            size_t byte_len = strlen(src);
            char *out = malloc(byte_len - (byte_b - byte_a) + enc + 1);
            if (!out) return;
            memcpy(out, src, byte_a);
            memcpy(out + byte_a, encoded, enc);
            memcpy(out + byte_a + enc, src + byte_b, byte_len - byte_b + 1);
            s_suppress_change = true;
            lv_textarea_set_text(s_textarea, out);
            lv_textarea_set_cursor_pos(s_textarea, (int32_t)a + 1);
            s_suppress_change = false;
            free(out);
            undo_record(lv_textarea_get_text(s_textarea));
            schedule_line_numbers();
            s_dirty = true;
            s_selecting = false;
            lv_textarea_clear_selection(s_textarea);
            update_position();
            return;
        }
    }
    if (!s_insert_mode && ch != '\n') {
        const char *src = lv_textarea_get_text(s_textarea);
        uint32_t pos = lv_textarea_get_cursor_pos(s_textarea);
        size_t char_len = utf8_chars(src), byte_pos = utf8_offset(src, pos);
        if (pos < char_len && src[byte_pos] != '\n') {
            size_t next = utf8_offset(src, (size_t)pos + 1);
            size_t len = strlen(src);
            char encoded[5] = {0};
            size_t enc = ch < 0x80 ? (encoded[0] = (char)ch, 1) :
                         ch < 0x800 ? (encoded[0] = (char)(0xC0 | (ch >> 6)), encoded[1] = (char)(0x80 | (ch & 0x3F)), 2) :
                         ch < 0x10000 ? (encoded[0] = (char)(0xE0 | (ch >> 12)), encoded[1] = (char)(0x80 | ((ch >> 6) & 0x3F)), encoded[2] = (char)(0x80 | (ch & 0x3F)), 3) :
                         (encoded[0] = (char)(0xF0 | (ch >> 18)), encoded[1] = (char)(0x80 | ((ch >> 12) & 0x3F)), encoded[2] = (char)(0x80 | ((ch >> 6) & 0x3F)), encoded[3] = (char)(0x80 | (ch & 0x3F)), 4);
            char *out = malloc(len - (next - byte_pos) + enc + 1);
            if (!out) return;
            memcpy(out, src, byte_pos);
            memcpy(out + byte_pos, encoded, enc);
            memcpy(out + byte_pos + enc, src + next, len - next + 1);
            s_suppress_change = true;
            lv_textarea_set_text(s_textarea, out);
            lv_textarea_set_cursor_pos(s_textarea, (int32_t)pos + 1);
            s_suppress_change = false;
            free(out);
            undo_record(lv_textarea_get_text(s_textarea));
            schedule_line_numbers();
            s_dirty = true;
            update_position();
            return;
        }
    }
    lv_textarea_add_char(s_textarea, ch);
}

static void textarea_insert_event(lv_event_t *event)
{
    if (s_insert_mode) return;
    const char *inserted = (const char *)lv_event_get_param(event);
    if (!inserted || !*inserted || *inserted == '\n' || *inserted == '\r' ||
        lv_textarea_text_is_selected(s_textarea)) return;
    const char *text = lv_textarea_get_text(s_textarea);
    uint32_t pos = lv_textarea_get_cursor_pos(s_textarea);
    if (pos < utf8_chars(text) && text[utf8_offset(text, pos)] != '\n')
        lv_textarea_delete_char_forward(s_textarea);
}

static void delete_selection(void)
{
    lv_obj_t *label = lv_textarea_get_label(s_textarea);
    uint32_t a = lv_label_get_text_selection_start(label);
    uint32_t b = lv_label_get_text_selection_end(label);
    const char *src = lv_textarea_get_text(s_textarea);
    size_t len = strlen(src), char_len = utf8_chars(src);
    if (a == LV_LABEL_TEXT_SELECTION_OFF || b == LV_LABEL_TEXT_SELECTION_OFF || a > char_len || b > char_len) return;
    if (a > b) { uint32_t t = a; a = b; b = t; }
    size_t byte_a = utf8_offset(src, a), byte_b = utf8_offset(src, b);
    char *out = malloc(len - (byte_b - byte_a) + 1);
    if (!out) return;
    memcpy(out, src, byte_a);
    memcpy(out + byte_a, src + byte_b, len - byte_b + 1);
    s_suppress_change = true;
    lv_textarea_set_text(s_textarea, out);
    lv_textarea_set_cursor_pos(s_textarea, (int32_t)a);
    s_suppress_change = false;
    free(out);
    schedule_line_numbers();
    undo_record(lv_textarea_get_text(s_textarea));
    s_dirty = true;
    s_selecting = false;
    lv_textarea_clear_selection(s_textarea);
    update_position();
}

static void cut_selection(void)
{
    if (!has_selection()) {
        set_status("Select text before cutting");
        return;
    }
    copy_selection();
    delete_selection();
    set_status("Selection cut");
}

static bool valid_sd_path(const char *path)
{
    if (!path || strncmp(path, "/sd/", 4) != 0 || strlen(path) >= PATH_CAP) return false;
    if (strstr(path, "/../") || strstr(path, "/./") || strstr(path, "//")) return false;
    size_t n = strlen(path);
    return n > 4 && strcmp(path + n - 3, "/..") != 0 && strcmp(path + n - 2, "/.") != 0;
}

static void mark_clean(void)
{
    s_dirty = false;
    if (s_status_label) lv_label_set_text(s_status_label, "Saved");
    update_position();
}

static bool load_text_file(const char *path)
{
    if (!s_fs || !s_fs->size || !s_fs->open || !s_fs->read || !s_fs->close) return false;
    long size = s_fs->size(path);
    if (size < 0) {
        set_status("Could not open that file.");
        return false;
    }
    if ((unsigned long)size > TEXT_LIMIT) {
        set_status("File is larger than the 512 KB text limit.");
        papp_ui_message("muEdit", "This build opens text files up to 512 KB.");
        return false;
    }
    char *buffer = (char *)malloc((size_t)size + 1u);
    if (!buffer) {
        set_status("Not enough memory to open this file.");
        return false;
    }
    papp_file_t *file = s_fs->open(path, "rb");
    if (!file) {
        free(buffer);
        set_status("Could not open that file.");
        return false;
    }
    size_t done = 0;
    while (done < (size_t)size) {
        size_t n = s_fs->read(file, buffer + done, (size_t)size - done);
        if (!n) break;
        done += n;
    }
    int close_result = s_fs->close(file);
    if (done != (size_t)size || close_result != 0) {
        free(buffer);
        set_status("The file could not be read completely.");
        return false;
    }
    if (memchr(buffer, '\0', done)) {
        free(buffer);
        set_status("That file contains binary data.");
        papp_ui_message("muEdit", "Choose a text file. Binary files are not editable here.");
        return false;
    }
    buffer[done] = '\0';
    s_suppress_change = true;
    lv_textarea_set_text(s_textarea, buffer);
    s_suppress_change = false;
    schedule_line_numbers();
    undo_reset(buffer);
    s_selecting = false;
    lv_textarea_clear_selection(s_textarea);
    free(buffer);
    set_path(path);
    mark_clean();
    return true;
}

static bool make_parent_dirs(const char *path)
{
    if (!s_fs || !s_fs->mkdir) return false;
    char parent[PATH_CAP];
    snprintf(parent, sizeof(parent), "%s", path);
    char *slash = strrchr(parent, '/');
    if (!slash || slash <= parent + 3) return true;
    *slash = '\0';
    for (char *p = parent + 4; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        (void)s_fs->mkdir(parent);
        *p = '/';
    }
    (void)s_fs->mkdir(parent);
    return true;
}

static bool write_text_file(const char *path)
{
    if (!valid_sd_path(path) || !s_fs || !s_fs->open || !s_fs->write || !s_fs->close) {
        set_status("Use a valid path under /sd/.");
        return false;
    }
    const char *text = lv_textarea_get_text(s_textarea);
    size_t length = strlen(text);
    if (length > TEXT_LIMIT) {
        set_status("This document exceeds the 512 KB save limit.");
        return false;
    }
    (void)make_parent_dirs(path);
    /* Write <path>.tmp first and put it in place only once it is complete, so a failed write
     * (card full, card pulled) leaves the original file as it was. Needs FS v2 (rename);
     * an older launcher writes the file directly, as before. */
    const bool safe = s_fs->hdr.version >= 2 && s_fs->rename && s_fs->remove;
    char tmp[PATH_CAP + 8];
    const char *target = path;
    if (safe) {
        if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
            set_status("The path is too long.");
            return false;
        }
        target = tmp;
    }
    papp_file_t *file = s_fs->open(target, "wb");
    if (!file) {
        set_status("Could not create the destination file.");
        return false;
    }
    size_t done = 0;
    while (done < length) {
        size_t n = s_fs->write(file, text + done, length - done);
        if (!n) break;
        done += n;
    }
    int close_result = s_fs->close(file);
    if (done != length || close_result != 0) {
        if (safe) (void)s_fs->remove(tmp);
        set_status(safe ? "Could not save: the file on the card is unchanged." :
                          "The file was not saved completely.");
        return false;
    }
    if (safe) {
        /* FAT's rename doesn't replace an existing file: remove the original first. If the
         * rename still fails, the text is kept in <path>.tmp. */
        if (s_fs->size(path) >= 0) (void)s_fs->remove(path);
        if (s_fs->rename(tmp, path) != 0) {
            set_status("Saved as .tmp: could not rename it over the original.");
            return false;
        }
    }
    set_path(path);
    mark_clean();
    return true;
}

static void do_open(void)
{
    static const papp_pick_cfg_t cfg = {
        .title = "Open text file",
        .root = "/sd",
        .extensions = ".txt,.md,.json,.cfg,.ini,.yaml,.yml,.xml,.html,.htm,.css,.js,.c,.h,.cpp,.hpp,.sh,.py,.csv,.log,.conf,.toml,.lua,.rs,.java,.go,.ts",
        .flags = PAPP_PICK_FILES_F
    };
    papp_pick_result_t result = {0};
    if (papp_ui_pick_file(&cfg, &result) > PAPP_PICK_CANCEL) (void)load_text_file(result.path);
}

static void clear_document(void)
{
    s_suppress_change = true;
    lv_textarea_set_text(s_textarea, "");
    s_suppress_change = false;
    schedule_line_numbers();
    set_path("Untitled");
    mark_clean();
    undo_reset("");
    s_selecting = false;
    lv_textarea_clear_selection(s_textarea);
    lv_group_focus_obj(s_textarea);
}

static void perform_pending_action(void);
static void begin_save_as(void);

/* Return: 1 saved, 0 opened the Save As view, -1 failed. */
static int save_current(void)
{
    if (valid_sd_path(s_path)) return write_text_file(s_path) ? 1 : -1;
    begin_save_as();
    return 0;
}

static void request_action(pending_action_t action)
{
    if (!s_dirty) {
        s_pending_action = action;
        perform_pending_action();
        return;
    }
    static const char *const choices[] = { "Save", "Discard changes", "Cancel" };
    int selected = papp_ui_menu("Unsaved changes", choices, 3, 0);
    if (selected == 2 || selected < 0) return;
    s_pending_action = action;
    if (selected == 0) {
        int result = save_current();
        if (result == 1) perform_pending_action();
        else if (result < 0) s_pending_action = ACT_NONE;
    } else {
        perform_pending_action();
    }
}

static void perform_pending_action(void)
{
    pending_action_t action = s_pending_action;
    s_pending_action = ACT_NONE;
    if (action == ACT_OPEN) do_open();
    else if (action == ACT_NEW) clear_document();
    else if (action == ACT_EXIT) s_quit = true;
}

static void save_screen_close(bool saved)
{
    lv_indev_set_group(s_keypad, s_main_group);
    lv_screen_load(s_main_root);
    if (s_overwrite_group) {
        lv_group_delete(s_overwrite_group);
        s_overwrite_group = NULL;
    }
    if (s_save_group) {
        lv_group_delete(s_save_group);
        s_save_group = NULL;
    }
    if (s_save_root) {
        lv_obj_del(s_save_root);
        s_save_root = NULL;
        s_save_keyboard = NULL;
        s_save_path = NULL;
    }
    s_overwrite_dialog = NULL;
    s_overwrite_path_label = NULL;
    if (s_textarea) lv_group_focus_obj(s_textarea);
    if (saved) perform_pending_action();
    else s_pending_action = ACT_NONE;
}

static void close_overwrite_dialog(void)
{
    if (s_overwrite_dialog) lv_obj_del(s_overwrite_dialog);
    s_overwrite_dialog = NULL;
    s_overwrite_path_label = NULL;
    lv_indev_set_group(s_keypad, s_save_group);
    if (s_overwrite_group) lv_group_delete(s_overwrite_group);
    s_overwrite_group = NULL;
    if (s_save_path) lv_group_focus_obj(s_save_path);
}

static void overwrite_dialog_event(lv_event_t *event)
{
    intptr_t action = (intptr_t)lv_event_get_user_data(event);
    if (action == 1) {
        if (write_text_file(s_overwrite_path)) save_screen_close(true);
        else if (s_overwrite_path_label)
            lv_label_set_text(s_overwrite_path_label, "Could not save the file. Check the path and SD card.");
        return;
    }
    close_overwrite_dialog();
}

static lv_obj_t *overwrite_dialog_button(lv_obj_t *parent, const char *text, intptr_t action)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, 190, 48);
    lv_obj_set_style_border_width(button, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_border_color(button, lv_color_hex(0x55D8FF), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(button, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_color(button, lv_color_hex(0x55D8FF), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(button, 1, LV_STATE_FOCUSED);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    lv_group_add_obj(s_overwrite_group, button);
    lv_obj_add_event_cb(button, overwrite_dialog_event, LV_EVENT_CLICKED, (void *)action);
    return button;
}

static void show_overwrite_dialog(const char *path)
{
    if (s_overwrite_dialog || !s_save_root) return;
    snprintf(s_overwrite_path, sizeof(s_overwrite_path), "%s", path);
    s_overwrite_dialog = lv_obj_create(s_save_root);
    lv_obj_set_size(s_overwrite_dialog, LV_PCT(100), LV_PCT(100));
    lv_obj_center(s_overwrite_dialog);
    lv_obj_set_style_pad_all(s_overwrite_dialog, 0, 0);
    lv_obj_set_style_border_width(s_overwrite_dialog, 0, 0);
    lv_obj_set_style_radius(s_overwrite_dialog, 0, 0);
    lv_obj_set_style_bg_color(s_overwrite_dialog, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_overwrite_dialog, LV_OPA_70, 0);
    lv_obj_set_scrollbar_mode(s_overwrite_dialog, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *panel = lv_obj_create(s_overwrite_dialog);
    lv_obj_set_size(panel, LV_PCT(76), 210);
    lv_obj_center(panel);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x17212B), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(0x4D6072), 0);
    lv_obj_set_style_border_width(panel, 2, 0);

    lv_obj_t *title = lv_label_create(panel);
    lv_label_set_text(title, "File already exists");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);
    s_overwrite_path_label = lv_label_create(panel);
    lv_obj_set_width(s_overwrite_path_label, LV_PCT(90));
    lv_label_set_long_mode(s_overwrite_path_label, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_overwrite_path_label, path);
    lv_obj_align(s_overwrite_path_label, LV_ALIGN_TOP_MID, 0, 66);

    lv_obj_t *buttons = lv_obj_create(panel);
    lv_obj_set_size(buttons, LV_PCT(100), 56);
    lv_obj_align(buttons, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_set_style_pad_all(buttons, 0, 0);
    lv_obj_set_style_pad_column(buttons, 16, 0);
    lv_obj_set_style_border_width(buttons, 0, 0);
    lv_obj_set_style_bg_opa(buttons, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(buttons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(buttons, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_overwrite_group = lv_group_create();
    lv_obj_t *overwrite = overwrite_dialog_button(buttons, "Overwrite", 1);
    overwrite_dialog_button(buttons, "Cancel", 0);
    lv_indev_set_group(s_keypad, s_overwrite_group);
    lv_group_focus_obj(overwrite);
}

static void save_as_event(lv_event_t *event)
{
    const intptr_t action = (intptr_t)lv_event_get_user_data(event);
    if (action == 0) {
        save_screen_close(false);
        return;
    }
    const char *path = lv_textarea_get_text(s_save_path);
    if (!valid_sd_path(path)) {
        papp_ui_message("Save As", "Enter a full file path under /sd/, for example /sd/documents/notes.txt.");
        return;
    }
    if (s_fs && s_fs->size && s_fs->size(path) >= 0) {
        show_overwrite_dialog(path);
        return;
    }
    if (write_text_file(path)) save_screen_close(true);
}

static lv_obj_t *make_button(lv_obj_t *parent, lv_group_t *group, const char *label,
                             int width, lv_event_cb_t callback, intptr_t user_data,
                             const char *controller_key)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, width, 48);
    lv_obj_set_style_border_width(button, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_border_color(button, lv_color_hex(0x55D8FF), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(button, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_color(button, lv_color_hex(0x55D8FF), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(button, 1, LV_STATE_FOCUSED);
    lv_obj_set_style_pad_hor(button, 3, 0);
    lv_obj_set_style_pad_column(button, 3, 0);
    lv_obj_set_flex_flow(button, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(button, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (controller_key) {
        bool face = strlen(controller_key) == 1 &&
                    (controller_key[0] == 'A' || controller_key[0] == 'B' ||
                     controller_key[0] == 'X' || controller_key[0] == 'Y' ||
                     controller_key[0] == '+' || controller_key[0] == '-');
        bool capture = strcmp(controller_key, "CAP") == 0;
        lv_obj_t *badge = lv_obj_create(button);
        lv_obj_set_size(badge, face ? 22 : capture ? 31 : 26, 22);
        lv_obj_set_style_radius(badge, face ? LV_RADIUS_CIRCLE : 6, 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(badge, 1, 0);
        lv_obj_set_style_border_color(badge, lv_color_hex(0xE6EEF4), 0);
        lv_obj_set_style_pad_all(badge, 0, 0);
        lv_obj_clear_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *key = lv_label_create(badge);
        lv_label_set_text(key, capture ? "CAP" : controller_key);
        lv_obj_set_style_text_font(key, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(key, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(key);
    }
    lv_obj_t *text = lv_label_create(button);
    lv_label_set_text(text, label);
    lv_obj_set_style_text_font(text, &lv_font_montserrat_14, 0);
    if (label && strcmp(label, "Insert") == 0) s_insert_text = text;
    if (group) lv_group_add_obj(group, button);
    if (group == s_main_group && s_toolbar_button_count < TOOLBAR_BUTTON_COUNT)
        s_toolbar_buttons[s_toolbar_button_count++] = button;
    if (callback) lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, (void *)user_data);
    return button;
}

static void close_find(void)
{
    lv_indev_set_group(s_keypad, s_main_group);
    lv_screen_load(s_main_root);
    if (s_find_root) lv_obj_del(s_find_root);
    s_find_root = s_find_text = s_find_keyboard = NULL;
    if (s_find_group) lv_group_delete(s_find_group);
    s_find_group = NULL;
    lv_group_focus_obj(s_textarea);
}

static void find_next(void)
{
    if (!s_find_text) return;
    const char *query = lv_textarea_get_text(s_find_text);
    if (!query || !*query) { set_status("Enter text to find"); return; }
    snprintf(s_search, sizeof(s_search), "%s", query);
    const char *text = lv_textarea_get_text(s_textarea);
    size_t text_len = strlen(text), qlen = strlen(s_search);
    size_t cursor = utf8_offset(text, lv_textarea_get_cursor_pos(s_textarea));
    size_t found = (size_t)-1;
    for (size_t pass = 0; pass < 2 && found == (size_t)-1; ++pass) {
        size_t begin = pass ? 0 : cursor;
        size_t end = pass ? cursor : text_len;
        if (qlen > end) continue;
        for (size_t i = begin; i + qlen <= end; ++i) {
            size_t j = 0;
            while (j < qlen && tolower((unsigned char)text[i + j]) ==
                                tolower((unsigned char)s_search[j])) ++j;
            if (j == qlen) { found = i; break; }
        }
    }
    if (found == (size_t)-1) { set_status("No match found"); return; }
    lv_textarea_set_cursor_pos(s_textarea, (int32_t)(utf8_chars(text) - utf8_chars(text + found) + utf8_chars(s_search)));
    lv_obj_t *label = lv_textarea_get_label(s_textarea);
    uint32_t start_chars = (uint32_t)(utf8_chars(text) - utf8_chars(text + found));
    lv_label_set_text_selection_start(label, start_chars);
    lv_label_set_text_selection_end(label, start_chars + (uint32_t)utf8_chars(s_search));
    set_status("Match selected");
    update_position();
}

static void find_button_event(lv_event_t *event)
{
    intptr_t action = (intptr_t)lv_event_get_user_data(event);
    if (action == 0) { find_next(); close_find(); return; }
    if (action == 1) { close_find(); return; }
    find_next();
}

static void find_keyboard_event(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_READY) {
        find_next();
        close_find();
    } else if (lv_event_get_code(event) == LV_EVENT_CANCEL) {
        close_find();
    }
}

static void begin_find(void)
{
    if (s_find_root) return;
    s_find_root = lv_obj_create(NULL);
    lv_obj_set_style_pad_all(s_find_root, 18, 0);
    lv_obj_set_style_bg_color(s_find_root, lv_color_hex(0x17212B), 0);
    lv_obj_set_style_bg_opa(s_find_root, LV_OPA_COVER, 0);
    lv_obj_t *title = lv_label_create(s_find_root);
    lv_label_set_text(title, "Find in document");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 4);
    s_find_group = lv_group_create();
    s_find_text = lv_textarea_create(s_find_root);
    lv_obj_set_size(s_find_text, LV_PCT(100), 56);
    lv_obj_align(s_find_text, LV_ALIGN_TOP_LEFT, 0, 52);
    lv_textarea_set_one_line(s_find_text, true);
    lv_textarea_set_placeholder_text(s_find_text, "Text to find");
    lv_textarea_set_text(s_find_text, s_search);
    lv_group_add_obj(s_find_group, s_find_text);
    lv_obj_t *next = make_button(s_find_root, s_find_group, "Find Next", 180, find_button_event, 2, NULL);
    lv_obj_align(next, LV_ALIGN_TOP_LEFT, 0, 118);
    lv_obj_t *done = make_button(s_find_root, s_find_group, "Find and Close", 220, find_button_event, 0, NULL);
    lv_obj_align(done, LV_ALIGN_TOP_MID, 0, 118);
    lv_obj_t *cancel = make_button(s_find_root, s_find_group, "Cancel", 150, find_button_event, 1, NULL);
    lv_obj_align(cancel, LV_ALIGN_TOP_RIGHT, 0, 118);
    s_find_keyboard = lv_keyboard_create(s_find_root);
    lv_obj_set_size(s_find_keyboard, LV_PCT(100), s_height * 0.47);
    lv_obj_align(s_find_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_find_keyboard, s_find_text);
    lv_obj_add_flag(s_find_keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_find_keyboard, find_keyboard_event, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_find_keyboard, find_keyboard_event, LV_EVENT_CANCEL, NULL);
    lv_group_add_obj(s_find_group, s_find_keyboard);
    lv_group_focus_obj(s_find_text);
    lv_indev_set_group(s_keypad, s_find_group);
    lv_screen_load(s_find_root);
}

static void begin_save_as(void)
{
    if (s_save_root) return;
    s_save_root = lv_obj_create(NULL);
    lv_obj_set_style_pad_all(s_save_root, 18, 0);
    lv_obj_set_style_bg_color(s_save_root, lv_color_hex(0x17212B), 0);
    lv_obj_set_style_bg_opa(s_save_root, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(s_save_root);
    lv_label_set_text(title, "Save text file to the SD card");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 4);

    s_save_group = lv_group_create();
    lv_obj_t *row = lv_obj_create(s_save_root);
    lv_obj_set_size(row, LV_PCT(100), 58);
    lv_obj_align(row, LV_ALIGN_TOP_LEFT, 0, 48);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 12, 0);

    s_save_path = lv_textarea_create(row);
    lv_obj_set_flex_grow(s_save_path, 1);
    lv_obj_set_height(s_save_path, 52);
    lv_textarea_set_one_line(s_save_path, true);
    lv_textarea_set_placeholder_text(s_save_path, "/sd/documents/notes.txt");
    lv_textarea_set_text(s_save_path,
        valid_sd_path(s_path) ? s_path : "/sd/documents/untitled.txt");
    lv_group_add_obj(s_save_group, s_save_path);

    lv_obj_t *save = make_button(row, s_save_group, "Save", 110, save_as_event, 1, NULL);
    lv_obj_t *cancel = make_button(row, s_save_group, "Cancel", 110, save_as_event, 0, NULL);
    (void)save;
    (void)cancel;

    s_save_keyboard = lv_keyboard_create(s_save_root);
    lv_obj_set_size(s_save_keyboard, LV_PCT(100), s_height * 0.47);
    lv_obj_align(s_save_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_save_keyboard, s_save_path);
    lv_group_add_obj(s_save_group, s_save_keyboard);
    lv_group_focus_obj(s_save_keyboard);
    lv_indev_set_group(s_keypad, s_save_group);
    lv_screen_load(s_save_root);
}

static void hide_editor_keyboard(void)
{
    if (!s_keyboard || lv_obj_has_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_add_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_path_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_app_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_position_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(s_editor_row, s_height - 184);
    lv_obj_set_height(s_textarea, s_height - 184);
    lv_indev_set_group(s_keypad, s_main_group);
    lv_group_focus_obj(s_textarea);
}

static void show_editor_keyboard(void)
{
    if (!s_keyboard) return;
    lv_obj_clear_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN);
    /* Reserve the bottom area for the keyboard so footer labels never draw
     * over its last row. The footer is restored when the keyboard closes. */
    lv_obj_add_flag(s_path_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_app_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_position_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
    int keyboard_height = s_height * 0.40;
    lv_obj_set_size(s_keyboard, LV_PCT(100), keyboard_height);
    lv_obj_align(s_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_height(s_editor_row, s_height - keyboard_height - 184);
    lv_obj_set_height(s_textarea, s_height - keyboard_height - 184);
    lv_keyboard_set_textarea(s_keyboard, s_textarea);
    lv_indev_set_group(s_keypad, s_main_group);
    lv_group_focus_obj(s_keyboard);
}

static void keyboard_event(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_READY || lv_event_get_code(event) == LV_EVENT_CANCEL)
        hide_editor_keyboard();
}

static void toggle_selection_mode(void)
{
    if (!s_selecting) {
        s_selection_anchor = lv_textarea_get_cursor_pos(s_textarea);
        s_selecting = true;
        lv_textarea_set_text_selection(s_textarea, true);
        set_status("Selection started; move the caret to extend it");
    } else {
        s_selecting = false;
        lv_textarea_clear_selection(s_textarea);
        set_status("Selection cleared");
    }
    selection_update();
}

static void button_event(lv_event_t *event)
{
    const intptr_t action = (intptr_t)lv_event_get_user_data(event);
    if (action == 1) request_action(ACT_NEW);
    else if (action == 2) request_action(ACT_OPEN);
    else if (action == 3) {
        int result = save_current();
        if (result < 0) papp_ui_message("Save", "The document could not be saved.");
    } else if (action == 4) begin_save_as();
    else if (action == 5) {
        if (s_keyboard && !lv_obj_has_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN)) hide_editor_keyboard();
        else show_editor_keyboard();
    } else if (action == 6) request_action(ACT_EXIT);
    else if (action == 7) begin_find();
    else if (action == 8) apply_history(s_undo_pos - 1);
    else if (action == 9) apply_history(s_undo_pos + 1);
    else if (action == 10) toggle_selection_mode();
    else if (action == 11) copy_selection();
    else if (action == 12) { delete_selection(); paste_clipboard(); }
    else if (action == 13) {
        s_insert_mode = !s_insert_mode;
        if (s_insert_button)
            lv_label_set_text(s_insert_text, s_insert_mode ? "Insert" : "Overwrite");
        set_status(s_insert_mode ? "Insert mode" : "Overwrite mode");
    } else if (action == 14) cut_selection();
    else if (action == 15) select_all_text();
}

static void text_changed(lv_event_t *event)
{
    (void)event;
    if (s_suppress_change) return;
    s_dirty = true;
    undo_record(lv_textarea_get_text(s_textarea));
    schedule_line_numbers();
    update_position();
}

static void build_main_screen(void)
{
    s_main_root = lv_obj_create(NULL);
    lv_obj_set_style_pad_all(s_main_root, 12, 0);
    lv_obj_set_style_bg_color(s_main_root, lv_color_hex(0x202A32), 0);
    lv_obj_set_style_bg_opa(s_main_root, LV_OPA_COVER, 0);

    lv_obj_t *header = lv_obj_create(s_main_root);
    lv_obj_set_size(header, LV_PCT(100), 56);
    lv_obj_align(header, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_pad_all(header, 0, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header, 8, 0);

    s_main_group = lv_group_create();
    int button_width = (s_width - 72) / 6;
    if (button_width < 82) button_width = 82;
    make_button(header, s_main_group, "New", button_width, button_event, 1, NULL);
    make_button(header, s_main_group, "Open", button_width, button_event, 2, "-");
    make_button(header, s_main_group, "Save", button_width, button_event, 3, "+");
    make_button(header, s_main_group, "Save As", button_width, button_event, 4, NULL);
    make_button(header, s_main_group, "Keyboard", button_width, button_event, 5, "X");
    make_button(header, s_main_group, "Exit", button_width, button_event, 6, "B");

    lv_obj_t *editbar = lv_obj_create(s_main_root);
    lv_obj_set_size(editbar, LV_PCT(100), 48);
    lv_obj_align(editbar, LV_ALIGN_TOP_LEFT, 0, 56);
    lv_obj_set_style_pad_all(editbar, 0, 0);
    lv_obj_set_style_border_width(editbar, 0, 0);
    lv_obj_set_style_bg_opa(editbar, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(editbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(editbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(editbar, 8, 0);
    int edit_width = (s_width - 96) / 9;
    if (edit_width < 72) edit_width = 72;
    make_button(editbar, s_main_group, "Find", edit_width, button_event, 7, "L1");
    make_button(editbar, s_main_group, "Undo", edit_width, button_event, 8, "L2");
    make_button(editbar, s_main_group, "Redo", edit_width, button_event, 9, "R2");
    make_button(editbar, s_main_group, "Select", edit_width, button_event, 10, "R1");
    make_button(editbar, s_main_group, "Copy", edit_width, button_event, 11, "CAP");
    make_button(editbar, s_main_group, "Paste", edit_width, button_event, 12, "Y");
    s_insert_button = make_button(editbar, s_main_group, "Insert", edit_width, button_event, 13, NULL);
    make_button(editbar, s_main_group, "Cut", edit_width, button_event, 14, "L3");
    make_button(editbar, s_main_group, "All", edit_width, button_event, 15, "R3");

    s_editor_row = lv_obj_create(s_main_root);
    lv_obj_set_size(s_editor_row, LV_PCT(100), s_height - 184);
    lv_obj_align(s_editor_row, LV_ALIGN_TOP_LEFT, 0, 110);
    lv_obj_set_style_pad_all(s_editor_row, 0, 0);
    lv_obj_set_style_pad_column(s_editor_row, 0, 0);
    lv_obj_set_style_border_width(s_editor_row, 0, 0);
    lv_obj_set_style_bg_opa(s_editor_row, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_editor_row, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(s_editor_row, LV_DIR_NONE);
    lv_obj_set_flex_flow(s_editor_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_editor_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    s_line_gutter = lv_obj_create(s_editor_row);
    lv_obj_set_width(s_line_gutter, 42);
    lv_obj_set_height(s_line_gutter, s_height - 184);
    lv_obj_set_style_pad_all(s_line_gutter, 0, 0);
    lv_obj_set_style_pad_top(s_line_gutter, 8, 0);
    lv_obj_set_style_border_width(s_line_gutter, 0, 0);
    lv_obj_set_style_bg_opa(s_line_gutter, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_line_gutter, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(s_line_gutter, LV_DIR_VER);

    s_line_numbers = lv_label_create(s_line_gutter);
    lv_obj_set_width(s_line_numbers, LV_PCT(100));
    lv_obj_set_style_text_font(s_line_numbers, EDITOR_FONT, 0);
    lv_obj_set_style_text_color(s_line_numbers, lv_color_hex(0x8A9AA8), 0);
    lv_obj_set_style_text_align(s_line_numbers, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_line_space(s_line_numbers, 0, 0);
    lv_label_set_long_mode(s_line_numbers, LV_LABEL_LONG_CLIP);

    s_textarea = lv_textarea_create(s_editor_row);
    lv_obj_set_flex_grow(s_textarea, 1);
    lv_obj_set_height(s_textarea, s_height - 184);
    lv_textarea_set_placeholder_text(s_textarea, "Open a text file or choose New to start editing.");
    lv_textarea_set_max_length(s_textarea, (uint32_t)TEXT_LIMIT);
    lv_obj_set_style_text_font(s_textarea, EDITOR_FONT, 0);
    lv_obj_t *textarea_label = lv_textarea_get_label(s_textarea);
    lv_obj_set_style_text_color(textarea_label, lv_color_hex(0x10202A), LV_PART_SELECTED);
    lv_obj_set_style_bg_color(textarea_label, lv_color_hex(0x75CFFF), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(textarea_label, LV_OPA_COVER, LV_PART_SELECTED);
    lv_obj_add_event_cb(s_textarea, text_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_textarea, editor_scroll_event, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(s_textarea, textarea_insert_event, LV_EVENT_INSERT, NULL);
    lv_group_add_obj(s_main_group, s_textarea);

    s_keyboard = lv_keyboard_create(s_main_root);
    lv_obj_set_size(s_keyboard, LV_PCT(100), s_height * 0.40);
    lv_obj_align(s_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(s_keyboard, s_textarea);
    lv_obj_add_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_keyboard, keyboard_event, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_keyboard, keyboard_event, LV_EVENT_CANCEL, NULL);
    lv_group_add_obj(s_main_group, s_keyboard);

    s_path_label = lv_label_create(s_main_root);
    int footer_side_width = (s_width - 160) / 2;
    if (footer_side_width < 180) footer_side_width = 180;
    lv_obj_set_width(s_path_label, footer_side_width);
    lv_label_set_long_mode(s_path_label, LV_LABEL_LONG_DOT);
    lv_obj_align(s_path_label, LV_ALIGN_BOTTOM_LEFT, 8, -5);
    lv_obj_set_style_text_color(s_path_label, lv_color_hex(0xB8D8EF), 0);
    set_path("Untitled");

    s_app_label = lv_label_create(s_main_root);
    init_title_font();
    lv_label_set_text(s_app_label, "μEdit");
    lv_obj_set_width(s_app_label, 128);
    lv_obj_set_style_text_font(s_app_label, &s_title_font, 0);
    lv_obj_set_style_text_align(s_app_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_app_label, LV_ALIGN_BOTTOM_MID, 0, -5);

    s_position_label = lv_label_create(s_main_root);
    lv_obj_set_width(s_position_label, s_width - 360);
    lv_label_set_long_mode(s_position_label, LV_LABEL_LONG_DOT);
    lv_obj_align(s_position_label, LV_ALIGN_BOTTOM_LEFT, 8, -28);

    s_status_label = lv_label_create(s_main_root);
    lv_obj_set_width(s_status_label, footer_side_width);
    lv_label_set_long_mode(s_status_label, LV_LABEL_LONG_DOT);
    lv_obj_align(s_status_label, LV_ALIGN_BOTTOM_RIGHT, -8, -5);
    lv_label_set_text(s_status_label, "Touch, controller, or USB keyboard");

    static const lv_point_precise_t cursor_points[] = {
        { 0, 0 }, { 0, 22 }, { 6, 16 }, { 10, 24 }, { 13, 22 }, { 9, 14 }, { 17, 14 }, { 0, 0 }
    };
    /* The pointer must remain visible over Save As and app-owned dialogs too. */
    s_mouse_cursor = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_mouse_cursor);
    lv_obj_set_size(s_mouse_cursor, 20, 26);
    lv_obj_remove_flag(s_mouse_cursor, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *outline = lv_line_create(s_mouse_cursor);
    lv_line_set_points(outline, cursor_points, sizeof(cursor_points) / sizeof(cursor_points[0]));
    lv_obj_set_style_line_color(outline, lv_color_hex(0x07111F), 0);
    lv_obj_set_style_line_width(outline, 4, 0);
    lv_obj_set_style_line_rounded(outline, true, 0);
    lv_obj_remove_flag(outline, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *face = lv_line_create(s_mouse_cursor);
    lv_line_set_points(face, cursor_points, sizeof(cursor_points) / sizeof(cursor_points[0]));
    lv_obj_set_style_line_color(face, lv_color_white(), 0);
    lv_obj_set_style_line_width(face, 1, 0);
    lv_obj_set_style_line_rounded(face, true, 0);
    lv_obj_remove_flag(face, LV_OBJ_FLAG_CLICKABLE);

    /* Start with a visible, usable controller focus on the first action. */
    if (s_toolbar_button_count) lv_group_focus_obj(s_toolbar_buttons[0]);
    else lv_group_focus_obj(s_textarea);
    undo_reset("");
    update_line_numbers();
    update_position();
}

static lv_obj_t *active_textarea(void)
{
    return s_save_root ? s_save_path : s_textarea;
}

static void handle_usb_keyboard(void)
{
    papp_input_event_t event;
    while (papp_input_poll_event(&event)) {
        if (event.type != PAPP_EV_KEY_DOWN) continue;
        lv_obj_t *area = active_textarea();
        if (!area) continue;
        if ((event.mods & (PAPP_MOD_LCTRL | PAPP_MOD_RCTRL)) &&
            !(event.mods & (PAPP_MOD_LSHIFT | PAPP_MOD_RSHIFT)) &&
            (event.code == 0x16 || event.text == 's' || event.text == 'S')) {
            int saved;
            if (s_save_root) {
                const char *path = lv_textarea_get_text(s_save_path);
                saved = write_text_file(path) ? 1 : -1;
                if (saved == 1) save_screen_close(true);
            } else {
                saved = save_current();
            }
            if (saved < 0) papp_ui_message("Save", "The document could not be saved.");
            continue;
        }
        if ((event.mods & (PAPP_MOD_LCTRL | PAPP_MOD_RCTRL)) && area == s_textarea) {
            switch (event.code) {
            case 0x04: begin_find(); continue; /* Ctrl+F */
            case 0x06: select_all_text(); continue; /* Ctrl+A */
            case 0x05: copy_selection(); continue; /* Ctrl+C */
            case 0x19: delete_selection(); paste_clipboard(); continue; /* Ctrl+V */
            case 0x1B: cut_selection(); continue; /* Ctrl+X */
            case 0x1D: apply_history(s_undo_pos - 1); continue; /* Ctrl+Z */
            case 0x1C: apply_history(s_undo_pos + 1); continue; /* Ctrl+Y */
            case 0x12: request_action(ACT_OPEN); continue; /* Ctrl+O */
            case 0x11: request_action(ACT_NEW); continue; /* Ctrl+N */
            case 0x16:
                if (event.mods & (PAPP_MOD_LSHIFT | PAPP_MOD_RSHIFT)) begin_save_as();
                continue; /* Ctrl+Shift+S */
            default: break;
            }
        }
        switch (event.code) {
        case 0x2A:
            if (area == s_textarea && has_selection()) delete_selection();
            else lv_textarea_delete_char(area);
            break;       /* Backspace */
        case 0x4C:
            if (area == s_textarea && has_selection()) delete_selection();
            else lv_textarea_delete_char_forward(area);
            break; /* Delete */
        case 0x28: case 0x58: lv_textarea_add_char(area, '\n'); break;
        case 0x2B: lv_textarea_add_char(area, '\t'); break;
        case 0x4F: case 0x50: case 0x51: case 0x52:
            if (area == s_textarea && (event.mods & (PAPP_MOD_LSHIFT | PAPP_MOD_RSHIFT)) && !s_selecting) {
                s_selecting = true;
                s_selection_anchor = lv_textarea_get_cursor_pos(area);
                lv_textarea_set_text_selection(area, true);
            }
            if (event.code == 0x4F) lv_textarea_cursor_right(area);
            else if (event.code == 0x50) lv_textarea_cursor_left(area);
            else if (event.code == 0x51) lv_textarea_cursor_down(area);
            else lv_textarea_cursor_up(area);
            if (area == s_textarea) selection_update();
            break;
        default:
            if (event.text >= 32) {
                if (area == s_textarea) type_character(event.text);
                else lv_textarea_add_char(area, event.text);
            }
            break;
        }
    }
}

static bool cursor_is_on_first_line(void)
{
    if (!s_textarea) return false;
    const char *text = lv_textarea_get_text(s_textarea);
    uint32_t cursor = lv_textarea_get_cursor_pos(s_textarea);
    const unsigned char *p = (const unsigned char *)text;
    for (uint32_t i = 0; p && *p && i < cursor; ++i) {
        if (*p == '\n') return false;
        if (*p < 0x80) ++p;
        else if ((*p & 0xE0) == 0xC0) p += 2;
        else if ((*p & 0xF0) == 0xE0) p += 3;
        else if ((*p & 0xF8) == 0xF0) p += 4;
        else ++p;
    }
    return true;
}

static int group_object_index(lv_group_t *group, lv_obj_t *object)
{
    if (!group || !object) return -1;
    uint32_t count = lv_group_get_obj_count(group);
    for (uint32_t i = 0; i < count; ++i)
        if (lv_group_get_obj_by_index(group, i) == object) return (int)i;
    return -1;
}

static bool focus_in_range(lv_group_t *group, int first, int last, uint32_t direction)
{
    if (!group || first > last) return false;
    int index = group_object_index(group, lv_group_get_focused(group));
    if (index < first || index > last) return false;
    int next = index;
    if (direction == PAPP_BTN_LEFT || direction == PAPP_BTN_UP) --next;
    else ++next;
    if (next < first) next = first;
    if (next > last) next = last;
    lv_group_focus_obj(lv_group_get_obj_by_index(group, (uint32_t)next));
    return true;
}

static lv_obj_t *visible_keyboard(void)
{
    if (s_overwrite_dialog) return NULL;
    if (s_find_keyboard && !lv_obj_has_flag(s_find_keyboard, LV_OBJ_FLAG_HIDDEN)) return s_find_keyboard;
    if (s_save_keyboard && !lv_obj_has_flag(s_save_keyboard, LV_OBJ_FLAG_HIDDEN)) return s_save_keyboard;
    if (s_keyboard && !lv_obj_has_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN)) return s_keyboard;
    return NULL;
}

/* Navigate the active keyboard matrix directly. This keeps D-pad and left
 * stick navigation reliable even when an LVGL focus group changes mode. */
static bool navigate_keyboard(lv_obj_t *keyboard, uint32_t direction)
{
    const char *const *map = lv_keyboard_get_map_array(keyboard);
    if (!map) return false;
    int row_start[8] = {0};
    int row_count[8] = {0};
    int rows = 1;
    int button_count = 0;
    for (int i = 0; map[i] && map[i][0]; ++i) {
        if (strcmp(map[i], "\n") == 0) {
            if (rows >= (int)(sizeof(row_start) / sizeof(row_start[0]))) return false;
            ++rows;
            row_start[rows - 1] = button_count;
        } else {
            ++button_count;
            ++row_count[rows - 1];
        }
    }
    if (button_count <= 0) return false;

    int selected = (int)lv_keyboard_get_selected_button(keyboard);
    if (selected < 0 || selected >= button_count) selected = 0;
    int row = rows - 1;
    for (int i = 0; i < rows; ++i) {
        if (selected >= row_start[i] && selected < row_start[i] + row_count[i]) {
            row = i;
            break;
        }
    }
    int col = selected - row_start[row];
    int next = selected;
    if (direction == PAPP_BTN_LEFT || direction == PAPP_BTN_RIGHT) {
        int count = row_count[row];
        col += direction == PAPP_BTN_LEFT ? -1 : 1;
        if (col < 0) col = count - 1;
        if (col >= count) col = 0;
        next = row_start[row] + col;
    } else {
        int next_row = row + (direction == PAPP_BTN_UP ? -1 : 1);
        if (next_row < 0) next_row = rows - 1;
        if (next_row >= rows) next_row = 0;
        int target_count = row_count[next_row];
        int source_count = row_count[row];
        int target_col = source_count > 1 ? (col * target_count) / source_count : 0;
        if (target_col >= target_count) target_col = target_count - 1;
        next = row_start[next_row] + target_col;
    }
    lv_buttonmatrix_set_selected_button(keyboard, (uint32_t)next);
    return true;
}

/* Make the D-pad a spatial navigator for the two toolbar rows. Down from
 * the second row enters the editor; Up at the first editor line returns to
 * the toolbar. Elsewhere, arrows continue to move the text caret normally. */
static bool navigate_main_controls(uint32_t direction)
{
    lv_obj_t *keyboard = visible_keyboard();
    if (keyboard) {
        lv_group_focus_obj(keyboard);
        return navigate_keyboard(keyboard, direction);
    }
    if (s_overwrite_dialog && s_overwrite_group) {
        return focus_in_range(s_overwrite_group, 0, 1, direction);
    }
    if (s_find_root && s_find_group) {
        if (s_find_keyboard && !lv_obj_has_flag(s_find_keyboard, LV_OBJ_FLAG_HIDDEN)) return false;
        lv_obj_t *focused = lv_group_get_focused(s_find_group);
        if (focused == s_find_text && direction == PAPP_BTN_DOWN) {
            lv_group_focus_obj(lv_group_get_obj_by_index(s_find_group, 1));
            return true;
        }
        if (group_object_index(s_find_group, focused) >= 1 &&
            group_object_index(s_find_group, focused) <= 3)
            return focus_in_range(s_find_group, 1, 3, direction);
        return false;
    }
    if (s_save_root && s_save_group) {
        if (s_save_keyboard && !lv_obj_has_flag(s_save_keyboard, LV_OBJ_FLAG_HIDDEN)) return false;
        lv_obj_t *focused = lv_group_get_focused(s_save_group);
        if (focused == s_save_path && direction == PAPP_BTN_DOWN) {
            lv_group_focus_obj(lv_group_get_obj_by_index(s_save_group, 1));
            return true;
        }
        if (focused == s_save_path && direction == PAPP_BTN_UP) return true;
        if (group_object_index(s_save_group, focused) == 1 ||
            group_object_index(s_save_group, focused) == 2)
            return focus_in_range(s_save_group, 1, 2, direction);
        return false;
    }
    if (!s_main_group || !s_textarea ||
        (s_keyboard && !lv_obj_has_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN))) return false;

    lv_obj_t *focused = lv_group_get_focused(s_main_group);
    int index = -1;
    for (unsigned i = 0; i < s_toolbar_button_count; ++i) {
        if (s_toolbar_buttons[i] == focused) {
            index = (int)i;
            break;
        }
    }

    if (index >= 0) {
        const int first_row_count = s_toolbar_button_count < 6 ? (int)s_toolbar_button_count : 6;
        if (direction == PAPP_BTN_LEFT || direction == PAPP_BTN_RIGHT) {
            int row_start = index < first_row_count ? 0 : first_row_count;
            int row_end = index < first_row_count ? first_row_count : (int)s_toolbar_button_count;
            int next = index + (direction == PAPP_BTN_LEFT ? -1 : 1);
            if (next < row_start) next = row_start;
            if (next >= row_end) next = row_end - 1;
            lv_group_focus_obj(s_toolbar_buttons[next]);
            return true;
        }
        if (direction == PAPP_BTN_DOWN) {
            if (index < first_row_count && s_toolbar_button_count > (unsigned)first_row_count) {
                int next = first_row_count + index;
                if (next >= (int)s_toolbar_button_count) next = (int)s_toolbar_button_count - 1;
                lv_group_focus_obj(s_toolbar_buttons[next]);
            } else if (index >= first_row_count) {
                lv_group_focus_obj(s_textarea);
            }
            return true;
        }
        if (direction == PAPP_BTN_UP) {
            if (index >= first_row_count) {
                int column = index - first_row_count;
                if (column >= first_row_count) column = first_row_count - 1;
                lv_group_focus_obj(s_toolbar_buttons[column]);
            }
            return true;
        }
    }

    if (focused == s_textarea && direction == PAPP_BTN_UP && cursor_is_on_first_line() &&
        s_toolbar_button_count) {
        lv_group_focus_obj(s_toolbar_buttons[s_toolbar_button_count - 1]);
        return true;
    }
    return false;
}

static void process_pad(void)
{
    papp_gamepad_t pad = {0};
    (void)papp_input_gamepad(0, &pad);
    const uint32_t dpad_mask = PAPP_BTN_UP | PAPP_BTN_DOWN | PAPP_BTN_LEFT | PAPP_BTN_RIGHT;
    uint32_t nav_buttons = pad.buttons;
    if (!(pad.buttons & dpad_mask)) {
        int lx = pad.lx, ly = pad.ly;
        int abs_x = lx < 0 ? -lx : lx;
        int abs_y = ly < 0 ? -ly : ly;
        const int left_stick_deadzone = 10000;
        if (abs_x > left_stick_deadzone || abs_y > left_stick_deadzone) {
            if (abs_x > abs_y) nav_buttons |= lx < 0 ? PAPP_BTN_LEFT : PAPP_BTN_RIGHT;
            else nav_buttons |= ly < 0 ? PAPP_BTN_UP : PAPP_BTN_DOWN;
        }
    }
    uint32_t pressed = nav_buttons & ~s_previous_buttons;
    s_previous_buttons = nav_buttons;
    int64_t now = (int64_t)papp_time_us();
    uint32_t now_ms = (uint32_t)(now / 1000);
    uint32_t dt = s_pad_pointer_tick ? now_ms - s_pad_pointer_tick : 0;
    s_pad_pointer_tick = now_ms;
    if (dt > 50) dt = 50;

    /* Match the Launcher UI pointer feel: the right stick moves the cursor
     * with a deadzone, gentle precision near center, and a higher top speed. */
    int rx = pad.rx, ry = pad.ry;
    const int deadzone = 6500;
    const int axes[] = { rx, ry };
    int speed[2] = { 0, 0 };
    for (int i = 0; i < 2; ++i) {
        int magnitude = axes[i] < 0 ? -axes[i] : axes[i];
        if (magnitude > deadzone) {
            int scaled = (magnitude - deadzone) * 1000 / (32767 - deadzone);
            speed[i] = 70 + (scaled * scaled * 950) / 1000000;
            if (axes[i] < 0) speed[i] = -speed[i];
        }
    }
    if (speed[0] || speed[1]) {
        s_pad_pointer_at = now_ms;
        s_cursor_active_at = now_ms;
        lv_obj_clear_flag(s_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
        int32_t accumulated_x = s_pad_pointer_remainder_x + speed[0] * (int32_t)dt;
        int32_t accumulated_y = s_pad_pointer_remainder_y + speed[1] * (int32_t)dt;
        int move_x = accumulated_x / 1000;
        int move_y = accumulated_y / 1000;
        s_pad_pointer_remainder_x = accumulated_x - move_x * 1000;
        s_pad_pointer_remainder_y = accumulated_y - move_y * 1000;
        s_mouse_x += move_x;
        s_mouse_y += move_y;
        if (s_mouse_x < 0) s_mouse_x = 0;
        if (s_mouse_y < 0) s_mouse_y = 0;
        if (s_mouse_x >= s_width) s_mouse_x = s_width - 1;
        if (s_mouse_y >= s_height) s_mouse_y = s_height - 1;
        lv_obj_set_pos(s_mouse_cursor, s_mouse_x, s_mouse_y);
        lv_obj_move_foreground(s_mouse_cursor);
    } else {
        s_pad_pointer_remainder_x = 0;
        s_pad_pointer_remainder_y = 0;
    }

    const uint32_t directions[] = { PAPP_BTN_UP, PAPP_BTN_DOWN, PAPP_BTN_LEFT, PAPP_BTN_RIGHT };
    const uint32_t keys[] = { LV_KEY_UP, LV_KEY_DOWN, LV_KEY_LEFT, LV_KEY_RIGHT };
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t bit = directions[i];
        if (pressed & bit) {
            if (!navigate_main_controls(bit)) key_push(keys[i]);
            s_repeat_button = bit;
            s_repeat_at = now + 400000;
        } else if ((nav_buttons & bit) && s_repeat_button == bit && now >= s_repeat_at) {
            if (!navigate_main_controls(bit)) key_push(keys[i]);
            s_repeat_at = now + 85000;
        }
    }
    if (!(nav_buttons & s_repeat_button)) s_repeat_button = 0;

    if (pressed & PAPP_BTN_A) {
        if (now_ms - s_pad_pointer_at < 1500) s_pad_mouse_click_pending = true;
        else key_push(LV_KEY_ENTER);
    }
    if (pressed & PAPP_BTN_B) {
        if (s_find_root) close_find();
        else if (s_save_root) save_screen_close(false);
        else if (s_keyboard && !lv_obj_has_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN)) hide_editor_keyboard();
        else request_action(ACT_EXIT);
    }
    if (pressed & PAPP_BTN_X) {
        if (s_find_root && s_find_keyboard) {
            if (!lv_obj_has_flag(s_find_keyboard, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(s_find_keyboard, LV_OBJ_FLAG_HIDDEN);
                lv_group_focus_obj(s_find_text);
            } else {
                lv_obj_clear_flag(s_find_keyboard, LV_OBJ_FLAG_HIDDEN);
                lv_group_focus_obj(s_find_keyboard);
            }
        } else if (s_save_root) {
            if (s_save_keyboard && !lv_obj_has_flag(s_save_keyboard, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(s_save_keyboard, LV_OBJ_FLAG_HIDDEN);
                lv_group_focus_obj(s_save_path);
            } else if (s_save_keyboard) {
                lv_obj_clear_flag(s_save_keyboard, LV_OBJ_FLAG_HIDDEN);
                lv_group_focus_obj(s_save_keyboard);
            }
        } else if (s_keyboard && !lv_obj_has_flag(s_keyboard, LV_OBJ_FLAG_HIDDEN)) {
            hide_editor_keyboard();
        } else {
            show_editor_keyboard();
        }
    }
    if (pressed & PAPP_BTN_Y) {
        lv_obj_t *area = s_save_root ? s_save_path : s_find_root ? s_find_text : s_textarea;
        if (area == s_textarea) delete_selection();
        if (s_clipboard && s_clipboard_len) lv_textarea_add_text(area, s_clipboard);
        else set_status("Clipboard is empty");
    }
    if (pressed & PAPP_BTN_START) {
        if (s_save_root) {
            const char *path = lv_textarea_get_text(s_save_path);
            if (write_text_file(path)) save_screen_close(true);
        } else {
            int result = save_current();
            if (result < 0) papp_ui_message("Save", "The document could not be saved.");
        }
    }
    bool main_screen_active = !s_find_root && !s_save_root && !s_overwrite_dialog;
    if (main_screen_active && (pressed & PAPP_BTN_L1)) begin_find();
    if (main_screen_active && (pressed & PAPP_BTN_L2)) apply_history(s_undo_pos - 1);
    if (main_screen_active && (pressed & PAPP_BTN_R2)) apply_history(s_undo_pos + 1);
    if (main_screen_active && (pressed & PAPP_BTN_R1)) toggle_selection_mode();
    if (main_screen_active && (pressed & PAPP_BTN_L3)) cut_selection();
    if (main_screen_active && (pressed & PAPP_BTN_R3)) select_all_text();
    if (main_screen_active && (pressed & PAPP_BTN_MISC)) copy_selection();
    if (main_screen_active && (pressed & PAPP_BTN_SELECT)) request_action(ACT_OPEN);
}

static int load_startup_argument(int argc, char **argv)
{
    if (argc < 2 || !argv || !argv[1] || !valid_sd_path(argv[1])) return 0;
    return load_text_file(argv[1]) ? 1 : -1;
}

int main(int argc, char **argv)
{
    s_fs = papp_fs();
    if (!s_fs) {
        papp_ui_message("muEdit", "This launcher does not provide the PAPP2 filesystem service.");
        return 1;
    }
    papp_disp_info_t info = {0};
    if (papp_disp_info(&info) && info.width >= 400 && info.height >= 240) {
        s_width = info.width;
        s_height = info.height;
    }
    s_mouse_x = s_width / 2;
    s_mouse_y = s_height / 2;

    papp_surface_cfg_t cfg = { .width = (uint16_t)s_width, .height = (uint16_t)s_height,
        .format = PAPP_PIXFMT_RGB565, .scale = PAPP_SCALE_FIT_ASPECT, .buffers = 1 };
    s_surface = papp_disp_surface_create(&cfg);
    if (!s_surface) {
        papp_ui_message("muEdit", "Could not create the display surface.");
        return 1;
    }
    void *framebuffer = papp_disp_lock(s_surface, &s_stride);
    if (!framebuffer || s_stride < s_width) {
        papp_disp_surface_destroy(s_surface);
        papp_ui_message("muEdit", "Could not allocate the display buffer.");
        return 1;
    }

    lv_init();
    lv_tick_set_cb(tick_ms);
    s_display = lv_display_create(s_width, s_height);
    if (s_display == NULL) {
        papp_disp_surface_destroy(s_surface);
        papp_ui_message("muEdit", "Could not create the LVGL display.");
        return 1;
    }
    /* P4 Launcher apps share LVGL with the launcher display; make this
     * PAPP surface the default before creating any widgets or indevs. */
    lv_display_set_default(s_display);
    lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_display, framebuffer, NULL,
        (uint32_t)s_stride * (uint32_t)s_height * sizeof(uint16_t), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(s_display, flush_display);
    lv_theme_t *theme = lv_theme_default_init(s_display, lv_palette_main(LV_PALETTE_BLUE),
        lv_palette_main(LV_PALETTE_ORANGE), true, LV_FONT_DEFAULT);
    lv_display_set_theme(s_display, theme);

    s_touch = lv_indev_create();
    lv_indev_set_type(s_touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_touch, touch_read);
    lv_indev_set_display(s_touch, s_display);
    s_mouse_indev = lv_indev_create();
    lv_indev_set_type(s_mouse_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_mouse_indev, mouse_read);
    lv_indev_set_display(s_mouse_indev, s_display);
    /* Match the Internet Archive PAPP mouse path: read relative touchpad
     * motion at display cadence instead of LVGL's slower default interval. */
    lv_timer_t *mouse_read_timer = lv_indev_get_read_timer(s_mouse_indev);
    if (mouse_read_timer != NULL) lv_timer_set_period(mouse_read_timer, 16);
    s_keypad = lv_indev_create();
    lv_indev_set_type(s_keypad, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(s_keypad, keypad_read);
    lv_indev_set_display(s_keypad, s_display);

    build_main_screen();
    lv_indev_set_group(s_keypad, s_main_group);
    lv_screen_load(s_main_root);
    /* Attach the cursor after its screen is active, matching Internet Archive. */
    lv_indev_set_cursor(s_mouse_indev, s_mouse_cursor);
    int startup = load_startup_argument(argc, argv);
    if (startup == 0) set_status("Choose Open, or New to create a document.");

    while (!papp_exit_requested() && !s_quit) {
        process_pad();
        process_mouse();
        handle_usb_keyboard();
        if (s_line_numbers_dirty && (int32_t)(tick_ms() - s_line_numbers_update_at) >= 0)
            update_line_numbers();
        uint32_t wait = lv_timer_handler();
        if (!s_save_root && !s_find_root) {
            selection_update();
            update_position();
        }
        papp_delay_ms(wait > 10 ? 10 : wait ? wait : 1);
    }

    lv_deinit();
    for (int i = 0; i < s_undo_count; ++i) free(s_undo[i]);
    free(s_clipboard);
    papp_disp_surface_destroy(s_surface);
    s_surface = NULL;
    return 0;
}
