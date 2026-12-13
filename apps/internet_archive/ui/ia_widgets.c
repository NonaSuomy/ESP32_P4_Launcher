/* Internet Archive app: LVGL glue and widget event handlers (ROM picker, keyboard, clock, settings).
 * Part of ui/main.c (included there, one translation unit). */

static uint32_t tick_cb(void)
{
  return (uint32_t)(g_svc->get_time_us() / 1000);
}

static void disp_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map)
{
  if (g_flush_count < 3) {
    g_svc->log_printf("launcher_ui LVGL flush %d: %dx%d\n", g_flush_count + 1,
                      lv_area_get_width(area), lv_area_get_height(area));
    g_flush_count++;
  }
  /* LVGL supplies tightly packed dirty rectangles in PARTIAL mode. The
   * host retains the complete canvas for screenshots and presents small
   * updates without rotating/copying the whole native-resolution screen. */
  uint64_t flush_start=timing_now();
  g_svc->display_write_rect(area->x1, area->y1,
                           lv_area_get_width(area), lv_area_get_height(area),
                           (const uint16_t *)px_map);
  if (lv_display_flush_is_last(display)){
    g_svc->display_flush();
    if(g_action_pending_us){timing_record(&g_action_time,timing_now()-g_action_pending_us);g_action_pending_us=0;}
  }
  timing_record(&g_flush_time,timing_now()-flush_start);
  lv_display_flush_ready(display);
}

static bool g_syncing_search;
static unsigned g_ui_builds, g_row_updates, g_label_updates, g_button_updates;
static unsigned g_keyboard_transitions, g_metadata_flushes;
static lv_obj_t *g_footer_label;
static int g_keyboard_layout=-1, g_last_settings_focus=-1;
typedef struct {lv_obj_t *object;bool selected;} ButtonAppearance;
static ButtonAppearance g_button_appearance[128];
static unsigned g_button_appearance_count;

static void label_text_changed(lv_obj_t *label, const char *text)
{
  if(label && (!lv_label_get_text(label) || strcmp(lv_label_get_text(label),text)!=0)){
    lv_label_set_text(label,text);g_label_updates++;
  }
}
static void label_number_changed(lv_obj_t *label, int number, const char *suffix)
{
  char text[40];lv_snprintf(text,sizeof(text),"%d%s",number,suffix);
  label_text_changed(label,text);
}

