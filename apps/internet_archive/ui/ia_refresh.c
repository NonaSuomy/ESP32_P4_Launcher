/* Internet Archive app: Refreshing the screen from the model: progress, list rows, selection.
 * Part of ui/main.c (included there, one translation unit). */

static void poll_install_status(void)
{
  if (g_svc == NULL || g_svc->store_install_status == NULL) return;
  pax_install_progress_t progress;
  if (g_svc->store_install_status(&progress) != 0) return;
  if(progress.state==0){g_transfer_busy=false;return;}
  g_transfer_busy=progress.state==1;
  copy_text(g_transfer_message,sizeof(g_transfer_message),progress.status);
  work_status(g_transfer_message);
  if(!g_transfer_busy){g_catalog_stale=true;g_settings_scan_pending=true;}
  if(g_detail_index<0 || !g_detail_is_remote || strcmp(g_detail_name,g_transfer_name)!=0)return;
  g_install_state = progress.state;
  g_install_done = progress.done;
  g_install_total = progress.total;
  copy_text(g_install_status, sizeof(g_install_status), progress.status);
  if(progress.state==2)g_transfer_verify_pending=true;
}

static void poll_archive_download(void)
{
  if (!g_archive_download_active || g_svc == NULL || g_svc->store_install_status == NULL) return;
  pax_install_progress_t progress;
  if (g_svc->store_install_status(&progress) != 0) return;
  g_install_done = progress.done;
  uint32_t display_total = progress.total;
  bool total_estimated = false;
  if (g_archive_queue_current >= 0 && g_archive_queue_current < g_archive_queue_count) {
    ArchiveQueueItem *item = &g_archive_queue[g_archive_queue_current];
    item->done = progress.done;
    if (progress.total > 0) {
      if (item->total != progress.total || item->total_estimated) {
        item->total = progress.total;
        item->total_estimated = false;
        (void)archive_queue_save();
      }
    } else if (item->total > 0) {
      display_total = item->total;
    }
    total_estimated = item->total_estimated;
  }
  g_install_total = display_total;
  const uint32_t now = (uint32_t)(g_svc->get_time_us() / 1000U);
  const uint32_t elapsed = now - g_archive_rate_sample_ms;
  if (elapsed >= 500U) {
    const uint32_t delta = progress.done >= g_archive_rate_sample_done ?
                           progress.done - g_archive_rate_sample_done : 0;
    g_archive_rate_bytes_per_second = (uint32_t)(((uint64_t)delta * 1000U) / elapsed);
    g_archive_rate_sample_done = progress.done;
    g_archive_rate_sample_ms = now;
    if (g_archive_queue_current >= 0 && g_archive_queue_current < g_archive_queue_count)
      g_archive_queue[g_archive_queue_current].rate = g_archive_rate_bytes_per_second;
  }
  if (progress.state == 1) {
    char done[24], total[24], rate[24], status[128];
    archive_format_size(done, sizeof(done), progress.done);
    archive_format_size(total, sizeof(total), display_total);
    archive_format_size(rate, sizeof(rate), g_archive_rate_bytes_per_second);
    copy_text(status, sizeof(status), "Downloading ");
    append_text(status, sizeof(status), g_archive_download_name);
    append_text(status, sizeof(status), " | ");
    append_text(status, sizeof(status), done);
    if (display_total > 0) {
      append_text(status, sizeof(status), " / ");
      if (total_estimated) append_text(status, sizeof(status), "~");
      append_text(status, sizeof(status), total);
    }
    append_text(status, sizeof(status), " | ");
    append_text(status, sizeof(status), rate);
    append_text(status, sizeof(status), "/s");
    copy_text(g_archive_status, sizeof(g_archive_status), status);
    if (display_total > 0) {
      unsigned percent = (unsigned)(((uint64_t)progress.done * 100U) / display_total);
      if (total_estimated && percent >= 100U && progress.state == 1) percent = 99U;
      (void)snprintf(g_archive_progress_info, sizeof(g_archive_progress_info),
                     total_estimated ? "%s of ~%s\n%s/s   |   about %u%%" :
                                       "%s of %s\n%s/s   |   %u%%",
                     done, total, rate, percent > 100U ? 100U : percent);
    } else {
      (void)snprintf(g_archive_progress_info, sizeof(g_archive_progress_info),
                     "%s downloaded\nTotal size unavailable  |  %s/s", done, rate);
    }
    if (g_svc->ui_call_sync != NULL)
      (void)g_svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
  } else if (progress.state == 2) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Download complete - file synced to SD card");
    g_archive_download_active = false;
    if (g_archive_queue_current >= 0 && g_archive_queue_current < g_archive_queue_count) {
      ArchiveQueueItem *item = &g_archive_queue[g_archive_queue_current];
      item->done = progress.done;
      if (progress.total > 0) {
        item->total = progress.total;
        item->total_estimated = false;
      }
      if (g_svc->file_stat != NULL) {
        pax_file_stat_t downloaded = {0};
        if (g_svc->file_stat(item->path, &downloaded) == 0 && !downloaded.is_dir &&
            downloaded.size <= UINT32_MAX) {
          item->done = (uint32_t)downloaded.size;
          if (item->total == 0 || item->total_estimated) {
            item->total = item->done;
            item->total_estimated = false;
          }
        }
      }
      item->state = 2;
    }
    const bool play_after_download = g_archive_play_requested;
    const bool play_unavailable = g_archive_queue_current >= 0 &&
        g_archive_queue_current < g_archive_queue_count &&
        g_archive_queue[g_archive_queue_current].play && !play_after_download;
    if (g_archive_play_requested) {
      copy_text(g_archive_status, sizeof(g_archive_status), "Download complete; opening file...");
      g_open_index = ARCHIVE_ACTION_PLAY;
    } else if (play_unavailable) {
      copy_text(g_archive_status, sizeof(g_archive_status),
                "Download complete; open this item from Downloads.");
    }
    g_archive_play_requested = false;
    g_archive_queue_current = -1;
    (void)archive_queue_save();
    if (g_svc->ui_call_sync != NULL)
      (void)g_svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
    if (!play_after_download) (void)archive_queue_start_next();
  } else if (progress.state == 3) {
    copy_text(g_archive_status, sizeof(g_archive_status), progress.status[0] != '\0' ?
              progress.status : "Download failed; file was not committed");
    g_archive_download_active = false;
    if (g_archive_queue_current >= 0 && g_archive_queue_current < g_archive_queue_count)
      g_archive_queue[g_archive_queue_current].state = 3;
    g_archive_play_requested = false;
    g_archive_queue_current = -1;
    (void)archive_queue_save();
    if (g_svc->ui_call_sync != NULL)
      (void)g_svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
    (void)archive_queue_start_next();
  }
}

