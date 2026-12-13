/* Internet Archive app: UI pump, teardown, gamepad and USB keyboard input.
 * Part of ui/main.c (included there, one translation unit). */

static int pump_ui_on_host(void *arg)
{
  (void)arg;
  if (g_display == NULL) return -1;
  uint64_t start=timing_now();
  tooltip_poll();
  g_next_handler_ms = lv_timer_handler();
  timing_record(&g_pump_time,timing_now()-start);
  if (g_next_handler_ms > 20) g_next_handler_ms = 20;
  if (g_next_handler_ms == 0) g_next_handler_ms = 1;
  return 0;
}

static lv_obj_t *settings_text(lv_obj_t *parent, const char *text, int x, int y,
                               int width, const lv_font_t *font, bool muted)
{
  lv_obj_t *label = lv_label_create(parent);
  lv_label_set_text(label, text);
  lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(label, width);
  lv_obj_set_height(label, ui_px(18));
  lv_obj_set_style_text_color(label, lv_color_hex(muted ? COL_MUTED : COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
  lv_obj_align(label, LV_ALIGN_TOP_LEFT, x, y + (ui_px(22) - ui_px(18)) / 2);
  return label;
}

static lv_obj_t *settings_button(lv_obj_t *parent, int focus, int x, int y,
                                 int width, int height, int action)
{
  lv_obj_t *button = lv_button_create(parent);
  lv_obj_set_size(button, width, height);
  lv_obj_set_pos(button, x, y + (ui_px(22) - height) / 2);
  lv_obj_set_style_pad_hor(button, ui_px(5), LV_PART_MAIN);
  style_button(button, g_settings_focus == focus);
  lv_obj_add_event_cb(button, toolbar_button_event, LV_EVENT_CLICKED,
                      (void *)(intptr_t)action);
  lv_obj_add_event_cb(button, settings_focus_event, LV_EVENT_PRESSED,
                      (void *)(intptr_t)focus);
  if (focus >= 0 && focus < SETTINGS_FOCUS_COUNT) g_settings_focus_widgets[focus] = button;
  return button;
}

static int teardown_ui_on_host(void *arg)
{
  controller_close();
  (void)arg;
  tooltip_reset();g_tooltips_value=NULL;
  if (g_indev != NULL) {
    lv_indev_delete(g_indev);
    g_indev = NULL;
  }
  if (g_mouse_indev != NULL) {
    lv_indev_delete(g_mouse_indev);
    g_mouse_indev = NULL;
  }
  g_mouse_cursor = NULL;g_background_widget=NULL;g_work_label=NULL;
  if (g_display != NULL) {
    lv_display_delete(g_display);
    g_display = NULL;
  }
  g_count_label = NULL;
  g_list = NULL;
  g_list_scrollbar = NULL;
  g_list_scrollbar_thumb = NULL;
  g_settings_panel = NULL;
  g_detail_info_view = NULL;
  __atomic_store_n(&g_mouse_wheel_pending, 0, __ATOMIC_RELAXED);
  g_empty_label = NULL;
  g_detail_status_label = NULL;
  g_detail_version_label = NULL;
  g_detail_progress = NULL;
  g_search_area = NULL;
  g_keyboard = NULL;g_footer_label=NULL;
  g_volume_slider = NULL;
  g_brightness_slider = NULL;
  g_volume_value = NULL;
  g_brightness_value = NULL;
  g_settings_back_button = NULL;
  g_app_details_switch = NULL;
  g_list_switches[0]=g_list_switches[1]=NULL;
  g_theme_value_label=NULL;
  g_sort_value_label=NULL;g_size_value_label=NULL;
  g_auto_brightness_button = NULL;
  g_archive_collection_button = NULL;
  g_archive_startup_value_label = NULL;
  g_background_button = NULL;
  g_background_dropdown = NULL;
  g_wifi_dropdown = NULL;g_wifi_scan_message_label=NULL;
  g_network_status_label = NULL;
  g_network_dhcp_button = NULL;
  g_network_dhcp_label = NULL;
  g_network_apply_button = NULL;
  for(int i=0;i<4;i++){g_network_extra_labels[i]=NULL;}
  g_settings_message_label = NULL;
  for (int i = 0; i < SETTINGS_FOCUS_COUNT; i++) g_settings_focus_widgets[i] = NULL;
  for (int i = 0; i < 4; i++) g_network_value_labels[i] = NULL;
  for (int i = 0; i < PAX_STORAGE_COUNT; i++) {
    g_storage_status_labels[i] = NULL;
    g_storage_buttons[i] = NULL;
    g_storage_button_labels[i] = NULL;
  }
  g_status_clock_icon = NULL;
  g_status_clock = NULL;
  g_status_network_icon = NULL;
  g_status_battery_icon = NULL;
  g_status_battery_level = NULL;
  g_archive_status_label = NULL;
  g_archive_progress = NULL;
  g_archive_download_dialog = NULL;
  g_archive_download_name_label = NULL;
  g_archive_download_info_label = NULL;
  g_archive_download_path_label = NULL;
  g_archive_download_progress = NULL;
  for (int i = 0; i < DETAIL_ACTION_COUNT; i++) {
    g_detail_buttons[i] = NULL;
    g_detail_button_labels[i] = NULL;
  }
  for (int i = 0; i < ROM_PICKER_VISIBLE_ROWS; i++) {
    g_rom_picker_rows[i] = NULL;
    g_rom_picker_row_labels[i] = NULL;
  }
  g_rom_picker_status = NULL;
  for (int i = 0; i < MAX_DETAIL_FILES; i++) g_detail_file_state_labels[i] = NULL;
  for (int row = 0; row < VISIBLE_ROWS; row++) {
    g_buttons[row] = NULL;
    g_labels[row] = NULL;
    g_list_detail_labels[row] = NULL;
  }
  lv_deinit();
  return 0;
}

static bool poll_controller(void)
{
  pax_gamepad_state_t pad;
  g_svc->input_gamepad_read(&pad);
  const bool up = pad.values[PAX_INPUT_UP] != 0 || g_keyboard_nav_down[0] ||
                  g_keyboard_nav_pending[0];
  const bool right = pad.values[PAX_INPUT_RIGHT] != 0 || g_keyboard_nav_down[1] ||
                     g_keyboard_nav_pending[1];
  const bool down = pad.values[PAX_INPUT_DOWN] != 0 || g_keyboard_nav_down[2] ||
                    g_keyboard_nav_pending[2];
  const bool left = pad.values[PAX_INPUT_LEFT] != 0 || g_keyboard_nav_down[3] ||
                    g_keyboard_nav_pending[3];
  const bool a = pad.values[PAX_INPUT_A] != 0 || g_keyboard_enter_down ||
                 g_keyboard_enter_pending;
  const bool b = pad.values[PAX_INPUT_B] != 0;
  const bool x = pad.values[PAX_INPUT_X] != 0;
  const bool y = pad.values[PAX_INPUT_Y] != 0;
  const bool select = pad.values[PAX_INPUT_SELECT] != 0;
  /* USB Enter is also exposed as gamepad Start by the shared input layer.
   * In this UI, treat it only as the standard focused-item accept key. */
  const bool start = pad.values[PAX_INPUT_START] != 0 &&
                     !g_keyboard_enter_down && !g_keyboard_enter_pending;
  const bool l = pad.values[PAX_INPUT_L] != 0;
  const bool r = pad.values[PAX_INPUT_R] != 0;
  const bool l3 = g_svc->input_l3_read != NULL && g_svc->input_l3_read() != 0;
  const uint32_t now_ms = (uint32_t)(g_svc->get_time_us() / 1000U);
  const bool up_pressed = pax_input_repeat_step(&g_nav_repeat[0], up, now_ms);
  const bool right_pressed = pax_input_repeat_step(&g_nav_repeat[1], right, now_ms);
  const bool down_pressed = pax_input_repeat_step(&g_nav_repeat[2], down, now_ms);
  const bool left_pressed = pax_input_repeat_step(&g_nav_repeat[3], left, now_ms);
  const bool page_up_pressed = pax_input_repeat_step(&g_nav_repeat[4], l, now_ms);
  const bool page_down_pressed = pax_input_repeat_step(&g_nav_repeat[5], r, now_ms);
  for (int i = 0; i < 4; i++) g_keyboard_nav_pending[i] = false;
  g_keyboard_enter_pending = false;
  bool changed = false;
  const int previous_action=g_open_index;
  const bool toolbar_was_active = g_toolbar_focus >= 0;
  if(controller_root){
    for(int i=0;i<PAX_INPUT_MAX;i++)g_pad_last[i]=pad.values[i]!=0;
    return false;
  }
  if (g_archive_queue_open) {
    const bool queue_popup_was_open = g_archive_queue_action_open;
    if (g_archive_queue_action_open) {
      if (left_pressed && g_archive_queue_action_focus > 0) {
        g_archive_queue_action_focus--;
        changed = true;
      } else if (right_pressed && g_archive_queue_action_focus < 2) {
        g_archive_queue_action_focus++;
        changed = true;
      } else if (up_pressed && g_archive_queue_action_focus != 0) {
        g_archive_queue_action_focus = 0;
        changed = true;
      } else if (down_pressed && g_archive_queue_action_focus != 2) {
        g_archive_queue_action_focus = 2;
        changed = true;
      }
      if (a && !g_pad_last[PAX_INPUT_A]) {
        if (g_archive_queue_action_focus == 0)
          g_open_index = ARCHIVE_ACTION_QUEUE_PLAY;
        else if (g_archive_queue_action_focus == 1 &&
                 g_archive_queue_selected >= 0 &&
                 g_archive_queue_selected < g_archive_queue_count &&
                 g_archive_queue[g_archive_queue_selected].state != 1)
          g_open_index = ARCHIVE_ACTION_QUEUE_REMOVE;
        g_archive_queue_action_open = false;
        if (g_archive_queue_action_overlay != NULL)
          lv_obj_add_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
        changed = true;
      }
      if (b && !g_pad_last[PAX_INPUT_B]) {
        g_archive_queue_action_open = false;
        if (g_archive_queue_action_overlay != NULL)
          lv_obj_add_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
        changed = true;
      }
    } else if (g_archive_queue_focus == 0) {
      if (right_pressed) {
        g_archive_queue_focus = 1;
        changed = true;
      } else if (left_pressed) {
        g_archive_queue_focus = 5;
        changed = true;
      } else if (up_pressed && g_archive_queue_selected > 0) {
        g_archive_queue_selected--;
        changed = true;
      } else if (down_pressed && g_archive_queue_selected + 1 < g_archive_queue_count) {
        g_archive_queue_selected++;
        changed = true;
      } else if (down_pressed) {
        g_archive_queue_focus = 1;
        changed = true;
      }
      if (a && !g_pad_last[PAX_INPUT_A]) {
        if (g_archive_queue_selected >= 0 && g_archive_queue_selected < g_archive_queue_count) {
          g_archive_queue_action_open = true;
          g_archive_queue_action_focus = 0;
          changed = true;
        }
      }
      if (x && !g_pad_last[PAX_INPUT_X]) {
        archive_queue_compact_finished();
        (void)archive_queue_save();
        changed = true;
      }
    } else {
      if (up_pressed) {
        g_archive_queue_focus = 0;
        changed = true;
      } else if (left_pressed && g_archive_queue_focus > 1) {
        g_archive_queue_focus--;
        changed = true;
      } else if ((right_pressed || down_pressed) && g_archive_queue_focus < 5) {
        g_archive_queue_focus++;
        changed = true;
      }
      if (a && !g_pad_last[PAX_INPUT_A]) {
        if (g_archive_queue_focus == 1) archive_queue_remove_selected();
        else if (g_archive_queue_focus == 2) {
          if (archive_queue_prepare_play_selected()) g_open_index = ARCHIVE_ACTION_PLAY;
        } else if (g_archive_queue_focus == 3) {
          g_archive_queue_paused = !g_archive_queue_paused;
          (void)archive_queue_save();
          if (!g_archive_queue_paused) (void)archive_queue_start_next();
        } else if (g_archive_queue_focus == 4) {
          archive_queue_compact_finished();
          (void)archive_queue_save();
        } else if (g_archive_queue_focus == 5) g_open_index = ARCHIVE_ACTION_QUEUE_CLOSE;
        changed = true;
      }
      if (x && !g_pad_last[PAX_INPUT_X]) {
        archive_queue_compact_finished();
        (void)archive_queue_save();
        changed = true;
      }
    }
    if (!queue_popup_was_open && b && !g_pad_last[PAX_INPUT_B]) {
      g_open_index = ARCHIVE_ACTION_QUEUE_CLOSE;
      changed = true;
    }
    if (changed || g_open_index != previous_action)
      (void)g_svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
  } else if(g_settings_mode && g_wifi_dropdown_open && !g_keyboard_open){
    int count=(g_wifi_scan.state==2 ? (int)g_wifi_scan.count : 0)+2;
    if(up_pressed || down_pressed){g_wifi_choice=(g_wifi_choice+count+(up_pressed ? -1 : 1))%count;changed=true;}
    if(a && !g_pad_last[PAX_INPUT_A]){g_wifi_dropdown_open=false;g_open_index=wifi_choice_action();}
    if((b && !g_pad_last[PAX_INPUT_B]) || (x && !g_pad_last[PAX_INPUT_X]) || l3){g_wifi_dropdown_open=false;changed=true;}
    if(changed || !g_wifi_dropdown_open)(void)g_svc->ui_call_sync(wifi_dropdown_state_on_host,NULL,1000);
  }else if (g_rom_picker_active) {
    if (!g_rom_prepare_busy && up_pressed && g_rom_picker_count > 0) {
      g_rom_picker_selected = (g_rom_picker_selected + g_rom_picker_count - 1) % g_rom_picker_count;
      changed = true;
    } else if (!g_rom_prepare_busy && down_pressed && g_rom_picker_count > 0) {
      g_rom_picker_selected = (g_rom_picker_selected + 1) % g_rom_picker_count;
      changed = true;
    }
    if (changed) {
      if (g_rom_picker_selected < g_rom_picker_first)
        g_rom_picker_first = g_rom_picker_selected;
      else if (g_rom_picker_selected >= g_rom_picker_first + g_rom_picker_rows_shown)
        g_rom_picker_first = g_rom_picker_selected - g_rom_picker_rows_shown + 1;
      (void)g_svc->ui_call_sync(update_rom_picker_on_host, NULL, 1000);
    }
    if (!g_rom_prepare_busy && a && !g_pad_last[PAX_INPUT_A] && g_rom_picker_count > 0) g_open_index = -60;
    if ((b && !g_pad_last[PAX_INPUT_B]) || (x && !g_pad_last[PAX_INPUT_X]) || l3)
      g_open_index = -61;
  } else if (g_detail_index >= 0) {
    if (g_toolbar_focus >= 0 && g_toolbar_focus < SOURCE_COUNT) {
      if (left_pressed) {
        g_toolbar_focus = (g_toolbar_focus + SOURCE_COUNT - 1) % SOURCE_COUNT;
        changed = true;
      } else if (right_pressed) {
        g_toolbar_focus = (g_toolbar_focus + 1) % SOURCE_COUNT;
        changed = true;
      }
      if ((down_pressed) || (b && !g_pad_last[PAX_INPUT_B])) {
        g_toolbar_focus = -1;
        changed = true;
      }
      if (a && !g_pad_last[PAX_INPUT_A]) select_source(g_toolbar_focus);
    } else {
      const char *detail_direction = NULL;
      if (up_pressed) detail_direction = "up";
      else if (down_pressed) detail_direction = "down";
      else if (left_pressed) detail_direction = "left";
      else if (right_pressed) detail_direction = "right";
      if (up_pressed) {
        if (g_detail_focus > 0) {
          g_detail_focus--;
          changed = true;
        } else {
          g_toolbar_focus = g_source;
          changed = true;
        }
      } else if (down_pressed) {
        if (g_detail_focus + 1 < g_detail_action_count) {
          g_detail_focus++;
          changed = true;
        }
      }
      if (detail_direction != NULL && g_svc->log_printf != NULL)
        g_svc->log_printf("launcher_ui detail dpad=%s action=%d/%d%s\n",
                          detail_direction, g_detail_focus + 1, g_detail_action_count,
                          (strcmp(detail_direction, "left") == 0 ||
                           strcmp(detail_direction, "right") == 0) ? " (horizontal ignored)" : "");
      if (page_up_pressed)
        (void)g_svc->ui_call_sync(detail_scroll_on_host, (void *)(intptr_t)-4, 1000);
      else if (page_down_pressed)
        (void)g_svc->ui_call_sync(detail_scroll_on_host, (void *)(intptr_t)4, 1000);
      if (a && !g_pad_last[PAX_INPUT_A] && (!mutations_busy() || g_detail_focus==g_detail_action_count-1)) g_open_index = g_detail_focus;
      if (b && !g_pad_last[PAX_INPUT_B]) g_open_index = g_detail_action_count - 1;
    }
    if ((x && !g_pad_last[PAX_INPUT_X]) || l3) g_open_index = -2;
  } else if (g_settings_mode && !g_keyboard_open) {
    if (page_up_pressed) {
      if (g_settings_focus == 3 && g_background_dropdown_open) {
        const int option_count = g_background_count + 1;
        const int jump = VISIBLE_ROWS % option_count;
        g_background_choice = (g_background_choice + option_count - jump) % option_count;
        (void)g_svc->ui_call_sync(background_dropdown_choice_on_host,
                                  (void *)(intptr_t)g_background_choice, 1000);
      } else {
        g_settings_focus = settings_focus_step(g_settings_focus, -VISIBLE_ROWS);
      }
      changed = true;
    } else if (page_down_pressed) {
      if (g_settings_focus == 3 && g_background_dropdown_open) {
        const int option_count = g_background_count + 1;
        g_background_choice = (g_background_choice + 5) % option_count;
        (void)g_svc->ui_call_sync(background_dropdown_choice_on_host,
                                  (void *)(intptr_t)g_background_choice, 1000);
      } else {
        g_settings_focus = settings_focus_step(g_settings_focus, VISIBLE_ROWS);
      }
      changed = true;
    }
    if (up_pressed) {
      if (g_settings_focus == 3 && g_background_dropdown_open) {
        const int option_count = g_background_count + 1;
        g_background_choice = (g_background_choice + option_count - 1) % option_count;
        (void)g_svc->ui_call_sync(background_dropdown_choice_on_host,
                                  (void *)(intptr_t)g_background_choice, 1000);
        changed = true;
      } else {
        g_settings_focus = settings_focus_step(g_settings_focus, -1);
        changed = true;
      }
    } else if (down_pressed) {
      if (g_settings_focus == 3 && g_background_dropdown_open) {
        const int option_count = g_background_count + 1;
        g_background_choice = (g_background_choice + 1) % option_count;
        (void)g_svc->ui_call_sync(background_dropdown_choice_on_host,
                                  (void *)(intptr_t)g_background_choice, 1000);
        changed = true;
      } else {
        g_settings_focus = settings_focus_step(g_settings_focus, 1);
        changed = true;
      }
    }
    const int direction = (right_pressed) ? 1 :
                          ((left_pressed) ? -1 : 0);
    if (direction != 0 && g_settings_focus == 0) {
    } else if (direction != 0 && g_settings_focus == 1) {
    } else if (direction != 0 && g_settings_focus == 2) {
      set_auto_brightness(direction > 0);
      changed = true;
    } else if (direction != 0 && g_settings_focus == 12) {
      g_network_config.dhcp_enabled = direction > 0;g_network_config_dirty=true;
      copy_text(g_settings_message, sizeof(g_settings_message), "DHCP mode staged; select APPLY NETWORK");
      changed = true;
    }
    if(a && !g_pad_last[PAX_INPUT_A] && g_settings_focus==36){
      g_wifi_dropdown_open=true;g_wifi_choice=0;
      (void)g_svc->ui_call_sync(wifi_dropdown_state_on_host,NULL,1000);
      if(g_wifi_scan.state==0)g_open_index=-80;
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 2) {
      toggle_auto_brightness();
      changed = true;
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 3) {
      if (g_background_dropdown_open) {
        g_background_index = g_background_choice - 1;
        g_background_dropdown_open = false;
        g_open_index = -10;
      } else {
        g_background_choice = g_background_index + 1;
        g_background_dropdown_open = true;
        g_open_index = -17;
      }
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 0) g_open_index = -86;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 1) g_open_index = -85;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 22) {
      g_archive_s3_access_revealed = !g_archive_s3_access_revealed;
      changed = true;
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 23) {
      g_archive_s3_secret_revealed = !g_archive_s3_secret_revealed;
      changed = true;
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 4) g_open_index = -13;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 40) g_open_index = -84;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 5) g_open_index = -40;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 6) g_open_index = -41;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 7) g_open_index = -42;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 8) g_open_index = -44;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 9) g_open_index = -45;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 10) g_open_index = -46;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 11) g_open_index = -47;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 12) {
      g_network_config.dhcp_enabled = !g_network_config.dhcp_enabled;g_network_config_dirty=true;
      copy_text(g_settings_message, sizeof(g_settings_message), "DHCP mode staged; select APPLY NETWORK");
      changed = true;
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus >= 13 && g_settings_focus <= 16)
      g_open_index = -30 - (g_settings_focus - 13);
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus>=25 && g_settings_focus<=28)g_open_index=-62-(g_settings_focus-25);
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 17 && !g_settings_scan_busy && !g_settings_scan_pending && !mutations_busy()) g_open_index = -35;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 18 && !g_settings_scan_busy && !g_settings_scan_pending && !mutations_busy()) g_open_index = -36;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 19 && !g_settings_scan_busy && !g_settings_scan_pending && !mutations_busy()) g_open_index = -37;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 20) {
      g_app_details_enabled = !g_app_details_enabled;
      g_open_index = -43;
    }
    if(g_settings_focus==30 && ((left && !g_pad_last[PAX_INPUT_LEFT]) || (right && !g_pad_last[PAX_INPUT_RIGHT]) || (a && !g_pad_last[PAX_INPUT_A]))){
      g_size_direction=left ? -1 : 1;g_open_index=-68;
    }
    if(g_settings_focus==29 && ((left && !g_pad_last[PAX_INPUT_LEFT]) || (right && !g_pad_last[PAX_INPUT_RIGHT]) || (a && !g_pad_last[PAX_INPUT_A]))){
      g_sort_direction=left ? -1 : 1;g_open_index=-67;
    }
    if(g_settings_focus==24 && ((left && !g_pad_last[PAX_INPUT_LEFT]) || (right && !g_pad_last[PAX_INPUT_RIGHT]) || (a && !g_pad_last[PAX_INPUT_A]))){
      g_theme_direction=left ? -1 : 1;g_open_index=-49;
    }
    if(a && !g_pad_last[PAX_INPUT_A] && (g_settings_focus==22 || g_settings_focus==23)){
      if(g_settings_focus==22)g_hide_pax_extension=!g_hide_pax_extension;
      else g_list_file_details=!g_list_file_details;
      g_open_index=-48;
    }
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 37) g_open_index=-75;
    if (a && !g_pad_last[PAX_INPUT_A] && g_settings_focus == 21) g_open_index = -9;
    if ((b && !g_pad_last[PAX_INPUT_B]) || (x && !g_pad_last[PAX_INPUT_X]) || l3) {
      if (g_background_dropdown_open) {
        g_background_dropdown_open = false;
        g_open_index = -17;
      } else {
        g_open_index = -9;
      }
    }
  } else if (g_keyboard_open) {
    if (left_pressed) { move_keyboard_focus(-1, 0); changed = true; }
    else if (right_pressed) { move_keyboard_focus(1, 0); changed = true; }
    else if (up_pressed) { move_keyboard_focus(0, -1); changed = true; }
    else if (down_pressed) { move_keyboard_focus(0, 1); changed = true; }
    if (a && !g_pad_last[PAX_INPUT_A])
      (void)g_svc->ui_call_sync(keyboard_activate_on_host, NULL, 1000);
    if ((b && !g_pad_last[PAX_INPUT_B]) || (x && !g_pad_last[PAX_INPUT_X]) || l3) {
      g_keyboard_open = false;
      g_open_index = -3;
    }
    if (changed) (void)g_svc->ui_call_sync(keyboard_focus_on_host, NULL, 1000);
  } else if (g_toolbar_focus >= 0) {
    if (left_pressed) {
      g_toolbar_focus = toolbar_focus_step(g_toolbar_focus, -1);
      changed = true;
    } else if (right_pressed) {
      g_toolbar_focus = toolbar_focus_step(g_toolbar_focus, 1);
      changed = true;
    }
    if (down_pressed) {
      g_toolbar_focus = g_toolbar_focus < 6 ? 7 : -1;
      changed = true;
    }
    if (up_pressed && g_toolbar_focus >= 6) {
      g_toolbar_focus = g_toolbar_focus == 6 ? (g_favorites_mode ? 4 : g_source) :
                        ((g_toolbar_focus == 11 || g_toolbar_focus == 12) ? SOURCE_ARCHIVE : 5);
      changed = true;
    }
    if (b && !g_pad_last[PAX_INPUT_B]) {
      g_toolbar_focus = -1;
      changed = true;
    }
    if (a && !g_pad_last[PAX_INPUT_A]) {
      if (g_toolbar_focus < SOURCE_COUNT) {
        if (g_toolbar_focus == SOURCE_ARCHIVE && g_source == SOURCE_ARCHIVE &&
            g_archive_level != ARCHIVE_LEVEL_SEARCH)
          g_open_index = -15;
        else if (g_toolbar_focus == g_source && g_toolbar_focus == SOURCE_ARCHIVE)
          g_open_index = -3;
        else
          select_source(g_toolbar_focus);
      } else if (g_toolbar_focus == 4) g_open_index = -6;
      else if (g_toolbar_focus == 5) g_open_index = -7;
      else if (g_toolbar_focus == 6) g_open_index = -5;
      else if (g_toolbar_focus == 7) g_open_index = -8;
      else if (g_toolbar_focus == 8) g_open_index = -12;
      else if (g_toolbar_focus == 9) g_open_index = -8;
      else if (g_toolbar_focus == 10) g_open_index = -3;
      else if (g_toolbar_focus == 11 && g_source == SOURCE_ARCHIVE &&
               g_archive_level != ARCHIVE_LEVEL_SEARCH) g_open_index = -15;
      else if (g_toolbar_focus == 12 && g_source == SOURCE_ARCHIVE) g_open_index = ARCHIVE_ACTION_QUEUE;
    }
  } else if (g_view_count > 0) {
    if (page_up_pressed) {
      g_selected -= VISIBLE_ROWS;
      if (g_selected < 0) g_selected = 0;
      changed = true;
    } else if (page_down_pressed) {
      g_selected += VISIBLE_ROWS;
      if (g_selected >= g_view_count) g_selected = g_view_count - 1;
      changed = true;
    }
    if (up_pressed && g_selected == 0) {
      g_toolbar_focus = g_favorites_mode ? 4 : g_source;
      changed = true;
    } else if (up_pressed) { g_selected--; changed = true; }
    if (left_pressed) { g_selected--; changed = true; }
    if (down_pressed) { g_selected++; changed = true; }
    if (right_pressed) { g_selected++; changed = true; }
    if (g_selected < 0) g_selected = g_view_count - 1;
    if (g_selected >= g_view_count) g_selected = 0;
    if (g_selected < g_first_visible)
      g_first_visible = g_selected;
    else if (g_selected >= g_first_visible + VISIBLE_ROWS)
      g_first_visible = g_selected - VISIBLE_ROWS + 1;
    const int max_first = g_view_count > VISIBLE_ROWS ? g_view_count - VISIBLE_ROWS : 0;
    if (g_first_visible > max_first) g_first_visible = max_first;
  } else if (up_pressed) {
    /* Empty lists still need a route to sources, settings and search. */
    g_toolbar_focus = g_favorites_mode ? 4 : g_source;
    changed = true;
  } else if (page_up_pressed) {
  } else if (page_down_pressed) {
  }
  if (g_detail_index < 0 && !g_rom_picker_active && !g_archive_queue_open) {
    if (!g_settings_mode && !g_keyboard_open && !toolbar_was_active && g_toolbar_focus < 0 &&
        a && !g_pad_last[PAX_INPUT_A]) {
      const int record = selected_record_index();
      if (record >= 0)
        g_open_index = g_item_source[record] == SOURCE_ARCHIVE ? -14 :
                       (g_app_details_enabled ? -18 : record);
    }
    if (!g_settings_mode && !g_keyboard_open && !toolbar_was_active && g_toolbar_focus < 0 &&
        y && !g_pad_last[PAX_INPUT_Y]) {
      const int record = selected_record_index();
      const int archive_type = record >= 0 && record < g_app_count &&
                               g_item_source[record] == SOURCE_ARCHIVE ?
                               g_archive_record_type[record] : 0;
      if (g_source == SOURCE_ARCHIVE &&
          (archive_type == ARCHIVE_RECORD_ZIP || archive_type == ARCHIVE_RECORD_FILE ||
           archive_type == ARCHIVE_RECORD_MEMBER))
        g_open_index = ARCHIVE_ACTION_QUEUE_SELECTED;
      else
        g_open_index = -5;
    }
    if (!g_settings_mode && !g_keyboard_open && !toolbar_was_active && g_toolbar_focus < 0 &&
        start && !g_pad_last[PAX_INPUT_START])
      g_open_index = -6;
    if (!g_settings_mode && !g_keyboard_open && !toolbar_was_active && g_toolbar_focus < 0 &&
        select && !g_pad_last[PAX_INPUT_SELECT])
      g_open_index = -7;
    if (!g_settings_mode && !g_keyboard_open && !toolbar_was_active && g_toolbar_focus < 0 &&
        x && !g_pad_last[PAX_INPUT_X] && archive_context_favorite_path() != NULL)
      g_open_index = ARCHIVE_ACTION_FAVORITE_CONTEXT;
    if (!g_settings_mode && !g_keyboard_open && !toolbar_was_active && g_toolbar_focus < 0 &&
        ((b && !g_pad_last[PAX_INPUT_B]) ||
         (x && !g_pad_last[PAX_INPUT_X] && archive_context_favorite_path() == NULL) || l3))
      g_open_index = g_source == SOURCE_ARCHIVE && g_archive_level != ARCHIVE_LEVEL_SEARCH ? -15 : -2;
  }
  if(changed || previous_action!=g_open_index)mark_ui_action();
  const bool accept_pressed = a && !g_pad_last[PAX_INPUT_A];
  const bool back_pressed = b && !g_pad_last[PAX_INPUT_B];
  if (changed) {
    if (g_settings_mode && g_settings_focus == 0 &&
        ((right_pressed) || (left_pressed)))
      play_ui_sound(PAX_UI_SOUND_VOLUME, (uint8_t)g_volume_level);
    else
      play_ui_sound(PAX_UI_SOUND_CLICK, 0);
  }
  if (accept_pressed && !g_keyboard_open)
    play_ui_sound(PAX_UI_SOUND_CONFIRM, 0);
  else if (back_pressed)
    play_ui_sound(PAX_UI_SOUND_BACK, 0);
  g_pad_last[PAX_INPUT_UP] = up;
  g_pad_last[PAX_INPUT_RIGHT] = right;
  g_pad_last[PAX_INPUT_DOWN] = down;
  g_pad_last[PAX_INPUT_LEFT] = left;
  g_pad_last[PAX_INPUT_A] = a;
  g_pad_last[PAX_INPUT_B] = b;
  g_pad_last[PAX_INPUT_X] = x;
  g_pad_last[PAX_INPUT_Y] = y;
  g_pad_last[PAX_INPUT_SELECT] = select;
  g_pad_last[PAX_INPUT_START] = start;
  g_pad_last[PAX_INPUT_L] = l;
  g_pad_last[PAX_INPUT_R] = r;
  return changed;
}

