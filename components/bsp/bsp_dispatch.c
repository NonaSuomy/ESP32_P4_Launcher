/*
 * The bsp.h entry points the core calls: each forwards to the picked board's table (bsp_board.h), or gives
 * the answer of a board without that feature when its entry is NULL (bsp_fns.h has the values).
 */
#include "bsp_board.h"

#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"

static const char *TAG = "bsp";

static const bsp_info_t s_no_board = { .id = "none", .name = "no board" };

#define MAX_BOARDS 8
static const bsp_board_t *s_boards[MAX_BOARDS];
static int s_count;
static const bsp_board_t *s_board;

void bsp_board_register(const bsp_board_t *board)
{
    if (board && s_count < MAX_BOARDS) s_boards[s_count++] = board;
}

static const char *board_id(const bsp_board_t *b)
{
    const bsp_info_t *i = b->info ? b->info() : NULL;
    return i && i->id ? i->id : "?";
}

/* "launcher_<id>", or plain "launcher" for the 4.3" v1 (its image kept the project's name) */
static bool names_board(const char *project, const char *id)
{
    if (strcmp(project, "launcher") == 0) return strcmp(id, "guition_p4_43") == 0;
    return strncmp(project, "launcher_", 9) == 0 && strcmp(project + 9, id) == 0;
}

const bsp_board_t *bsp_board_pick(void)
{
    if (s_board) return s_board;
    const char *project = esp_app_get_description()->project_name;
    for (int i = 0; i < s_count; i++) {
        if (names_board(project, board_id(s_boards[i]))) {
            s_board = s_boards[i];
            break;
        }
    }
    if (!s_board && s_count) {
        s_board = s_boards[0];
        if (s_count > 1) ESP_LOGW(TAG, "image \"%s\" names none of the %d boards: taking %s", project, s_count,
                                  board_id(s_board));
    }
    if (s_board) {
        ESP_LOGI(TAG, "board %s (image \"%s\", %d board%s linked)", board_id(s_board), project, s_count,
                 s_count == 1 ? "" : "s");
    } else {
        static const bsp_board_t none;
        s_board = &none;
        ESP_LOGE(TAG, "no board linked");
    }
    return s_board;
}

static inline const bsp_board_t *B(void)
{
    return s_board ? s_board : bsp_board_pick();
}

const void *bsp_board_camera_cfg(void)
{
    const bsp_board_t *b = B();
    return b->camera_cfg ? b->camera_cfg() : NULL;
}

#define BSP_FN(ret, name, params, args, dflt) \
    ret bsp_##name params { const bsp_board_t *b = B(); return b->name ? b->name args : (dflt); }
#define BSP_FNV(name, params, args) \
    void bsp_##name params { const bsp_board_t *b = B(); if (b->name) b->name args; }
#include "bsp_fns.h"
