#include "pax_wifi_settings.h"
#include "pax_wifi_scan.h"
#include "rom_profiles.h"
/*
 * launcher_ui — phase 2 LVGL PAX.
 *
 * This is the first real launcher screen behind the PAX boundary. The PAX
 * owns its LVGL 9.5 instance, but every LVGL call is dispatched to the
 * loader's ESPHome task through ui_call_sync(). The entry task owns the model
 * and pumps input/UI while a single cancellable worker handles catalog I/O.
 */

#define LAUNCHER_UI_VERSION "0.7.2"
#define PAX_APP_SIDE 1
#include "psram_app.h"
#include "lvgl.h"
#include "src/misc/cache/lv_image_cache.h"
#include "src/misc/cache/lv_image_header_cache.h"

/* Font Awesome Free Solid 5.15.4 subset used by the original ESPHome UI.
 * Keep the glyphs compact so they fit the launcher's small icon buttons. */
#include "fontawesome_icons.c"

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "input_repeat.h"
#include "pax_directory_page.h"
#include "list_presentation.h"
#include "touch_layout.h"
#include "network_file_info.h"
#include "list_sort.h"
#include "pax_theme_profile.h"
#include "controller_panel.h"
#include "papp/papp.h"

#define DEFAULT_PANEL_W 800
#define DEFAULT_PANEL_H 480
#define DEFAULT_CANVAS_W 400
#define DEFAULT_CANVAS_H 240
#define MAX_APPS       2048
#define MAX_FAVORITES 192
#define VISIBLE_ROWS   5
#define NAME_BYTES     128
#define PATH_BYTES     256
#define SEARCH_QUERY_BYTES 384
#define SEARCH_ENCODED_BYTES (SEARCH_QUERY_BYTES * 3)
#define SEARCH_URL_BYTES 1408
#define LIST_BYTES     8192
#define REMOTE_BYTES   524288 /* larger IA folder indexes can contain thousands of rows */
#define DETAIL_TEXT_BYTES 1024
#define FAVORITES_FILE "/sd/config/internet_archive_favorites.txt"
#define BACKGROUND_PREF_FILE "/sd/config/internet_archive_background.txt"
#define ARCHIVE_COLLECTION_FILE "/sd/config/internet_archive_collection.txt"
#define ARCHIVE_COLLECTION_LEGACY_FILE "/sd/roms/pax/.launcher_ui_archive_collection"
#define ARCHIVE_QUEUE_FILE "/sd/config/internet_archive_download_queue.txt"
#define ARCHIVE_STARTUP_FILE "/sd/config/internet_archive_startup.txt"
#define ARCHIVE_LOGIN_FILE "/sd/config/internet_archive_login.txt"
#define ARCHIVE_LOGIN_LEGACY_FILE "/sd/roms/pax/.launcher_ui_archive_login"
#define ARCHIVE_S3_KEYS_FILE "/sd/config/internet_archive_s3.txt"
#define ARCHIVE_S3_KEYS_LEGACY_FILE "/sd/roms/pax/.launcher_ui_archive_s3"
#define APP_DETAILS_PREF_FILE "/sd/config/internet_archive_details.txt"
#define DETAIL_COVER_TEMP_SD "/sd/launcher/internet_archive_cover.png"
#define DETAIL_COVER_TEMP_USB "/usb/.internet_archive_cover.png"
#define DEFAULT_ARCHIVE_COLLECTION "open_source_software"
#define MAX_BACKGROUNDS 32
#define SETTINGS_FOCUS_COUNT 41
#define TOOLTIPS_PREF_FILE "/sd/config/internet_archive_tooltips.txt"
#define LIST_PREF_FILE "/sd/config/internet_archive_list_view.txt"
#define LIST_LABEL_BYTES (NAME_BYTES + 120)
#define DETAIL_ACTION_COUNT 5
#define DETAIL_ACTIONS_DEFAULT 4
#define RECIPE_APP_ID "tool.recipe"
#define TEXT_EDITOR_APP_ID "tool.muedit"
#define MEDIA_PLAYER_APP_ID "tool.player"
#define MAX_ROM_CHOICES 128
#define ROM_PICKER_VISIBLE_ROWS 6
#define MAX_DETAIL_FILES 24
#define MAX_EXTRACT_MEDIA 4
#define MAX_EXTRACT_FILES 24
#define EXTRACT_MAX_IMAGE_BYTES (1024U * 1024U * 1024U)
#define EXTRACT_MAX_FILE_BYTES (128U * 1024U * 1024U)

#define SOURCE_STORAGE 0
#define SOURCE_NETWORK 1
#define SOURCE_STORE    2
#define SOURCE_ARCHIVE  3
#define SOURCE_COUNT    4
#define TOOLBAR_BUTTON_COUNT 14
#define ARCHIVE_QUEUE_MAX 8
#define ARCHIVE_QUEUE_VISIBLE 4
#define ARCHIVE_LEVEL_SEARCH 0
#define ARCHIVE_LEVEL_ITEM   1
#define ARCHIVE_LEVEL_ZIP    2
#define ARCHIVE_LEVEL_DIRECTORY 3
#define ARCHIVE_RECORD_ITEM   1
#define ARCHIVE_RECORD_FILE   2
#define ARCHIVE_RECORD_ZIP    3
#define ARCHIVE_RECORD_MEMBER 4
#define ARCHIVE_RECORD_DIRECTORY 5
#define ARCHIVE_ACTION_PLAY (-110)
#define ARCHIVE_ACTION_QUEUE (-111)
#define ARCHIVE_ACTION_QUEUE_CLEAR (-112)
#define ARCHIVE_ACTION_QUEUE_CLOSE (-113)
#define ARCHIVE_ACTION_QUEUE_REMOVE (-114)
#define ARCHIVE_ACTION_QUEUE_SELECTED (-115)
#define ARCHIVE_ACTION_HOME (-116)
#define ARCHIVE_ACTION_QUEUE_TOGGLE_PAUSE (-117)
#define ARCHIVE_ACTION_QUEUE_PLAY (-118)
#define ARCHIVE_ACTION_QUEUE_POPUP_CANCEL (-119)
#define ARCHIVE_ACTION_FAVORITE_CONTEXT (-89)

/* lv_color_hex() takes RGB888, not RGB565.  Keeping these as RGB888 also
 * makes the text colors predictable on both the host-owned and PAX-owned
 * LVGL display configurations. */
#define COL_BG (g_theme.colors[0])
#define COL_PANEL (g_theme.colors[1])
#define COL_SELECTED (g_theme.colors[2])
#define COL_ACCENT (g_theme.colors[3])
#define COL_TEXT (g_theme.colors[4])
#define COL_MUTED (g_theme.colors[5])
#define COL_OK (g_theme.colors[6])
#define COL_WARN (g_theme.colors[7])
#define COL_ERROR (g_theme.colors[8])