static bool poll_usb_keyboard(void)
{
  if (g_svc->input_keyboard_read == NULL) return false;
  pax_keyboard_event_t event;
  bool updated = false;
  /* Drain a small bounded burst so held/rapid typing feels responsive without
   * starving display refresh or controller polling. */
  for (int i = 0; i < 8 && g_svc->input_keyboard_read(&event); i++) {
    if(controller_root)continue; /* The touch wizard owns input while learning. */
    int direction = -1;
    if (event.key == PAX_KEY_UP) direction = 0;
    else if (event.key == PAX_KEY_RIGHT) direction = 1;
    else if (event.key == PAX_KEY_DOWN) direction = 2;
    else if (event.key == PAX_KEY_LEFT) direction = 3;
    if (direction >= 0) {
      const bool editing_search = !g_settings_mode && g_toolbar_focus == 7 &&
                                  g_detail_index < 0;
      if (editing_search && (event.key == PAX_KEY_LEFT || event.key == PAX_KEY_RIGHT)) {
        if (event.down) {
          g_pending_key = event.key;
          g_pending_key_valid = true;
          (void)g_svc->ui_call_sync(usb_text_on_host, NULL, 1000);
          updated = true;
        }
        continue;
      }
      static const char *const direction_names[4] = {"up", "right", "down", "left"};
      if (event.down && g_svc->log_printf != NULL)
        g_svc->log_printf("launcher_ui USB keyboard arrow: %s (key=%d)\n",
                          direction_names[direction], event.key);
      if (event.down && !g_keyboard_nav_down[direction])
        g_keyboard_nav_pending[direction] = true;
      g_keyboard_nav_down[direction] = event.down != 0;
      continue;
    }
    if (event.key == PAX_KEY_ENTER) {
      const bool submitting_search = !g_settings_mode && g_toolbar_focus == 7 &&
                                     g_detail_index < 0;
      if (event.down && submitting_search) {
        g_keyboard_enter_pending = false;
        g_keyboard_enter_down = false;
        (void)g_svc->ui_call_sync(keyboard_submit_on_host, NULL, 1000);
        updated = true;
      } else {
        if (event.down && !g_keyboard_enter_down)
          g_keyboard_enter_pending = true;
        g_keyboard_enter_down = event.down != 0;
      }
      continue;
    }
    if (!event.down) continue;
    if ((event.key >= 32 && event.key <= 126) || event.key == 8 || event.key == 127) {
      g_pending_key = event.key;
      g_pending_key_valid = true;
      (void)g_svc->ui_call_sync(usb_text_on_host, NULL, 1000);
      updated = true;
    }
  }
  return updated;
}

