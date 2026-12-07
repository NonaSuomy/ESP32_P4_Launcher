/* Private adapter contract between this app's legacy extraction UI and its
 * PAPP2 host. It is not exported to or implemented by P4 Launcher. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RECIPE_SERVICES_VERSION 1u
#define RECIPE_MEM_CAP_SPIRAM (1u << 10)
#define RECIPE_MEM_CAP_INTERNAL (1u << 11)
#define RECIPE_MEM_CAP_DMA (1u << 2)
enum { RECIPE_INPUT_UP, RECIPE_INPUT_RIGHT, RECIPE_INPUT_DOWN, RECIPE_INPUT_LEFT,
       RECIPE_INPUT_SELECT, RECIPE_INPUT_START, RECIPE_INPUT_A, RECIPE_INPUT_B,
       RECIPE_INPUT_X, RECIPE_INPUT_Y, RECIPE_INPUT_L, RECIPE_INPUT_R,
       RECIPE_INPUT_MENU, RECIPE_INPUT_VOLUME, RECIPE_INPUT_MAX };
typedef struct { int values[RECIPE_INPUT_MAX]; } recipe_gamepad_state_t;
typedef struct { uint64_t size; int64_t mtime; uint32_t is_dir, reserved; } recipe_file_stat_t;
typedef struct { uint32_t state, done, total; int32_t result; char status[96]; } recipe_install_progress_t;
typedef void (*recipe_file_progress_fn_t)(void *, uint64_t, uint64_t);
typedef int (*recipe_ui_call_fn_t)(void *);

typedef struct recipe_services {
  uint32_t abi_version;
  int (*display_set_canvas)(int, int);
  void (*display_write_frame_custom)(const uint16_t *, uint16_t, uint16_t, float, bool);
  void (*input_gamepad_read)(recipe_gamepad_state_t *);
  void *(*file_open)(const char *, const char *);
  int (*file_close)(void *);
  size_t (*file_read)(void *, size_t, size_t, void *);
  size_t (*file_write)(const void *, size_t, size_t, void *);
  int (*file_seek)(void *, long, int);
  long (*file_tell)(void *);
  int (*file_list_dir)(const char *, char *, int);
  int (*file_mkdir)(const char *);
  int (*file_remove)(const char *);
  int (*file_rename)(const char *, const char *);
  int (*file_stat)(const char *, recipe_file_stat_t *);
  int (*file_zip_extract_first)(const char *, const char *, const char *, const char *, char *, size_t);
  int (*ui_call_sync)(recipe_ui_call_fn_t, void *, uint32_t);
  int (*store_install_status)(recipe_install_progress_t *);
  int (*archive_download_start)(const char *, const char *);
  int (*file_zip_extract_named)(const char *, const char *, const char *, uint32_t, uint32_t *);
  int (*file_zip_extract_first_progress)(const char *, const char *, const char *, const char *, char *, size_t, recipe_file_progress_fn_t, void *);
  void *(*mem_alloc)(size_t);
  void *(*mem_caps_alloc)(size_t, uint32_t);
  void (*mem_free)(void *);
  void (*delay_ms)(int);
  int64_t (*get_time_us)(void);
  int (*touch_read)(int *, int *);
  int (*input_l3_read)(void);
  int (*display_get_size)(int *, int *);
  int (*app_get_arg)(char *, int);
  int (*log_printf)(const char *, ...);
} recipe_services_t;