static const internet_archive_services_t *g_svc;
static uint16_t *g_canvas;
#include "catalog_memory.h"
static CatalogMemory g_catalog_memory;
static bool g_catalog_limited;
static char (*g_names)[NAME_BYTES];
/* Display titles never replace the canonical package names or paths. */
static char (*g_titles)[NAME_BYTES];
static char (*g_paths)[PATH_BYTES];
static int g_item_source[MAX_APPS];
static int g_visible_indices[MAX_APPS];
static int g_view_count;
static char g_favorite_paths[MAX_FAVORITES][PATH_BYTES];
static int g_favorite_count;
static bool g_favorites_mode;
static bool g_settings_mode;
static bool g_keyboard_open;
static pax_theme_profile_t g_theme;
static char g_network_url[PATH_BYTES];
static bool g_network_auto=true;
#define MAX_THEMES 20
static pax_theme_profile_t g_themes[MAX_THEMES];
static int g_theme_count, g_theme_index, g_theme_direction=1;
static bool g_app_details_enabled = true;
static bool g_tooltips_enabled = true;
static lv_obj_t *g_tooltips_value;
static bool g_hide_pax_extension, g_list_file_details;
static int g_sort_mode, g_sort_direction=1;
static int g_size_unit, g_size_direction=1;
static pax_file_stat_t *g_list_stats;
static bool g_list_stats_valid[MAX_APPS];
static char g_detail_file_info[PATH_BYTES + 240];
static bool g_auto_brightness_enabled;
static volatile bool g_filter_dirty;
static volatile bool g_settings_dirty;
static char g_search_text[PATH_BYTES];
static int g_archive_level;
static char g_archive_identifier[128];
static char g_archive_title[NAME_BYTES];
static char g_archive_collection[64] = DEFAULT_ARCHIVE_COLLECTION;
static char g_archive_startup_url[PATH_BYTES];
static char g_archive_email[96];
static char g_archive_password[96];
static char g_archive_s3_access[96];
static char g_archive_s3_secret[128];
static char g_archive_s3_status[96] = "Keys not configured";
static bool g_archive_s3_access_revealed;
static bool g_archive_s3_secret_revealed;
static int g_archive_auth_edit_field = -1;
static bool g_archive_startup_edit_active;
static bool g_archive_authenticated;
static char g_archive_auth_status[80] = "Not signed in";
static char g_archive_zip_url[PATH_BYTES];
static char g_archive_directory_url[PATH_BYTES];
static char g_archive_directory_parent_url[PATH_BYTES];
static bool g_archive_zip_parent_is_directory;
static bool g_archive_return_to_favorites;
static bool g_archive_favorite_long_pressed;
static char g_archive_status[128];
static bool g_archive_download_active;
static bool g_archive_play_requested;
static bool g_archive_queue_open;
static bool g_archive_queue_paused;
static int g_archive_queue_count;
static int g_archive_queue_selected;
static int g_archive_queue_focus;
static int g_archive_queue_current = -1;
typedef struct {
  char url[PATH_BYTES];
  char path[PATH_BYTES];
  char name[NAME_BYTES];
  char app[PATH_BYTES];
  char rom[PATH_BYTES];
  uint32_t done;
  uint32_t total;
  uint32_t rate;
  uint8_t state; /* 0 queued, 1 downloading, 2 complete, 3 failed */
  bool play;
  bool total_estimated;
} ArchiveQueueItem;
static ArchiveQueueItem g_archive_queue[ARCHIVE_QUEUE_MAX];
static lv_obj_t *g_archive_queue_overlay;
static lv_obj_t *g_archive_queue_action_overlay;
static lv_obj_t *g_archive_queue_action_name;
static lv_obj_t *g_archive_queue_action_buttons[3];
static bool g_archive_queue_action_open;
static int g_archive_queue_action_focus;
static lv_obj_t *g_archive_queue_scroll_track;
static lv_obj_t *g_archive_queue_scroll_thumb;
static lv_obj_t *g_archive_queue_remove_button;
static lv_obj_t *g_archive_queue_play_button;
static lv_obj_t *g_archive_queue_pause_button;
static lv_obj_t *g_archive_queue_pause_label;
static lv_obj_t *g_archive_queue_clear_button;
static lv_obj_t *g_archive_queue_close_button;
static lv_obj_t *g_archive_queue_rows[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_names[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_states[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_amounts[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_percents[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_etas[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_speeds[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_paths[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_row_bars[ARCHIVE_QUEUE_VISIBLE];
static lv_obj_t *g_archive_queue_empty;
static lv_obj_t *g_archive_queue_title;
static lv_obj_t *g_archive_queue_hint;
static lv_obj_t *g_archive_queue_button_count;
static char g_archive_play_app[PATH_BYTES];
static char g_archive_play_rom[PATH_BYTES];
static char g_archive_download_name[NAME_BYTES];
static char g_archive_download_path[PATH_BYTES];
static char g_archive_progress_info[128];
static uint32_t g_archive_rate_bytes_per_second;
static uint32_t g_archive_rate_sample_ms;
static uint32_t g_archive_rate_sample_done;
static bool g_archive_search_pending;
static uint32_t g_archive_search_changed_ms;
static int g_archive_record_type[MAX_APPS];
static uint32_t g_archive_estimated_sizes[MAX_APPS];
static char (*g_archive_filenames)[PATH_BYTES];
static char g_background_paths[MAX_BACKGROUNDS][PATH_BYTES];
static char g_background_options[MAX_BACKGROUNDS * (NAME_BYTES + 1) + 8];
static int g_background_count;
static int g_background_index;
static int g_background_choice;
static bool g_background_dropdown_open;
static uint16_t *g_background_pixels;
static uint16_t g_background_width;
static uint16_t g_background_height;
static lv_image_dsc_t g_background_descriptor;
static lv_obj_t *g_background_widget,*g_work_label;
static bool g_settings_scan_pending,g_settings_scan_busy,g_settings_reload_network;
static bool g_action_busy,g_transfer_busy,g_transfer_verify_pending;
static char g_transfer_name[65],g_transfer_message[160];

static int g_volume_level;
static int g_brightness_level;
static int g_settings_focus;
static pax_device_status_t g_device_status;
static pax_network_config_t g_network_config;
static pax_network_config_t g_network_live;
static bool g_network_config_dirty;
static uint32_t g_connection_poll_ms;
static pax_storage_status_t g_storage_status[PAX_STORAGE_COUNT];
static int g_storage_app_count[PAX_STORAGE_COUNT];
static bool g_storage_status_inferred[PAX_STORAGE_COUNT];
static bool g_storage_path_accessible[PAX_STORAGE_COUNT];
static int g_network_edit_field = -1;
static pax_wifi_status_t g_wifi_status;
static bool g_wifi_available, g_wifi_password_changed;
static char g_wifi_ssid[33], g_wifi_password[65];
static pax_wifi_scan_status_t g_wifi_scan;
static bool g_wifi_scan_available,g_wifi_dropdown_open,g_wifi_needs_password;
static uint32_t g_wifi_scan_poll_ms,g_wifi_scan_started_ms;
static int g_wifi_choice;
static lv_obj_t *g_wifi_dropdown;
static lv_obj_t *g_wifi_scan_message_label;
static char g_wifi_options[2300];
static int update_wifi_picker_on_host(void *unused);
static lv_obj_t *g_network_extra_labels[4];
static char g_search_before_settings_edit[sizeof(g_search_text)];
static char g_settings_message[128];
static int g_keyboard_focus;
static int g_toolbar_focus = -1;
static int g_pending_key;
static bool g_pending_key_valid;
static void save_favorites(void);
static bool ends_with(const char *text, const char *suffix);
static bool extract_ends_with_ci(const char *text, const char *suffix);
static bool extract_has_char(const char *text, char wanted);
static const char *detail_action_text(int action);
static int update_selection_on_host(void *arg);
static int update_archive_download_dialog_on_host(void *arg);
/* Keep only the directory scratch buffer static.  The visible names must be
 * copied into the loader task's own stack: LVGL and its label allocator run
 * there, while PAX BSS is not a reliable backing store for host-side text. */
static char g_listing[LIST_BYTES];
static char g_remote[REMOTE_BYTES];
/* Login and HTTP scratch stays out of the 8 KiB PAX worker stack. The
 * launcher performs these synchronous requests serially on that one worker. */
static char g_http_request[SEARCH_URL_BYTES + 1400];
static char g_http_cookie[1100];
static char g_archive_encoded_email[288];
static char g_archive_encoded_password[288];
static char g_archive_form_body[640];
static char g_archive_logged_in_user[512];
static char g_archive_logged_in_sig[512];
static int g_app_count;
static bool g_catalog_failed;
static volatile int g_selected;
static int g_first_visible;
static lv_point_t g_list_touch_start;
static lv_point_t g_list_touch_last;
static int g_list_touch_scroll_accum;
static int g_list_touch_row_step;
static bool g_list_touch_tracking;
static bool g_list_touch_swiped;
static volatile int g_detail_index = -1;
static int g_detail_focus;
static lv_obj_t *settings_text(lv_obj_t *parent, const char *text, int x, int y,
                               int width, const lv_font_t *font, bool scroll);
static lv_obj_t *settings_button(lv_obj_t *parent, int focus, int x, int y,
                                 int width, int height, int action);
static char g_detail_name[NAME_BYTES];
static char g_detail_title[NAME_BYTES];
static char g_detail_version[32];
static char g_detail_local_version[32];
static char g_detail_description[DETAIL_TEXT_BYTES];
static char g_detail_author[96];
static char g_detail_category[48];
static char g_detail_license[96];
static char g_detail_controls[256];
typedef struct {
  char path[PATH_BYTES];
  char note[128];
  bool optional;
  bool download;
  bool found;
} detail_file_t;
typedef struct {
  char source[128];
  char target[PATH_BYTES];
  bool optional;
} extract_file_t;
typedef struct {
  char format[24];
  char entry[192];
  char zip_name[96];
  bool auto_entry;
  int first_file;
  int file_count;
} extract_media_t;
typedef struct {
  bool valid;
  char archive_dir[PATH_BYTES];
  int media_count;
  int file_count;
  extract_media_t media[MAX_EXTRACT_MEDIA];
  extract_file_t files[MAX_EXTRACT_FILES];
} extract_recipe_t;
static detail_file_t g_detail_files[MAX_DETAIL_FILES];
static int g_detail_file_count;
static extract_recipe_t g_detail_extract_recipe;
static int g_detail_action_count = DETAIL_ACTIONS_DEFAULT;
static const pax_rom_profile_t *g_rom_picker_profile;
static bool g_rom_picker_active;
static bool g_rom_prepare_busy;
static uint64_t g_rom_prepare_started;
static bool g_rom_picker_rom_selected;
static int g_rom_picker_count;
static int g_rom_picker_app_index = -1;
static volatile int g_rom_picker_selected;
static int g_rom_picker_first;
static int g_rom_picker_rows_shown;
static char g_rom_picker_names[MAX_ROM_CHOICES][NAME_BYTES];
static char g_rom_picker_paths[MAX_ROM_CHOICES][PATH_BYTES];
static lv_obj_t *g_detail_file_state_labels[MAX_DETAIL_FILES];
static char g_detail_sha256[65];
static char g_detail_local_path[PATH_BYTES];
static char g_detail_recipe_path[PATH_BYTES];
static uint32_t g_detail_size;
static bool g_detail_install_valid;
static bool g_detail_is_remote;
static bool g_detail_is_installed;
static bool g_detail_update_available;
static bool g_detail_uninstall_confirm;
static uint16_t *g_detail_cover_pixels;
static uint16_t g_detail_cover_width;
static uint16_t g_detail_cover_height;
static lv_image_dsc_t g_detail_cover_descriptor;
static uint32_t g_install_state;
static uint32_t g_install_done;
static uint32_t g_install_total;
static char g_install_status[96];
static volatile int g_open_index;
static volatile int g_source;
static bool g_pad_last[PAX_INPUT_MAX];
static PaxInputRepeat g_nav_repeat[6];
static bool g_keyboard_nav_down[4];
static bool g_keyboard_nav_pending[4];
static bool g_keyboard_enter_down;
static bool g_keyboard_enter_pending;

static lv_display_t *g_display;
static lv_indev_t *g_indev;
static lv_indev_t *g_mouse_indev;
static lv_obj_t *g_mouse_cursor;
static lv_coord_t g_mouse_x;
static lv_coord_t g_mouse_y;
static int g_mouse_buttons;
static bool g_mouse_cursor_seen;
static uint32_t g_mouse_last_activity_ms;
#define MOUSE_CURSOR_IDLE_MS 3000U
static volatile int g_mouse_wheel_pending;
static lv_obj_t *g_list;
static lv_obj_t *g_list_scrollbar;
static lv_obj_t *g_list_scrollbar_thumb;
static int g_list_scrollbar_height;
static lv_obj_t *g_settings_panel;
static lv_obj_t *g_detail_info_view;
static lv_obj_t *g_count_label;
static lv_obj_t *g_detail_buttons[DETAIL_ACTION_COUNT];
static lv_obj_t *g_detail_button_labels[DETAIL_ACTION_COUNT];
static lv_obj_t *g_rom_picker_rows[ROM_PICKER_VISIBLE_ROWS];
static lv_obj_t *g_rom_picker_row_labels[ROM_PICKER_VISIBLE_ROWS];
static lv_obj_t *g_rom_picker_status;
static lv_obj_t *g_detail_status_label;
static lv_obj_t *g_detail_version_label;
static lv_obj_t *g_detail_progress;
static lv_obj_t *g_search_area;
static lv_obj_t *g_archive_up_button;
static lv_obj_t *g_keyboard;
static lv_obj_t *g_volume_slider;
static lv_obj_t *g_brightness_slider;
static lv_obj_t *g_volume_value;
static lv_obj_t *g_brightness_value;
static lv_obj_t *g_settings_back_button;
static lv_obj_t *g_app_details_switch;
static lv_obj_t *g_list_switches[2];
static lv_obj_t *g_theme_value_label;
static lv_obj_t *g_sort_value_label;
static lv_obj_t *g_size_value_label;
static lv_obj_t *g_auto_brightness_button;
static lv_obj_t *g_auto_brightness_state_label;
static lv_obj_t *g_empty_label;
static lv_obj_t *g_background_button;
static lv_obj_t *g_background_value_label;
static lv_obj_t *g_background_dropdown;
static lv_obj_t *g_archive_collection_button;
static lv_obj_t *g_archive_collection_value_label;
static lv_obj_t *g_archive_startup_value_label;
static lv_obj_t *g_settings_focus_widgets[SETTINGS_FOCUS_COUNT];
static lv_obj_t *g_network_status_label;
static lv_obj_t *g_network_value_labels[4];
static lv_obj_t *g_network_dhcp_button;
static lv_obj_t *g_network_dhcp_label;
static lv_obj_t *g_network_apply_button;
static lv_obj_t *g_storage_status_labels[PAX_STORAGE_COUNT];
static lv_obj_t *g_storage_buttons[PAX_STORAGE_COUNT];
static lv_obj_t *g_storage_button_labels[PAX_STORAGE_COUNT];
static lv_obj_t *g_settings_message_label;
static lv_obj_t *g_archive_auth_status_label;
static lv_obj_t *g_archive_s3_status_label;
static lv_obj_t *g_archive_email_value_label;
static lv_obj_t *g_archive_password_value_label;
static lv_obj_t *g_archive_s3_access_value_label;
static lv_obj_t *g_archive_s3_secret_value_label;
static lv_obj_t *g_archive_s3_eye_buttons[2];
static lv_obj_t *g_archive_s3_eye_slashes[2];
static lv_obj_t *g_archive_login_button_label;
static lv_obj_t *g_archive_login_button;
static lv_obj_t *g_status_clock_icon;
static lv_obj_t *g_status_clock;
static bool g_show_date;
static lv_obj_t *g_status_network_icon;
static lv_obj_t *g_status_battery_icon;
static lv_obj_t *g_status_battery_level;
static lv_obj_t *g_toolbar_buttons[TOOLBAR_BUTTON_COUNT];
static lv_obj_t *g_archive_status_label;
static lv_obj_t *g_archive_progress;
static lv_obj_t *g_archive_download_dialog;
static lv_obj_t *g_archive_download_name_label;
static lv_obj_t *g_archive_download_info_label;
static lv_obj_t *g_archive_download_path_label;
static lv_obj_t *g_archive_download_progress;
/* Reuse a small fixed number of LVGL rows while the selection moves through
 * the catalog. A store can contain hundreds of apps; allocating one button
 * and label per entry needlessly holds LVGL heap while the launcher runs. */
static lv_obj_t *g_buttons[VISIBLE_ROWS];
static lv_obj_t *g_labels[VISIBLE_ROWS];
static lv_obj_t *g_list_detail_labels[VISIBLE_ROWS];
static lv_obj_t *g_archive_columns_bar;
static bool g_archive_columns_layout;
/* The launcher is the one PAX that is allowed to use the panel's native
 * logical size.  It is unloaded before an emulator starts, so its larger
 * LVGL framebuffer does not consume game memory or video bandwidth. */
static int g_panel_w = DEFAULT_PANEL_W;
static int g_panel_h = DEFAULT_PANEL_H;
static int g_canvas_w = DEFAULT_PANEL_W;
static int g_canvas_h = DEFAULT_PANEL_H;
static int g_layout_status_h;
static int g_layout_header_h;
static float g_render_scale = 1.0f;
static float g_ui_scale = 1.0f;
static uint32_t g_next_handler_ms = 5;
static int g_flush_count;

static void play_ui_sound(uint8_t sound, uint8_t param)
{
  if (g_svc != NULL && g_svc->ui_sound != NULL)
    g_svc->ui_sound(sound, param);
}

#include "async_io.h"
#include "supply_discovery.h"
static bool mutations_busy(void){return g_action_busy || g_transfer_busy || g_archive_download_active;}
#include "timing.h"
static PaxTiming g_pump_time,g_flush_time,g_action_time,g_image_time,g_scan_time;
static uint64_t g_action_pending_us;
static uint64_t timing_now(void){return (uint64_t)g_svc->get_time_us();}
static void mark_ui_action(void){if(!g_action_pending_us)g_action_pending_us=timing_now();}
static void log_timing(const char *name,const PaxTiming *value)
{
  g_svc->log_printf("launcher_ui timing %s: samples=%u avg_us=%u max_us=%u over_16ms=%u\n",
      name,value->samples,value->samples ? (uint32_t)(value->total/value->samples) : 0,
      value->maximum,value->over_16ms);
}

static int ui_px(int value)
{
  int scaled = (int)(value * g_ui_scale + 0.5f);
  return scaled > 0 ? scaled : 1;
}

static int abs_int(int value)
{
  return value < 0 ? -value : value;
}

static const lv_font_t *ui_font(void)
{
  /* Keep narrow canvases readable while leaving room for long labels. */
  if (g_canvas_w < 800) return &lv_font_montserrat_12;
  if (g_ui_scale >= 2.0f) return &lv_font_montserrat_28;
  if (g_ui_scale >= 1.5f) return &lv_font_montserrat_20;
  return &lv_font_montserrat_14;
}

static const char *source_label(int source)
{
  if (source == SOURCE_NETWORK) return "LAN";
  if (source == SOURCE_STORE) return "STORE";
  if (source == SOURCE_ARCHIVE) return "ARCHIVE";
  return "SD/USB";
}

static const char *source_url(int source)
{
  if (source == SOURCE_NETWORK) return g_network_url;
  if (source == SOURCE_STORE) return "https://nonasuomy.github.io/esphomebrew/";
  return NULL;
}

static void copy_text(char *destination, size_t capacity, const char *source)
{
  if (destination == NULL || capacity == 0) return;
  size_t i = 0;
  if (source != NULL) {
    while (i + 1 < capacity && source[i] != '\0') {
      destination[i] = source[i];
      i++;
    }
  }
  destination[i] = '\0';
}

/* The app's Montserrat fonts have ASCII glyphs only. Names shown in lists
 * are folded in place: accented Latin letters lose the accent (U+00C0..017F),
 * curly quotes, dashes, ellipsis and no-break space become ASCII, anything
 * else becomes '?'. The result is never longer than the UTF-8 input. */
static uint32_t utf8_next(const char **cursor)
{
  const unsigned char *s = (const unsigned char *)*cursor;
  uint32_t cp = s[0];
  const int extra = cp >= 0xF0 && cp < 0xF5 ? 3 : cp >= 0xE0 && cp < 0xF0 ? 2 :
                    cp >= 0xC2 && cp < 0xE0 ? 1 : 0;
  if (cp < 0x80 || extra == 0) { *cursor += 1; return cp < 0x80 ? cp : 0xFFFD; }
  cp &= 0x3F >> extra;
  for (int i = 1; i <= extra; i++) {
    if ((s[i] & 0xC0) != 0x80) { *cursor += i; return 0xFFFD; }
    cp = (cp << 6) | (s[i] & 0x3F);
  }
  *cursor += extra + 1;
  return cp;
}

static void fold_to_ascii(char *text)
{
  static const char latin1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
  static const char latin_a[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
  if (text == NULL) return;
  const char *in = text;
  char *out = text;
  while (*in != '\0') {
    const uint32_t cp = utf8_next(&in);
    if (cp < 0x80) *out++ = (char)cp;
    else if (cp >= 0xC0 && cp <= 0xFF) *out++ = latin1[cp - 0xC0];
    else if (cp >= 0x100 && cp <= 0x17F) *out++ = latin_a[cp - 0x100];
    else if (cp == 0xA0) *out++ = ' ';
    else if (cp == 0x2018 || cp == 0x2019) *out++ = '\'';
    else if (cp == 0x201C || cp == 0x201D) *out++ = '"';
    else if (cp == 0x2013 || cp == 0x2014) *out++ = '-';
    else if (cp == 0x2026) { *out++ = '.'; *out++ = '.'; *out++ = '.'; }
    else *out++ = '?';
  }
  *out = '\0';
}

/* Keep credentials and session tokens from lingering in stack buffers. A
 * volatile byte loop prevents the compiler from removing the wipe as dead
 * stores. */
static void secure_clear(void *memory, size_t length)
{
  volatile unsigned char *bytes = (volatile unsigned char *)memory;
  while (length-- > 0) *bytes++ = 0;
}

static void append_text(char *destination, size_t capacity, const char *source)
{
  if (destination == NULL || capacity == 0 || source == NULL) return;
  size_t used = 0;
  while (used + 1 < capacity && destination[used] != '\0') used++;
  size_t i = 0;
  while (used + 1 < capacity && source[i] != '\0') destination[used++] = source[i++];
  destination[used] = '\0';
}

static void append_uint(char *destination, size_t capacity, uint32_t value)
{
  char digits[10];
  size_t count = 0;
  do {
    digits[count++] = (char)('0' + (value % 10U));
    value /= 10U;
  } while (value != 0 && count < sizeof(digits));
  while (count > 0) {
    char digit[2] = {digits[--count], '\0'};
    append_text(destination, capacity, digit);
  }
}

static bool has_prefix(const char *text, const char *prefix)
{
  size_t i = 0;
  if (text == NULL || prefix == NULL) return false;
  while (prefix[i] != '\0') {
    if (text[i] != prefix[i]) return false;
    i++;
  }
  return true;
}

static bool has_prefix_ascii_case_insensitive(const char *text, const char *prefix)
{
  size_t i = 0;
  if (text == NULL || prefix == NULL) return false;
  while (prefix[i] != '\0') {
    char a = text[i];
    char b = prefix[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
    if (a != b) return false;
    i++;
  }
  return true;
}

static int find_bytes(const char *buffer, int length, const char *needle)
{
  size_t needle_length = 0;
  while (needle != NULL && needle[needle_length] != '\0') needle_length++;
  if (needle_length == 0 || buffer == NULL || length < (int)needle_length) return -1;
  for (int i = 0; i <= length - (int)needle_length; i++) {
    size_t j = 0;
    while (j < needle_length && buffer[i + (int)j] == needle[j]) j++;
    if (j == needle_length) return i;
  }
  return -1;
}

static const char *find_char(const char *text, char wanted)
{
  if (text == NULL) return NULL;
  for (size_t i = 0; text[i] != '\0'; i++) if (text[i] == wanted) return text + i;
  return NULL;
}

static const char *find_substring(const char *text, const char *wanted)
{
  if (text == NULL || wanted == NULL || wanted[0] == '\0') return NULL;
  const size_t wanted_length = strlen(wanted);
  for (size_t i = 0; text[i] != '\0'; i++) {
    size_t j = 0;
    while (j < wanted_length && text[i + j] != '\0' && text[i + j] == wanted[j]) j++;
    if (j == wanted_length) return text + i;
  }
  return NULL;
}

static const char *find_last_char(const char *text, char wanted)
{
  const char *found = NULL;
  if (text == NULL) return NULL;
  for (size_t i = 0; text[i] != '\0'; i++) if (text[i] == wanted) found = text + i;
  return found;
}

static const char *find_first_of(const char *text, const char *characters)
{
  if (text == NULL || characters == NULL) return NULL;
  for (size_t i = 0; text[i] != '\0'; i++)
    for (size_t j = 0; characters[j] != '\0'; j++)
      if (text[i] == characters[j]) return text + i;
  return NULL;
}

static bool contains_substring(const char *text, const char *wanted)
{
  return find_substring(text, wanted) != NULL;
}

static bool append_exact(char *destination, size_t capacity, const char *text, size_t length)
{
  if (destination == NULL || text == NULL || capacity == 0) return false;
  const size_t used = strlen(destination);
  if (used + length >= capacity) return false;
  memcpy(destination + used, text, length);
  destination[used + length] = '\0';
  return true;
}

static bool append_text_checked(char *destination, size_t capacity, const char *text)
{
  return text != NULL && append_exact(destination, capacity, text, strlen(text));
}

static int find_ascii_case_insensitive(const char *buffer, int length, const char *needle)
{
  size_t needle_length = 0;
  while (needle != NULL && needle[needle_length] != '\0') needle_length++;
  if (needle_length == 0 || buffer == NULL || length < (int)needle_length) return -1;
  for (int i = 0; i <= length - (int)needle_length; i++) {
    size_t j = 0;
    while (j < needle_length) {
      char a = buffer[i + (int)j], b = needle[j];
      if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
      if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
      if (a != b) break;
      j++;
    }
    if (j == needle_length) return i;
  }
  return -1;
}

static bool range_ends_with(const char *text, int length, const char *suffix)
{
  size_t suffix_length = 0;
  while (suffix != NULL && suffix[suffix_length] != '\0') suffix_length++;
  if (text == NULL || suffix_length > (size_t)length) return false;
  for (size_t i = 0; i < suffix_length; i++)
    if (text[length - (int)suffix_length + (int)i] != suffix[i]) return false;
  return true;
}

#include "ia_http.c"

#include "ia_json.c"

#include "ia_account.c"

#include "ia_recipe.c"

#include "ia_browse.c"

#include "ia_download.c"

#include "ia_detail.c"

#include "ia_prefs.c"

#include "ia_widgets.c"

#include "ia_refresh.c"

#include "ia_build_ui.c"

#include "ia_input.c"

int app_entry(const internet_archive_services_t *svc)
{
  if (svc == NULL || svc->abi_version != PAX_ABI_VERSION ||
      svc->ui_call_sync == NULL || svc->display_write_frame_custom == NULL ||
      svc->display_write_rect == NULL || svc->display_flush == NULL ||
      svc->input_gamepad_read == NULL || svc->mem_caps_alloc == NULL || svc->mem_free == NULL)
    return -1;
  svc->log_printf("launcher_ui startup: services validated\n");
  g_svc = svc;
  g_discard_io=false;
  if(!io_start()){svc->log_printf("launcher_ui: I/O worker unavailable\n");return -4;}
  poll_install_status(); /* Adopt an install still running after launcher relaunch. */
  refresh_archive_auth_state();
  svc->log_printf("launcher_ui startup: archive auth read\n");
  load_archive_collection();
  svc->log_printf("launcher_ui startup: collection read\n");
  load_archive_startup_url();
  svc->log_printf("launcher_ui startup: Archive folder preference read\n");
  archive_queue_load();
  if (g_archive_queue_count > 0) {
    svc->log_printf("launcher_ui: restoring %d saved Archive.org download queue items\n",
                    g_archive_queue_count);
    (void)archive_queue_start_next();
  }
  load_archive_credentials();
  svc->log_printf("launcher_ui startup: account credentials read\n");
  load_archive_s3_keys();
  svc->log_printf("launcher_ui startup: S3 credentials read\n");
  /* The newer loader offers the active panel size without requiring an app
   * to know the LCD model. The launcher is intentionally native-resolution:
   * it is unloaded before an emulator starts, so the extra framebuffer is
   * reclaimed at hand-off and cannot slow the game PAX. Older loaders leave
   * the appended callback NULL and retain the 800x480 fallback. */
  int canvas_w = DEFAULT_PANEL_W;
  int canvas_h = DEFAULT_PANEL_H;
  if (svc->display_get_size != NULL && svc->display_set_canvas != NULL) {
    int offered_w = 0, offered_h = 0;
    svc->log_printf("launcher_ui startup: querying offered canvas\n");
    svc->display_get_size(&offered_w, &offered_h);
    svc->log_printf("launcher_ui startup: offered canvas=%dx%d\n", offered_w, offered_h);
    int canvas_result = -1;
    if (offered_w >= 320 && offered_h >= 240 && (offered_w % 2) == 0 && (offered_h % 2) == 0) {
      svc->log_printf("launcher_ui startup: selecting offered canvas\n");
      canvas_result = svc->display_set_canvas(offered_w, offered_h);
      svc->log_printf("launcher_ui startup: canvas callback returned %d\n", canvas_result);
    }
    if (canvas_result == 0) {
      canvas_w = offered_w;
      canvas_h = offered_h;
      svc->log_printf("launcher_ui startup: offered canvas selected\n");
    } else {
      svc->log_printf("launcher_ui: offered canvas %dx%d could not be selected; using %dx%d\n",
                      offered_w, offered_h, DEFAULT_PANEL_W, DEFAULT_PANEL_H);
    }
  } else {
    svc->log_printf("launcher_ui: canvas selection API unavailable; using legacy %dx%d\n",
                    DEFAULT_PANEL_W, DEFAULT_PANEL_H);
  }
  g_render_scale = 1.0f;
  g_panel_w = canvas_w;
  g_panel_h = canvas_h;
  g_canvas_w = canvas_w;
  g_canvas_h = canvas_h;
  g_mouse_x = (lv_coord_t)(g_canvas_w / 2);
  g_mouse_y = (lv_coord_t)(g_canvas_h / 2);
  g_mouse_buttons = 0;
  g_mouse_cursor_seen = false;
  g_mouse_last_activity_ms = 0;
  const float sx = (float)g_canvas_w / (float)DEFAULT_CANVAS_W;
  const float sy = (float)g_canvas_h / (float)DEFAULT_CANVAS_H;
  g_ui_scale = sx < sy ? sx : sy;
  if (g_ui_scale < 0.75f) g_ui_scale = 0.75f;
  svc->log_printf("launcher_ui canvas selected=%dx%d scale=%.2f ui=%.2f\n",
                  g_canvas_w, g_canvas_h,
                  (double)g_render_scale, (double)g_ui_scale);
  g_canvas = (uint16_t *)svc->mem_caps_alloc((size_t)g_canvas_w * g_canvas_h * sizeof(uint16_t),
                                             PAX_MEM_CAP_SPIRAM | PAX_MEM_CAP_DMA);
  if (g_canvas == NULL) {io_finish();return -2;}

  g_selected = 0;
  g_first_visible = 0;
  g_source = SOURCE_ARCHIVE;
  g_rom_picker_active = false;
  g_rom_picker_rom_selected = false;
  g_rom_picker_count = 0;
  g_rom_picker_selected = 0;
  g_rom_picker_first = 0;
  g_rom_picker_app_index = -1;
  g_favorites_mode = false;
  g_settings_mode = false;
  g_keyboard_open = false;
  load_network_url();
  load_themes();
  load_app_details_preference();
  load_tooltips_preference();
  load_list_preferences();
  svc->log_printf("launcher_ui: App Details on Select=%s (missing preference defaults on)\n",
                  g_app_details_enabled ? "ON" : "OFF");
  g_filter_dirty = false;
  g_settings_dirty = false;
  g_search_text[0] = '\0';
  g_empty_label = NULL;
  g_favorite_count = 0;
  load_favorites();
  load_backgrounds();
  build_background_options();
  g_volume_level = svc->settings_volume_get != NULL ? (int)svc->settings_volume_get() : 100;
  g_brightness_level = svc->settings_brightness_get != NULL ? (int)svc->settings_brightness_get() : 100;
  g_auto_brightness_enabled = svc->settings_auto_brightness_get != NULL &&
                              svc->settings_auto_brightness_get() != 0;
  if (g_volume_level < 0) g_volume_level = 0;
  if (g_volume_level > 100) g_volume_level = 100;
  if (g_brightness_level < 5) g_brightness_level = 5;
  if (g_brightness_level > 100) g_brightness_level = 100;
  if (g_archive_startup_url[0] != '\0') {
    g_source = SOURCE_ARCHIVE;
    g_favorites_mode = false;
    g_archive_level = ARCHIVE_LEVEL_SEARCH;
    g_selected = 0;
    g_first_visible = 0;
    copy_text(g_search_text, sizeof(g_search_text), g_archive_startup_url);
    svc->log_printf("launcher_ui startup: opening saved Archive folder %s\n",
                    g_archive_startup_url);
  }
  for (int i = 0; i < PAX_INPUT_MAX; i++) g_pad_last[i] = false;
  int chosen = -2;
  bool launch_recipe_app = false;
  bool detail_mode = false;
  bool built_plain_list=false;
  unsigned built_layout=~0U;
  for (;;) {
    g_open_index = -1;
    g_discard_io=false;
    if(g_display && built_layout!=ui_layout_kind())(void)svc->ui_call_sync(teardown_ui_on_host,NULL,2000);
    if (!detail_mode && !g_settings_mode && g_catalog_stale) {
      g_detail_index = -1;
      g_catalog_loading=true;g_app_count=0;g_view_count=0;
      if(!g_display){
        if(svc->ui_call_sync(build_ui_on_host,NULL,25000)!=0){
          (void)svc->ui_call_sync(teardown_ui_on_host,NULL,2000);
          io_finish();svc->mem_free(g_canvas);g_canvas=NULL;return -3;
        }
        built_layout=ui_layout_kind();
        built_plain_list=built_layout==0;
      }
      else (void)svc->ui_call_sync(update_selection_on_host,NULL,1000);
      load_background_image();
      load_apps();
      g_catalog_loading=false;
      g_catalog_stale=g_discard_io;
      if(!g_discard_io)(void)svc->ui_call_sync(update_selection_on_host,NULL,1000);
    }
    svc->log_printf("launcher_ui source=%s apps=%d visible=%d favorites=%d\n",
                    g_favorites_mode ? "FAVORITES" : source_label(g_source),
                    g_app_count, g_view_count, g_favorite_count);
    for (int i = 0; !detail_mode && i < g_view_count && i < VISIBLE_ROWS; i++) {
      const int record = g_visible_indices[i];
      svc->log_printf("launcher_ui loaded item %d: name='%s' path='%s'\n",
                      i, g_names[record], g_paths[record]);
    }
    wait_for_input_release();

    bool list_ui=!detail_mode && !g_settings_mode && !g_rom_picker_active && g_source!=SOURCE_ARCHIVE;
    if(g_display && built_layout!=ui_layout_kind())(void)svc->ui_call_sync(teardown_ui_on_host,NULL,2000);
    int result = g_display ? svc->ui_call_sync(update_selection_on_host,NULL,1000) : svc->ui_call_sync(build_ui_on_host, NULL, 25000);
    if (result != 0) {
      svc->log_printf("launcher_ui: LVGL setup failed: %d\n", result);
      (void)svc->ui_call_sync(teardown_ui_on_host,NULL,2000);
      io_finish();svc->mem_free(g_canvas);g_canvas=NULL;return -3;
    }
    built_layout=ui_layout_kind();
    built_plain_list=list_ui;
    load_background_image();
    if(g_settings_mode && g_settings_scan_pending && !g_discard_io){
      g_settings_scan_pending=false;bool reload_network=g_settings_reload_network;g_settings_reload_network=false;refresh_settings_snapshot(reload_network);
    }
    svc->log_printf("launcher_ui: LVGL %s screen created through loader bridge\n",
                    source_label(g_source));

    uint32_t last_progress_update_ms = 0;
    uint32_t last_status_update_ms = 0;
  while (g_open_index == -1) {
      if(!g_settings_mode && !detail_mode && load_visible_metadata())g_metadata_pending=true;
      (void)flush_metadata_updates(false);
      if(g_open_index!=-1)break;
      const bool keyboard_changed = poll_usb_keyboard();
      const bool selection_changed = poll_controller();
      const int wheel = __atomic_exchange_n(&g_mouse_wheel_pending, 0, __ATOMIC_ACQ_REL);
      if (wheel != 0)
        (void)svc->ui_call_sync(mouse_scroll_on_host, (void *)(intptr_t)wheel, 1000);
      poll_controller_setup();
      poll_wifi_scan();
      poll_settings_connection();
      const uint32_t now_ms = (uint32_t)(svc->get_time_us() / 1000U);
      if (g_filter_dirty) {
        g_filter_dirty = false;
        apply_filter();
        (void)svc->ui_call_sync(update_selection_on_host, NULL, 1000);
      } else if (selection_changed || keyboard_changed) {
        if(!flush_metadata_updates(true))(void)svc->ui_call_sync(update_selection_on_host, NULL, 1000);
      }
      if (g_source == SOURCE_ARCHIVE && !g_favorites_mode &&
          !g_settings_mode && !detail_mode && g_archive_search_pending &&
          (uint32_t)(now_ms - g_archive_search_changed_ms) >= 550U) {
        g_archive_search_pending = false;
        archive_search_load();
        apply_filter();
        (void)svc->ui_call_sync(update_selection_on_host, NULL, 1000);
      }
      if (g_settings_dirty) {
        if (svc->settings_volume_set != NULL) svc->settings_volume_set(g_volume_level);
        if (svc->settings_brightness_set != NULL) svc->settings_brightness_set(g_brightness_level);
        g_settings_dirty = false;
      }
      if ((uint32_t)(now_ms - last_status_update_ms) >= 1000) {
        (void)svc->ui_call_sync(update_device_status_on_host, NULL, 1000);
        last_status_update_ms = now_ms;
      }
      refresh_pending_settings_scan();
      if(g_open_index!=-1)break;
      if(g_transfer_verify_pending){
        g_transfer_verify_pending=false;
        if(g_detail_index>=0 && g_detail_is_remote && strcmp(g_detail_name,g_transfer_name)==0){
          refresh_installed_detail();
          (void)svc->ui_call_sync(update_selection_on_host,NULL,1000);
        }
      }
      if (g_transfer_busy && g_svc->store_install_status != NULL) {
        if ((uint32_t)(now_ms - last_progress_update_ms) >= 250) {
          poll_install_status();
          (void)svc->ui_call_sync(update_selection_on_host, NULL, 1000);
          last_progress_update_ms = now_ms;
        }
      }
      if (g_archive_download_active &&
          (uint32_t)(now_ms - last_progress_update_ms) >= 250U) {
        poll_archive_download();
        (void)svc->ui_call_sync(update_selection_on_host, NULL, 1000);
        last_progress_update_ms = now_ms;
      }
      const int pump_result=svc->ui_call_sync(pump_ui_on_host,NULL,3000);
      if(pump_result==-2 || pump_result==-3){
        /* A busy host/SD/RPC task can delay a queued UI call. Keep the
         * launcher alive and retry instead of treating that as app exit. */
        svc->delay_ms(20);
        continue;
      }
      if(pump_result!=0){
        svc->log_printf("launcher_ui: UI pump failed: %d\n",pump_result);
        break;
      }
      svc->delay_ms((int)g_next_handler_ms);
    }

    chosen = g_open_index;
 dispatch_action: ;
    if (g_settings_dirty) {
      if (svc->settings_volume_set != NULL) svc->settings_volume_set(g_volume_level);
      if (svc->settings_brightness_set != NULL) svc->settings_brightness_set(g_brightness_level);
      g_settings_dirty = false;
    }
    const bool archive_browse_action = !detail_mode && !g_settings_mode &&
        g_source == SOURCE_ARCHIVE && chosen >= 0;
    if(mutations_busy() && ((!detail_mode && ((chosen>=0 && !archive_browse_action) || chosen==-60 || chosen==-35 || chosen==-36 || chosen==-37 || chosen==-65 || chosen==-71 || chosen==-72)) ||
       (detail_mode && chosen>=0 && chosen<g_detail_action_count-1))){
      copy_text(g_settings_message,sizeof(g_settings_message),"A transfer is active; wait for it to finish");
      wait_for_input_release();continue;
    }
    bool reuse_list_ui=built_plain_list && !detail_mode && !g_settings_mode && !g_keyboard_open && !g_rom_picker_active && g_source!=SOURCE_ARCHIVE && chosen==-3;
    const bool loading_detail=built_plain_list && !detail_mode && (chosen==-18 || chosen==-4);
    const bool retain_install=g_display && detail_mode && chosen==1 && g_detail_is_remote;
    const bool retain_page=g_display && !detail_mode && !g_rom_picker_active && chosen<=-3 &&
                           chosen!=-49 && chosen!=ARCHIVE_ACTION_PLAY;
    const bool preparing_rom=g_rom_picker_active && chosen==-60;
    if(!preparing_rom && !retain_install && !retain_page && !reuse_list_ui && !loading_detail)(void)svc->ui_call_sync(teardown_ui_on_host, NULL, 2000);
    if (g_rom_picker_active && chosen == -61) {
      g_rom_picker_active = false;
      wait_for_input_release();
      continue;
    }
    if (g_rom_picker_active && chosen == -60) {
      if (!rom_picker_set_selected_game()) {
        if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
        /* Keep the picker and error visible so another ROM can be selected. */
        wait_for_input_release();
        continue;
      }
      g_rom_picker_active = false;
      chosen = g_rom_picker_app_index;
      detail_mode = false;
      g_detail_index = -1;
      release_detail_cover();
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE) {
      g_archive_queue_open = !g_archive_queue_open;
      g_archive_queue_focus = 0;
      g_toolbar_focus = -1;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE_CLOSE) {
      g_archive_queue_open = false;
      g_archive_queue_focus = 0;
      g_toolbar_focus = -1;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE_PLAY) {
      if (archive_queue_prepare_play_selected()) {
        chosen = ARCHIVE_ACTION_PLAY;
        goto dispatch_action;
      }
      (void)svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE_TOGGLE_PAUSE) {
      g_archive_queue_paused = !g_archive_queue_paused;
      (void)archive_queue_save();
      if (!g_archive_queue_paused) (void)archive_queue_start_next();
      (void)svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE_CLEAR) {
      archive_queue_compact_finished();
      (void)archive_queue_save();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE_REMOVE) {
      archive_queue_remove_selected();
      wait_for_input_release();
      continue;
    }
    if (chosen == -3) {
      if(g_keyboard_layout==(int)g_keyboard_open)g_catalog_stale=true;
      if (g_settings_mode && g_archive_auth_edit_field >= 0 && !g_keyboard_open) {
        commit_archive_auth_edit();
        wait_for_input_release();
        continue;
      }
      if (g_settings_mode && g_archive_startup_edit_active && !g_keyboard_open) {
        (void)commit_archive_startup_edit();
        wait_for_input_release();
        continue;
      }
      if (g_settings_mode && g_network_edit_field >= 0 && !g_keyboard_open) {
        (void)commit_network_edit();
        wait_for_input_release();
        continue;
      }
      detail_mode = false;
      g_detail_index = -1;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -40) {
      begin_archive_auth_edit(0);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -41) {
      begin_archive_auth_edit(1);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -84) {
      begin_archive_startup_edit();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -44) {
      begin_archive_auth_edit(2);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -45) {
      begin_archive_auth_edit(3);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -46) {
      archive_s3_check_action();
      if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -47) {
      clear_archive_s3_keys();
      copy_text(g_settings_message, sizeof(g_settings_message),
                has_prefix(g_archive_s3_status, "Keys cleared") ?
                "Archive S3 keys cleared from SD card" :
                "Could not remove saved Archive S3 keys");
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -42) {
      archive_account_action();
      if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -17) {
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -14) {
      const int record = selected_record_index();
      const bool navigates = record >= 0 && record < g_app_count &&
          (g_archive_record_type[record] == ARCHIVE_RECORD_ITEM ||
           g_archive_record_type[record] == ARCHIVE_RECORD_DIRECTORY ||
           g_archive_record_type[record] == ARCHIVE_RECORD_ZIP);
      archive_open_selected();
      if (g_open_index == -3) {
        g_catalog_stale=true;
        wait_for_input_release();
        continue;
      }
      /* Only navigation changes the catalog. Keep the current item/ZIP list
       * in place when a member download starts, instead of reloading and
       * risking a return to a parent search page while the transfer begins. */
      g_catalog_stale = navigates;
      g_open_index = -1;
      if (!navigates && g_display)
        (void)g_svc->ui_call_sync(update_selection_on_host, NULL, 1000);
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_QUEUE_SELECTED) {
      const int record = selected_record_index();
      if (record >= 0 && record < g_app_count && g_item_source[record] == SOURCE_ARCHIVE &&
          (g_archive_record_type[record] == ARCHIVE_RECORD_ZIP ||
           g_archive_record_type[record] == ARCHIVE_RECORD_FILE ||
           g_archive_record_type[record] == ARCHIVE_RECORD_MEMBER)) {
        archive_start_download(record, false, NULL);
      }
      g_open_index = -1;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_HOME) {
      g_source = SOURCE_ARCHIVE;
      g_favorites_mode = false;
      g_archive_return_to_favorites = false;
      g_archive_level = ARCHIVE_LEVEL_SEARCH;
      g_archive_zip_parent_is_directory = false;
      g_selected = 0;
      g_first_visible = 0;
      g_toolbar_focus = -1;
      copy_text(g_search_text, sizeof(g_search_text), g_archive_startup_url);
      copy_text(g_archive_status, sizeof(g_archive_status), "Opening saved Archive listing...");
      g_catalog_stale = true;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -15) {
      g_catalog_stale=true;
      if (g_archive_level == ARCHIVE_LEVEL_ZIP) {
        if (g_archive_zip_parent_is_directory) {
          g_archive_level = ARCHIVE_LEVEL_DIRECTORY;
          g_archive_zip_parent_is_directory = false;
        } else if (g_archive_return_to_favorites) {
          g_archive_level = ARCHIVE_LEVEL_SEARCH;
          g_favorites_mode = true;
          g_archive_return_to_favorites = false;
        } else g_archive_level = ARCHIVE_LEVEL_ITEM;
      } else if (g_archive_level == ARCHIVE_LEVEL_DIRECTORY && g_archive_return_to_favorites) {
        g_archive_level = ARCHIVE_LEVEL_SEARCH;
        g_favorites_mode = true;
        g_archive_return_to_favorites = false;
      } else if (g_archive_level == ARCHIVE_LEVEL_ITEM ||
                 g_archive_level == ARCHIVE_LEVEL_DIRECTORY)
        g_archive_level = ARCHIVE_LEVEL_SEARCH;
      g_selected = 0;
      g_first_visible = 0;
      g_toolbar_focus = -1;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -5) {
      g_toolbar_focus = -1;
      toggle_selected_favorite();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == ARCHIVE_ACTION_FAVORITE_CONTEXT) {
      g_toolbar_focus = -1;
      toggle_archive_context_favorite();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -6) {
      g_toolbar_focus = -1;
      g_favorites_mode = !g_favorites_mode;
      g_catalog_stale=true;
      g_settings_mode = false;
      g_selected = 0;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -7) {
      g_toolbar_focus = -1;
      g_settings_mode = true;
      g_settings_focus = 0;
      g_keyboard_open = false;
      g_network_edit_field = -1;
      g_settings_message[0] = '\0';
      load_archive_credentials();
      load_archive_s3_keys();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -85) {
      (void)papp_ui_volume();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -86) {
      const int wifi_result = papp_ui_wifi();
      copy_text(g_settings_message, sizeof(g_settings_message),
          wifi_result > 0 ? "Wi-Fi connected" :
          wifi_result == 0 ? "Wi-Fi setup cancelled" : "Wi-Fi setup unavailable on this launcher");
      (void)g_svc->ui_call_sync(update_selection_on_host, NULL, 1000);
      wait_for_input_release();
      continue;
    }
    if(!detail_mode && chosen==-75){
      g_tooltips_enabled=!g_tooltips_enabled;
      copy_text(g_settings_message,sizeof(g_settings_message),save_tooltips_preference() ? "Tooltip preference saved on SD card" : "Tooltip preference applied; SD unavailable for saving");
      g_settings_focus=37;wait_for_input_release();continue;
    }
    if(!detail_mode && chosen==-49){
      g_theme_index=(g_theme_index+g_theme_direction+g_theme_count)%g_theme_count;
      g_theme=g_themes[g_theme_index];g_theme_direction=1;
      copy_text(g_settings_message,sizeof(g_settings_message),save_theme() ? "Theme saved; Left/Right changes theme" : "Theme applied; SD card unavailable for saving");
      g_settings_focus=24;wait_for_input_release();continue;
    }
    if(!detail_mode && chosen==-68){
      g_size_unit=(g_size_unit+g_size_direction+PAX_SIZE_COUNT)%PAX_SIZE_COUNT;g_size_direction=1;
      copy_text(g_settings_message,sizeof(g_settings_message),save_list_preferences() ? "Size units saved (KB = 1000 bytes)" : "Size units applied; SD unavailable for saving");
      g_settings_focus=30;wait_for_input_release();continue;
    }
    if(!detail_mode && chosen==-67){
      g_sort_mode=(g_sort_mode+g_sort_direction+PAX_SORT_COUNT)%PAX_SORT_COUNT;g_sort_direction=1;
      g_selected=0;g_first_visible=0;apply_filter();
      copy_text(g_settings_message,sizeof(g_settings_message),save_list_preferences() ? "List sort saved; Left/Right changes order" : "Sort applied; SD card unavailable for saving");
      g_settings_focus=29;wait_for_input_release();continue;
    }
    if(!detail_mode && chosen==-48){
      copy_text(g_settings_message,sizeof(g_settings_message),save_list_preferences() ? "App list preference saved on SD card" : "Could not save preference; SD card may be unavailable");
      wait_for_input_release();continue;
    }
    if (!detail_mode && chosen == -43) {
      copy_text(g_settings_message, sizeof(g_settings_message),
                save_app_details_preference() ? "App details preference saved on SD card" :
                                                "Could not save preference; SD card may be unavailable");
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -8) {
      g_keyboard_open = !g_keyboard_open;
      g_toolbar_focus = g_keyboard_open ? 7 : -1;
      g_keyboard_focus = 0;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -9) {
      g_catalog_stale=true;
      g_settings_mode = false;
      secure_clear(g_archive_password, sizeof(g_archive_password));
      g_archive_auth_edit_field = -1;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -13) {
      g_settings_mode = false;
      g_favorites_mode = false;
      g_source = SOURCE_ARCHIVE;
      g_catalog_stale=true;
      g_archive_level = ARCHIVE_LEVEL_SEARCH;
      copy_text(g_search_text, sizeof(g_search_text), "collection:");
      g_selected = 0;
      g_first_visible = 0;
      g_toolbar_focus = -1;
      g_keyboard_open = true;
      g_keyboard_focus = 0;
      g_archive_search_pending = false;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -11) {
      toggle_auto_brightness();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -10) {
      save_background_preference();
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen <= -30 && chosen >= -33) {
      begin_network_edit(-30 - chosen);
      wait_for_input_release();
      continue;
    }
    if(!detail_mode && chosen==-83){
      (void)svc->ui_call_sync(controller_open_on_host,NULL,1000);wait_for_input_release();continue;
    }
    if(!detail_mode && chosen==-80){
      request_wifi_scan();
      if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
      wait_for_input_release();continue;
    }
    if(!detail_mode && (chosen==-81 || (chosen<=-1000 && chosen>-1000-(int)PAX_WIFI_SCAN_MAX))){
      g_wifi_dropdown_open=false;(void)svc->ui_call_sync(wifi_dropdown_state_on_host,NULL,1000);
      if(chosen==-81){g_wifi_needs_password=false;begin_network_edit(5);}
      else if(select_wifi_network(-1000-chosen)){
        if(g_wifi_needs_password)begin_network_edit(6);
        else (void)svc->ui_call_sync(update_selection_on_host,NULL,1000);
      }
      wait_for_input_release();continue;
    }
    if(!detail_mode && chosen<=-62 && chosen>=-64){begin_network_edit(4+(-62-chosen));wait_for_input_release();continue;}
    if(!detail_mode && chosen==-65){apply_wifi_settings();if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}wait_for_input_release();continue;}
    if (!detail_mode && chosen == -34) {
      g_network_config.dhcp_enabled = !g_network_config.dhcp_enabled;g_network_config_dirty=true;
      copy_text(g_settings_message, sizeof(g_settings_message), "DHCP mode staged; select APPLY NETWORK");
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -35) {
      if (svc->network_config_set == NULL) {
        copy_text(g_settings_message, sizeof(g_settings_message), "Network configuration service unavailable");
      } else {
        pax_network_config_t request=g_network_config;
        const int result = run_action(network_apply_job,&request,"Applying network... Please wait");
        if (result == 0) {
          copy_text(g_settings_message, sizeof(g_settings_message),
                    "Network config saved; the connection may briefly restart");
          g_network_config_dirty=false;
          if(!g_discard_io)refresh_settings_snapshot(false);
        } else {
          copy_text(g_settings_message, sizeof(g_settings_message),
                    result == -2 ? "Network interface is not available" :
                    (result == -3 ? "Network applied, but could not save it" :
                                    "Network settings rejected; check the IPv4 values"));
        }
      }
      if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && (chosen == -36 || chosen == -37)) {
      const int storage = chosen == -36 ? PAX_STORAGE_SD : PAX_STORAGE_USB;
      if (svc->storage_set_mounted == NULL) {
        copy_text(g_settings_message, sizeof(g_settings_message), "Storage controls unavailable");
      } else {
        const int should_mount = !g_storage_status[storage].mounted;
        MountJob request={storage,should_mount};
        const int result = run_action(mount_job,&request,should_mount ? "Mounting storage... Please wait" : "Safely ejecting storage... Please wait");
        g_catalog_stale=true;g_settings_scan_pending=true;
        if (result == 0) {
          copy_text(g_settings_message, sizeof(g_settings_message),
                    should_mount ? "Storage mounted" : "Storage safely ejected");
          if(!g_discard_io){g_settings_scan_pending=false;refresh_settings_snapshot(false);}
        } else {
          copy_text(g_settings_message, sizeof(g_settings_message),
                    should_mount ? (storage == PAX_STORAGE_USB ?
                                    (result == -3 ? "USB drive detected but mount failed; check its filesystem" :
                                                   "Mount failed; connect a USB drive first") :
                                    "SD mount failed; check the card and filesystem") :
                                   "Could not safely eject storage");
          if(result==-4)copy_text(g_settings_message,sizeof(g_settings_message),"Storage is busy with a transfer or firmware update");
          if(!g_discard_io){g_settings_scan_pending=false;refresh_settings_snapshot(false);}
        }
      }
      if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && chosen == -12) {
      g_search_text[0] = '\0';
      g_filter_dirty = false;
      if (g_source == SOURCE_ARCHIVE && g_archive_level == ARCHIVE_LEVEL_SEARCH) {
        g_archive_search_pending = true;
        g_archive_search_changed_ms = (uint32_t)(svc->get_time_us() / 1000U);
      }
      apply_filter();
      g_toolbar_focus = 8;
      wait_for_input_release();
      continue;
    }
    if (!detail_mode && (chosen == -18 || chosen == -4)) {
      const int selected_record = selected_record_index();
      if (selected_record < 0 || g_item_source[selected_record] == SOURCE_ARCHIVE) continue;
      /* Keep the list interactive while reading details. Detail navigation
       * becomes active only after its model is ready. */
      g_detail_index = -1;
      g_detail_focus = 0;
      g_open_index = -1; /* A second row click must be a new action. */
      (void)fetch_app_detail(selected_record);
      if(g_discard_io){
        detail_mode=false;chosen=g_open_index;g_discard_io=false;
        g_open_index=-1;
        goto dispatch_action;
      }
      g_detail_index=selected_record;
      detail_mode = true;
      wait_for_input_release();
      continue;
    }
    if (detail_mode && chosen == 1) {
      if (!g_detail_is_remote) {
        /* Keep update installs on the existing Store detail path so the
         * package hash and size are still checked before writing anything. */
        g_source = SOURCE_STORE;g_catalog_stale=true;
        g_favorites_mode = false;
        g_settings_mode = false;
        copy_text(g_search_text, sizeof(g_search_text), g_detail_name);
        g_selected = 0;
        g_first_visible = 0;
        detail_mode = false;
        g_detail_index = -1;
        release_detail_cover();
        wait_for_input_release();
        continue;
      } else if (!g_detail_install_valid || svc->store_install_start == NULL) {
        copy_text(g_install_status, sizeof(g_install_status), "This listing cannot be installed safely.");
      } else {
        InstallJob request={0};
        copy_text(request.url,sizeof(request.url),g_paths[g_detail_index]);
        copy_text(request.name,sizeof(request.name),g_detail_name);
        copy_text(request.title,sizeof(request.title),g_detail_title);
        copy_text(request.version,sizeof(request.version),g_detail_version);
        copy_text(request.sha256,sizeof(request.sha256),g_detail_sha256);request.size=g_detail_size;
        const int install_result=run_action(install_start_job,&request,"Starting install... Please wait");
        if (install_result == 0) {
          g_install_state = 1;g_transfer_busy=true;copy_text(g_transfer_name,sizeof(g_transfer_name),request.name);
          copy_text(g_transfer_message,sizeof(g_transfer_message),"Preparing install...");work_status(NULL);
          copy_text(g_install_status, sizeof(g_install_status), "Install started; preparing files...");
        } else {
          g_install_state = 3;
          copy_text(g_install_status, sizeof(g_install_status), install_result == -2 ?
                    "Another install is already running." : "Install could not be started.");
        }
      }
      if(g_discard_io){chosen=g_open_index;g_open_index=-1;g_discard_io=false;goto dispatch_action;}
      wait_for_input_release();
      continue;
    }
    if (detail_mode && chosen == 2) {
      if (!g_detail_is_installed) {
        copy_text(g_install_status, sizeof(g_install_status), "This app is not installed locally.");
      } else if (!g_detail_uninstall_confirm) {
        g_detail_uninstall_confirm = true;
        copy_text(g_install_status, sizeof(g_install_status),
                  "Select CONFIRM REMOVE again to delete the app package and its JSON listing.");
      } else if (!remove_detail_package()) {
        g_detail_uninstall_confirm = false;
        copy_text(g_install_status, sizeof(g_install_status), "Could not remove app; check storage status.");
      }
      wait_for_input_release();
      continue;
    }
    if (detail_mode && chosen == 3 && g_detail_extract_recipe.valid) {
      /* Recipe owns the game-data acquisition workflow. Pass its JSON recipe
       * as argv[1] so it can download and extract the files it describes. */
      launch_recipe_app = g_detail_recipe_path[0] != '\0';
      if (!launch_recipe_app) {
        copy_text(g_install_status, sizeof(g_install_status),
                  "This listing has no usable Recipe file.");
        wait_for_input_release();
        continue;
      }
      break;
    }
    if (detail_mode && chosen == g_detail_action_count - 1) {
      g_catalog_stale=true;
      detail_mode = false;
      g_detail_index = -1;
      release_detail_cover();
      wait_for_input_release();
      continue;
    }
    if (detail_mode && chosen == 0) {
      if (g_detail_index >= 0 && g_detail_index < g_app_count &&
          pax_rom_profile_for_app(g_paths[g_detail_index]) != NULL) {
        rom_picker_load_games(g_paths[g_detail_index]);
        g_rom_picker_app_index = g_detail_index;
        g_rom_picker_active = true;
        svc->log_printf("launcher_ui: opening ROM picker (%d local games)\n",
                        g_rom_picker_count);
        wait_for_input_release();
        continue;
      }
      chosen = g_detail_index;
      detail_mode = false;
      g_detail_index = -1;
      release_detail_cover();
    }
    if (!detail_mode && !g_rom_picker_active && !g_rom_picker_rom_selected &&
        chosen >= 0 && chosen < g_app_count &&
        pax_rom_profile_for_app(g_paths[chosen]) != NULL) {
      rom_picker_load_games(g_paths[chosen]);
      g_rom_picker_app_index = chosen;
      g_rom_picker_active = true;
      svc->log_printf("launcher_ui: opening ROM picker (%d local games)\n",
                      g_rom_picker_count);
      wait_for_input_release();
      continue;
    }
    break;
  }
  if(g_display)(void)svc->ui_call_sync(teardown_ui_on_host,NULL,2000);
  if (g_background_pixels != NULL) {
    svc->mem_free(g_background_pixels);
    g_background_pixels = NULL;
  }
  release_detail_cover();
  io_finish();
  log_timing("pump",&g_pump_time);log_timing("flush",&g_flush_time);
  log_timing("action_to_flush",&g_action_time);log_timing("image_job",&g_image_time);log_timing("storage_scan",&g_scan_time);
  svc->log_printf("launcher_ui render: builds=%u rows=%u labels=%u styles=%u keyboard=%u metadata=%u\n",g_ui_builds,g_row_updates,g_label_updates,g_button_updates,g_keyboard_transitions,g_metadata_flushes);
  svc->log_printf("launcher_ui I/O: %u jobs, %u cancelled\n",g_io_jobs,g_io_cancelled);
  if (launch_recipe_app) {
    svc->log_printf("Internet Archive: opening Recipe app id=%s with %s\n",
                    RECIPE_APP_ID, g_detail_recipe_path);
    const int result = papp_ui_open_app(RECIPE_APP_ID, g_detail_recipe_path);
    if (result == PAPP_E_NOT_FOUND) {
      if (papp_ui_open_store(RECIPE_APP_ID) != PAPP_E_OK)
        papp_ui_message("Recipe app required",
                        "Install Recipe from the Store, then choose Get Game Data again.");
    } else if (result != PAPP_E_OK) {
      papp_ui_message("Could not open Recipe",
                       "Update P4 Launcher and try opening Recipe again.");
    }
  } else if (chosen == ARCHIVE_ACTION_PLAY && g_archive_play_app[0] != '\0' &&
      g_archive_play_rom[0] != '\0') {
    svc->log_printf("Internet Archive hand-off: emulator=%s rom=%s\n",
                    g_archive_play_app, g_archive_play_rom);
    const int result = papp_ui_open_app(g_archive_play_app, g_archive_play_rom);
    if (result == PAPP_E_NOT_FOUND) {
      if (strcmp(g_archive_play_app, MEDIA_PLAYER_APP_ID) == 0) {
        if (papp_ui_open_store(MEDIA_PLAYER_APP_ID) != PAPP_E_OK)
          papp_ui_message("Media Player required", "Install Media Player from the Store, then open this download again.");
      } else if (strncmp(g_archive_play_app, "emu.", 4) == 0) {
        (void)archive_offer_emulator_store(g_archive_play_app);
      } else if (strcmp(g_archive_play_app, TEXT_EDITOR_APP_ID) == 0) {
        if (papp_ui_open_store(TEXT_EDITOR_APP_ID) != PAPP_E_OK)
          papp_ui_message("muEdit required", "Install muEdit from the Store, then open this download again.");
      }
    } else if (result != PAPP_E_OK) {
      papp_ui_message("Could not open download", "The selected app could not open this file. Check that the file format is supported.");
    }
  } else {
    svc->log_printf("Internet Archive: returning to P4 Launcher\n");
  }
  svc->display_clear(0x0000);
  svc->display_flush();
  svc->mem_free(g_canvas);
  catalog_memory_release(&g_catalog_memory,svc->mem_free);
  g_canvas = NULL;
  return 0;
}