static void style_button(lv_obj_t *button, bool selected)
{
  /* Reset with the display: object addresses must never survive deletion. */
  unsigned index=0;
  while(index<g_button_appearance_count && g_button_appearance[index].object!=button)index++;
  if(index<g_button_appearance_count && g_button_appearance[index].selected==selected)return;
  if(index<128){
    g_button_appearance[index]=(ButtonAppearance){button,selected};
    if(index==g_button_appearance_count)g_button_appearance_count++;
  }
  g_button_updates++;
  lv_obj_set_style_radius(button, 8, LV_PART_MAIN);
  lv_obj_set_style_bg_color(button, lv_color_hex(selected ? COL_SELECTED : COL_PANEL), LV_PART_MAIN);
  lv_obj_set_style_border_color(button, lv_color_hex(selected ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
  lv_obj_set_style_border_width(button, selected ? 2 : 1, LV_PART_MAIN);
  /* Let a little of the selected launcher background show through the
   * controls without sacrificing the contrast of their labels and borders. */
  lv_obj_set_style_bg_opa(button, LV_OPA_60, LV_PART_MAIN);
  lv_obj_set_style_bg_color(button, lv_color_hex(COL_SELECTED), LV_PART_MAIN | LV_STATE_PRESSED);
  lv_obj_set_style_border_color(button, lv_color_hex(COL_ACCENT), LV_PART_MAIN | LV_STATE_FOCUSED);
}

#include "tooltips.h"

static void rom_picker_button_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  const intptr_t row = (intptr_t)lv_event_get_user_data(event);
  if (row < 0) {
    g_open_index = -61;
    return;
  }
  if (g_rom_prepare_busy) return;
  const int index = g_rom_picker_first + (int)row;
  if (index >= 0 && index < g_rom_picker_count) {
    g_rom_picker_selected = index;
    g_open_index = -60;
  }
}

static int update_rom_picker_on_host(void *unused)
{
  (void)unused;
  char host_names[ROM_PICKER_VISIBLE_ROWS][NAME_BYTES];
  for (int row = 0; row < ROM_PICKER_VISIBLE_ROWS; row++) {
    const int index = g_rom_picker_first + row;
    if (row < g_rom_picker_rows_shown && index >= 0 && index < g_rom_picker_count)
      copy_text(host_names[row], sizeof(host_names[row]), g_rom_picker_names[index]);
    else
      host_names[row][0] = '\0';
  }
  for (int row = 0; row < ROM_PICKER_VISIBLE_ROWS; row++) {
    if (g_rom_picker_rows[row] == NULL || g_rom_picker_row_labels[row] == NULL) continue;
    if (host_names[row][0] == '\0') {
      lv_obj_add_flag(g_rom_picker_rows[row], LV_OBJ_FLAG_HIDDEN);
      continue;
    }
    lv_obj_clear_flag(g_rom_picker_rows[row], LV_OBJ_FLAG_HIDDEN);
    if (g_rom_prepare_busy) lv_obj_add_state(g_rom_picker_rows[row], LV_STATE_DISABLED);
    else lv_obj_clear_state(g_rom_picker_rows[row], LV_STATE_DISABLED);
    style_button(g_rom_picker_rows[row], g_rom_picker_first + row == g_rom_picker_selected);
    lv_label_set_text(g_rom_picker_row_labels[row], host_names[row]);
  }
  if (g_rom_picker_status != NULL) {
    if (g_rom_prepare_busy) {
      const uint64_t elapsed = g_svc->get_time_us() - g_rom_prepare_started;
      static const char *const phases[] = {".", "..", "...", "...."};
      lv_label_set_text_fmt(g_rom_picker_status, "Preparing ROM%s  %us  |  B BACK (after preparation)",
                            phases[(elapsed / 250000U) % 4], (unsigned)(elapsed / 1000000U));
    } else if (g_install_status[0]) lv_label_set_text(g_rom_picker_status, g_install_status);
    else if (g_rom_picker_count == 0) {
      const char *id = g_rom_picker_profile->id;
      const char *legacy = NULL;
      if (strcmp(id, "stella") == 0) legacy = "a26";
      else if (strcmp(id, "atari800") == 0) legacy = "a800/ or roms/a52";
      else if (strcmp(id, "prosystem") == 0) legacy = "a78";
      else if (strcmp(id, "handy") == 0) legacy = "lynx";
      else if (strcmp(id, "genesis") == 0) legacy = "gen";
      else if (strcmp(id, "gb") == 0) legacy = "gbc";
      else if (strcmp(id, "sms") == 0) legacy = "gg";
      else if (strcmp(id, "nesplus") == 0) legacy = "nes";
      if (legacy)
        lv_label_set_text_fmt(g_rom_picker_status, "No games found in roms/%s/ or roms/%s/ on SD or USB. Formats: %s ZIP",
                              id, legacy, g_rom_picker_profile->extensions);
      else
        lv_label_set_text_fmt(g_rom_picker_status, "No games found in roms/%s/ on SD or USB. Formats: %s ZIP",
                              id, g_rom_picker_profile->extensions);
    } else
      lv_label_set_text_fmt(g_rom_picker_status, "%d game%s  |  A SELECT  |  B BACK",
                            g_rom_picker_count, g_rom_picker_count == 1 ? "" : "s");
  }
  return 0;
}

static void rom_picker_add_folder(const char *folder, const char *storage_tag)
{
  if (g_svc == NULL || g_svc->file_list_dir == NULL ||
      g_rom_picker_count >= MAX_ROM_CHOICES) return;
  memset(g_listing, 0, sizeof(g_listing));
  const int entry_count = g_svc->file_list_dir(folder, g_listing, sizeof(g_listing));
  if (entry_count < 0) {
    if (g_svc->log_printf != NULL)
      g_svc->log_printf("launcher_ui: ROM folder unavailable: %s\n", folder);
    return;
  }
  const int count_before = g_rom_picker_count;
  int cursor = 0;
  for (int entry = 0; entry < entry_count && g_rom_picker_count < MAX_ROM_CHOICES; entry++) {
    if (cursor >= (int)sizeof(g_listing)) break;
    const char *name = g_listing + cursor;
    size_t length = 0;
    while (cursor + (int)length < (int)sizeof(g_listing) && name[length] != '\0') length++;
    if (cursor + (int)length >= (int)sizeof(g_listing)) break;
    cursor += (int)length + 1;
    if (length == 0 || name[length - 1] == '/' ||
        !pax_rom_profile_accepts(g_rom_picker_profile, name)) continue;

    if (strlen(folder) + length >= PATH_BYTES) continue;
    char path[PATH_BYTES];
    copy_text(path, sizeof(path), folder);
    append_text(path, sizeof(path), name);
    bool duplicate = false;
    for (int i = 0; i < g_rom_picker_count; i++)
      if (strcmp(g_rom_picker_paths[i], path) == 0) duplicate = true;
    if (duplicate) continue;
    const int index = g_rom_picker_count++;
    copy_text(g_rom_picker_paths[index], sizeof(g_rom_picker_paths[index]), path);
    copy_text(g_rom_picker_names[index], sizeof(g_rom_picker_names[index]), storage_tag);
    append_text(g_rom_picker_names[index], sizeof(g_rom_picker_names[index]), name);
  }
  if (g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui: ROM folder %s entries=%d supported=%d\n",
                      folder, entry_count, g_rom_picker_count - count_before);
}

static void rom_picker_load_games(const char *app_path)
{
  g_rom_picker_count = 0;
  g_install_status[0] = '\0';
  g_rom_picker_selected = 0;
  g_rom_picker_first = 0;
  g_rom_picker_rows_shown = ROM_PICKER_VISIBLE_ROWS;
  g_rom_picker_rom_selected = false;
  g_rom_picker_profile = pax_rom_profile_for_app(app_path);
  if (g_rom_picker_profile == NULL) return;
  char folder[PATH_BYTES];
  copy_text(folder, sizeof(folder), "/sd/roms/");
  append_text(folder, sizeof(folder), g_rom_picker_profile->id);
  append_text(folder, sizeof(folder), "/");
  rom_picker_add_folder(folder, "SD  ");
  copy_text(folder, sizeof(folder), "/usb/roms/");
  append_text(folder, sizeof(folder), g_rom_picker_profile->id);
  append_text(folder, sizeof(folder), "/");
  rom_picker_add_folder(folder, "USB ");
  /* Search older system folder names as well as the current app folder. */
  for (size_t i = 0; i < sizeof(pax_rom_aliases) / sizeof(pax_rom_aliases[0]); ++i) {
    if (strcmp(g_rom_picker_profile->id, pax_rom_aliases[i].id) != 0) continue;
    copy_text(folder, sizeof(folder), "/sd/roms/");
    append_text(folder, sizeof(folder), pax_rom_aliases[i].folder);
    append_text(folder, sizeof(folder), "/");
    rom_picker_add_folder(folder, "SD  ");
    copy_text(folder, sizeof(folder), "/usb/roms/");
    append_text(folder, sizeof(folder), pax_rom_aliases[i].folder);
    append_text(folder, sizeof(folder), "/");
    rom_picker_add_folder(folder, "USB ");
  }
}

/* Inputs and output belong to the waiting entry task. The worker never reads
 * mutable picker selection/profile state or publishes a ROM preference. */
typedef struct {
  char path[PATH_BYTES], extensions[128], stem[64], extracted[PATH_BYTES];
} RomPrepareJob;
static int rom_prepare_job(void *argument)
{
  RomPrepareJob *job = argument;
  return g_svc->file_zip_extract_first(job->path, job->extensions,
      "/sd/roms/pax/.zipcache", job->stem, job->extracted, sizeof(job->extracted));
}

static bool rom_picker_set_selected_game(void)
{
  if (mutations_busy() || g_rom_picker_selected < 0 || g_rom_picker_selected >= g_rom_picker_count)
    return false;
  char launch_path[PATH_BYTES];
  copy_text(launch_path, sizeof(launch_path), g_rom_picker_paths[g_rom_picker_selected]);
  if (extract_ends_with_ci(launch_path, ".zip") &&
      strstr(g_rom_picker_profile->extensions, ".zip|") == NULL) {
    if (g_svc->file_zip_extract_first == NULL) {
      copy_text(g_install_status, sizeof(g_install_status), "ZIP extraction is not available in this firmware.");
      return false;
    }
    uint32_t hash = 2166136261U;
    for (const unsigned char *p = (const unsigned char *)launch_path; *p != '\0'; p++)
      hash = (hash ^ *p) * 16777619U;
    static const char hex[] = "0123456789abcdef";
    char cache_stem[64];
    copy_text(cache_stem, sizeof(cache_stem), g_rom_picker_profile->id);
    append_text(cache_stem, sizeof(cache_stem), "_00000000");
    const size_t hash_start = strlen(cache_stem) - 8;
    for (int digit = 0; digit < 8; digit++)
      cache_stem[hash_start + digit] = hex[(hash >> (28 - digit * 4)) & 0x0fU];
    RomPrepareJob job = {0};
    copy_text(job.path, sizeof(job.path), launch_path);
    copy_text(job.extensions, sizeof(job.extensions), g_rom_picker_profile->extensions);
    copy_text(job.stem, sizeof(job.stem), cache_stem);
    g_rom_prepare_busy = true;
    g_rom_prepare_started = g_svc->get_time_us();
    (void)g_svc->ui_call_sync(update_rom_picker_on_host, NULL, 1000);
    const int result = run_action(rom_prepare_job, &job, "Preparing ROM... Please wait");
    g_rom_prepare_busy = false;
    /* Finish the cache write safely, then honor Back/navigation without
     * changing the selected ROM or launching the previously selected app. */
    if (g_discard_io) return false;
    if (result != 0 || !job.extracted[0]) {
      copy_text(g_install_status, sizeof(g_install_status), "No compatible ROM could be extracted from that ZIP.");
      (void)g_svc->ui_call_sync(update_rom_picker_on_host, NULL, 1000);
      return false;
    }
    copy_text(launch_path, sizeof(launch_path), job.extracted);
  }
  if (g_svc->settings_rom_path_set == NULL) {
    copy_text(g_install_status, sizeof(g_install_status), "This firmware cannot save the ROM selection.");
    return false;
  }
  g_svc->settings_rom_path_set(launch_path);
  if (g_svc->file_open != NULL && g_svc->file_write != NULL && g_svc->file_close != NULL) {
    char config_path[PATH_BYTES];
    copy_text(config_path, sizeof(config_path), "/sd/roms/pax/");
    append_text(config_path, sizeof(config_path), g_rom_picker_profile->id);
    append_text(config_path, sizeof(config_path), ".rom");
    void *sidecar = g_svc->file_open(config_path, "wb");
    if (sidecar != NULL) {
      const size_t length = strlen(launch_path);
      (void)g_svc->file_write(launch_path, 1, length, sidecar);
      (void)g_svc->file_write("\n", 1, 1, sidecar);
      (void)g_svc->file_close(sidecar);
    }
  }
  g_rom_picker_rom_selected = true;
  g_svc->log_printf("launcher_ui: selected ROM %s\n", launch_path);
  return true;
}

static int build_rom_picker_overlay(lv_obj_t *screen)
{
  lv_obj_t *shade = lv_obj_create(screen);
  lv_obj_remove_style_all(shade);
  lv_obj_set_size(shade, g_canvas_w, g_canvas_h);
  lv_obj_set_pos(shade, 0, 0);
  lv_obj_set_style_bg_color(shade, lv_color_hex(0x000000), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(shade, LV_OPA_70, LV_PART_MAIN);
  lv_obj_clear_flag(shade, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

  const int margin = ui_px(12);
  const int panel_w = g_canvas_w - 2 * margin;
  const int panel_h = g_canvas_h - 2 * margin;
  lv_obj_t *panel = lv_obj_create(screen);
  lv_obj_set_size(panel, panel_w, panel_h);
  lv_obj_center(panel);
  lv_obj_set_style_bg_color(panel, lv_color_hex(COL_BG), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_color(panel, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_border_width(panel, 2, LV_PART_MAIN);
  lv_obj_set_style_pad_all(panel, ui_px(10), LV_PART_MAIN);
  lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *title = lv_label_create(panel);
  lv_label_set_text_fmt(title, "SELECT GAME: %s", g_rom_picker_profile->title);
  lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_text_font(title, ui_font(), LV_PART_MAIN);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, ui_px(5));

  const int button_h = ui_px(18);
  const int gap = ui_px(2);
  const int status_h = ui_px(12);
  const int cancel_h = ui_px(22);
  const int list_y = ui_px(28);
  const int reserved = list_y + status_h + cancel_h + ui_px(10);
  const int available = panel_h - reserved;
  g_rom_picker_rows_shown = available / (button_h + gap);
  if (g_rom_picker_rows_shown > ROM_PICKER_VISIBLE_ROWS)
    g_rom_picker_rows_shown = ROM_PICKER_VISIBLE_ROWS;
  if (g_rom_picker_rows_shown < 1) g_rom_picker_rows_shown = 1;
  if (g_rom_picker_first + g_rom_picker_rows_shown > g_rom_picker_count)
    g_rom_picker_first = g_rom_picker_count > g_rom_picker_rows_shown ?
                         g_rom_picker_count - g_rom_picker_rows_shown : 0;

  for (int row = 0; row < ROM_PICKER_VISIBLE_ROWS; row++) {
    g_rom_picker_rows[row] = lv_button_create(panel);
    lv_obj_set_size(g_rom_picker_rows[row], panel_w - ui_px(24), button_h);
    lv_obj_set_pos(g_rom_picker_rows[row], ui_px(2), list_y + row * (button_h + gap));
    lv_obj_set_style_radius(g_rom_picker_rows[row], 4, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(g_rom_picker_rows[row], ui_px(8), LV_PART_MAIN);
    style_button(g_rom_picker_rows[row], false);
    lv_obj_add_event_cb(g_rom_picker_rows[row], rom_picker_button_event, LV_EVENT_CLICKED,
                        (void *)(intptr_t)row);
    g_rom_picker_row_labels[row] = lv_label_create(g_rom_picker_rows[row]);
    lv_label_set_long_mode(g_rom_picker_row_labels[row], LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_rom_picker_row_labels[row], panel_w - ui_px(44));
    lv_obj_set_style_text_color(g_rom_picker_row_labels[row], lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_rom_picker_row_labels[row], &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(g_rom_picker_row_labels[row], LV_ALIGN_LEFT_MID, 0, 0);
  }

  g_rom_picker_status = lv_label_create(panel);
  lv_obj_set_style_text_color(g_rom_picker_status, lv_color_hex(COL_MUTED), LV_PART_MAIN);
  lv_obj_set_style_text_font(g_rom_picker_status, &lv_font_montserrat_12, LV_PART_MAIN);
  lv_obj_align(g_rom_picker_status, LV_ALIGN_BOTTOM_MID, 0, -cancel_h - ui_px(8));
  lv_obj_t *cancel = lv_button_create(panel);
  lv_obj_set_size(cancel, touch_keyboard_height(g_canvas_h,ui_px(100)), cancel_h);
  lv_obj_align(cancel, LV_ALIGN_BOTTOM_MID, 0, -ui_px(2));
  style_button(cancel, false);
  lv_obj_add_event_cb(cancel, rom_picker_button_event, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
  lv_obj_t *cancel_label = lv_label_create(cancel);
  lv_label_set_text(cancel_label, "BACK");
  lv_obj_set_style_text_color(cancel_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_center(cancel_label);
  (void)update_rom_picker_on_host(NULL);
  lv_obj_move_foreground(panel);
  return 0;
}

static void search_value_event(lv_event_t *event)
{
  if (g_syncing_search || lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || g_search_area == NULL) return;
  copy_text(g_search_text, sizeof(g_search_text), lv_textarea_get_text(g_search_area));
  if (g_settings_mode && (g_network_edit_field >= 0 || g_archive_auth_edit_field >= 0 ||
                          g_archive_startup_edit_active)) return;
  if (g_source == SOURCE_ARCHIVE && g_archive_level == ARCHIVE_LEVEL_SEARCH) {
    g_archive_search_pending = true;
    g_archive_search_changed_ms = g_svc != NULL && g_svc->get_time_us != NULL ?
        (uint32_t)(g_svc->get_time_us() / 1000U) : 0;
  }
  mark_ui_action();g_filter_dirty = true;
}

static void search_click_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  /* Keep the caret active; a second click in the query only moves it and must
   * not toggle the on-screen keyboard closed. */
  lv_obj_add_state(g_search_area, LV_STATE_FOCUSED);
  g_keyboard_focus = 0;
  g_toolbar_focus = 7;
  play_ui_sound(PAX_UI_SOUND_CONFIRM, 0);
  mark_ui_action();
  if (!g_keyboard_open) g_open_index = -8;
}

static void keyboard_close_event(lv_event_t *event)
{
  const lv_event_code_t code = lv_event_get_code(event);
  if ((code != LV_EVENT_READY && code != LV_EVENT_CANCEL) || g_keyboard == NULL) return;
  g_keyboard_focus = (int)lv_buttonmatrix_get_selected_button(g_keyboard);
  g_keyboard_open = false;
  if (code == LV_EVENT_READY && !g_settings_mode && g_toolbar_focus == 7 &&
      g_detail_index < 0) {
    g_toolbar_focus = -1;
    g_selected = 0;
    g_first_visible = 0;
    if (g_source == SOURCE_ARCHIVE && g_archive_level == ARCHIVE_LEVEL_SEARCH) {
      g_archive_search_pending = true;
      const uint32_t now_ms = g_svc != NULL && g_svc->get_time_us != NULL ?
          (uint32_t)(g_svc->get_time_us() / 1000U) : 0;
      g_archive_search_changed_ms = now_ms - 550U;
    }
  }
  mark_ui_action();g_open_index = -3;
}

static int keyboard_submit_on_host(void *unused)
{
  (void)unused;
  /* Physical Enter is a submit command, not an activation of the currently
   * highlighted OSK key (which defaults to "1#"). Apply the same state change
   * as READY directly; synthetic LVGL READY events don't consistently close
   * the keyboard on every launcher build. */
  g_keyboard_open = false;
  g_toolbar_focus = -1;
  g_selected = 0;
  g_first_visible = 0;
  if (!g_settings_mode && g_source == SOURCE_ARCHIVE &&
      g_archive_level == ARCHIVE_LEVEL_SEARCH) {
    g_archive_search_pending = true;
    const uint32_t now_ms = g_svc != NULL && g_svc->get_time_us != NULL ?
        (uint32_t)(g_svc->get_time_us() / 1000U) : 0;
    g_archive_search_changed_ms = now_ms - 550U;
  }
  mark_ui_action();
  g_open_index = -3;
  return 0;
}

static void keyboard_value_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || g_keyboard == NULL) return;
  g_keyboard_focus = (int)lv_buttonmatrix_get_selected_button(g_keyboard);
  play_ui_sound(PAX_UI_SOUND_CLICK, 0);
}

static int keyboard_focus_on_host(void *unused)
{
  (void)unused;
  if (g_keyboard != NULL) {
    lv_buttonmatrix_set_selected_button(g_keyboard, (uint32_t)g_keyboard_focus);
    lv_obj_add_state(g_keyboard, LV_STATE_FOCUSED);
  }
  return 0;
}

static int keyboard_activate_on_host(void *unused)
{
  (void)unused;
  if (g_keyboard == NULL || g_search_area == NULL) return -1;
  if (g_keyboard_focus < 0) g_keyboard_focus = 0;
  lv_buttonmatrix_set_selected_button(g_keyboard, (uint32_t)g_keyboard_focus);
  const char *key = lv_keyboard_get_button_text(g_keyboard, (uint32_t)g_keyboard_focus);
  if (key == NULL) return -1;

  /* LVGL's default keyboard callback is designed for pointer-release events.
   * A gamepad A press has no pointer event, so dispatch its selected key
   * action directly while already on the LVGL host thread. */
  if (strcmp(key, "1#") == 0) {
    lv_keyboard_set_mode(g_keyboard, LV_KEYBOARD_MODE_SPECIAL);
    g_keyboard_focus = 0;
  } else if (strcmp(key, "ABC") == 0) {
    lv_keyboard_set_mode(g_keyboard, LV_KEYBOARD_MODE_TEXT_UPPER);
    g_keyboard_focus = 0;
  } else if (strcmp(key, "abc") == 0) {
    lv_keyboard_set_mode(g_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    g_keyboard_focus = 0;
  } else if (strcmp(key, LV_SYMBOL_BACKSPACE) == 0) {
    lv_textarea_delete_char(g_search_area);
  } else if (strcmp(key, LV_SYMBOL_LEFT) == 0) {
    lv_textarea_cursor_left(g_search_area);
  } else if (strcmp(key, LV_SYMBOL_RIGHT) == 0) {
    lv_textarea_cursor_right(g_search_area);
  } else if (strcmp(key, LV_SYMBOL_NEW_LINE) == 0 || strcmp(key, LV_SYMBOL_OK) == 0) {
    lv_obj_send_event(g_keyboard, LV_EVENT_READY, NULL);
    lv_obj_send_event(g_search_area, LV_EVENT_READY, NULL);
  } else if (strcmp(key, LV_SYMBOL_KEYBOARD) == 0 || strcmp(key, LV_SYMBOL_CLOSE) == 0) {
    lv_obj_send_event(g_keyboard, LV_EVENT_CANCEL, NULL);
    lv_obj_send_event(g_search_area, LV_EVENT_CANCEL, NULL);
  } else {
    lv_textarea_add_text(g_search_area, key);
  }
  play_ui_sound(PAX_UI_SOUND_CLICK, 0);
  return 0;
}

static void move_keyboard_focus(int dx, int dy)
{
  /* LVGL 9.5's lower/upper text keyboard has four rows with these button
   * counts. Keeping directional movement row-aware makes the native widget
   * usable from a controller rather than only from touch. */
  static const int row_start[] = {0, 12, 23, 35};
  static const int row_count[] = {12, 11, 12, 5};
  int row = 0;
  for (int i = 0; i < 4; i++) {
    if (g_keyboard_focus >= row_start[i]) row = i;
  }
  int col = g_keyboard_focus - row_start[row];
  int target_row = row + dy;
  if (target_row < 0) target_row = 0;
  if (target_row > 3) target_row = 3;
  if (dy != 0 && target_row != row) {
    col = row_count[row] > 1 ?
        (col * (row_count[target_row] - 1) + (row_count[row] - 1) / 2) /
            (row_count[row] - 1) : 0;
  }
  if (dx != 0) {
    col += dx;
    if (col < 0) col = 0;
    if (col >= row_count[target_row]) col = row_count[target_row] - 1;
  }
  g_keyboard_focus = row_start[target_row] + col;
}

static int usb_text_on_host(void *unused)
{
  (void)unused;
  if (!g_pending_key_valid) return 0;
  if (g_search_area == NULL ||
      (g_settings_mode && g_network_edit_field < 0 && g_archive_auth_edit_field < 0 &&
       !g_archive_startup_edit_active) ||
      g_detail_index >= 0) {
    g_pending_key_valid = false;
    return 0;
  }
  g_toolbar_focus = 7;
  lv_obj_add_state(g_search_area, LV_STATE_FOCUSED);
  if (g_pending_key == PAX_KEY_LEFT)
    lv_textarea_cursor_left(g_search_area);
  else if (g_pending_key == PAX_KEY_RIGHT)
    lv_textarea_cursor_right(g_search_area);
  if (g_pending_key == 8)
    lv_textarea_delete_char(g_search_area);
  else if (g_pending_key == 127)
    lv_textarea_delete_char_forward(g_search_area);
  else if (g_pending_key >= 32 && g_pending_key <= 126)
    lv_textarea_add_char(g_search_area, (uint32_t)g_pending_key);
  g_pending_key_valid = false;
  return 0;
}

/* Refresh independently of focus changes so a long verification keeps
 * updating the bar without rebuilding or closing the Settings page. */

static void update_clock_label(void)
{
  if (g_status_clock == NULL) return;
  const char *text = g_device_status.local_time[0] != '\0' ?
                       g_device_status.local_time : "--:--";
  char compact[48];
  if (g_show_date) {
    char date[64];
    text = "No date";
    if (g_svc->device_date_get != NULL) {
      if (g_svc->device_date_get(date, sizeof(date)) == 0) {
        /* Firmware returns weekday\nDD Month YYYY. Keep the full weekday
         * and year, abbreviating only the month for a single-line date. */
        const char *day = strchr(date, '\n');
        if (day != NULL && strlen(day + 1) >= 6) {
          const char *year = strchr(day + 4, ' ');
          if (year != NULL && year > day + 6) {
            size_t prefix = (size_t)(day - date);
            if (prefix > 15) prefix = 15;
            for (size_t i = 0; i < prefix; ++i) compact[i] = date[i];
            compact[prefix++] = ' ';
            compact[prefix++] = day[1]; compact[prefix++] = day[2]; compact[prefix++] = ' ';
            compact[prefix++] = day[4]; compact[prefix++] = day[5]; compact[prefix++] = day[6];
            compact[prefix++] = ' '; compact[prefix] = '\0';
            append_text(compact, sizeof(compact), year + 1);
            text = compact;
          }
        }
      } else text = "Syncing...";
    }
  }
  lv_obj_set_style_text_font(g_status_clock, g_show_date ?
                             &lv_font_montserrat_14 : &lv_font_montserrat_20, LV_PART_MAIN);
  lv_label_set_text(g_status_clock, text);
}

static void clock_tap_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  g_show_date = !g_show_date;
  update_clock_label();
}

static int update_device_status_on_host(void *unused)
{
  (void)unused;
  if (g_status_clock == NULL || g_status_network_icon == NULL ||
      g_status_battery_icon == NULL || g_status_battery_level == NULL)
    return 0;
  memset(&g_device_status, 0, sizeof(g_device_status));
  g_device_status.battery_percent = -1;
  if (g_svc->device_status_get != NULL)
    (void)g_svc->device_status_get(&g_device_status);
  update_clock_label();
  const uint32_t network_icon = g_device_status.network_type == PAX_NETWORK_ETHERNET ? 0xf796U :
                                (g_device_status.network_type == PAX_NETWORK_WIFI ? 0xf1ebU : 0xf071U);
  set_fa_glyph(g_status_network_icon, network_icon);
  if (g_device_status.battery_percent >= 0) {
    const int percent = g_device_status.battery_percent;
    const uint32_t battery_icon = percent >= 75 ? 0xf240U :
                                  (percent >= 50 ? 0xf241U :
                                   (percent >= 25 ? 0xf242U :
                                    (percent >= 10 ? 0xf243U : 0xf244U)));
    set_fa_glyph(g_status_battery_icon, battery_icon);
    lv_label_set_text_fmt(g_status_battery_level, "%d%%", percent);
  } else {
    set_fa_glyph(g_status_battery_icon, 0xf240U);
    lv_label_set_text(g_status_battery_level, "--");
  }
  return 0;
}

static void toggle_auto_brightness(void)
{
  g_auto_brightness_enabled = !g_auto_brightness_enabled;
  if (g_svc->settings_auto_brightness_set != NULL)
    g_svc->settings_auto_brightness_set(g_auto_brightness_enabled ? 1 : 0);
}

static void set_auto_brightness(bool enabled)
{
  if (g_auto_brightness_enabled == enabled) return;
  g_auto_brightness_enabled = enabled;
  if (g_svc->settings_auto_brightness_set != NULL)
    g_svc->settings_auto_brightness_set(enabled ? 1 : 0);
}

static void select_source(int source)
{
  if (source < 0 || source >= SOURCE_COUNT) return;
  if (source != g_source || g_favorites_mode)
    play_ui_sound(PAX_UI_SOUND_CHIME, 0);
  /* Cancel a deferred Archive search before another source can own the list. */
  g_archive_search_pending = false;
  __atomic_add_fetch(&g_navigation_generation,1,__ATOMIC_ACQ_REL);
  mark_ui_action();
  g_source = source;
  g_catalog_stale=true;
  g_favorites_mode = false;
  g_settings_mode = false;
  g_toolbar_focus = -1;
  g_selected = 0;
  if (source == SOURCE_ARCHIVE) {
    g_archive_level = ARCHIVE_LEVEL_SEARCH;
    g_archive_identifier[0] = '\0';
    g_archive_zip_url[0] = '\0';
    g_search_text[0] = '\0';
    g_archive_search_pending = false;
  }
  g_open_index = -3;
}

static void source_button_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  int source = (int)(intptr_t)lv_event_get_user_data(event);
  if (source != SOURCE_ARCHIVE) return;
  if (source < 0 || source >= SOURCE_COUNT) return;
  if (g_detail_index >= 0 && g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui detail toolbar click: source=%d active=%d\n",
                      source, g_source);
  g_toolbar_focus = -1;
  if (source == g_source && !g_favorites_mode) {
    /* Choosing the already-active source from an app's details page is still
     * an explicit request to return to that source's list. Without this,
     * controller A remains armed on the detail page's Play action. */
    if (g_detail_index >= 0 || g_settings_mode ||
        __atomic_load_n(&g_io_state,__ATOMIC_ACQUIRE)==1) {
      select_source(source);
      return;
    }
    if (source == SOURCE_ARCHIVE)
      g_open_index = g_archive_level != ARCHIVE_LEVEL_SEARCH ? -15 : -3;
    return;
  }
  select_source(source);
}

static void toolbar_button_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  g_toolbar_focus = -1;
  const int action = (int)(intptr_t)lv_event_get_user_data(event);
  if(mutations_busy() && (action==-35 || action==-36 || action==-37 || action==-65 || action==-71 || action==-72))return;
  play_ui_sound(action == -9 || action == -2 ? PAX_UI_SOUND_BACK : PAX_UI_SOUND_CONFIRM, 0);
  g_open_index = action;mark_ui_action();
}

static void favorite_button_event(lv_event_t *event)
{
  const lv_event_code_t code = lv_event_get_code(event);
  if (code == LV_EVENT_LONG_PRESSED) {
    if (archive_context_favorite_path() != NULL) {
      g_archive_favorite_long_pressed = true;
      g_open_index = ARCHIVE_ACTION_FAVORITE_CONTEXT;
      mark_ui_action();
    }
    return;
  }
  if (code != LV_EVENT_CLICKED) return;
  if (g_archive_favorite_long_pressed) {
    g_archive_favorite_long_pressed = false;
    return;
  }
  g_toolbar_focus = -1;
  g_open_index = selected_record_index() < 0 && archive_context_favorite_path() != NULL ?
                 ARCHIVE_ACTION_FAVORITE_CONTEXT : -5;
  mark_ui_action();
}

static void archive_queue_item_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  g_archive_queue_focus = 0;
  const int row = (int)(intptr_t)lv_event_get_user_data(event);
  const int index = row + (g_archive_queue_count > ARCHIVE_QUEUE_VISIBLE ?
      (g_archive_queue_selected / ARCHIVE_QUEUE_VISIBLE) * ARCHIVE_QUEUE_VISIBLE : 0);
  if (index >= 0 && index < g_archive_queue_count) {
    g_archive_queue_selected = index;
    g_archive_queue_action_open = true;
    g_archive_queue_action_focus = 0;
    if (g_archive_queue_action_overlay != NULL) {
      lv_obj_clear_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(g_archive_queue_action_overlay);
    }
    for (int visible = 0; visible < ARCHIVE_QUEUE_VISIBLE; visible++) {
      if (g_archive_queue_rows[visible] == NULL) continue;
      const int shown = visible + (g_archive_queue_count > ARCHIVE_QUEUE_VISIBLE ?
          (g_archive_queue_selected / ARCHIVE_QUEUE_VISIBLE) * ARCHIVE_QUEUE_VISIBLE : 0);
      style_button(g_archive_queue_rows[visible], shown == g_archive_queue_selected);
    }
    if (g_archive_queue_action_name != NULL)
      label_text_changed(g_archive_queue_action_name, g_archive_queue[index].name);
    if (g_archive_queue_action_buttons[1] != NULL) {
      if (g_archive_queue[index].state == 1)
        lv_obj_add_state(g_archive_queue_action_buttons[1], LV_STATE_DISABLED);
      else
        lv_obj_clear_state(g_archive_queue_action_buttons[1], LV_STATE_DISABLED);
    }
    for (int button = 0; button < 3; button++)
      if (g_archive_queue_action_buttons[button] != NULL)
        style_button(g_archive_queue_action_buttons[button], button == g_archive_queue_action_focus);
  }
}

static void archive_queue_action_button_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  const int action = (int)(intptr_t)lv_event_get_user_data(event);
  g_archive_queue_action_open = false;
  if (g_archive_queue_action_overlay != NULL)
    lv_obj_add_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
  if (action != ARCHIVE_ACTION_QUEUE_POPUP_CANCEL) {
    g_open_index = action;
    mark_ui_action();
  }
}

static int toolbar_focus_step(int current, int direction)
{
  static const int archive_topbar_order[] = {SOURCE_ARCHIVE, 4, 12, 5};
  for (size_t i = 0; i < sizeof(archive_topbar_order) / sizeof(archive_topbar_order[0]); i++) {
    if (archive_topbar_order[i] == current) {
      const int count = (int)(sizeof(archive_topbar_order) / sizeof(archive_topbar_order[0]));
      const int next = ((int)i + (direction > 0 ? 1 : count - 1)) % count;
      return archive_topbar_order[next];
    }
  }
  if (current < SOURCE_COUNT + 2) {
    int next = (current + direction + SOURCE_COUNT + 2) % (SOURCE_COUNT + 2);
    return next;
  }

  /* The second toolbar row follows its visual left-to-right order. Archive
   * inserts the parent-directory control between Favorites and Search. */
  static const int archive_order[] = {13, 6, 11, 7, 8, 9, 10};
  static const int standard_order[] = {6, 7, 8, 9, 10};
  const int *order = g_source == SOURCE_ARCHIVE ? archive_order : standard_order;
  const int count = g_source == SOURCE_ARCHIVE ?
                    (int)(sizeof(archive_order) / sizeof(archive_order[0])) :
                    (int)(sizeof(standard_order) / sizeof(standard_order[0]));
  int position = 0;
  while (position < count && order[position] != current) position++;
  if (position == count) position = 0;
  position = (position + direction + count) % count;
  return order[position];
}

static int background_dropdown_choice_on_host(void *arg)
{
  const int choice = (int)(intptr_t)arg;
  if (g_background_dropdown == NULL || choice < 0 || choice > g_background_count) return -1;
  lv_dropdown_set_selected(g_background_dropdown, (uint32_t)choice);
  return 0;
}

static int wifi_choice_action(void)
{
  return g_wifi_choice==0 ? -80 : g_wifi_choice==1 ? -81 : -1000-(g_wifi_choice-2);
}
static int wifi_dropdown_state_on_host(void *unused)
{
  (void)unused;if(!g_wifi_dropdown)return 0;
  lv_dropdown_set_selected(g_wifi_dropdown,(uint32_t)g_wifi_choice);
  if(g_wifi_dropdown_open){
    if(g_wifi_scan_message_label)lv_obj_scroll_to_view(g_wifi_scan_message_label,LV_ANIM_OFF);
    lv_dropdown_open(g_wifi_dropdown);
  }else lv_dropdown_close(g_wifi_dropdown);
  return 0;
}
static int update_wifi_picker_on_host(void *unused)
{
  (void)unused;if(!g_wifi_dropdown)return 0;
  copy_text(g_wifi_options,sizeof(g_wifi_options),g_wifi_scan.state==1 ? "Scanning...\nEnter manually" : "Scan again\nEnter manually");
  if(g_wifi_scan.state==2)for(uint32_t i=0;i<g_wifi_scan.count;i++){
    char name[33],line[96];copy_text(name,sizeof(name),g_wifi_scan.aps[i].ssid);
    for(char *p=name;*p;p++)if((unsigned char)*p<32 || *p==127)*p='?';
    lv_snprintf(line,sizeof(line),"\n%s  %ld dBm  %s",name,(long)g_wifi_scan.aps[i].rssi,g_wifi_scan.aps[i].secured ? "Secured" : "Open");
    append_text(g_wifi_options,sizeof(g_wifi_options),line);
  }
  lv_dropdown_set_options(g_wifi_dropdown,g_wifi_options);
  if(g_wifi_choice<0 || (uint32_t)g_wifi_choice>=g_wifi_scan.count+2)g_wifi_choice=0;
  lv_dropdown_set_selected(g_wifi_dropdown,(uint32_t)g_wifi_choice);
  lv_dropdown_set_text(g_wifi_dropdown,g_wifi_scan.state==1 ? "SCANNING..." : g_wifi_scan.state==2 ? "CHOOSE NETWORK" : "SCAN NEARBY");
  if(g_wifi_scan_message_label)lv_label_set_text(g_wifi_scan_message_label,g_wifi_scan.message[0] ? g_wifi_scan.message : "Scan nearby, or enter a network name manually");
  if(g_settings_message_label)lv_label_set_text(g_settings_message_label,g_settings_message);
  if(g_wifi_dropdown_open && !g_keyboard_open){
    if(g_wifi_scan_message_label)lv_obj_scroll_to_view(g_wifi_scan_message_label,LV_ANIM_OFF);
    lv_dropdown_open(g_wifi_dropdown);
  }
  return 0;
}

static void settings_focus_event(lv_event_t *event)
{
  const lv_event_code_t code = lv_event_get_code(event);
  if (code != LV_EVENT_PRESSED && code != LV_EVENT_CLICKED) return;
  const int focus = (int)(intptr_t)lv_event_get_user_data(event);
  if (focus >= 0 && focus < SETTINGS_FOCUS_COUNT) g_settings_focus = focus;
}

static void update_archive_s3_credential_display(void)
{
  const char *access_text = g_archive_s3_access[0] == '\0' ?
      "Select to enter access key" :
      (g_archive_s3_access_revealed ? g_archive_s3_access : "********");
  const char *secret_text = g_archive_s3_secret[0] == '\0' ?
      "Select to enter secret key" :
      (g_archive_s3_secret_revealed ? g_archive_s3_secret : "********");
  if (g_archive_s3_access_value_label != NULL) {
    lv_label_set_text_fmt(g_archive_s3_access_value_label, "S3 access key: %s", access_text);
    lv_label_set_long_mode(g_archive_s3_access_value_label,
        g_archive_s3_access_revealed ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
  }
  if (g_archive_s3_secret_value_label != NULL) {
    lv_label_set_text_fmt(g_archive_s3_secret_value_label, "S3 secret key: %s", secret_text);
    lv_label_set_long_mode(g_archive_s3_secret_value_label,
        g_archive_s3_secret_revealed ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
  }
  for (int field = 0; field < 2; field++) {
    lv_obj_t *slash = g_archive_s3_eye_slashes[field];
    if (slash == NULL) continue;
    const bool revealed = field == 0 ? g_archive_s3_access_revealed :
                                      g_archive_s3_secret_revealed;
    if (revealed) lv_obj_add_flag(slash, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(slash, LV_OBJ_FLAG_HIDDEN);
  }
}

static void archive_s3_visibility_event(lv_event_t *event)
{
  if (lv_event_get_code(event) != LV_EVENT_CLICKED) return;
  const int field = (int)(intptr_t)lv_event_get_user_data(event);
  if (field == 0) {
    g_archive_s3_access_revealed = !g_archive_s3_access_revealed;
    g_settings_focus = 8;
  } else if (field == 1) {
    g_archive_s3_secret_revealed = !g_archive_s3_secret_revealed;
    g_settings_focus = 9;
  } else {
    return;
  }
  play_ui_sound(PAX_UI_SOUND_CLICK, 0);
  update_archive_s3_credential_display();
}

static lv_obj_t *create_archive_s3_visibility_button(lv_obj_t *parent, int x, int y,
                                                     int field)
{
  lv_obj_t *button = lv_button_create(parent);
  const int button_size = ui_px(18);
  lv_obj_set_size(button, button_size, button_size);
  lv_obj_set_pos(button, x, y + (ui_px(22) - button_size) / 2);
  lv_obj_set_style_pad_all(button, 0, LV_PART_MAIN);
  style_button(button, false);
  /* Keep this adjacent visibility control's click local so it toggles the
   * value instead of opening the key editor. */
  lv_obj_clear_flag(button, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_add_event_cb(button, archive_s3_visibility_event, LV_EVENT_CLICKED,
                      (void *)(intptr_t)field);

  static const lv_point_precise_t eye_points[] = {
    {0, 5}, {5, 0}, {10, 5}, {5, 10}, {0, 5}
  };
  static const lv_point_precise_t slash_points[] = {{1, 10}, {10, 1}};
  lv_obj_t *outline = lv_line_create(button);
  lv_line_set_points(outline, eye_points,
                     (uint32_t)(sizeof(eye_points) / sizeof(eye_points[0])));
  lv_obj_set_style_line_color(outline, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_line_width(outline, 1, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(outline, true, LV_PART_MAIN);
  lv_obj_center(outline);
  lv_obj_t *pupil = lv_obj_create(button);
  lv_obj_remove_style_all(pupil);
  lv_obj_set_size(pupil, ui_px(3), ui_px(3));
  lv_obj_set_style_radius(pupil, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(pupil, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(pupil, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_center(pupil);
  lv_obj_t *slash = lv_line_create(button);
  lv_line_set_points(slash, slash_points,
                     (uint32_t)(sizeof(slash_points) / sizeof(slash_points[0])));
  lv_obj_set_style_line_color(slash, lv_color_hex(COL_WARN), LV_PART_MAIN);
  lv_obj_set_style_line_width(slash, 2, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(slash, true, LV_PART_MAIN);
  lv_obj_center(slash);

  g_archive_s3_eye_buttons[field] = button;
  g_archive_s3_eye_slashes[field] = slash;
  return button;
}

static void begin_network_edit(int field)
{
  if (field < 0 || field > 7) return;
  copy_text(g_search_before_settings_edit, sizeof(g_search_before_settings_edit), g_search_text);
  uint32_t value = field == 0 ? g_network_config.ipv4 :
                   field == 1 ? g_network_config.netmask :
                   field == 2 ? g_network_config.gateway : g_network_config.dns;
  if(field<4)ipv4_to_text(value,g_search_text,sizeof(g_search_text));
  else copy_text(g_search_text,sizeof(g_search_text),field==4 ? (g_network_auto ? "auto" : g_network_url) : field==5 ? g_wifi_ssid : g_wifi_password);
  g_network_edit_field = field;
  g_keyboard_focus = 0;
  g_keyboard_open = true;
  g_toolbar_focus = 7;
}

static bool commit_network_edit(void)
{
  if (g_network_edit_field < 0 || g_network_edit_field > 6) return false;
  uint32_t address = 0;
  const int field = g_network_edit_field;
  bool valid=false;
  if(field==4){
    if(strlen(g_search_text)==4 && has_prefix_ascii_case_insensitive(g_search_text,"auto")){valid=save_network_mode(true);if(valid)g_catalog_stale=true;}
    else {char normalized[PATH_BYTES];valid=normalize_network_url(g_search_text,normalized,sizeof(normalized)) && save_network_url(normalized) && save_network_mode(false);if(valid)g_catalog_stale=true;}
    copy_text(g_settings_message,sizeof(g_settings_message),valid ? (g_network_auto ? "Automatic PAX Supply discovery enabled; open LAN" : "Manual PAX Supply URL saved on SD") : "Enter auto for discovery or an HTTP(S) URL; SD is required to save");
  }
  else if(field==5){g_wifi_needs_password=false;valid=strlen(g_search_text)>0 && strlen(g_search_text)<sizeof(g_wifi_ssid);if(valid)copy_text(g_wifi_ssid,sizeof(g_wifi_ssid),g_search_text);copy_text(g_settings_message,sizeof(g_settings_message),valid ? "Wi-Fi name staged; choose APPLY WI-FI" : "Wi-Fi name must be 1-32 bytes");}
  else if(field==6){valid=strlen(g_search_text)<sizeof(g_wifi_password);if(valid){copy_text(g_wifi_password,sizeof(g_wifi_password),g_search_text);g_wifi_password_changed=true;}copy_text(g_settings_message,sizeof(g_settings_message),valid ? "Password staged; choose APPLY WI-FI (blank means open network)" : "Password is too long");}
  else valid=ipv4_from_text(g_search_text,&address);
  if (field<4 && valid) {
    g_network_config_dirty=true;
    if (field == 0) g_network_config.ipv4 = address;
    else if (field == 1) g_network_config.netmask = address;
    else if (field == 2) g_network_config.gateway = address;
    else g_network_config.dns = address;
    copy_text(g_settings_message, sizeof(g_settings_message), "Address staged; select APPLY NETWORK to save");
  } else if(field<4) {
    copy_text(g_settings_message, sizeof(g_settings_message), "Invalid IPv4 address; expected n.n.n.n");
  }
  secure_clear(g_search_text,sizeof(g_search_text));
  copy_text(g_search_text, sizeof(g_search_text), g_search_before_settings_edit);
  secure_clear(g_search_before_settings_edit,sizeof(g_search_before_settings_edit));
  g_network_edit_field = -1;
  g_toolbar_focus = -1;
  return valid;
}

static void append_storage_size(char *out, size_t capacity, uint64_t bytes)
{
  const char *unit = "B";
  uint64_t divisor = 1;
  if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
    unit = "GB";
    divisor = 1024ULL * 1024ULL * 1024ULL;
  } else if (bytes >= 1024ULL * 1024ULL) {
    unit = "MB";
    divisor = 1024ULL * 1024ULL;
  } else if (bytes >= 1024ULL) {
    unit = "KB";
    divisor = 1024ULL;
  }
  append_uint(out, capacity, (uint32_t)(bytes / divisor));
  if (divisor > 1) {
    append_text(out, capacity, ".");
    append_uint(out, capacity, (uint32_t)(((bytes % divisor) * 10ULL) / divisor));
  }
  append_text(out, capacity, " ");
  append_text(out, capacity, unit);
}

static void format_storage_status(int storage, char *out, size_t capacity)
{
  if(g_settings_scan_busy || g_settings_scan_pending){copy_text(out,capacity,"Checking storage...");return;}
  if (storage < 0 || storage >= PAX_STORAGE_COUNT) {
    copy_text(out, capacity, storage == PAX_STORAGE_SD ? "Not mounted" : "Not connected");
    return;
  }
  if (g_storage_status_inferred[storage] && g_storage_path_accessible[storage]) {
    copy_text(out, capacity, "Mounted | ");
    append_uint(out, capacity, (uint32_t)g_storage_app_count[storage]);
    append_text(out, capacity, " apps | capacity unavailable");
    return;
  }
  if (!g_storage_status[storage].available || !g_storage_status[storage].mounted) {
    if (g_storage_path_accessible[storage]) {
      copy_text(out, capacity, "Path accessible | ");
      append_uint(out, capacity, (uint32_t)g_storage_app_count[storage]);
      append_text(out, capacity, " apps | capacity unavailable");
    } else if (g_storage_status[storage].available) {
      copy_text(out, capacity, "Connected | Not mounted");
    } else {
      copy_text(out, capacity, storage == PAX_STORAGE_SD ? "Not mounted" : "Not connected");
    }
    return;
  }
  const uint64_t total = g_storage_status[storage].total_bytes;
  const uint64_t free_bytes = g_storage_status[storage].free_bytes;
  if (total == 0) {
    copy_text(out, capacity, "Mounted | ");
    append_uint(out, capacity, (uint32_t)g_storage_app_count[storage]);
    append_text(out, capacity, " apps | capacity unavailable");
    return;
  }
  const uint64_t used_bytes = free_bytes < total ? total - free_bytes : 0;
  out[0] = '\0';
  copy_text(out, capacity, "Mounted | ");
  append_uint(out, capacity, (uint32_t)g_storage_app_count[storage]);
  append_text(out, capacity, " apps | ");
  append_storage_size(out, capacity, total);
  append_text(out, capacity, " total | ");
  append_storage_size(out, capacity, used_bytes);
  append_text(out, capacity, " used | ");
  append_storage_size(out, capacity, free_bytes);
  append_text(out, capacity, " free");
}

static void app_button_event(lv_event_t *event)
{
  if (lv_event_get_code(event) == LV_EVENT_CLICKED && g_list_touch_swiped) {
    /* A drag over a row must scroll it, never launch the row on release. */
    g_list_touch_swiped = false;
    return;
  }
  const int row = (int)(intptr_t)lv_event_get_user_data(event);
  const int view_index = g_first_visible + row;
  if (view_index < 0 || view_index >= g_view_count) return;
  const int index = g_visible_indices[view_index];
  g_selected = view_index;
  for (int visible_row = 0; visible_row < VISIBLE_ROWS; visible_row++) {
    if (g_buttons[visible_row] != NULL)
      style_button(g_buttons[visible_row], visible_row == row);
  }
  if (g_toolbar_buttons[6] != NULL) {
    const bool allowed = favorite_allowed(index);
    if (allowed) lv_obj_clear_state(g_toolbar_buttons[6], LV_STATE_DISABLED);
    else lv_obj_add_state(g_toolbar_buttons[6], LV_STATE_DISABLED);
    style_button(g_toolbar_buttons[6], allowed && path_is_favorite(g_paths[index]));
  }
  if (lv_event_get_code(event) == LV_EVENT_CLICKED)
    play_ui_sound(PAX_UI_SOUND_CONFIRM, 0);
  if (lv_event_get_code(event) == LV_EVENT_CLICKED)
    g_open_index = g_item_source[index] == SOURCE_ARCHIVE ? -14 :
                   (g_app_details_enabled ? -18 : index);
}

static void detail_button_event(lv_event_t *event)
{
  const int action = (int)(intptr_t)lv_event_get_user_data(event);
  if (action < 0 || action >= g_detail_action_count) return;
  if(mutations_busy() && action<g_detail_action_count-1)return;
  if (g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui detail action click: action=%d\n", action);
  g_detail_focus = action;
  for (int i = 0; i < g_detail_action_count; i++) {
    if (g_detail_buttons[i] != NULL)
      style_button(g_detail_buttons[i], i == action);
  }
  if (lv_event_get_code(event) == LV_EVENT_CLICKED)
    play_ui_sound(PAX_UI_SOUND_CONFIRM, 0);
  if (lv_event_get_code(event) == LV_EVENT_CLICKED)
    g_open_index = action;mark_ui_action();
}

/* Settings are rendered with storage first so card status and mount controls
 * are immediately visible. Preserve the existing IDs used by callbacks and
 * expose navigation in that same visual order. */
static int settings_focus_step(int focus, int delta)
{
  static const uint8_t order[] = {0, 1, 4, 40, 5, 6, 7, 8, 22, 9, 23, 10, 11, 21};
  int position = 0;
  for (int i = 0; i < (int)(sizeof(order) / sizeof(order[0])); i++)
    if (order[i] == focus) { position = i; break; }
  const int count = (int)(sizeof(order) / sizeof(order[0]));
  int next = (position + delta) % count;
  if (next < 0) next += count;
  return order[next];
}

static void detail_info_scroll_event(lv_event_t *event)
{
  const lv_event_code_t code = lv_event_get_code(event);
  if (code != LV_EVENT_SCROLL_BEGIN && code != LV_EVENT_SCROLL_END) return;
  lv_obj_t *view = lv_event_get_target(event);
  if (g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui detail info scroll %s: offset=%ld remaining=%ld\n",
                      code == LV_EVENT_SCROLL_BEGIN ? "begin" : "end",
                      (long)lv_obj_get_scroll_y(view), (long)lv_obj_get_scroll_bottom(view));
}

/* Trigger scrolling for long app descriptions. Positive/negative values
 * represent a small page count and this runs on LVGL's host task. */
static int detail_scroll_on_host(void *arg)
{
  const int pages = (int)(intptr_t)arg;
  const int direction = pages < 0 ? -1 : pages > 0 ? 1 : 0;
  lv_obj_t *view = g_detail_info_view;
  if (view == NULL || direction == 0) return 0;

  lv_obj_update_layout(view);
  const int scroll_y = lv_obj_get_scroll_y(view);
  const int scroll_bottom = lv_obj_get_scroll_bottom(view);
  if ((direction < 0 && scroll_y <= 0) ||
      (direction > 0 && scroll_bottom <= 0))
    return 0;

  /* LVGL uses a negative dy to reveal content farther down the document. */
  int page_count = pages < 0 ? -pages : pages;
  if (page_count > 5) page_count = 5;
  lv_obj_scroll_by_bounded(view, 0, -direction * ui_px(42) * page_count, LV_ANIM_OFF);
  if (g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui detail info trigger scroll: direction=%s pages=%d y=%ld remaining=%ld\n",
                      direction < 0 ? "up" : "down",
                      page_count,
                      (long)lv_obj_get_scroll_y(view),
                      (long)lv_obj_get_scroll_bottom(view));
  return 1;
}