static void wait_for_input_release(void)
{
  pax_gamepad_state_t pad;
  for (int sample = 0; sample < 100; sample++) {
    g_svc->input_gamepad_read(&pad);
    bool held = false;
    for (int i = 0; i < PAX_INPUT_MAX; i++) {
      if (pad.values[i] != 0) { held = true; break; }
    }
    if (!held) break;
    g_svc->delay_ms(10);
  }
  if (g_svc->input_keyboard_read != NULL) {
    pax_keyboard_event_t event;
    for (int sample = 0; sample < 32 && g_svc->input_keyboard_read(&event); sample++) {}
  }
  for (int i = 0; i < PAX_INPUT_MAX; i++) g_pad_last[i] = false;
  for (int i = 0; i < 4; i++) {
    g_keyboard_nav_down[i] = false;
    g_keyboard_nav_pending[i] = false;
  }
  memset(g_nav_repeat, 0, sizeof(g_nav_repeat));
  g_keyboard_enter_down = false;
  g_keyboard_enter_pending = false;
}

/* Entry-task publication: a displayed row never changes its mapping between
 * a metadata arrival and the matching LVGL update. Input forces publication. */
static bool flush_metadata_updates(bool force)
{
  if(!g_metadata_pending || g_catalog_loading || g_settings_mode || g_detail_index>=0 || g_open_index!=-1)return false;
  uint32_t now=(uint32_t)(g_svc->get_time_us()/1000U);
  if(!force && (uint32_t)(now-g_metadata_last_flush)<150U)return false;
  const int selected=selected_record_index();
  apply_filter();
  for(int i=0;i<g_view_count;i++)if(g_visible_indices[i]==selected){g_selected=i;break;}
  if(g_selected<g_first_visible)g_first_visible=g_selected;
  if(g_selected>=g_first_visible+VISIBLE_ROWS)g_first_visible=g_selected-VISIBLE_ROWS+1;
  g_metadata_pending=false;g_metadata_last_flush=now;g_metadata_flushes++;
  (void)g_svc->ui_call_sync(update_selection_on_host,NULL,1000);
  return true;
}