typedef struct {
  bool valid, details, scrolling;
  int width, unit;
  char name[LIST_LABEL_BYTES], info[120];
} RowAppearance;
static RowAppearance g_row_appearance[VISIBLE_ROWS];
static void update_list_row_text(int row, int index, const char *name)
{
  lv_obj_t *label=g_labels[row], *details=g_list_detail_labels[row];
  /* The list uses flex rows whose width is percentage-based.  On the first
   * screen build LVGL may not have resolved that percentage yet, so measuring
   * the button immediately can return a near-zero content width.  That makes
   * LV_LABEL_LONG_DOT replace the whole item name with a lone ellipsis. */
  if (g_buttons[row] != NULL) lv_obj_update_layout(g_buttons[row]);
  char text[120]="";
  const bool archive_listing_details=index>=0 && g_source==SOURCE_ARCHIVE &&
      (g_archive_level==ARCHIVE_LEVEL_DIRECTORY || g_archive_level==ARCHIVE_LEVEL_ZIP) &&
      g_list_stats_valid[index];
  const bool show=index>=0 && (g_list_file_details || archive_listing_details);
  const bool scrolling=index>=0 && g_source==SOURCE_ARCHIVE && g_selected>=0 &&
      g_selected<g_view_count && g_visible_indices[g_selected]==index;
  if(show && archive_listing_details && g_list_stats[index].mtime > 0) {
    char date[40];
    date[0] = '\0';
    pax_info_date(date, sizeof(date), g_list_stats[index].mtime);
    const size_t date_length = strlen(date);
    if (date_length >= 4 && strcmp(date + date_length - 4, " UTC") == 0)
      date[date_length - 4] = '\0';
    pax_info_append(text, sizeof(text), date);
    pax_info_append(text, sizeof(text), " | ");
    /* Archive listings include arbitrary-size ROM archives. Auto units keep
     * the size legible beside the full modified date and time. */
    pax_info_size(text, sizeof(text), g_list_stats[index].size, PAX_SIZE_AUTO);
  } else if(show) {
    pax_list_details_units(text,sizeof(text),g_list_stats_valid[index] ? &g_list_stats[index] : NULL,g_size_unit);
  }
  int width=lv_obj_get_content_width(g_buttons[row]);
  /* A percent-width flex child can report a tiny width while LVGL is still
   * laying out a freshly rebuilt list. Fall back to the already-sized list
   * viewport, accounting for the reserved scrollbar lane. */
  if (width <= ui_px(40) && g_list != NULL) {
    width = lv_obj_get_content_width(g_list) - (g_view_count > VISIBLE_ROWS ? ui_px(16) : 0);
  }
  if (width <= ui_px(40)) width = g_canvas_w - ui_px(64);
  RowAppearance *cache=&g_row_appearance[row];
  if(cache->valid && cache->width==width && cache->details==show && cache->scrolling==scrolling && cache->unit==g_size_unit &&
     !strcmp(cache->name,name) && !strcmp(cache->info,text))return;
  g_row_updates++;
  cache->valid=true;cache->width=width;cache->details=show;cache->scrolling=scrolling;cache->unit=g_size_unit;
  copy_text(cache->name,sizeof(cache->name),name);copy_text(cache->info,sizeof(cache->info),text);
  label_text_changed(label,name);
  lv_obj_set_height(label,lv_font_get_line_height(lv_obj_get_style_text_font(label,LV_PART_MAIN)));
  lv_label_set_long_mode(label,scrolling ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_CLIP);
  const int inset=ui_px(8);
  int detail_width=0;
  if(show){
    const lv_font_t *font=(g_canvas_w<800) ? &lv_font_montserrat_12 : (g_ui_scale>=1.5f ? &lv_font_montserrat_20 : &lv_font_montserrat_12);
    lv_obj_set_style_text_font(details,font,LV_PART_MAIN);
    label_text_changed(details,text);
    lv_point_t size;lv_text_get_size(&size,text,font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    detail_width=size.x;if(detail_width>width*3/5)detail_width=width*3/5;
    lv_obj_set_width(details,detail_width);lv_obj_clear_flag(details,LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(details,LV_ALIGN_RIGHT_MID,-inset,0);
  }else lv_obj_add_flag(details,LV_OBJ_FLAG_HIDDEN);
  int name_width=width-2*inset-(detail_width ? detail_width+inset : 0);
  lv_obj_set_width(label,name_width>0 ? name_width : 1);
  lv_obj_align(label,LV_ALIGN_LEFT_MID,inset,0);
}

static void update_list_scrollbar(void);
static void archive_columns_sync_on_host(void)
{
  if (g_list == NULL || g_settings_mode || g_detail_index >= 0) return;
  const bool want_columns = g_source == SOURCE_ARCHIVE &&
      (g_archive_level == ARCHIVE_LEVEL_DIRECTORY || g_archive_level == ARCHIVE_LEVEL_ZIP);
  if (want_columns == g_archive_columns_layout) return;
  const int delta = ui_px(19);
  const int list_x = lv_obj_get_x(g_list);
  const int list_y = lv_obj_get_y(g_list);
  const int list_w = lv_obj_get_width(g_list);
  const int list_h = lv_obj_get_height(g_list);
  const int row_delta = delta / VISIBLE_ROWS;
  if (want_columns) {
    g_archive_columns_bar = lv_obj_create(lv_display_get_screen_active(g_display));
    lv_obj_remove_style_all(g_archive_columns_bar);
    lv_obj_set_pos(g_archive_columns_bar, list_x, list_y);
    lv_obj_set_size(g_archive_columns_bar, list_w, ui_px(17));
    lv_obj_set_style_bg_color(g_archive_columns_bar, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_archive_columns_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(g_archive_columns_bar, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_width(g_archive_columns_bar, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(g_archive_columns_bar, ui_px(8), LV_PART_MAIN);
    lv_obj_clear_flag(g_archive_columns_bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *name_heading = lv_label_create(g_archive_columns_bar);
    lv_label_set_text(name_heading, "Name");
    lv_obj_set_style_text_color(name_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(name_heading, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(name_heading, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *details_heading = lv_label_create(g_archive_columns_bar);
    lv_label_set_text(details_heading, "Modified | Size");
    lv_obj_set_style_text_color(details_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(details_heading, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(details_heading, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_clear_flag(name_heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(details_heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(g_list, list_x, list_y + delta);
    lv_obj_set_height(g_list, list_h - delta);
    for (int row = 0; row < VISIBLE_ROWS; row++)
      if (g_buttons[row] != NULL)
        lv_obj_set_height(g_buttons[row], lv_obj_get_height(g_buttons[row]) - row_delta);
    g_list_touch_row_step -= row_delta;
    if (g_list_scrollbar != NULL) {
      lv_obj_set_y(g_list_scrollbar, lv_obj_get_y(g_list_scrollbar) + delta);
      lv_obj_set_height(g_list_scrollbar, lv_obj_get_height(g_list_scrollbar) - delta);
    }
    g_list_scrollbar_height -= delta;
    g_archive_columns_layout = true;
    lv_obj_move_foreground(g_archive_columns_bar);
  } else {
    if (g_archive_columns_bar != NULL) {
      lv_obj_delete(g_archive_columns_bar);
      g_archive_columns_bar = NULL;
    }
    lv_obj_set_pos(g_list, list_x, list_y - delta);
    lv_obj_set_height(g_list, list_h + delta);
    for (int row = 0; row < VISIBLE_ROWS; row++)
      if (g_buttons[row] != NULL)
        lv_obj_set_height(g_buttons[row], lv_obj_get_height(g_buttons[row]) + row_delta);
    g_list_touch_row_step += row_delta;
    if (g_list_scrollbar != NULL) {
      lv_obj_set_y(g_list_scrollbar, lv_obj_get_y(g_list_scrollbar) - delta);
      lv_obj_set_height(g_list_scrollbar, lv_obj_get_height(g_list_scrollbar) + delta);
    }
    g_list_scrollbar_height += delta;
    g_archive_columns_layout = false;
  }
  memset(g_row_appearance, 0, sizeof(g_row_appearance));
  if (g_list != NULL) lv_obj_update_layout(g_list);
  update_list_scrollbar();
}

/* The list recycles five row objects, so its scrollbar follows the logical
 * viewport rather than LVGL's physical child bounds. */
static int list_scrollbar_thumb_height(void)
{
  if (g_view_count <= VISIBLE_ROWS) return g_list_scrollbar_height;
  int height = g_list_scrollbar_height * VISIBLE_ROWS / g_view_count;
  if (height < ui_px(22)) height = ui_px(22);
  if (height > g_list_scrollbar_height) height = g_list_scrollbar_height;
  return height;
}

static void update_list_scrollbar(void)
{
  if (g_list_scrollbar == NULL || g_list_scrollbar_thumb == NULL) return;
  /* Filtering can change overflow without rebuilding the row widgets. */
  if (g_list != NULL){
    const int pad=lv_obj_get_style_pad_left(g_list,LV_PART_MAIN)+(g_view_count>VISIBLE_ROWS ? ui_px(16) : 0);
    if(lv_obj_get_style_pad_right(g_list,LV_PART_MAIN)!=pad)lv_obj_set_style_pad_right(g_list,pad,LV_PART_MAIN);
  }
  if (g_view_count <= VISIBLE_ROWS) {
    lv_obj_add_flag(g_list_scrollbar, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  lv_obj_clear_flag(g_list_scrollbar, LV_OBJ_FLAG_HIDDEN);
  const int height = list_scrollbar_thumb_height();
  const int travel = g_list_scrollbar_height - height;
  const int max_first = g_view_count - VISIBLE_ROWS;
  lv_obj_set_height(g_list_scrollbar_thumb, height);
  lv_obj_set_y(g_list_scrollbar_thumb, travel * g_first_visible / max_first);
}

static void sync_search_context(void)
{
  if(!g_search_area)return;
  g_syncing_search=true;
  char search_placeholder[96];
  if (g_source == SOURCE_ARCHIVE && g_archive_level == ARCHIVE_LEVEL_SEARCH) {
    copy_text(search_placeholder, sizeof(search_placeholder),
              "Search or url:https://archive.org/download/item/folder/");
  } else {
    copy_text(search_placeholder, sizeof(search_placeholder), "Search apps");
  }
  if (g_settings_mode && g_archive_auth_edit_field == 0)
    copy_text(search_placeholder, sizeof(search_placeholder), "Archive.org email");
  else if (g_settings_mode && g_archive_auth_edit_field == 1)
    copy_text(search_placeholder, sizeof(search_placeholder), "Archive.org password");
  else if (g_settings_mode && g_archive_auth_edit_field == 2)
    copy_text(search_placeholder, sizeof(search_placeholder), "Archive S3 access key");
  else if (g_settings_mode && g_archive_auth_edit_field == 3)
    copy_text(search_placeholder, sizeof(search_placeholder), "Archive S3 secret key");
  else if (g_settings_mode && g_archive_startup_edit_active)
    copy_text(search_placeholder, sizeof(search_placeholder), "Archive.org folder URL; blank disables");
  if(g_settings_mode && g_network_edit_field>=4)copy_text(search_placeholder,sizeof(search_placeholder),g_network_edit_field==4 ? "auto or http://computer-ip:8000/" : g_network_edit_field==5 ? "Wi-Fi network name" : "New Wi-Fi password; blank for open");
  lv_textarea_set_max_length(g_search_area,g_network_edit_field==5 ? 32 : g_network_edit_field==6 ? 64 : sizeof(g_search_text)-1);
  if(!lv_textarea_get_placeholder_text(g_search_area) || strcmp(lv_textarea_get_placeholder_text(g_search_area),search_placeholder))lv_textarea_set_placeholder_text(g_search_area, search_placeholder);
  if(strcmp(lv_textarea_get_text(g_search_area),g_search_text))lv_textarea_set_text(g_search_area, g_search_text);
  bool secret=g_settings_mode && (g_archive_auth_edit_field==1 || g_archive_auth_edit_field==3 || g_network_edit_field==6);
  if(lv_textarea_get_password_mode(g_search_area)!=secret)lv_textarea_set_password_mode(g_search_area,secret);
  g_syncing_search=false;
 }
static int sync_search_context_on_host(void *unused)
{
  (void)unused;
  sync_search_context();
  return 0;
}
static void sync_keyboard_layout(void);

static int update_archive_download_dialog_on_host(void *arg)
{
  (void)arg;
  if (g_archive_status_label != NULL)
    label_text_changed(g_archive_status_label, g_archive_status);
  if (g_archive_progress != NULL) {
    const int percent = g_install_total == 0 ? 0 :
        (int)(((uint64_t)g_install_done * 100U) / g_install_total);
    lv_bar_set_value(g_archive_progress, percent > 100 ? 100 : percent, LV_ANIM_OFF);
  }
  if (g_archive_download_dialog != NULL)
    lv_obj_add_flag(g_archive_download_dialog, LV_OBJ_FLAG_HIDDEN);
  if (g_archive_queue_overlay != NULL) {
    if (g_archive_queue_open) {
      lv_obj_clear_flag(g_archive_queue_overlay, LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(g_archive_queue_overlay);
    } else {
      lv_obj_add_flag(g_archive_queue_overlay, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (g_archive_queue_action_overlay != NULL) {
    if (g_archive_queue_open && g_archive_queue_action_open) {
      lv_obj_clear_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
      lv_obj_move_foreground(g_archive_queue_action_overlay);
    } else {
      lv_obj_add_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (g_archive_download_name_label != NULL)
    label_text_changed(g_archive_download_name_label, g_archive_download_name);
  if (g_archive_download_info_label != NULL)
    label_text_changed(g_archive_download_info_label, g_archive_progress_info);
  if (g_archive_download_path_label != NULL) {
    char path_text[PATH_BYTES + 16];
    (void)snprintf(path_text, sizeof(path_text), "Saving to: %s", g_archive_download_path);
    label_text_changed(g_archive_download_path_label, path_text);
  }
  if (g_archive_download_progress != NULL) {
    const int percent = g_install_total == 0 ? 0 :
        (int)(((uint64_t)g_install_done * 100U) / g_install_total);
    lv_bar_set_value(g_archive_download_progress, percent > 100 ? 100 : percent, LV_ANIM_OFF);
  }
  if (g_archive_queue_button_count != NULL) {
    char count[12];
    const int pending = archive_queue_pending_count();
    (void)snprintf(count, sizeof(count), "%d", pending);
    label_text_changed(g_archive_queue_button_count, count);
  }
  if (g_archive_queue_title != NULL) {
    char title[96];
    (void)snprintf(title, sizeof(title), "Downloads   %d in progress / waiting   •   %d total%s",
                   archive_queue_pending_count(), g_archive_queue_count,
                   g_archive_queue_paused ? "   •   PAUSED" : "");
    label_text_changed(g_archive_queue_title, title);
  }
  if (g_archive_queue_hint != NULL) {
    const bool play_error = strstr(g_archive_status, "Install the matching emulator") != NULL ||
                            strstr(g_archive_status, "emulator is known") != NULL ||
                            strstr(g_archive_status, "not finished downloading") != NULL ||
                            strstr(g_archive_status, "downloaded file is missing") != NULL ||
                            strstr(g_archive_status, "App launching is unavailable") != NULL;
    label_text_changed(g_archive_queue_hint, play_error ? g_archive_status :
        "Tap item for actions   •   D-pad: items / buttons   •   A: Select   •   B: Back");
  }
  if (g_archive_queue_action_open && g_archive_queue_action_name != NULL &&
      g_archive_queue_selected >= 0 && g_archive_queue_selected < g_archive_queue_count)
    label_text_changed(g_archive_queue_action_name,
                       g_archive_queue[g_archive_queue_selected].name);
  if (g_archive_queue_action_buttons[1] != NULL &&
      g_archive_queue_selected >= 0 && g_archive_queue_selected < g_archive_queue_count) {
    if (g_archive_queue[g_archive_queue_selected].state == 1)
      lv_obj_add_state(g_archive_queue_action_buttons[1], LV_STATE_DISABLED);
    else
      lv_obj_clear_state(g_archive_queue_action_buttons[1], LV_STATE_DISABLED);
  }
  for (int button = 0; button < 3; button++)
    if (g_archive_queue_action_buttons[button] != NULL)
      style_button(g_archive_queue_action_buttons[button],
                   g_archive_queue_action_open && button == g_archive_queue_action_focus);
  if (g_archive_queue_pause_label != NULL)
    label_text_changed(g_archive_queue_pause_label,
                       g_archive_queue_paused ? "Resume queue" : "Pause queue");
  if (g_archive_queue_empty != NULL) {
    if (g_archive_queue_count == 0) lv_obj_clear_flag(g_archive_queue_empty, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(g_archive_queue_empty, LV_OBJ_FLAG_HIDDEN);
  }
  for (int row = 0; row < ARCHIVE_QUEUE_VISIBLE; row++) {
    if (g_archive_queue_rows[row] == NULL) continue;
    const int index = row + (g_archive_queue_count > ARCHIVE_QUEUE_VISIBLE ?
        (g_archive_queue_selected / ARCHIVE_QUEUE_VISIBLE) * ARCHIVE_QUEUE_VISIBLE : 0);
    if (index < 0 || index >= g_archive_queue_count) {
      lv_obj_add_flag(g_archive_queue_rows[row], LV_OBJ_FLAG_HIDDEN);
      continue;
    }
    lv_obj_clear_flag(g_archive_queue_rows[row], LV_OBJ_FLAG_HIDDEN);
    const ArchiveQueueItem *item = &g_archive_queue[index];
    char done[24], total[24], rate[24], amount[64], percent[20], eta[24], speed[32], path[PATH_BYTES + 8];
    archive_format_size(done, sizeof(done), item->done);
    archive_format_size(total, sizeof(total), item->total);
    archive_format_size(rate, sizeof(rate), item->rate);
    const char *state = item->state == 1 ? "DOWNLOADING" : item->state == 2 ? "COMPLETE" :
                        item->state == 3 ? "FAILED" : g_archive_queue_paused ? "PAUSED" : "QUEUED";
    if (item->state == 1 || item->state == 2) {
      if (item->total > 0) {
        (void)snprintf(amount, sizeof(amount), item->total_estimated ? "%s / ~%s" : "%s / %s",
                       done, total);
        unsigned shown_percent = (unsigned)(((uint64_t)item->done * 100U) / item->total);
        if (item->state == 2)
          copy_text(percent, sizeof(percent), "100%");
        else if (item->state == 1 && item->total_estimated && shown_percent >= 100U)
          copy_text(percent, sizeof(percent), "~99%+");
        else
          (void)snprintf(percent, sizeof(percent), "%s%u%%",
                         item->total_estimated && item->state == 1 ? "~" : "",
                         shown_percent > 100U ? 100U : shown_percent);
        archive_format_eta(eta, sizeof(eta), item->total, item->done, item->rate);
        if (item->total_estimated && item->state == 1 && strcmp(eta, "--:--") != 0) {
          char eta_estimate[24];
          (void)snprintf(eta_estimate, sizeof(eta_estimate), "~%.22s", eta);
          copy_text(eta, sizeof(eta), eta_estimate);
        }
        if (item->state == 1 && item->total_estimated && item->done >= item->total)
          copy_text(eta, sizeof(eta), "--:--");
        (void)snprintf(speed, sizeof(speed), "%s/s", rate);
        if (item->state == 2) copy_text(speed, sizeof(speed), "--");
      } else {
        (void)snprintf(amount, sizeof(amount), "%s downloaded", done);
        copy_text(percent, sizeof(percent), "--");
        copy_text(eta, sizeof(eta), "--:--");
        (void)snprintf(speed, sizeof(speed), "%s/s", rate);
      }
      if (item->state == 2) copy_text(eta, sizeof(eta), "Done");
    } else {
      copy_text(amount, sizeof(amount), item->state == 3 ? "Transfer failed" : "Waiting for its turn");
      copy_text(percent, sizeof(percent), "--");
      copy_text(eta, sizeof(eta), "--:--");
      copy_text(speed, sizeof(speed), "--");
    }
    if (g_archive_queue_names[row] != NULL)
      label_text_changed(g_archive_queue_names[row], item->name);
    if (g_archive_queue_states[row] != NULL)
      label_text_changed(g_archive_queue_states[row], state);
    if (g_archive_queue_amounts[row] != NULL)
      label_text_changed(g_archive_queue_amounts[row], amount);
    if (g_archive_queue_percents[row] != NULL)
      label_text_changed(g_archive_queue_percents[row], percent);
    if (g_archive_queue_etas[row] != NULL)
      label_text_changed(g_archive_queue_etas[row], eta);
    if (g_archive_queue_speeds[row] != NULL)
      label_text_changed(g_archive_queue_speeds[row], speed);
    if (g_archive_queue_paths[row] != NULL) {
      (void)snprintf(path, sizeof(path), "TO %s", item->path);
      label_text_changed(g_archive_queue_paths[row], path);
    }
    if (g_archive_queue_row_bars[row] != NULL) {
      int percent = item->total == 0 ? 0 :
          (int)(((uint64_t)item->done * 100U) / item->total);
      if (item->state == 2) percent = 100;
      if (item->total_estimated && item->state == 1 && percent >= 100) percent = 99;
      lv_bar_set_value(g_archive_queue_row_bars[row], percent > 100 ? 100 : percent, LV_ANIM_OFF);
    }
    style_button(g_archive_queue_rows[row], index == g_archive_queue_selected);
  }
  if (g_archive_queue_scroll_track != NULL && g_archive_queue_scroll_thumb != NULL) {
    const int track_height = lv_obj_get_height(g_archive_queue_scroll_track);
    const int items = g_archive_queue_count > 0 ? g_archive_queue_count : 1;
    int thumb_height = track_height * ARCHIVE_QUEUE_VISIBLE / items;
    if (thumb_height < ui_px(18)) thumb_height = ui_px(18);
    if (thumb_height > track_height) thumb_height = track_height;
    const int max_first = g_archive_queue_count > ARCHIVE_QUEUE_VISIBLE ?
                          g_archive_queue_count - ARCHIVE_QUEUE_VISIBLE : 0;
    const int first = max_first > 0 ?
                      (g_archive_queue_selected / ARCHIVE_QUEUE_VISIBLE) * ARCHIVE_QUEUE_VISIBLE : 0;
    const int thumb_travel = track_height - thumb_height;
    const int thumb_y = max_first > 0 ? thumb_travel * first / max_first : 0;
    lv_obj_set_height(g_archive_queue_scroll_thumb, thumb_height);
    lv_obj_set_y(g_archive_queue_scroll_thumb, thumb_y);
    lv_obj_clear_flag(g_archive_queue_scroll_track, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(g_archive_queue_scroll_thumb, LV_OBJ_FLAG_HIDDEN);
  }
  if (g_archive_queue_remove_button != NULL)
    style_button(g_archive_queue_remove_button, g_archive_queue_focus == 1);
  if (g_archive_queue_play_button != NULL)
    style_button(g_archive_queue_play_button, g_archive_queue_focus == 2);
  if (g_archive_queue_pause_button != NULL)
    style_button(g_archive_queue_pause_button, g_archive_queue_focus == 3);
  if (g_archive_queue_clear_button != NULL)
    style_button(g_archive_queue_clear_button, g_archive_queue_focus == 4);
  if (g_archive_queue_close_button != NULL)
    style_button(g_archive_queue_close_button, g_archive_queue_focus == 5);
  if (g_toolbar_buttons[12] != NULL) style_button(g_toolbar_buttons[12], g_toolbar_focus == 12);
  return 0;
}

static int update_selection_on_host(void *arg)
{
  (void)arg;
  sync_search_context();
  sync_keyboard_layout();
  tooltip_focus_current();
  if(g_tooltips_value)label_text_changed(g_tooltips_value,g_tooltips_enabled ? "ON" : "OFF");
  if(g_footer_label && !g_settings_mode && g_detail_index<0){
    char footer[160];lv_snprintf(footer,sizeof(footer),"%s   L/R SOURCE   %s   START FAV   SELECT SETTINGS",
        g_favorites_mode ? "FAVORITES" : source_label(g_source),
        archive_context_favorite_path() != NULL ? "X STAR FOLDER  Y QUEUE" : "Y STAR");
    label_text_changed(g_footer_label,footer);
  }
  if (g_detail_index >= 0) {
    const bool source_focus = g_toolbar_focus >= 0 && g_toolbar_focus < SOURCE_COUNT;
    for (int i = 0; i < SOURCE_COUNT; i++) {
      if (g_toolbar_buttons[i] != NULL)
        style_button(g_toolbar_buttons[i], source_focus ? i == g_toolbar_focus : i == g_source);
    }
    for (int i = 0; i < g_detail_action_count; i++) {
      if (g_detail_buttons[i] != NULL)
        style_button(g_detail_buttons[i], !source_focus && i == g_detail_focus);
      if (g_detail_button_labels[i] != NULL)
        label_text_changed(g_detail_button_labels[i], detail_action_text(i));
      if (g_detail_buttons[i] != NULL) {
        if ((i == 1 && g_detail_is_remote && !g_detail_install_valid) ||
            (i == 2 && !g_detail_is_installed) ||
            (mutations_busy() && i < g_detail_action_count-1))
          lv_obj_add_state(g_detail_buttons[i], LV_STATE_DISABLED);
        else
          lv_obj_clear_state(g_detail_buttons[i], LV_STATE_DISABLED);
      }
    }
    if (g_detail_version_label != NULL) {
      char version_text[96];
      detail_version_text(version_text, sizeof(version_text));
      label_text_changed(g_detail_version_label, version_text);
    }
    if (g_detail_status_label != NULL)
      label_text_changed(g_detail_status_label, g_install_status);
    if (g_detail_progress != NULL) {
      const int percent = g_install_total == 0 ? 0 :
          (int)(((uint64_t)g_install_done * 100U) / g_install_total);
      lv_bar_set_value(g_detail_progress, percent > 100 ? 100 : percent, LV_ANIM_OFF);
    }
    return 0;
  }
  const int selected = g_selected;
  for (int i = 0; i < TOOLBAR_BUTTON_COUNT; i++) {
    const bool active = i == g_toolbar_focus ||
                        (i < SOURCE_COUNT && !g_favorites_mode && i == g_source) ||
                        (i == 4 && g_favorites_mode) ||
                        (i == 5 && g_settings_mode) ||
                        (i == 9 && g_keyboard_open);
    if (g_toolbar_buttons[i] != NULL) style_button(g_toolbar_buttons[i], active);
  }
  if (g_toolbar_buttons[6] != NULL) {
    const int record = selected_record_index();
    const char *context_path = archive_context_favorite_path();
    const bool allowed = favorite_allowed(record) || context_path != NULL;
    if (allowed) lv_obj_clear_state(g_toolbar_buttons[6], LV_STATE_DISABLED);
    else lv_obj_add_state(g_toolbar_buttons[6], LV_STATE_DISABLED);
    const bool selected_favorite = favorite_allowed(record) && path_is_favorite(g_paths[record]);
    style_button(g_toolbar_buttons[6], selected_favorite ||
                 (context_path != NULL && path_is_favorite(context_path)));
  }
  if (g_search_area != NULL)
    lv_obj_set_style_border_color(g_search_area,
        lv_color_hex(g_toolbar_focus == 7 ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
  if (g_archive_up_button != NULL) {
    style_button(g_archive_up_button, g_toolbar_focus == 11);
    if (g_source == SOURCE_ARCHIVE && g_archive_level == ARCHIVE_LEVEL_SEARCH)
      lv_obj_add_state(g_archive_up_button, LV_STATE_DISABLED);
    else
      lv_obj_clear_state(g_archive_up_button, LV_STATE_DISABLED);
  }
  archive_columns_sync_on_host();
  update_list_scrollbar();
  if(g_list)lv_obj_update_layout(g_list);
  char visible_names[VISIBLE_ROWS][LIST_LABEL_BYTES];
  for (int row = 0; row < VISIBLE_ROWS; row++) {
    const int view_index = g_first_visible + row;
    const bool visible = view_index < g_view_count;
    if (g_buttons[row] != NULL) {
      if (visible) {
        const int index = g_visible_indices[view_index];
        pax_list_label(visible_names[row], sizeof(visible_names[row]), display_name_for(index), g_hide_pax_extension && !g_titles[index][0]);
        lv_obj_clear_flag(g_buttons[row], LV_OBJ_FLAG_HIDDEN);
        update_list_row_text(row, index, visible_names[row]);
        style_button(g_buttons[row], view_index == selected);
      } else {
        lv_obj_add_flag(g_buttons[row], LV_OBJ_FLAG_HIDDEN);
      }
    }
  }
  if (g_count_label != NULL)
    label_number_changed(g_count_label,g_view_count,g_catalog_limited ? "+ ITEMS":" ITEMS");
  if (g_archive_status_label != NULL)
    label_text_changed(g_archive_status_label, g_archive_status);
  if (g_archive_progress != NULL) {
    const int percent = g_install_total == 0 ? 0 :
        (int)(((uint64_t)g_install_done * 100U) / g_install_total);
    lv_bar_set_value(g_archive_progress, percent > 100 ? 100 : percent, LV_ANIM_OFF);
  }
  if (g_empty_label != NULL) {
    if (g_view_count > 0) lv_obj_add_flag(g_empty_label, LV_OBJ_FLAG_HIDDEN);
    else {
      const char *message = g_catalog_loading ? "LOADING APPS... YOU CAN SWITCH SOURCES" : g_catalog_failed ? (g_source==SOURCE_NETWORK ? "PAX SUPPLY UNAVAILABLE - START SERVER OR CHECK URL" : "SEARCH FAILED - CHECK STATUS OR REFRESH") :
          (g_favorites_mode ? "NO FAVORITES YET - STAR A FILE, FOLDER OR ZIP TO SAVE IT" :
           (g_search_text[0] != '\0' ? "NO SEARCH MATCHES" : "NO APPS FOUND"));
      label_text_changed(g_empty_label, message);
      lv_obj_clear_flag(g_empty_label, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (g_volume_slider != NULL) {
    lv_slider_set_value(g_volume_slider, g_volume_level, LV_ANIM_OFF);
    if (g_volume_value != NULL) label_number_changed(g_volume_value,g_volume_level,"%");
    lv_obj_set_style_border_color(g_volume_slider,
        lv_color_hex(g_settings_focus == 0 ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_width(g_volume_slider, g_settings_focus == 0 ? 2 : 1, LV_PART_MAIN);
  }
  if (g_brightness_slider != NULL) {
    lv_slider_set_value(g_brightness_slider, g_brightness_level, LV_ANIM_OFF);
    if (g_brightness_value != NULL) label_number_changed(g_brightness_value,g_brightness_level,"%");
    lv_obj_set_style_border_color(g_brightness_slider,
        lv_color_hex(g_settings_focus == 1 ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_width(g_brightness_slider, g_settings_focus == 1 ? 2 : 1, LV_PART_MAIN);
  }
  for (int i = 0; i < SETTINGS_FOCUS_COUNT; i++) {
    if (g_settings_focus_widgets[i] == NULL) continue;
    const bool focused = i == g_settings_focus;
    if (g_settings_focus_widgets[i] == g_volume_slider ||
        g_settings_focus_widgets[i] == g_brightness_slider) {
      lv_obj_set_style_border_color(g_settings_focus_widgets[i],
                                    lv_color_hex(focused ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
      lv_obj_set_style_border_width(g_settings_focus_widgets[i], focused ? 2 : 1, LV_PART_MAIN);
    } else if (g_settings_focus_widgets[i] == g_background_dropdown) {
      lv_obj_set_style_border_color(g_background_dropdown,
                                    lv_color_hex(focused ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
      lv_obj_set_style_border_width(g_background_dropdown, focused ? 2 : 1, LV_PART_MAIN);
    } else {
      style_button(g_settings_focus_widgets[i], focused);
    }
  }
  if (g_settings_back_button != NULL)
    style_button(g_settings_back_button, g_settings_focus == 21);
  if (g_app_details_switch != NULL) {
    if (g_app_details_enabled) lv_obj_add_state(g_app_details_switch, LV_STATE_CHECKED);
    else lv_obj_clear_state(g_app_details_switch, LV_STATE_CHECKED);
    lv_obj_set_style_border_color(g_app_details_switch,
        lv_color_hex(g_settings_focus == 20 ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
  }
  for(int option=0;option<2;option++)if(g_list_switches[option]){
    if(option==0 ? g_hide_pax_extension : g_list_file_details)lv_obj_add_state(g_list_switches[option],LV_STATE_CHECKED);
    else lv_obj_clear_state(g_list_switches[option],LV_STATE_CHECKED);
    lv_obj_set_style_border_color(g_list_switches[option],lv_color_hex(g_settings_focus==22+option ? COL_ACCENT : COL_MUTED),LV_PART_MAIN);
  }
  if(g_theme_value_label)label_text_changed(g_theme_value_label,g_theme.name);
  if(g_size_value_label)label_text_changed(g_size_value_label,pax_size_unit_name(g_size_unit));
  if(g_sort_value_label)label_text_changed(g_sort_value_label,pax_sort_name(g_sort_mode));
  if (g_auto_brightness_button != NULL) {
    style_button(g_auto_brightness_button, g_settings_focus == 2);
    if (g_auto_brightness_state_label != NULL)
      label_text_changed(g_auto_brightness_state_label, g_auto_brightness_enabled ? "ON" : "OFF");
  }
  if (g_background_dropdown != NULL) {
    lv_obj_set_style_border_color(g_background_dropdown,
        lv_color_hex(g_settings_focus == 3 ? COL_ACCENT : COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_width(g_background_dropdown, g_settings_focus == 3 ? 2 : 1, LV_PART_MAIN);
    if (g_background_value_label != NULL) {
      lv_label_set_long_mode(g_background_value_label,
          g_settings_focus == 3 ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_CLIP);
      if (g_background_index >= 0 && g_background_index < g_background_count) {
        const char *name = g_background_paths[g_background_index];
        for (const char *p = name; *p != '\0'; p++) if (*p == '/') name = p + 1;
        label_text_changed(g_background_value_label, name);
      } else {
        label_text_changed(g_background_value_label, "None");
      }
    }
  }
  if(g_archive_collection_value_label){
    lv_label_set_text_fmt(g_archive_collection_value_label,"Collection: %s",g_archive_collection);
  }
  if (g_archive_collection_button != NULL)
    style_button(g_archive_collection_button, g_settings_focus == 4);
  if (g_archive_startup_value_label != NULL) {
    lv_label_set_text_fmt(g_archive_startup_value_label,"Startup listing: %s",
                          g_archive_startup_url[0] ? g_archive_startup_url : "Off");
  }
  if (g_settings_focus_widgets[40] != NULL)
    style_button(g_settings_focus_widgets[40], g_settings_focus == 40);
  if (g_archive_email_value_label != NULL)
    lv_label_set_text_fmt(g_archive_email_value_label,"Archive email: %s",
                          g_archive_email[0] ? g_archive_email : "Not set");
  if (g_archive_password_value_label != NULL)
    lv_label_set_text_fmt(g_archive_password_value_label,"Archive password: %s",
                          g_archive_password[0] ? "********" : "Not set");
  update_archive_s3_credential_display();
  if (g_archive_s3_status_label != NULL) {
    label_text_changed(g_archive_s3_status_label, g_archive_s3_status);
    const uint32_t status_color = has_prefix(g_archive_s3_status, "S3 keys verified") ? COL_OK :
        (has_prefix(g_archive_s3_status, "S3 key check was not accepted") ||
         has_prefix(g_archive_s3_status, "S3 keys rejected") ? COL_ERROR : COL_MUTED);
    lv_obj_set_style_text_color(g_archive_s3_status_label, lv_color_hex(status_color), LV_PART_MAIN);
  }
  if (g_archive_auth_status_label != NULL)
    label_text_changed(g_archive_auth_status_label, g_archive_auth_status);
  if (g_archive_login_button != NULL) {
    style_button(g_archive_login_button, g_settings_focus == 7);
    if (g_archive_login_button_label != NULL)
      label_text_changed(g_archive_login_button_label, g_archive_authenticated ? "SIGN OUT" : "SIGN IN");
  }
  for(int i=0;i<4;i++)if(g_network_extra_labels[i]){
    char supply_value[PATH_BYTES+16];
    lv_snprintf(supply_value,sizeof(supply_value),g_network_auto ? "AUTO: %s" : "%s",g_network_url[0] ? g_network_url : "Open LAN to find server");
    const char *value=i==0 ? supply_value : i==1 ? g_wifi_ssid : i==2 ? (g_wifi_password_changed ? (g_wifi_password[0] ? "******** (staged)" : "Open network (staged)") : (g_wifi_available ? (g_wifi_status.password_set ? "******** (unchanged)" : "Open network") : "Firmware update needed")) : (!g_wifi_available ? "FIRMWARE UPDATE NEEDED" : g_wifi_status.status==1 ? "CONNECTING..." : g_wifi_status.status==-1 ? "FAILED; RESTORING WORKING WI-FI" : g_wifi_status.status==-2 ? "NOT CONNECTED; CHECK NAME/PASSWORD, THEN RETRY" : "APPLY WI-FI");
    label_text_changed(g_network_extra_labels[i],value);
  }
  if (g_network_dhcp_label != NULL)
    label_text_changed(g_network_dhcp_label, g_network_config.dhcp_enabled ? "ON" : "OFF");
  if (g_network_status_label != NULL) {
    char network_summary[128] = "Wi-Fi status unavailable";
    const papp_if_net_t *native_net = papp_net();
    if (native_net != NULL && native_net->info != NULL) {
      papp_net_info_t info = {0};
      native_net->info(&info);
      if (info.state == PAPP_NET_CONNECTED) {
        char address[20];
        lv_snprintf(address, sizeof(address), "%u.%u.%u.%u",
                    info.ip[0], info.ip[1], info.ip[2], info.ip[3]);
        lv_snprintf(network_summary, sizeof(network_summary), "Connected to %s  |  %s",
                    info.ssid[0] ? info.ssid : "Wi-Fi", address);
      } else if (info.state == PAPP_NET_CONNECTING) {
        copy_text(network_summary, sizeof(network_summary), "Wi-Fi connecting…");
      } else {
        copy_text(network_summary, sizeof(network_summary), "Wi-Fi disconnected — configure in P4 Launcher");
      }
    }
    label_text_changed(g_network_status_label, network_summary);
  }
  uint32_t network_values[4] = {g_network_config.ipv4, g_network_config.netmask,
                                g_network_config.gateway, g_network_config.dns};
  for (int i = 0; i < 4; i++) {
    if (g_network_value_labels[i] == NULL) continue;
    char address[20];
    ipv4_to_text(network_values[i], address, sizeof(address));
    label_text_changed(g_network_value_labels[i], address);
  }
  const int mutation_focus[]={28};
  for(size_t k=0;k<sizeof(mutation_focus)/sizeof(mutation_focus[0]);k++){
    int focus=mutation_focus[k];
    if(focus<SETTINGS_FOCUS_COUNT && g_settings_focus_widgets[focus]){
      if(mutations_busy())lv_obj_add_state(g_settings_focus_widgets[focus],LV_STATE_DISABLED);
      else lv_obj_clear_state(g_settings_focus_widgets[focus],LV_STATE_DISABLED);
    }
  }
  if(g_network_apply_button){
    if(g_settings_scan_busy || g_settings_scan_pending || mutations_busy())lv_obj_add_state(g_network_apply_button,LV_STATE_DISABLED);
    else lv_obj_clear_state(g_network_apply_button,LV_STATE_DISABLED);
  }
  for (int i = 0; i < PAX_STORAGE_COUNT; i++) {
    if(g_storage_buttons[i]){
      if(g_settings_scan_busy || g_settings_scan_pending || mutations_busy())lv_obj_add_state(g_storage_buttons[i],LV_STATE_DISABLED);
      else lv_obj_clear_state(g_storage_buttons[i],LV_STATE_DISABLED);
    }
    if (g_storage_status_labels[i] != NULL) {
      char summary[120];
      format_storage_status(i, summary, sizeof(summary));
      label_text_changed(g_storage_status_labels[i], summary);
    }
    if (g_storage_button_labels[i] != NULL)
      label_text_changed(g_storage_button_labels[i],
          g_storage_status[i].mounted ? "EJECT" : "MOUNT");
  }
  if (g_settings_message_label != NULL)
    label_text_changed(g_settings_message_label, g_settings_message);
  if (g_settings_mode) {
    lv_obj_t *focused = g_settings_focus >= 0 && g_settings_focus < SETTINGS_FOCUS_COUNT ?
                        g_settings_focus_widgets[g_settings_focus] : NULL;
    if (focused != NULL && g_last_settings_focus!=g_settings_focus){lv_obj_scroll_to_view(focused, LV_ANIM_OFF);g_last_settings_focus=g_settings_focus;}
  }
  return 0;
}

static void list_scrollbar_event(lv_event_t *event)
{
  const lv_event_code_t code = lv_event_get_code(event);
  lv_indev_t *indev = lv_indev_active();
  if ((code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) ||
      indev == NULL || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER ||
      g_view_count <= VISIBLE_ROWS) return;
  lv_point_t point;
  lv_area_t area;
  lv_indev_get_point(indev, &point);
  lv_obj_get_coords(g_list_scrollbar, &area);
  const int height = list_scrollbar_thumb_height();
  const int travel = g_list_scrollbar_height - height;
  if (travel <= 0) return;
  int offset = point.y - area.y1 - height / 2;
  if (offset < 0) offset = 0;
  if (offset > travel) offset = travel;
  const int max_first = g_view_count - VISIBLE_ROWS;
  const int first = (offset * max_first + travel / 2) / travel;
  if (first == g_first_visible) return;
  g_first_visible = first;
  if (g_selected < first) g_selected = first;
  if (g_selected >= first + VISIBLE_ROWS) g_selected = first + VISIBLE_ROWS - 1;
  g_toolbar_focus = -1;
  (void)update_selection_on_host(NULL);
}

static void list_touch_event(lv_event_t *event)
{
  const lv_event_code_t code = lv_event_get_code(event);
  lv_indev_t *indev = lv_indev_active();
  if (code == LV_EVENT_PRESSED) {
    g_list_touch_tracking = indev != NULL &&
                            lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER;
    g_list_touch_swiped = false;
    g_list_touch_scroll_accum = 0;
    if (g_list_touch_tracking) {
      lv_indev_get_point(indev, &g_list_touch_start);
      g_list_touch_last = g_list_touch_start;
    }
    return;
  }
  if (code == LV_EVENT_RELEASED) {
    g_list_touch_tracking = false;
    return;
  }
  if (code != LV_EVENT_PRESSING || !g_list_touch_tracking ||
      indev == NULL || g_view_count <= VISIBLE_ROWS)
    return;

  lv_point_t point;
  lv_indev_get_point(indev, &point);
  const int total_dx = point.x - g_list_touch_start.x;
  const int total_dy = point.y - g_list_touch_start.y;
  if (abs_int(total_dy) <= abs_int(total_dx)) return;

  g_list_touch_scroll_accum += point.y - g_list_touch_last.y;
  g_list_touch_last = point;
  /* Advance one virtual row per row-height of finger travel. The former
   * fixed 32 px threshold plus LVGL's page gesture caused a single drag to
   * jump five entries (and sometimes applied both handlers). */
  const int row_step = g_list_touch_row_step > 0 ? g_list_touch_row_step : ui_px(48);
  if (abs_int(g_list_touch_scroll_accum) < row_step) return;

  int steps = abs_int(g_list_touch_scroll_accum) / row_step;
  const int direction = g_list_touch_scroll_accum < 0 ? 1 : -1;
  g_list_touch_scroll_accum += direction * steps * row_step;
  /* Even a drag at either end of the list is a scroll gesture, not a tap
   * that should accidentally launch the row when the finger is released. */
  g_list_touch_swiped = true;
  const int old_selected = g_selected;
  const int old_first = g_first_visible;
  const int max_first = g_view_count > VISIBLE_ROWS ?
                        g_view_count - VISIBLE_ROWS : 0;
  g_selected += direction * steps;
  if (g_selected < 0) g_selected = 0;
  if (g_selected >= g_view_count) g_selected = g_view_count - 1;
  g_first_visible += direction * steps;
  if (g_first_visible < 0) g_first_visible = 0;
  if (g_first_visible > max_first) g_first_visible = max_first;
  if (g_selected < g_first_visible)
    g_first_visible = g_selected;
  else if (g_selected >= g_first_visible + VISIBLE_ROWS)
    g_first_visible = g_selected - VISIBLE_ROWS + 1;
  if (g_first_visible > max_first) g_first_visible = max_first;
  if (g_selected == old_selected && g_first_visible == old_first) return;
  if (g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui list touch drag: %d->%d first=%d/%d\n",
                      old_selected, g_selected, g_first_visible, g_view_count);
  (void)update_selection_on_host(NULL);
}