static void io_ui_pulse(void)
{
  static uint32_t last_ui,last_status,last_transfer,last_rom;
  if(!g_display)return;
  uint32_t now=(uint32_t)(g_svc->get_time_us()/1000U);
  if((uint32_t)(now-last_ui)<16)return;
  last_ui=now;
  poll_wifi_scan();
  poll_settings_connection();
  if(g_rom_prepare_busy && (uint32_t)(now-last_rom)>=250){
    (void)g_svc->ui_call_sync(update_rom_picker_on_host,NULL,1000);last_rom=now;
  }
  if(g_transfer_busy && (uint32_t)(now-last_transfer)>=250){poll_install_status();last_transfer=now;}
  bool changed=poll_usb_keyboard();changed=poll_controller() || changed;
  const int wheel=__atomic_exchange_n(&g_mouse_wheel_pending,0,__ATOMIC_ACQ_REL);
  if(wheel)(void)g_svc->ui_call_sync(mouse_scroll_on_host,(void *)(intptr_t)wheel,1000);
  if(g_filter_dirty && !g_catalog_loading){g_filter_dirty=false;apply_filter();changed=true;}
  if(!flush_metadata_updates(changed) && changed)(void)g_svc->ui_call_sync(update_selection_on_host,NULL,1000);
  if((uint32_t)(now-last_status)>=1000){
    (void)g_svc->ui_call_sync(update_device_status_on_host,NULL,1000);last_status=now;
  }
  (void)g_svc->ui_call_sync(pump_ui_on_host,NULL,1000);
}

/* Distinct screens have different object trees; only update matching ones. */
static unsigned ui_layout_kind(void)
{
  return (g_settings_mode ? 2U : 0U) |
         (g_detail_index>=0 ? 4U : 0U) |
         (g_source==SOURCE_ARCHIVE && !g_favorites_mode ? 8U : 0U) |
         (g_rom_picker_active ? 16U : 0U) |
         (g_archive_queue_open ? 32U : 0U);
}

__attribute__((section(".text.entry")))
