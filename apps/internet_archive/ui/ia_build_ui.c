/* Internet Archive app: Touch, mouse and keyboard layout, and building the screens.
 * Part of ui/main.c (included there, one translation unit). */

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
  (void)indev;
  int x = 0, y = 0;
  if (g_svc->touch_read != NULL && g_svc->touch_read(&x, &y)) {
    /* The loader already maps physical touch coordinates into the selected
     * PAX canvas. Preserve them directly; scaling a canvas coordinate again
     * would shift touch targets whenever the launcher uses a non-legacy size. */
    data->point.x = (lv_coord_t)x;
    data->point.y = (lv_coord_t)y;
    if (data->point.x < 0) data->point.x = 0;
    if (data->point.y < 0) data->point.y = 0;
    if (data->point.x >= g_canvas_w) data->point.x = g_canvas_w - 1;
    if (data->point.y >= g_canvas_h) data->point.y = g_canvas_h - 1;
    data->state = LV_INDEV_STATE_PRESSED;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}

static void mouse_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
  (void)indev;
  static uint32_t diag_last_ms;
  static uint32_t diag_reads;
  bool activity = false;
  int dx = 0, dy = 0, buttons = 0;
  const bool report = g_svc != NULL && g_svc->input_mouse_read != NULL &&
                      g_svc->input_mouse_read(&dx, &dy, &buttons);
  diag_reads++;
  if (report) {
    /* The HID provider normalizes relative movement to screen direction. */
    g_mouse_x += dx;
    g_mouse_y += dy;
    activity = dx != 0 || dy != 0 || buttons != g_mouse_buttons;
    g_mouse_buttons = buttons;
  }
  int wheel = 0;
  if (g_svc != NULL && g_svc->input_mouse_scroll_read != NULL &&
      g_svc->input_mouse_scroll_read(&wheel) && wheel != 0) {
    activity = true;
    int pending = __atomic_add_fetch(&g_mouse_wheel_pending, wheel, __ATOMIC_RELAXED);
    if (pending > 32) __atomic_store_n(&g_mouse_wheel_pending, 32, __ATOMIC_RELAXED);
    if (pending < -32) __atomic_store_n(&g_mouse_wheel_pending, -32, __ATOMIC_RELAXED);
  }
  const uint32_t now_ms = lv_tick_get();
  if (g_svc != NULL && g_svc->log_printf != NULL &&
      (uint32_t)(now_ms - diag_last_ms) >= 2500U) {
    g_svc->log_printf("launcher_ui mouse poll=%u report=%d dx=%d dy=%d buttons=%d cursor=%d,%d\n",
                      (unsigned)diag_reads, report ? 1 : 0, dx, dy, buttons,
                      (int)g_mouse_x, (int)g_mouse_y);
    diag_last_ms = now_ms;
  }
  if (activity) {
    g_mouse_cursor_seen = true;
    g_mouse_last_activity_ms = now_ms;
  }
  if (g_mouse_cursor != NULL) {
    const bool visible = g_mouse_cursor_seen &&
        (g_mouse_buttons != 0 || (uint32_t)(now_ms - g_mouse_last_activity_ms) < MOUSE_CURSOR_IDLE_MS);
    if (visible) {
      lv_obj_clear_flag(g_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
      /* The background image is created after the cursor and can cover it.
       * Keep the custom pointer above the page whenever mouse input is active. */
      lv_obj_move_foreground(g_mouse_cursor);
    }
    else lv_obj_add_flag(g_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
  }
  if (g_mouse_x < 0) g_mouse_x = 0;
  if (g_mouse_y < 0) g_mouse_y = 0;
  if (g_mouse_x >= g_canvas_w) g_mouse_x = g_canvas_w - 1;
  if (g_mouse_y >= g_canvas_h) g_mouse_y = g_canvas_h - 1;
  data->point.x = g_mouse_x;
  data->point.y = g_mouse_y;
  data->state = g_mouse_cursor_seen && (g_mouse_buttons & 3) != 0 ?
                LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  data->continue_reading = false;
}

static void create_mouse_cursor(lv_obj_t *screen)
{
  if (g_svc == NULL || g_svc->input_mouse_read == NULL) return;
  /* Cursor dimensions are canvas pixels, independent of the UI text scale. */
  static lv_point_precise_t arrow_points[8];
  arrow_points[0] = (lv_point_precise_t){0, 0};
  arrow_points[1] = (lv_point_precise_t){0, 15};
  arrow_points[2] = (lv_point_precise_t){4, 11};
  arrow_points[3] = (lv_point_precise_t){7, 17};
  arrow_points[4] = (lv_point_precise_t){10, 16};
  arrow_points[5] = (lv_point_precise_t){7, 10};
  arrow_points[6] = (lv_point_precise_t){13, 10};
  arrow_points[7] = (lv_point_precise_t){0, 0};
  g_mouse_indev = lv_indev_create();
  if (g_mouse_indev == NULL) return;
  lv_indev_set_type(g_mouse_indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(g_mouse_indev, mouse_read_cb);
  lv_indev_set_display(g_mouse_indev, g_display);
  /* Read touchpad reports at display cadence rather than LVGL's slower
   * default input period, which makes relative-pointer movement feel less
   * stepped without increasing the display refresh rate. */
  lv_timer_t *read_timer = lv_indev_get_read_timer(g_mouse_indev);
  if (read_timer != NULL) lv_timer_set_period(read_timer, 16);
  g_mouse_cursor = lv_obj_create(screen);
  if (g_mouse_cursor == NULL) return;
  lv_obj_remove_style_all(g_mouse_cursor);
  lv_obj_set_size(g_mouse_cursor, 15, 19);
  lv_obj_clear_flag(g_mouse_cursor, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t *outline = lv_line_create(g_mouse_cursor);
  lv_line_set_points(outline, arrow_points,
                     sizeof(arrow_points) / sizeof(arrow_points[0]));
  lv_obj_set_style_line_color(outline, lv_color_hex(COL_BG), LV_PART_MAIN);
  lv_obj_set_style_line_width(outline, 2, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(outline, false, LV_PART_MAIN);
  lv_obj_t *fill = lv_line_create(g_mouse_cursor);
  lv_line_set_points(fill, arrow_points,
                     sizeof(arrow_points) / sizeof(arrow_points[0]));
  lv_obj_set_style_line_color(fill, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_line_width(fill, 1, LV_PART_MAIN);
  lv_obj_set_style_line_rounded(fill, false, LV_PART_MAIN);
  lv_obj_add_flag(g_mouse_cursor, LV_OBJ_FLAG_HIDDEN);
  lv_indev_set_cursor(g_mouse_indev, g_mouse_cursor);
}

static bool mouse_inside_object(const lv_obj_t *object)
{
  if (object == NULL) return false;
  lv_area_t area;
  lv_obj_get_coords(object, &area);
  return g_mouse_x >= area.x1 && g_mouse_x <= area.x2 &&
         g_mouse_y >= area.y1 && g_mouse_y <= area.y2;
}

/* Called on the LVGL host task. Wheel-positive is the HID convention for
 * scrolling toward earlier content; LVGL uses negative dy for that motion. */
static int mouse_scroll_on_host(void *arg)
{
  const int wheel = (int)(intptr_t)arg;
  if (wheel == 0) return 0;

  if (g_detail_index >= 0) {
    if (!mouse_inside_object(g_detail_info_view)) return 0;
    const int steps = wheel > 8 ? 8 : (wheel < -8 ? -8 : wheel);
    lv_obj_scroll_by_bounded(g_detail_info_view, 0, -steps * ui_px(34), LV_ANIM_ON);
    return 1;
  }
  if (g_settings_mode) {
    if (!mouse_inside_object(g_settings_panel)) return 0;
    const int steps = wheel > 8 ? 8 : (wheel < -8 ? -8 : wheel);
    int y=lv_obj_get_scroll_y(g_settings_panel);
    int bottom=y+lv_obj_get_scroll_bottom(g_settings_panel);
    if(bottom<0)bottom=0;
    int target=y+steps*ui_px(32);
    if(target<0)target=0;if(target>bottom)target=bottom;
    lv_obj_scroll_to_y(g_settings_panel,target,LV_ANIM_ON);
    return 1;
  }
  if (!mouse_inside_object(g_list) || g_view_count <= 0) return 0;

  /* The library is virtualized to a handful of visible rows, so move its
   * logical selection rather than scrolling those recycled row widgets away. */
  g_toolbar_focus = -1;
  g_selected -= wheel;
  if (g_selected < 0) g_selected = 0;
  if (g_selected >= g_view_count) g_selected = g_view_count - 1;
  if (g_selected < g_first_visible)
    g_first_visible = g_selected;
  else if (g_selected >= g_first_visible + VISIBLE_ROWS)
    g_first_visible = g_selected - VISIBLE_ROWS + 1;
  const int max_first = g_view_count > VISIBLE_ROWS ? g_view_count - VISIBLE_ROWS : 0;
  if (g_first_visible > max_first) g_first_visible = max_first;
  (void)update_selection_on_host(NULL);
  return 1;
}

/* Preserve readable fonts; narrower panels stack each label above its controls.
 * Reflow once on creation, leaving scrolling and live updates in place. */
static void settings_touch_layout(lv_obj_t *panel,int content_w,int control_x,
                                  int control_w,int first_y,int step_y)
{
  const int target_min=content_w>=480 ? TOUCH_TARGET_MIN : touch_target_min_for_width(content_w);
  const int target_gap=touch_gap_min_for_target(target_min);
  const bool stacked=content_w<760;
  const int new_step=touch_settings_step(step_y,stacked,target_min,target_gap);
  const int top=0; /* A separate fixed Settings header reserves the title space. */
  lv_obj_update_layout(panel);
  const uint32_t count=lv_obj_get_child_count(panel);
  int section_y[16],section_count=0;
  if(stacked)for(uint32_t i=0;i<count && section_count<16;i++){
    lv_obj_t *child=lv_obj_get_child(panel,i);
    if(lv_obj_check_type(child,&lv_label_class) && lv_obj_get_y(child)>=first_y &&
       lv_color_eq(lv_obj_get_style_text_color(child,LV_PART_MAIN),lv_color_hex(COL_ACCENT)))
      section_y[section_count++]=lv_obj_get_y(child);
  }
  for(uint32_t i=0;i<count;i++){
    lv_obj_t *child=lv_obj_get_child(panel,i);
    int x=lv_obj_get_x(child),y=lv_obj_get_y(child),w=lv_obj_get_width(child);
    if(y<first_y-ui_px(3))continue;
    int next_y=top+(y-first_y)*new_step/step_y;
    for(int section=0;section<section_count;section++)if(y>=section_y[section]+step_y/2)
      next_y-=new_step-target_min; /* Headings do not need a two-line control row. */
    if(stacked && x>=control_x-ui_px(2)){
      x=ui_px(8)+(x-control_x)*(content_w-ui_px(16))/control_w;
      w=w*(content_w-ui_px(16))/control_w;
      next_y+=36;
    }else if(stacked && x<control_x && w<content_w*7/10){
      w=content_w-x-ui_px(8);
    }
    lv_obj_set_align(child,LV_ALIGN_DEFAULT);
    lv_obj_set_pos(child,x,next_y);lv_obj_set_width(child,w);
    if(lv_obj_has_flag(child,LV_OBJ_FLAG_CLICKABLE)){
      if(child==g_volume_slider || child==g_brightness_slider){
        lv_obj_set_ext_click_area(child,target_min/2);
      }else{
        lv_obj_set_style_min_height(child,target_min,LV_PART_MAIN);
        lv_obj_set_style_min_width(child,target_min,LV_PART_MAIN);
      }
    }
  }
  lv_obj_set_style_min_height(g_settings_back_button,target_min,LV_PART_MAIN);
  lv_obj_set_style_min_width(g_settings_back_button,target_min*2,LV_PART_MAIN);
  lv_obj_update_layout(panel);
}

static void ensure_keyboard(lv_obj_t *screen)
{
  if(g_keyboard)return;
    g_keyboard = lv_keyboard_create(screen);
    if (g_keyboard != NULL) {
      g_svc->log_printf("launcher_ui: keyboard created; screen=%dx%d initial=%dx%d\n",
                        lv_obj_get_width(screen), lv_obj_get_height(screen),
                        lv_obj_get_width(g_keyboard), lv_obj_get_height(g_keyboard));
      lv_obj_set_size(g_keyboard, g_canvas_w - 2 * ui_px(8), touch_keyboard_height(g_canvas_h,ui_px(100)));
      /* lv_keyboard_create() aligns itself to the parent's bottom edge.
       * Clear that inherited alignment before applying an explicit position;
       * otherwise LVGL interprets keyboard_y as a bottom-alignment offset and
       * places the keyboard below the screen. */
      lv_obj_set_align(g_keyboard, LV_ALIGN_DEFAULT);
      lv_obj_set_pos(g_keyboard, ui_px(8), g_canvas_h-touch_keyboard_height(g_canvas_h,ui_px(100))-ui_px(4));
      /* LVGL stores position/size as style values and resolves object coords
       * during layout. Force that pass before rendering the first keyboard
       * frame; otherwise the fresh button-matrix can remain at 0x0 until a
       * later layout event, leaving only the list's reserved blank area. */
      lv_obj_update_layout(screen);
      lv_obj_move_foreground(g_keyboard);
      lv_keyboard_set_textarea(g_keyboard, g_search_area);
      lv_keyboard_set_mode(g_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
      lv_keyboard_set_popovers(g_keyboard, false);
      lv_obj_set_style_bg_color(g_keyboard, lv_color_hex(COL_BG), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(g_keyboard, LV_OPA_60, LV_PART_MAIN);
      lv_obj_set_style_border_color(g_keyboard, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
      lv_obj_set_style_border_width(g_keyboard, 1, LV_PART_MAIN);
      lv_obj_set_style_radius(g_keyboard, ui_px(5), LV_PART_MAIN);
      lv_obj_set_style_pad_all(g_keyboard, ui_px(2), LV_PART_MAIN);
      lv_obj_set_style_bg_color(g_keyboard, lv_color_hex(COL_PANEL), LV_PART_ITEMS);
      lv_obj_set_style_bg_opa(g_keyboard, LV_OPA_70, LV_PART_ITEMS);
      lv_obj_set_style_border_color(g_keyboard, lv_color_hex(COL_MUTED), LV_PART_ITEMS);
      lv_obj_set_style_border_width(g_keyboard, 1, LV_PART_ITEMS);
      lv_obj_set_style_radius(g_keyboard, ui_px(3), LV_PART_ITEMS);
      lv_obj_set_style_text_color(g_keyboard, lv_color_hex(COL_TEXT), LV_PART_ITEMS);
      lv_obj_set_style_text_opa(g_keyboard, LV_OPA_COVER, LV_PART_ITEMS);
      lv_obj_set_style_text_font(g_keyboard, &lv_font_montserrat_20, LV_PART_ITEMS);
      lv_obj_set_style_pad_row(g_keyboard, ui_px(2), LV_PART_MAIN);
      lv_obj_set_style_pad_column(g_keyboard, ui_px(2), LV_PART_MAIN);
      lv_obj_set_style_bg_color(g_keyboard, lv_color_hex(COL_SELECTED),
                                LV_PART_ITEMS | LV_STATE_FOCUSED);
      lv_obj_set_style_bg_opa(g_keyboard, LV_OPA_90,
                               LV_PART_ITEMS | LV_STATE_FOCUSED);
      lv_obj_set_style_border_color(g_keyboard, lv_color_hex(COL_ACCENT),
                                    LV_PART_ITEMS | LV_STATE_FOCUSED);
      lv_obj_set_style_text_color(g_keyboard, lv_color_hex(COL_TEXT),
                                  LV_PART_ITEMS | LV_STATE_FOCUSED);
      lv_obj_add_event_cb(g_keyboard, keyboard_value_event, LV_EVENT_VALUE_CHANGED, NULL);
      lv_obj_add_event_cb(g_keyboard, keyboard_close_event, LV_EVENT_READY, NULL);
      lv_obj_add_event_cb(g_keyboard, keyboard_close_event, LV_EVENT_CANCEL, NULL);
      /* LVGL 9.5's text keyboard map has 40 focusable keys across four rows. */
      if (g_keyboard_focus < 0 || g_keyboard_focus >= 40) g_keyboard_focus = 0;
      lv_buttonmatrix_set_selected_button(g_keyboard, (uint32_t)g_keyboard_focus);
      lv_obj_add_state(g_keyboard, LV_STATE_FOCUSED);
      lv_obj_add_flag(g_keyboard, LV_OBJ_FLAG_HIDDEN);
      g_svc->log_printf("launcher_ui: native keyboard visible=%d at (%d,%d) %dx%d; focus=%d\n",
                        lv_obj_is_visible(g_keyboard) ? 1 : 0,
                        lv_obj_get_x(g_keyboard), lv_obj_get_y(g_keyboard),
                        lv_obj_get_width(g_keyboard), lv_obj_get_height(g_keyboard),
                        g_keyboard_focus);
    }
 }

static void sync_keyboard_layout(void)
{
  if(!g_keyboard || g_keyboard_layout==(int)g_keyboard_open)return;
  if(g_keyboard_layout>=0)g_keyboard_transitions++;
  g_keyboard_layout=g_keyboard_open;
  if(g_keyboard_open){
    lv_obj_clear_flag(g_keyboard,LV_OBJ_FLAG_HIDDEN);lv_obj_move_foreground(g_keyboard);
    lv_buttonmatrix_set_selected_button(g_keyboard,(uint32_t)g_keyboard_focus);
  }else lv_obj_add_flag(g_keyboard,LV_OBJ_FLAG_HIDDEN);
  if(g_footer_label){if(g_keyboard_open)lv_obj_add_flag(g_footer_label,LV_OBJ_FLAG_HIDDEN);else lv_obj_clear_flag(g_footer_label,LV_OBJ_FLAG_HIDDEN);}
  if(g_archive_status_label){if(g_keyboard_open)lv_obj_add_flag(g_archive_status_label,LV_OBJ_FLAG_HIDDEN);else lv_obj_clear_flag(g_archive_status_label,LV_OBJ_FLAG_HIDDEN);}
  if(g_count_label){if(g_keyboard_open)lv_obj_add_flag(g_count_label,LV_OBJ_FLAG_HIDDEN);else lv_obj_clear_flag(g_count_label,LV_OBJ_FLAG_HIDDEN);}
  if(g_archive_progress){if(g_keyboard_open)lv_obj_add_flag(g_archive_progress,LV_OBJ_FLAG_HIDDEN);else lv_obj_clear_flag(g_archive_progress,LV_OBJ_FLAG_HIDDEN);}
  const int list_y=g_layout_status_h+g_layout_header_h+ui_px(5)+
      (g_archive_columns_layout ? ui_px(19) : 0),pad=ui_px(5),gap=ui_px(4);
  const int keyboard_y=g_canvas_h-touch_keyboard_height(g_canvas_h,ui_px(100))-ui_px(4);
  if(g_settings_panel){
    const int bottom=g_keyboard_open ? keyboard_y-ui_px(4) : g_canvas_h-ui_px(30);
    lv_obj_set_height(g_settings_panel,bottom-(g_layout_status_h+g_layout_header_h+ui_px(7)));
  }
  if(g_list){
    const int bottom=g_keyboard_open ? keyboard_y-ui_px(4) : (g_source==SOURCE_ARCHIVE ? g_canvas_h-ui_px(34) : g_canvas_h-ui_px(24)-ui_px(5));
    const int height=bottom-list_y,row=(height-2*pad-(VISIBLE_ROWS-1)*gap)/VISIBLE_ROWS;
    lv_obj_set_height(g_list,height);g_list_scrollbar_height=height-2*pad;
    if(g_list_scrollbar)lv_obj_set_height(g_list_scrollbar,g_list_scrollbar_height);
    g_list_touch_row_step=(row>ui_px(25) ? row : ui_px(25))+gap;
    for(int i=0;i<VISIBLE_ROWS;i++)if(g_buttons[i])lv_obj_set_height(g_buttons[i],row>ui_px(25) ? row : ui_px(25));
    memset(g_row_appearance,0,sizeof(g_row_appearance));update_list_scrollbar();
  }
}

static int build_ui_on_host(void *arg)
{
  tooltip_reset();
  g_tooltips_value=NULL;
  g_ui_builds++;g_button_appearance_count=0;
  memset(g_row_appearance,0,sizeof(g_row_appearance));
  g_keyboard_layout=-1;g_last_settings_focus=-1;g_footer_label=NULL;
  (void)arg;
  char host_names[VISIBLE_ROWS][LIST_LABEL_BYTES];
  /* load_apps() already fetched and parsed this source on the PAX worker.
   * Copy its bounded snapshot here for LVGL instead of repeating SD/network
   * I/O from the ESPHome UI task. In particular, a TLS fetch here could block
   * the whole dashboard for seconds while the network/store tab is opened. */
  for (int row = 0; row < VISIBLE_ROWS; row++) {
    g_buttons[row] = NULL;
    g_labels[row] = NULL;
    g_list_detail_labels[row] = NULL;
  }
  g_list_scrollbar = NULL;
  g_list_scrollbar_thumb = NULL;
  g_archive_columns_bar = NULL;
  g_archive_columns_layout = false;
  g_settings_panel = NULL;
  g_detail_info_view = NULL;
  __atomic_store_n(&g_mouse_wheel_pending, 0, __ATOMIC_RELAXED);
  g_keyboard = NULL;
  for (int i = 0; i < TOOLBAR_BUTTON_COUNT; i++) g_toolbar_buttons[i] = NULL;
  for (int i = 0; i < MAX_DETAIL_FILES; i++) g_detail_file_state_labels[i] = NULL;
  g_search_area = NULL;
  g_archive_up_button = NULL;
  g_archive_status_label = NULL;
  g_count_label = NULL;
  g_archive_progress = NULL;
  g_archive_download_dialog = NULL;
  g_archive_queue_overlay = NULL;
  g_archive_queue_action_overlay = NULL;
  g_archive_queue_action_name = NULL;
  g_archive_queue_action_open = false;
  g_archive_queue_action_focus = 0;
  for (int button = 0; button < 3; button++) g_archive_queue_action_buttons[button] = NULL;
  g_archive_queue_scroll_track = NULL;
  g_archive_queue_scroll_thumb = NULL;
  g_archive_queue_remove_button = NULL;
  g_archive_queue_play_button = NULL;
  g_archive_queue_pause_button = NULL;
  g_archive_queue_pause_label = NULL;
  g_archive_queue_clear_button = NULL;
  g_archive_queue_close_button = NULL;
  g_archive_queue_title = NULL;
  g_archive_queue_hint = NULL;
  g_archive_queue_button_count = NULL;
  g_archive_queue_empty = NULL;
  for (int row = 0; row < ARCHIVE_QUEUE_VISIBLE; row++) {
    g_archive_queue_rows[row] = NULL;
    g_archive_queue_names[row] = NULL;
    g_archive_queue_states[row] = NULL;
    g_archive_queue_amounts[row] = NULL;
    g_archive_queue_percents[row] = NULL;
    g_archive_queue_etas[row] = NULL;
    g_archive_queue_speeds[row] = NULL;
    g_archive_queue_paths[row] = NULL;
    g_archive_queue_row_bars[row] = NULL;
  }
  g_archive_download_name_label = NULL;
  g_archive_download_info_label = NULL;
  g_archive_download_path_label = NULL;
  g_archive_download_progress = NULL;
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
  g_auto_brightness_state_label = NULL;
  g_background_value_label = NULL;
  g_archive_collection_value_label = NULL;
  g_archive_startup_value_label = NULL;
  g_archive_collection_button = NULL;
  g_status_clock_icon = NULL;
  g_status_clock = NULL;
  g_status_network_icon = NULL;
  g_status_battery_icon = NULL;
  g_status_battery_level = NULL;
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
  g_archive_auth_status_label = NULL;
  g_archive_s3_status_label = NULL;
  g_archive_email_value_label = NULL;
  g_archive_password_value_label = NULL;
  g_archive_s3_access_value_label = NULL;
  g_archive_s3_secret_value_label = NULL;
  for (int i = 0; i < 2; i++) {
    g_archive_s3_eye_buttons[i] = NULL;
    g_archive_s3_eye_slashes[i] = NULL;
  }
  g_archive_login_button_label = NULL;
  g_archive_login_button = NULL;
  for (int i = 0; i < 4; i++) g_network_value_labels[i] = NULL;
  for (int i = 0; i < PAX_STORAGE_COUNT; i++) {
    g_storage_status_labels[i] = NULL;
    g_storage_buttons[i] = NULL;
    g_storage_button_labels[i] = NULL;
  }
  g_empty_label = NULL;
  for (int row = 0; row < VISIBLE_ROWS; row++) {
    const int view_index = g_first_visible + row;
    if (view_index < g_view_count)
      pax_list_label(host_names[row], sizeof(host_names[row]), display_name_for(g_visible_indices[view_index]), g_hide_pax_extension && !g_titles[g_visible_indices[view_index]][0]);
    else
      host_names[row][0] = '\0';
  }
  g_svc->log_printf("launcher_ui host rows=%d/%d first='%s'\n",
                    g_view_count < VISIBLE_ROWS ? g_view_count : VISIBLE_ROWS,
                    g_view_count,
                    g_view_count > 0 ? host_names[0] : "(none)");
  lv_init();
  lv_tick_set_cb(tick_cb);
  g_display = lv_display_create(g_canvas_w, g_canvas_h);
  if (g_display == NULL) return -1;
  /* This PAX creates a second LVGL display beside ESPHome's dashboard. Make
   * the PAX display explicit so screen and overlay-layer helpers (notably the
   * on-screen keyboard) cannot accidentally attach to the dashboard display. */
  lv_display_set_default(g_display);
  lv_display_set_flush_cb(g_display, disp_flush_cb);
  lv_display_set_buffers(g_display, g_canvas, NULL, g_canvas_w * g_canvas_h * sizeof(uint16_t),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  g_indev = lv_indev_create();
  if (g_indev == NULL) return -2;
  lv_indev_set_type(g_indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(g_indev, touch_read_cb);
  lv_indev_set_display(g_indev, g_display);

  lv_obj_t *screen = lv_display_get_screen_active(g_display);
  if (screen == NULL) return -3;
  lv_obj_set_style_bg_color(screen, lv_color_hex(COL_BG), LV_PART_MAIN);
  lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
  create_mouse_cursor(screen);
  g_background_widget=lv_image_create(screen);
  lv_obj_clear_flag(g_background_widget,LV_OBJ_FLAG_CLICKABLE);
  lv_image_set_antialias(g_background_widget,false);
  if (g_background_pixels != NULL && g_background_width > 0 && g_background_height > 0) {
    lv_obj_t *background = g_background_widget;
    lv_image_set_src(background, &g_background_descriptor);
    const uint32_t scale_x = (uint32_t)(((uint64_t)g_canvas_w * 256U) / g_background_width);
    const uint32_t scale_y = (uint32_t)(((uint64_t)g_canvas_h * 256U) / g_background_height);
    lv_image_set_scale_x(background, scale_x);
    lv_image_set_scale_y(background, scale_y);
    lv_image_set_antialias(background, false);
    lv_obj_center(background);
  }else lv_obj_add_flag(g_background_widget,LV_OBJ_FLAG_HIDDEN);

  const int status_h = ui_px(24);
  const int header_h = ui_px(30);
  g_layout_status_h=status_h;
  g_layout_header_h=header_h;
  const int margin = ui_px(8);
  const lv_font_t *font = ui_font();
  const int logical_width = (int)(g_canvas_w / g_ui_scale);
  lv_point_t max_count_size;
  lv_text_get_size(&max_count_size, "2048+ ITEMS", &lv_font_montserrat_14,
                   0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  const int count_w = max_count_size.x + ui_px(8);
  const int footer_gap = ui_px(8);

  lv_obj_t *topbar = lv_obj_create(screen);
  lv_obj_remove_style_all(topbar);
  lv_obj_set_size(topbar, g_canvas_w, status_h);
  lv_obj_set_pos(topbar, 0, 0);
  lv_obj_set_style_bg_color(topbar, lv_color_hex(COL_PANEL), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(topbar, LV_OPA_60, LV_PART_MAIN);
  lv_obj_set_style_border_side(topbar, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
  lv_obj_set_style_border_color(topbar, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_border_width(topbar, 1, LV_PART_MAIN);

  /* Keep the LAN source distinct from the live Ethernet status glyph at the
   * right of the top bar. */
  const int target_min=touch_target_min_for_width(g_canvas_w);
  const int view_size=touch_at_least(ui_px(18),target_min);
  const int view_gap=touch_at_least(ui_px(2),touch_gap_min_for_target(target_min));
  const uint32_t view_icons[6] = {0xf0a0U, 0xf6ffU, 0xf54eU, 0xf187U, 0xf005U, 0xf013U};
  const bool topbar_archive_source = g_source == SOURCE_ARCHIVE;
  for (int i = 0; i < 6; i++) {
    if (i != SOURCE_ARCHIVE && i != 4 && i != 5) continue;
    lv_obj_t *button = lv_button_create(topbar);
    g_toolbar_buttons[i] = button;
    lv_obj_set_size(button,view_size,view_size);
    const int visible_index = i == SOURCE_ARCHIVE ? 0 :
                              i == 4 ? 1 :
                              i == 5 && topbar_archive_source ? 3 : 2;
    lv_obj_set_pos(button,ui_px(8)+visible_index*(view_size+view_gap),(status_h-view_size)/2);
    lv_obj_set_style_pad_all(button, 0, LV_PART_MAIN);
    style_button(button, i < SOURCE_COUNT ?
                 (!g_favorites_mode && i == g_source) :
                 (i == 4 ? g_favorites_mode : g_settings_mode));
    if (i < SOURCE_COUNT)
      lv_obj_add_event_cb(button, source_button_event, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    else
      lv_obj_add_event_cb(button, toolbar_button_event, LV_EVENT_CLICKED,
                          (void *)(intptr_t)(i == 4 ? -6 : -7));
    lv_obj_t *icon = create_fa_label(button, view_icons[i], lv_color_hex(COL_TEXT));
    lv_obj_center(icon);
  }
  if (topbar_archive_source) {
    g_toolbar_buttons[12] = lv_button_create(topbar);
    lv_obj_set_size(g_toolbar_buttons[12], view_size, view_size);
    lv_obj_set_pos(g_toolbar_buttons[12], ui_px(8) + 2 * (view_size + view_gap),
                   (status_h - view_size) / 2);
    lv_obj_set_style_pad_all(g_toolbar_buttons[12], 0, LV_PART_MAIN);
    style_button(g_toolbar_buttons[12], g_toolbar_focus == 12);
    lv_obj_add_event_cb(g_toolbar_buttons[12], toolbar_button_event, LV_EVENT_CLICKED,
                        (void *)(intptr_t)ARCHIVE_ACTION_QUEUE);
    lv_obj_t *queue_icon = create_fa_label(g_toolbar_buttons[12], 0xf019U,
                                          lv_color_hex(COL_TEXT));
    lv_obj_center(queue_icon);
    g_archive_queue_button_count = lv_label_create(g_toolbar_buttons[12]);
    lv_label_set_text(g_archive_queue_button_count, "0");
    lv_obj_set_style_text_font(g_archive_queue_button_count, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(g_archive_queue_button_count, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_align(g_archive_queue_button_count, LV_ALIGN_TOP_RIGHT, -ui_px(2), 0);
  }

  lv_obj_t *brand = lv_label_create(topbar);
  int brand_width = ui_px(112);
  const lv_font_t *brand_font = g_canvas_w<800 ? &lv_font_montserrat_12 : &lv_font_montserrat_28;
  lv_point_t brand_size;
  const char *brand_text = "INTERNET ARCHIVE";
  lv_text_get_size(&brand_size, brand_text, brand_font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  if (brand_size.x > brand_width) brand_font = &lv_font_montserrat_20;
  lv_label_set_text(brand, brand_text);
  lv_label_set_long_mode(brand, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(brand, brand_width);
  lv_obj_set_style_text_color(brand, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_text_font(brand, brand_font, LV_PART_MAIN);
  lv_obj_set_style_text_align(brand, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

  const int status_item_h = ui_px(18);
  /* Use the text's actual font height as a visual reference: the labels are
   * top-aligned inside their boxes, so center-aligning the boxes alone leaves
   * the right-hand status row looking high next to the brand. */
  const int status_item_y = (status_h - status_item_h) / 2 + ui_px(5);
  /* Reserve the widest time before laying out the row. Font metrics are in
   * physical pixels, unlike ui_px(), and 10:00 AM exceeds the old 44-unit box.
   * Check every digit and suffix so the row stays still as the time changes;
   * the same box also accommodates 24-hour HH:MM strings. */
  int clock_width = ui_px(44);
  for (char digit = '0'; digit <= '9'; ++digit) {
    char sample[] = "00:00 AM";
    sample[0] = sample[1] = sample[3] = sample[4] = digit;
    for (int pm = 0; pm < 2; ++pm) {
      sample[6] = pm ? 'P' : 'A';
      lv_point_t size;
      lv_text_get_size(&size, sample, &lv_font_montserrat_20, 0, 0,
                       LV_COORD_MAX, LV_TEXT_FLAG_NONE);
      if (size.x + ui_px(2) > clock_width) clock_width = size.x + ui_px(2);
    }
  }
  /* Reserve the longest weekday/month combination too, keeping the bar
   * stable when tapping between the clock and its full local date. */
  const char *weekdays[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
  const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  for (int day = 0; day < 7; ++day) for (int month = 0; month < 12; ++month) {
    char sample[48];
    copy_text(sample, sizeof(sample), weekdays[day]);
    append_text(sample, sizeof(sample), " 88 ");
    append_text(sample, sizeof(sample), months[month]);
    append_text(sample, sizeof(sample), " 8888");
    lv_point_t size;
    lv_text_get_size(&size, sample, &lv_font_montserrat_14, 0, 0,
                     LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (size.x + ui_px(2) > clock_width) clock_width = size.x + ui_px(2);
  }
  const int clock_x = ui_px(logical_width - 84) - clock_width;
  const int clock_icon_x = clock_x - ui_px(18);
  /* Compact canvases keep the title in this same row by reducing its font and
   * giving it the space between the source buttons and status icons. */
  const bool compact_header=g_canvas_w<800;
  const bool tiny_header=g_canvas_w<480;
  const int brand_left=ui_px(8)+6*(view_size+view_gap);
  /* On compact displays, pack the network and battery indicators into a
   * small right-aligned cluster. This gives the brand title more room while
   * keeping the status glyphs legible and separated. */
  const int status_group_x=ui_px(logical_width-(compact_header ? 56 : 80));
  const int brand_right=compact_header ? (tiny_header ? g_canvas_w-ui_px(8) : status_group_x-ui_px(8))
                                       : clock_icon_x-ui_px(4);
  int available_brand=brand_right-brand_left;
  if (available_brand <= 0) lv_obj_add_flag(brand, LV_OBJ_FLAG_HIDDEN);
  else {
    if(!compact_header && available_brand>brand_width) available_brand=brand_width;
    lv_text_get_size(&brand_size,"ESPHOMEBREW",brand_font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    if(brand_size.x>available_brand){
      const lv_font_t *smaller_fonts[]={&lv_font_montserrat_14,&lv_font_montserrat_12};
      bool fits=false;
      for(size_t i=0;i<sizeof(smaller_fonts)/sizeof(smaller_fonts[0]);i++){
        lv_text_get_size(&brand_size,"ESPHOMEBREW",smaller_fonts[i],0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        if(brand_size.x<=available_brand){brand_font=smaller_fonts[i];fits=true;break;}
      }
      if(!fits)lv_obj_add_flag(brand,LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_text_font(brand,brand_font,LV_PART_MAIN);
    if(compact_header){
      lv_obj_set_style_text_align(brand,LV_TEXT_ALIGN_LEFT,LV_PART_MAIN);
      lv_obj_set_width(brand,brand_size.x+ui_px(2));
      lv_obj_set_pos(brand,brand_left+ui_px(8),(status_h-lv_font_get_line_height(brand_font))/2);
    }else{
      lv_obj_set_style_text_align(brand,LV_TEXT_ALIGN_CENTER,LV_PART_MAIN);
      lv_obj_set_width(brand,available_brand);
      int brand_x=(g_canvas_w-available_brand)/2;
      if(brand_x+available_brand>brand_right)brand_x=brand_right-available_brand;
      lv_obj_set_pos(brand,brand_x,(status_h-lv_font_get_line_height(brand_font))/2);
    }
  }
  g_status_clock_icon = create_fa_label(topbar, 0xf017U, lv_color_hex(COL_ACCENT));
  lv_obj_set_size(g_status_clock_icon, ui_px(16), status_item_h);
  lv_obj_set_pos(g_status_clock_icon, clock_icon_x, status_item_y);
  lv_obj_set_style_text_align(g_status_clock_icon, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  g_status_clock = lv_label_create(topbar);
  lv_label_set_long_mode(g_status_clock, LV_LABEL_LONG_CLIP);
  lv_obj_set_size(g_status_clock, clock_width, status_item_h);
  lv_obj_set_pos(g_status_clock, clock_x, status_item_y);
  lv_obj_set_style_text_color(g_status_clock, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_font(g_status_clock, &lv_font_montserrat_20, LV_PART_MAIN);
  lv_obj_set_style_text_align(g_status_clock, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  if(compact_header){lv_obj_add_flag(g_status_clock,LV_OBJ_FLAG_HIDDEN);lv_obj_add_flag(g_status_clock_icon,LV_OBJ_FLAG_HIDDEN);}
  lv_obj_add_flag(g_status_clock, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(g_status_clock, ui_px(4));
  lv_obj_add_event_cb(g_status_clock, clock_tap_event, LV_EVENT_CLICKED, NULL);
  lv_obj_add_flag(g_status_clock_icon, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(g_status_clock_icon, ui_px(4));
  lv_obj_add_event_cb(g_status_clock_icon, clock_tap_event, LV_EVENT_CLICKED, NULL);
  g_status_network_icon = create_fa_label(topbar, 0xf071U, lv_color_hex(COL_ACCENT));
  const int status_icon_w=ui_px(compact_header ? 14 : 16);
  lv_obj_set_size(g_status_network_icon, status_icon_w, status_item_h);
  lv_obj_set_pos(g_status_network_icon, status_group_x, status_item_y);
  lv_obj_set_style_text_align(g_status_network_icon, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  g_status_battery_icon = create_fa_label(topbar, 0xf240U, lv_color_hex(COL_ACCENT));
  lv_obj_set_size(g_status_battery_icon, status_icon_w, status_item_h);
  lv_obj_set_pos(g_status_battery_icon, ui_px(logical_width - (compact_header ? 39 : 51)), status_item_y);
  lv_obj_set_style_text_align(g_status_battery_icon, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  g_status_battery_level = lv_label_create(topbar);
  lv_obj_set_size(g_status_battery_level, ui_px(compact_header ? 16 : 27), status_item_h);
  lv_obj_set_pos(g_status_battery_level, ui_px(logical_width - (compact_header ? 21 : 32)), status_item_y);
  lv_obj_set_style_text_color(g_status_battery_level, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_font(g_status_battery_level, compact_header ? &lv_font_montserrat_12 : &lv_font_montserrat_14, LV_PART_MAIN);
  lv_obj_set_style_text_align(g_status_battery_level, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  if(tiny_header){
    lv_obj_add_flag(g_status_network_icon,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_status_battery_icon,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_status_battery_level,LV_OBJ_FLAG_HIDDEN);
  }
  (void)update_device_status_on_host(NULL);

  lv_obj_t *header = lv_obj_create(screen);
  lv_obj_remove_style_all(header);
  lv_obj_set_size(header, g_canvas_w, header_h);
  lv_obj_set_pos(header, 0, status_h);
  lv_obj_set_style_bg_color(header, lv_color_hex(COL_PANEL), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(header, LV_OPA_60, LV_PART_MAIN);

  lv_obj_t *favorite_item_button = lv_button_create(header);
  g_toolbar_buttons[6] = favorite_item_button;
  const int button_h = touch_at_least(ui_px(22),target_min);
  const int search_h = ui_px(25);
  const int search_y = (header_h - search_h) / 2;
  const int button_y = (header_h - button_h) / 2;
  const int button_w = touch_at_least(ui_px(20),target_min);
  const int button_gap = ui_px(4);
  lv_obj_t *home_button = lv_button_create(header);
  g_toolbar_buttons[13] = home_button;
  lv_obj_set_size(home_button, button_w, button_h);
  lv_obj_set_pos(home_button, ui_px(8), button_y);
  lv_obj_set_style_pad_all(home_button, 0, LV_PART_MAIN);
  style_button(home_button, g_toolbar_focus == 13);
  lv_obj_add_event_cb(home_button, toolbar_button_event, LV_EVENT_CLICKED,
                      (void *)(intptr_t)ARCHIVE_ACTION_HOME);
  lv_obj_t *home_icon = create_fa_label(home_button, 0xf015U, lv_color_hex(COL_TEXT));
  lv_obj_center(home_icon);

  lv_obj_set_size(favorite_item_button, button_w, button_h);
  lv_obj_set_pos(favorite_item_button, ui_px(8) + button_w + button_gap, button_y);
  lv_obj_set_style_pad_all(favorite_item_button, 0, LV_PART_MAIN);
  const int initially_selected = selected_record_index();
  style_button(favorite_item_button, initially_selected >= 0 &&
               favorite_allowed(initially_selected) &&
               path_is_favorite(g_paths[initially_selected]));
  const char *initial_context_path = archive_context_favorite_path();
  if (initial_context_path != NULL && path_is_favorite(initial_context_path))
    style_button(favorite_item_button, true);
  if (!favorite_allowed(initially_selected) && initial_context_path == NULL)
    lv_obj_add_state(favorite_item_button, LV_STATE_DISABLED);
  lv_obj_add_event_cb(favorite_item_button, favorite_button_event, LV_EVENT_CLICKED, NULL);
  lv_obj_add_event_cb(favorite_item_button, favorite_button_event, LV_EVENT_LONG_PRESSED, NULL);
  lv_obj_t *star_label = create_fa_label(favorite_item_button, 0xf005U, lv_color_hex(COL_TEXT));
  lv_obj_center(star_label);

  const bool archive_source = g_source == SOURCE_ARCHIVE;
  g_archive_up_button = lv_button_create(header);
  g_toolbar_buttons[11] = g_archive_up_button;
  lv_obj_set_size(g_archive_up_button, button_w, button_h);
  lv_obj_set_pos(g_archive_up_button,ui_px(8)+2*(button_w+button_gap),button_y);
  lv_obj_set_style_pad_all(g_archive_up_button, 0, LV_PART_MAIN);
  style_button(g_archive_up_button, g_toolbar_focus == 11);
  if (!archive_source) lv_obj_add_flag(g_archive_up_button, LV_OBJ_FLAG_HIDDEN);
  if (archive_source && g_archive_level == ARCHIVE_LEVEL_SEARCH)
    lv_obj_add_state(g_archive_up_button, LV_STATE_DISABLED);
  lv_obj_add_event_cb(g_archive_up_button, toolbar_button_event, LV_EVENT_CLICKED,
                      (void *)(intptr_t)-15);
  /* Draw a tray and up arrow in button-local coordinates. Some bundled FA
   * subsets omit upload glyphs, and rotated substitutes do not center
   * reliably across LVGL layouts. */
  const int icon_unit = 2;
  const int icon_cx = button_w / 2;
  const int icon_cy = button_h / 2;
  static lv_point_precise_t up_arrow_points[5];
  up_arrow_points[0] = (lv_point_precise_t){icon_cx - 5 * icon_unit, icon_cy - 2 * icon_unit};
  up_arrow_points[1] = (lv_point_precise_t){icon_cx, icon_cy - 7 * icon_unit};
  up_arrow_points[2] = (lv_point_precise_t){icon_cx + 5 * icon_unit, icon_cy - 2 * icon_unit};
  up_arrow_points[3] = (lv_point_precise_t){icon_cx, icon_cy - 7 * icon_unit};
  up_arrow_points[4] = (lv_point_precise_t){icon_cx, icon_cy + 3 * icon_unit};
  lv_obj_t *up_arrow = lv_line_create(g_archive_up_button);
  lv_line_set_points(up_arrow, up_arrow_points,
                     sizeof(up_arrow_points) / sizeof(up_arrow_points[0]));
  lv_obj_set_style_line_color(up_arrow, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_line_width(up_arrow, ui_px(1), LV_PART_MAIN);
  lv_obj_set_style_line_rounded(up_arrow, true, LV_PART_MAIN);
  lv_obj_clear_flag(up_arrow, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  static lv_point_precise_t tray_points[4];
  tray_points[0] = (lv_point_precise_t){icon_cx - 6 * icon_unit, icon_cy + 1 * icon_unit};
  tray_points[1] = (lv_point_precise_t){icon_cx - 6 * icon_unit, icon_cy + 6 * icon_unit};
  tray_points[2] = (lv_point_precise_t){icon_cx + 6 * icon_unit, icon_cy + 6 * icon_unit};
  tray_points[3] = (lv_point_precise_t){icon_cx + 6 * icon_unit, icon_cy + 1 * icon_unit};
  lv_obj_t *up_tray = lv_line_create(g_archive_up_button);
  lv_line_set_points(up_tray, tray_points,
                     sizeof(tray_points) / sizeof(tray_points[0]));
  lv_obj_set_style_line_color(up_tray, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_line_width(up_tray, ui_px(1), LV_PART_MAIN);
  lv_obj_set_style_line_rounded(up_tray, true, LV_PART_MAIN);
  lv_obj_clear_flag(up_tray, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

  const int search_gap = button_gap;
  const int right_pad = ui_px(8);
  const int search_x = ui_px(8)+button_w+button_gap+
                       (archive_source ? (button_w+button_gap)*2 : 0);
  const int refresh_x = g_canvas_w - right_pad - button_w;
  const int key_x = refresh_x - search_gap - button_w;
  const int clear_x = key_x - search_gap - button_w;
  const int search_width = clear_x - search_x - button_gap;
  g_search_area = lv_textarea_create(header);
  g_toolbar_buttons[7] = g_search_area;
  lv_obj_set_size(g_search_area, search_width > ui_px(24) ? search_width : ui_px(24), search_h);
  lv_obj_set_pos(g_search_area, search_x, search_y);
  lv_textarea_set_one_line(g_search_area, true);
  /* LVGL's one-line mode normalizes the textarea to its line height. Set the
   * intended control height again after enabling that mode so it remains
   * slightly taller than the compact icon buttons and gives the caret room. */
  lv_obj_set_height(g_search_area, search_h);
  lv_textarea_set_cursor_click_pos(g_search_area, true);
  lv_textarea_set_max_length(g_search_area, sizeof(g_search_text) - 1);
  lv_obj_set_scrollbar_mode(g_search_area, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_style_radius(g_search_area, 8, LV_PART_MAIN);
  lv_obj_set_style_border_width(g_search_area, 1, LV_PART_MAIN);
  /* LVGL's one-line textarea anchors the text to its upper inner edge. Add a
   * modest top inset so the text and caret sit near the middle of the taller
   * field instead of clinging to its top border. */
  lv_obj_set_style_pad_top(g_search_area, ui_px(7), LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(g_search_area, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_left(g_search_area, ui_px(5), LV_PART_MAIN);
  lv_obj_set_style_pad_right(g_search_area, ui_px(5), LV_PART_MAIN);
  sync_search_context();
  lv_obj_set_style_bg_color(g_search_area, lv_color_hex(COL_BG), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(g_search_area, (lv_opa_t)140, LV_PART_MAIN);
  lv_obj_set_style_border_color(g_search_area, lv_color_hex(COL_MUTED), LV_PART_MAIN);
  lv_obj_set_style_text_color(g_search_area, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  /* The dark theme uses light text; override LVGL's focused textarea cursor
   * too, since the default theme otherwise supplies a dark cursor color. */
  lv_obj_set_style_border_color(g_search_area, lv_color_hex(COL_TEXT), LV_PART_CURSOR);
  lv_obj_set_style_border_color(g_search_area, lv_color_hex(COL_TEXT),
                                LV_PART_CURSOR | LV_STATE_FOCUSED);
  /* Slightly smaller than the old header font leaves room for the caret and
   * keeps typed text vertically centered in the now-taller field. */
  lv_obj_set_style_text_font(g_search_area, &lv_font_montserrat_20, LV_PART_MAIN);
  lv_obj_add_event_cb(g_search_area, search_value_event, LV_EVENT_VALUE_CHANGED, NULL);
  lv_obj_add_event_cb(g_search_area, search_click_event, LV_EVENT_CLICKED, NULL);
  lv_obj_t *clear_button = lv_button_create(header);
  g_toolbar_buttons[8] = clear_button;
  lv_obj_set_size(clear_button, button_w, button_h);
  lv_obj_set_pos(clear_button, clear_x, button_y);
  lv_obj_set_style_pad_all(clear_button, 0, LV_PART_MAIN);
  style_button(clear_button, g_toolbar_focus == 8);
  lv_obj_add_event_cb(clear_button, toolbar_button_event, LV_EVENT_CLICKED, (void *)(intptr_t)-12);
  lv_obj_t *clear_label = lv_label_create(clear_button);
  set_fa_glyph(clear_label, 0xf00dU);
  lv_obj_set_style_text_color(clear_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_font(clear_label, &launcher_fa_icons, LV_PART_MAIN);
  lv_obj_center(clear_label);
  lv_obj_t *keyboard_button = lv_button_create(header);
  g_toolbar_buttons[9] = keyboard_button;
  lv_obj_set_size(keyboard_button, button_w, button_h);
  lv_obj_set_pos(keyboard_button, key_x, button_y);
  lv_obj_set_style_pad_all(keyboard_button, 0, LV_PART_MAIN);
  style_button(keyboard_button, g_keyboard_open);
  lv_obj_add_event_cb(keyboard_button, toolbar_button_event, LV_EVENT_CLICKED, (void *)(intptr_t)-8);
  lv_obj_t *keyboard_label = lv_label_create(keyboard_button);
  set_fa_glyph(keyboard_label, 0xf11cU);
  lv_obj_set_style_text_color(keyboard_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_font(keyboard_label, &launcher_fa_icons, LV_PART_MAIN);
  lv_obj_center(keyboard_label);

  /* Keep refresh next to the app count, as in the original launcher header. */
  lv_obj_t *refresh_button = lv_button_create(header);
  g_toolbar_buttons[10] = refresh_button;
  lv_obj_set_size(refresh_button, button_w, button_h);
  lv_obj_set_pos(refresh_button, refresh_x, button_y);
  lv_obj_set_style_pad_all(refresh_button, 0, LV_PART_MAIN);
  style_button(refresh_button, g_toolbar_focus == 10);
  lv_obj_add_event_cb(refresh_button, toolbar_button_event, LV_EVENT_CLICKED,
                      (void *)(intptr_t)-3);
  lv_obj_t *refresh_label = lv_label_create(refresh_button);
  set_fa_glyph(refresh_label, 0xf021U);
  lv_obj_set_style_text_color(refresh_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_font(refresh_label, &launcher_fa_icons, LV_PART_MAIN);
  lv_obj_center(refresh_label);

  if (g_settings_mode) {
    lv_obj_t *panel = lv_obj_create(screen);
    g_settings_panel = panel;
    const int panel_y = status_h + header_h + ui_px(7);
    const int panel_w = g_canvas_w - 2 * margin;
    const int panel_pad = ui_px(8);
    const int content_w = panel_w - 2 * panel_pad;
    const int settings_target_min=content_w>=480 ? TOUCH_TARGET_MIN : touch_target_min_for_width(content_w);
    const int keyboard_height = touch_keyboard_height(g_canvas_h,ui_px(100));
    const int keyboard_y = g_canvas_h - keyboard_height - ui_px(4);
    const int panel_bottom = g_keyboard_open ? keyboard_y - ui_px(4) : g_canvas_h - ui_px(10);
    lv_obj_set_pos(panel, margin, panel_y);
    lv_obj_set_size(panel, panel_w, panel_bottom - panel_y);
    lv_obj_set_style_bg_color(panel, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(panel, LV_OPA_60, LV_PART_MAIN);
    lv_obj_set_style_border_color(panel, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_width(panel, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(panel, panel_pad, LV_PART_MAIN);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_row(panel, ui_px(2), LV_PART_MAIN);
    lv_obj_t *heading = lv_label_create(panel);
    lv_label_set_text(heading, "SETTINGS");
    lv_obj_set_style_text_color(heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(heading, font, LV_PART_MAIN);
    lv_obj_set_pos(heading, ui_px(6), ui_px(1));
    lv_obj_set_width(heading, content_w - ui_px(110));
  g_settings_back_button = lv_button_create(panel);
    lv_obj_set_size(g_settings_back_button, ui_px(48), ui_px(17));
    lv_obj_align(g_settings_back_button, LV_ALIGN_TOP_RIGHT, -ui_px(6), ui_px(1));
    lv_obj_set_style_pad_all(g_settings_back_button, 0, LV_PART_MAIN);
    style_button(g_settings_back_button, g_settings_focus == 21);
    g_settings_focus_widgets[21] = g_settings_back_button;
    lv_obj_add_event_cb(g_settings_back_button, settings_focus_event, LV_EVENT_PRESSED,
                        (void *)(intptr_t)21);
    lv_obj_add_event_cb(g_settings_back_button, toolbar_button_event, LV_EVENT_CLICKED,
                        (void *)(intptr_t)-9);
    lv_obj_t *settings_back_label = create_fa_label(g_settings_back_button, 0xf053U,
                                                    lv_color_hex(COL_TEXT));
    lv_obj_center(settings_back_label);

    const int label_x = ui_px(8);
    const int control_x = content_w * 46 / 100;
    const int control_w = content_w - control_x - ui_px(8);
    const int row_h = ui_px(22);
    const int row_gap = ui_px(4);
    const int first_row_y = ui_px(24);
    const int step_y = row_h + row_gap;
    /* Native PAPP2 apps cannot control the PAX launcher’s brightness, mount
     * state, C6 updater, or static-IP settings. Delegate supported system
     * controls to P4 Launcher and keep this page focused on Archive options. */
    const int native_row_h = ui_px(26);
    const int native_step = native_row_h + ui_px(4);
    int native_y = first_row_y;
    lv_obj_t *wifi_button = settings_button(panel, 0, label_x, native_y,
        content_w - ui_px(16), native_row_h, -86);
    lv_obj_t *wifi_label = lv_label_create(wifi_button);
    lv_label_set_text(wifi_label, "WI-FI SETTINGS (P4 LAUNCHER)");
    lv_obj_set_style_text_color(wifi_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(wifi_label, font, LV_PART_MAIN);
    lv_obj_center(wifi_label);
    native_y += native_step;
    g_network_status_label = settings_text(panel, "", label_x, native_y,
        content_w - ui_px(16), font, true);
    lv_obj_set_height(g_network_status_label, ui_px(22));
    native_y += ui_px(24);

    lv_obj_t *volume_button = settings_button(panel, 1, label_x, native_y,
        content_w - ui_px(16), native_row_h, -85);
    lv_obj_t *volume_label = lv_label_create(volume_button);
    lv_label_set_text(volume_label, "MASTER VOLUME (P4 LAUNCHER)");
    lv_obj_set_style_text_color(volume_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(volume_label, font, LV_PART_MAIN);
    lv_obj_center(volume_label);
    native_y += native_step + ui_px(3);

    lv_obj_t *archive_heading = settings_text(panel, "INTERNET ARCHIVE", label_x,
        native_y, content_w - ui_px(16), font, false);
    lv_obj_set_style_text_color(archive_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    native_y += ui_px(24);

#define ARCHIVE_SETTING_ROW(focus_id, action_id, title, value_label, fallback) do { \
      lv_obj_t *row_button = settings_button(panel, focus_id, label_x, native_y, \
          content_w - ui_px(16), native_row_h, action_id); \
      lv_obj_t *row_label = lv_label_create(row_button); \
      value_label = row_label; \
      lv_label_set_text_fmt(row_label, "%s: %s", title, (fallback)); \
      lv_label_set_long_mode(row_label, LV_LABEL_LONG_DOT); \
      lv_obj_set_width(row_label, content_w - ui_px(30)); \
      lv_obj_set_style_text_color(row_label, lv_color_hex(COL_TEXT), LV_PART_MAIN); \
      lv_obj_set_style_text_font(row_label, font, LV_PART_MAIN); \
      lv_obj_align(row_label, LV_ALIGN_LEFT_MID, ui_px(5), 0); \
      native_y += native_step; \
    } while (0)

    ARCHIVE_SETTING_ROW(4, -13, "Collection", g_archive_collection_value_label,
                        g_archive_collection);
    ARCHIVE_SETTING_ROW(40, -84, "Startup listing", g_archive_startup_value_label,
                        g_archive_startup_url[0] ? g_archive_startup_url : "Off");
    ARCHIVE_SETTING_ROW(5, -40, "Archive email", g_archive_email_value_label,
                        g_archive_email[0] ? g_archive_email : "Not set");
    ARCHIVE_SETTING_ROW(6, -41, "Archive password", g_archive_password_value_label,
                        g_archive_password[0] ? "********" : "Not set");
    g_archive_login_button = settings_button(panel, 7, label_x, native_y,
        content_w - ui_px(16), native_row_h, -42);
    g_archive_login_button_label = lv_label_create(g_archive_login_button);
    lv_label_set_text(g_archive_login_button_label,
        g_archive_authenticated ? "SIGN OUT OF ARCHIVE" : "SIGN IN TO ARCHIVE");
    lv_obj_set_style_text_color(g_archive_login_button_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_login_button_label, font, LV_PART_MAIN);
    lv_obj_center(g_archive_login_button_label);
    native_y += native_step;
    lv_obj_t *access_button = settings_button(panel, 8, label_x, native_y,
        content_w - ui_px(40), native_row_h, -44);
    g_archive_s3_access_value_label = lv_label_create(access_button);
    lv_label_set_text_fmt(g_archive_s3_access_value_label, "S3 access key: %s",
        g_archive_s3_access[0] ? "********" : "Not set");
    lv_label_set_long_mode(g_archive_s3_access_value_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_archive_s3_access_value_label, content_w - ui_px(55));
    lv_obj_set_style_text_color(g_archive_s3_access_value_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_s3_access_value_label, font, LV_PART_MAIN);
    lv_obj_align(g_archive_s3_access_value_label, LV_ALIGN_LEFT_MID, ui_px(5), 0);
    lv_obj_t *access_eye = create_archive_s3_visibility_button(panel,
        label_x + content_w - ui_px(36), native_y, 0);
    lv_obj_add_event_cb(access_eye, settings_focus_event, LV_EVENT_PRESSED,
                        (void *)(intptr_t)22);
    g_settings_focus_widgets[22] = access_eye;
    native_y += native_step;
    lv_obj_t *secret_button = settings_button(panel, 9, label_x, native_y,
        content_w - ui_px(40), native_row_h, -45);
    g_archive_s3_secret_value_label = lv_label_create(secret_button);
    lv_label_set_text_fmt(g_archive_s3_secret_value_label, "S3 secret key: %s",
        g_archive_s3_secret[0] ? "********" : "Not set");
    lv_label_set_long_mode(g_archive_s3_secret_value_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_archive_s3_secret_value_label, content_w - ui_px(55));
    lv_obj_set_style_text_color(g_archive_s3_secret_value_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_s3_secret_value_label, font, LV_PART_MAIN);
    lv_obj_align(g_archive_s3_secret_value_label, LV_ALIGN_LEFT_MID, ui_px(5), 0);
    lv_obj_t *secret_eye = create_archive_s3_visibility_button(panel,
        label_x + content_w - ui_px(36), native_y, 1);
    lv_obj_add_event_cb(secret_eye, settings_focus_event, LV_EVENT_PRESSED,
                        (void *)(intptr_t)23);
    g_settings_focus_widgets[23] = secret_eye;
    native_y += native_step;
#undef ARCHIVE_SETTING_ROW

    g_archive_s3_status_label = settings_text(panel, g_archive_s3_status, label_x,
        native_y, content_w - ui_px(16), font, true);
    native_y += ui_px(24);
    const int key_button_gap = ui_px(6);
    const int key_button_w = (content_w - ui_px(16) - key_button_gap) / 2;
    lv_obj_t *check_button = settings_button(panel, 10, label_x, native_y,
        key_button_w, native_row_h, -46);
    lv_obj_t *check_label = lv_label_create(check_button);
    lv_label_set_text(check_label, "CHECK S3 KEYS");
    lv_obj_center(check_label);
    lv_obj_t *clear_button = settings_button(panel, 11, label_x + key_button_w + key_button_gap,
        native_y, key_button_w, native_row_h, -47);
    lv_obj_t *clear_label = lv_label_create(clear_button);
    lv_label_set_text(clear_label, "CLEAR KEYS");
    lv_obj_center(clear_label);
    native_y += native_step;
    g_settings_message_label = settings_text(panel, g_settings_message, label_x,
        native_y, content_w - ui_px(16), font, true);
    lv_label_set_long_mode(g_settings_message_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_height(g_settings_message_label, ui_px(38));

    settings_touch_layout(panel, content_w, label_x, content_w - ui_px(16),
                          first_row_y, native_step);
    const int settings_header_h = settings_target_min + touch_gap_min_for_target(settings_target_min);
    lv_obj_set_style_pad_top(panel, panel_pad + settings_header_h, LV_PART_MAIN);
    lv_obj_t *settings_header = lv_obj_create(screen);
    lv_obj_remove_style_all(settings_header);
    lv_obj_set_pos(settings_header, margin + 1, panel_y + 1);
    lv_obj_set_size(settings_header, panel_w - 2, settings_header_h);
    lv_obj_set_style_bg_color(settings_header, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(settings_header, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(settings_header, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_parent(heading, settings_header);
    lv_obj_align(heading, LV_ALIGN_LEFT_MID, ui_px(8), 0);
    lv_obj_set_parent(g_settings_back_button, settings_header);
    lv_obj_align(g_settings_back_button, LV_ALIGN_RIGHT_MID, -ui_px(8), 0);
    lv_obj_scroll_to_y(panel, 0, LV_ANIM_OFF);
    g_last_settings_focus = g_settings_focus;
    ensure_keyboard(screen);
    g_footer_label = lv_label_create(screen);
    lv_label_set_text(g_footer_label, "SETTINGS  A SELECT/EDIT  B BACK");
    lv_obj_set_style_text_color(g_footer_label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_footer_label, font, LV_PART_MAIN);
    lv_obj_align(g_footer_label, LV_ALIGN_BOTTOM_MID, 0, -ui_px(4));
    g_open_index = -1;
    mark_ui_action();
    sync_keyboard_layout();
    tooltip_configure();
    if (g_mouse_cursor != NULL) lv_obj_move_foreground(g_mouse_cursor);
    return 0;
  }

  if (g_detail_index >= 0) {
    const int detail_y = status_h + header_h + ui_px(2);
    const int detail_h = g_canvas_h - detail_y - status_h - ui_px(6);
    lv_obj_t *panel = lv_obj_create(screen);
    lv_obj_set_pos(panel, margin, detail_y);
    lv_obj_set_size(panel, g_canvas_w - 2 * margin, detail_h);
    lv_obj_set_style_bg_color(panel, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(panel, LV_OPA_90, LV_PART_MAIN);
    lv_obj_set_style_border_color(panel, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_border_width(panel, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_all(panel, ui_px(10), LV_PART_MAIN);
    /* The panel is only a frame. Keep it out of pointer hit-testing so that
     * its children and the fixed header are the actual touch targets. */
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    const int cover_size = ui_px(28);
    const int action_width = ui_px(72);
    const int action_x = ui_px(4);
    const int cover_x = (action_width - cover_size) / 2;
    const int cover_y = 0;
    const int info_x = ui_px(80);
    const int info_width = g_canvas_w - 2 * margin - info_x - ui_px(14);

    lv_obj_t *title = lv_label_create(panel);
    lv_label_set_text(title, g_detail_title[0] != '\0' ? g_detail_title : g_detail_name);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, font, LV_PART_MAIN);
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(title, info_x, ui_px(0));
    lv_obj_set_width(title, info_width);

    lv_obj_t *version_label = lv_label_create(panel);
    lv_label_set_text(version_label, "");
    lv_obj_set_style_text_color(version_label, lv_color_hex(COL_OK), LV_PART_MAIN);
    lv_obj_set_style_text_font(version_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_label_set_long_mode(version_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(version_label, info_width);

    lv_obj_t *metadata_label = lv_label_create(panel);
    lv_label_set_text(metadata_label, "");
    lv_obj_set_style_text_color(metadata_label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(metadata_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_label_set_long_mode(metadata_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(metadata_label, info_width);

    if (g_detail_cover_pixels != NULL) {
      lv_obj_t *cover_image = lv_image_create(panel);
      lv_image_set_src(cover_image, &g_detail_cover_descriptor);
      lv_image_set_antialias(cover_image, false);
      lv_obj_set_pos(cover_image, cover_x, cover_y);
    } else {
      lv_obj_t *placeholder = lv_obj_create(panel);
      lv_obj_set_size(placeholder, cover_size, cover_size);
      lv_obj_set_pos(placeholder, cover_x, cover_y);
      lv_obj_set_style_bg_color(placeholder, lv_color_hex(COL_PANEL), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(placeholder, LV_OPA_COVER, LV_PART_MAIN);
      lv_obj_set_style_border_color(placeholder, lv_color_hex(COL_MUTED), LV_PART_MAIN);
      lv_obj_t *no_art = lv_label_create(placeholder);
      lv_label_set_text(no_art, "NO ART");
      lv_obj_set_style_text_color(no_art, lv_color_hex(COL_MUTED), LV_PART_MAIN);
      lv_obj_set_style_text_font(no_art, &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_center(no_art);
    }

    const int action_height = ui_px(17);
    const int action_gap = ui_px(3);
    const int action_y = cover_size + ui_px(8);
    const int status_y = detail_h - ui_px(34);
    const int progress_y = status_y + ui_px(17);
    char version_text[96];
    char description_text[DETAIL_TEXT_BYTES];
    char metadata_text[256];
    detail_version_text(version_text, sizeof(version_text));
    copy_text(description_text, sizeof(description_text), g_detail_description[0] != '\0' ?
              g_detail_description : "No description was provided for this app.");
    copy_text(metadata_text, sizeof(metadata_text), g_detail_category);
    if (g_detail_author[0] != '\0') {
      if (metadata_text[0] != '\0') append_text(metadata_text, sizeof(metadata_text), "  |  ");
      append_text(metadata_text, sizeof(metadata_text), g_detail_author);
    }
    g_detail_version_label = version_label;
    lv_label_set_text(version_label, version_text);
    lv_label_set_text(metadata_label, metadata_text[0] != '\0' ? metadata_text : "App information");

    /* Wrap long titles, version/update status and author credits instead of
     * letting any header line run past the right edge. Measure the wrapped
     * rows so the scrollable details start below the complete header block. */
    lv_obj_update_layout(title);
    int header_y = lv_obj_get_height(title) + ui_px(1);
    lv_obj_set_pos(version_label, info_x, header_y);
    lv_obj_update_layout(version_label);
    header_y += lv_obj_get_height(version_label) + ui_px(1);
    lv_obj_set_pos(metadata_label, info_x, header_y);
    lv_obj_update_layout(metadata_label);
    const int info_y = header_y + lv_obj_get_height(metadata_label) + ui_px(6);

    lv_obj_t *info_view = lv_obj_create(panel);
    g_detail_info_view = info_view;
    lv_obj_remove_style_all(info_view);
    lv_obj_set_pos(info_view, info_x, info_y);
    lv_obj_set_size(info_view, info_width,
                    /* Keep status/progress clear while using nearly all the
                     * right column as the scrollable information document. */
                    status_y - info_y - ui_px(12));
    lv_obj_set_style_bg_opa(info_view, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(info_view, 0, LV_PART_MAIN);
    /* Make the detail text independently touch-scrollable. The panel itself
     * intentionally stays fixed so its header, artwork, and action buttons
     * remain on-screen while long descriptions move underneath. */
    lv_obj_add_flag(info_view, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(info_view, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(info_view, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_add_event_cb(info_view, detail_info_scroll_event, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(info_view, detail_info_scroll_event, LV_EVENT_SCROLL_END, NULL);
    lv_obj_t *about_heading = lv_label_create(info_view);
    lv_label_set_text(about_heading, "ABOUT");
    lv_obj_set_style_text_color(about_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(about_heading, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_clear_flag(about_heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *info_label = lv_label_create(info_view);
    lv_label_set_text(info_label, g_detail_description[0] != '\0' ?
                      g_detail_description : "No description was provided for this app.");
    lv_label_set_long_mode(info_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(info_label, info_width - ui_px(6));
    lv_obj_set_style_text_color(info_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(info_label, &lv_font_montserrat_14, LV_PART_MAIN);
    /* The scroll container owns pointer gestures; keep its wrapped label
     * passive so a press on the text cannot be mistaken for a child action. */
    lv_obj_clear_flag(info_label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_update_layout(info_label);
    int content_y = lv_obj_get_height(about_heading) + ui_px(4);
    lv_obj_set_pos(info_label, 0, content_y);
    content_y += lv_obj_get_height(info_label) + ui_px(9);

    lv_obj_t *package_info=lv_label_create(info_view);
    lv_label_set_text(package_info,g_detail_file_info);
    lv_label_set_long_mode(package_info,LV_LABEL_LONG_WRAP);
    lv_obj_set_width(package_info,info_width-ui_px(6));
    lv_obj_set_style_text_color(package_info,lv_color_hex(COL_MUTED),LV_PART_MAIN);
    lv_obj_set_style_text_font(package_info,&lv_font_montserrat_14,LV_PART_MAIN);
    lv_obj_set_pos(package_info,0,content_y);
    lv_obj_clear_flag(package_info,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_update_layout(package_info);content_y+=lv_obj_get_height(package_info)+ui_px(9);

    lv_obj_t *files_heading = lv_label_create(info_view);
    lv_label_set_text(files_heading, "FILES ON THE CARD");
    lv_obj_set_style_text_color(files_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_text_font(files_heading, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_pos(files_heading, 0, content_y);
    lv_obj_clear_flag(files_heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_update_layout(files_heading);
    content_y += lv_obj_get_height(files_heading) + ui_px(3);
    if (g_detail_file_count == 0) {
      lv_obj_t *no_files = lv_label_create(info_view);
      lv_label_set_text(no_files, "No card files are required by this app.");
      lv_obj_set_style_text_color(no_files, lv_color_hex(COL_OK), LV_PART_MAIN);
      lv_obj_set_style_text_font(no_files, &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_set_pos(no_files, 0, content_y);
      lv_obj_clear_flag(no_files, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_update_layout(no_files);
      content_y += lv_obj_get_height(no_files) + ui_px(6);
    } else {
      for (int i = 0; i < g_detail_file_count; i++) {
        const detail_file_t *required = &g_detail_files[i];
        const char *state = required->found ? "FOUND" :
                            required->download ? "NOT DOWNLOADED" :
                            required->optional ? "OPTIONAL - NOT FOUND" : "MISSING REQUIRED FILE";
        const uint32_t color = required->found ? COL_OK :
                               (required->optional || required->download) ? COL_WARN : COL_ERROR;
        lv_obj_t *file_state = lv_label_create(info_view);
        g_detail_file_state_labels[i] = file_state;
        lv_label_set_text(file_state, state);
        lv_obj_set_style_text_color(file_state, lv_color_hex(color), LV_PART_MAIN);
        lv_obj_set_style_text_font(file_state, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_pos(file_state, 0, content_y);
        lv_obj_clear_flag(file_state, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_update_layout(file_state);
        content_y += lv_obj_get_height(file_state) + ui_px(1);

        lv_obj_t *file_path = lv_label_create(info_view);
        lv_label_set_text(file_path, required->path);
        lv_label_set_long_mode(file_path, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(file_path, info_width - ui_px(6));
        lv_obj_set_style_text_color(file_path, lv_color_hex(COL_TEXT), LV_PART_MAIN);
        lv_obj_set_style_text_font(file_path, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_pos(file_path, 0, content_y);
        lv_obj_clear_flag(file_path, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_update_layout(file_path);
        content_y += lv_obj_get_height(file_path) + ui_px(2);

        if (required->note[0] != '\0' || required->download) {
          lv_obj_t *file_note = lv_label_create(info_view);
          if (required->download && required->note[0] != '\0') {
            char note[192];
            copy_text(note, sizeof(note), required->note);
            append_text(note, sizeof(note), required->found ?
                        " · Downloaded by the store" : " · Store-managed download");
            lv_label_set_text(file_note, note);
          } else if (required->download) {
            lv_label_set_text(file_note, required->found ?
                              "Downloaded by the store" : "Store-managed download");
          } else {
            lv_label_set_text(file_note, required->note);
          }
          lv_label_set_long_mode(file_note, LV_LABEL_LONG_WRAP);
          lv_obj_set_width(file_note, info_width - ui_px(6));
          lv_obj_set_style_text_color(file_note, lv_color_hex(COL_MUTED), LV_PART_MAIN);
          lv_obj_set_style_text_font(file_note, &lv_font_montserrat_14, LV_PART_MAIN);
          lv_obj_set_pos(file_note, 0, content_y);
          lv_obj_clear_flag(file_note, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
          lv_obj_update_layout(file_note);
          content_y += lv_obj_get_height(file_note) + ui_px(3);
        }
      }
    }

    if (g_detail_controls[0] != '\0') {
      content_y += ui_px(4);
      lv_obj_t *controls_heading = lv_label_create(info_view);
      lv_label_set_text(controls_heading, "CONTROLS");
      lv_obj_set_style_text_color(controls_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
      lv_obj_set_style_text_font(controls_heading, &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_set_pos(controls_heading, 0, content_y);
      lv_obj_clear_flag(controls_heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_update_layout(controls_heading);
      content_y += lv_obj_get_height(controls_heading) + ui_px(3);

      lv_obj_t *controls_label = lv_label_create(info_view);
      lv_label_set_text(controls_label, g_detail_controls);
      lv_label_set_long_mode(controls_label, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(controls_label, info_width - ui_px(6));
      lv_obj_set_style_text_color(controls_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
      lv_obj_set_style_text_font(controls_label, &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_set_pos(controls_label, 0, content_y);
      lv_obj_clear_flag(controls_label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
      /* On LVGL 9.5, a wrapped label's object height can still be a single
       * line immediately after creation. Measure the actual multiline text
       * explicitly so the following LICENSE section cannot overlap it. */
      lv_point_t controls_size = {};
      lv_text_get_size(&controls_size, g_detail_controls, &lv_font_montserrat_14,
                       0, 0, info_width - ui_px(6), LV_TEXT_FLAG_NONE);
      size_t controls_lines = 1;
      for (const char *p = g_detail_controls; *p != '\0'; p++)
        if (*p == '\n') controls_lines++;
      const int32_t line_height = lv_font_get_line_height(&lv_font_montserrat_14);
      const int32_t explicit_lines_height =
          (int32_t)controls_lines * line_height + ui_px(2);
      const int32_t controls_height = controls_size.y > explicit_lines_height ?
                                      controls_size.y : explicit_lines_height;
      lv_obj_set_height(controls_label, controls_height);
      content_y += controls_height + ui_px(5);
    }
    if (g_detail_license[0] != '\0') {
      lv_obj_t *license_heading = lv_label_create(info_view);
      lv_label_set_text(license_heading, "LICENSE");
      lv_obj_set_style_text_color(license_heading, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
      lv_obj_set_style_text_font(license_heading, &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_set_pos(license_heading, 0, content_y);
      lv_obj_clear_flag(license_heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_update_layout(license_heading);
      content_y += lv_obj_get_height(license_heading) + ui_px(3);

      lv_obj_t *license_text = lv_label_create(info_view);
      lv_label_set_text(license_text, g_detail_license);
      lv_label_set_long_mode(license_text, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(license_text, info_width - ui_px(6));
      lv_obj_set_style_text_color(license_text, lv_color_hex(COL_MUTED), LV_PART_MAIN);
      lv_obj_set_style_text_font(license_text, &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_set_pos(license_text, 0, content_y);
      lv_obj_clear_flag(license_text, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_update_layout(info_view);
    lv_obj_update_layout(info_label);
    if (g_svc != NULL && g_svc->log_printf != NULL)
      g_svc->log_printf("launcher_ui detail info layout: view=%dx%d content=%dx%d scroll-bottom=%ld text-bytes=%u\n",
                        lv_obj_get_width(info_view), lv_obj_get_height(info_view),
                        lv_obj_get_width(info_label), lv_obj_get_height(info_label),
                        (long)lv_obj_get_scroll_bottom(info_view),
                        (unsigned)(strlen(description_text) + strlen(g_detail_controls)));

    const uint32_t action_icons[DETAIL_ACTION_COUNT] = {
      0xf04bU, 0xf021U, 0xf071U, 0xf019U, 0xf053U
    };
    for (int i = 0; i < g_detail_action_count; i++) {
      g_detail_buttons[i] = lv_button_create(panel);
      lv_obj_set_size(g_detail_buttons[i], action_width, action_height);
      lv_obj_set_pos(g_detail_buttons[i], action_x, action_y + i * (action_height + action_gap));
      lv_obj_set_style_radius(g_detail_buttons[i], 4, LV_PART_MAIN);
      style_button(g_detail_buttons[i], i == g_detail_focus);
      if ((i == 1 && g_detail_is_remote && !g_detail_install_valid) ||
          (i == 2 && !g_detail_is_installed) ||
            (mutations_busy() && i < g_detail_action_count-1))
        lv_obj_add_state(g_detail_buttons[i], LV_STATE_DISABLED);
      /* React only to the finished click; LV_EVENT_ALL can recurse through
       * style updates and exhaust the ESPHome loop task's stack. */
      lv_obj_add_event_cb(g_detail_buttons[i], detail_button_event, LV_EVENT_CLICKED,
                          (void *)(intptr_t)i);
      const uint32_t action_icon = (!g_detail_extract_recipe.valid && i == 3) ?
                                   0xf053U : action_icons[i];
      lv_obj_t *label = create_fa_label(g_detail_buttons[i], action_icon,
                                        lv_color_hex(COL_TEXT));
      lv_obj_align(label, LV_ALIGN_LEFT_MID, ui_px(5), 0);
      lv_obj_t *button_text = lv_label_create(g_detail_buttons[i]);
      g_detail_button_labels[i] = button_text;
      lv_label_set_text(button_text, detail_action_text(i));
      lv_label_set_long_mode(button_text, LV_LABEL_LONG_CLIP);
      lv_obj_set_width(button_text, action_width - ui_px(28));
      lv_obj_set_style_text_color(button_text, lv_color_hex(COL_TEXT), LV_PART_MAIN);
      lv_obj_set_style_text_font(button_text, &lv_font_montserrat_12, LV_PART_MAIN);
      lv_obj_align(button_text, LV_ALIGN_LEFT_MID, ui_px(22), 0);
    }

    g_detail_progress = lv_bar_create(panel);
    lv_obj_set_size(g_detail_progress, info_width, ui_px(4));
    lv_obj_set_pos(g_detail_progress, info_x, progress_y);
    lv_bar_set_range(g_detail_progress, 0, 100);
    lv_bar_set_value(g_detail_progress, g_install_total == 0 ? 0 :
                     (int)(((uint64_t)g_install_done * 100U) / g_install_total), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(g_detail_progress, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_detail_progress, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);

    g_detail_status_label = lv_label_create(panel);
    lv_label_set_text(g_detail_status_label, g_install_status);
    lv_label_set_long_mode(g_detail_status_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_detail_status_label, info_width);
    lv_obj_set_style_text_color(g_detail_status_label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_detail_status_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_pos(g_detail_status_label, info_x, status_y);

    lv_obj_t *status = lv_label_create(screen);
    lv_label_set_text(status, "APP DETAILS   UP/DOWN ACTION   A SELECT   B BACK");
    lv_obj_set_style_text_color(status, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_align(status, LV_ALIGN_BOTTOM_MID, 0, -ui_px(8));
    /* The panel is created after the bars; raise them last so taps in the
     * top controls can never land on a detail action underneath. */
    lv_obj_move_foreground(topbar);
    lv_obj_move_foreground(header);
    if (g_rom_picker_active) (void)build_rom_picker_overlay(screen);
    lv_obj_invalidate(screen);
    tooltip_configure();
    return 0;
  }

  const int list_top = status_h + header_h + ui_px(5);
  g_list = lv_obj_create(screen);
  const int list_y = list_top;
  const int keyboard_height = touch_keyboard_height(g_canvas_h,ui_px(100));
  const int keyboard_y = g_canvas_h - keyboard_height - ui_px(4);
  const int list_bottom = g_keyboard_open ? keyboard_y - ui_px(4) :
      (g_source == SOURCE_ARCHIVE ? g_canvas_h - ui_px(34) : g_canvas_h - status_h - ui_px(5));
  const int list_h = list_bottom > list_y ? list_bottom - list_y : ui_px(80);
  const int list_pad = ui_px(5);
  const int list_gap = ui_px(4);
  /* Keep the launcher dense when there are many apps, but let a short list
   * use the available panel instead of leaving a large empty block below it. */
  const int row_h = (list_h - (2 * list_pad) - (VISIBLE_ROWS - 1) * list_gap) / VISIBLE_ROWS;
  g_list_touch_row_step = (row_h > ui_px(25) ? row_h : ui_px(25)) + list_gap;
  lv_obj_set_pos(g_list, margin, list_y);
  lv_obj_set_size(g_list, g_canvas_w - 2 * margin, list_h);
  lv_obj_set_style_bg_color(g_list, lv_color_hex(COL_BG), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(g_list, LV_OPA_60, LV_PART_MAIN);
  lv_obj_set_style_border_color(g_list, lv_color_hex(COL_MUTED), LV_PART_MAIN);
  lv_obj_set_style_border_width(g_list, 1, LV_PART_MAIN);
  lv_obj_set_style_pad_all(g_list, list_pad, LV_PART_MAIN);
  if (g_view_count > VISIBLE_ROWS)
    lv_obj_set_style_pad_right(g_list, list_pad + ui_px(16), LV_PART_MAIN);
  lv_obj_set_style_pad_row(g_list, list_gap, LV_PART_MAIN);
  lv_obj_set_flex_flow(g_list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_scrollbar_mode(g_list, LV_SCROLLBAR_MODE_OFF);
  /* The five visible rows are virtualized. Native LVGL scrolling cannot
   * reveal hidden rows and was fighting the drag-to-selection mapping. */
  lv_obj_clear_flag(g_list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);

  const int row_count = VISIBLE_ROWS;
  for (int row = 0; row < row_count; row++) {
    const int view_index = g_first_visible + row;
    const int index = view_index < g_view_count ? g_visible_indices[view_index] : -1;
    g_buttons[row] = lv_button_create(g_list);
    if (index < 0) lv_obj_add_flag(g_buttons[row], LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(g_buttons[row], LV_PCT(100));
    lv_obj_set_height(g_buttons[row], row_h > ui_px(25) ? row_h : ui_px(25));
    lv_obj_set_style_radius(g_buttons[row], 4, LV_PART_MAIN);
    lv_obj_set_style_pad_left(g_buttons[row], ui_px(8), LV_PART_MAIN);
    style_button(g_buttons[row], index >= 0 && view_index == g_selected);
    /* Restrict this to clicks: restyling from an LV_EVENT_ALL callback can
     * recursively trigger style events until the loopTask stack overflows. */
    lv_obj_add_event_cb(g_buttons[row], app_button_event, LV_EVENT_CLICKED,
                        (void *)(intptr_t)row);
    /* The row handler maps finger travel to one logical row at a time. */
    lv_obj_add_event_cb(g_buttons[row], list_touch_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(g_buttons[row], list_touch_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(g_buttons[row], list_touch_event, LV_EVENT_RELEASED, NULL);
    lv_obj_t *label = lv_label_create(g_buttons[row]);
    g_labels[row] = label;
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_height(label, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_opa(label, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_t *details = lv_label_create(g_buttons[row]);
    g_list_detail_labels[row] = details;
    lv_label_set_long_mode(details, LV_LABEL_LONG_DOT);
    lv_obj_set_height(details, LV_SIZE_CONTENT);
    lv_obj_set_style_text_color(details, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_align(details, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    update_list_row_text(row, index, index >= 0 ? host_names[row] : "");
  }
  /* Resolve the flex/percentage row widths before the first LVGL refresh.
   * Reapply the visible names now that each label can measure its real area. */
  lv_obj_update_layout(g_list);
  for (int row = 0; row < row_count; row++) {
    const int view_index = g_first_visible + row;
    if (view_index < g_view_count) {
      const int index = g_visible_indices[view_index];
      pax_list_label(host_names[row], sizeof(host_names[row]), display_name_for(index),
                     g_hide_pax_extension && !g_titles[index][0]);
      update_list_row_text(row, index, host_names[row]);
    }
  }
  /* A separate track keeps native scrolling disabled for recycled rows. */
  const int scrollbar_width = ui_px(10);
  g_list_scrollbar_height = list_h - 2 * list_pad;
  g_list_scrollbar = lv_obj_create(screen);
  lv_obj_remove_style_all(g_list_scrollbar);
  lv_obj_set_pos(g_list_scrollbar, g_canvas_w - margin - list_pad - scrollbar_width,
                 list_y + list_pad);
  lv_obj_set_size(g_list_scrollbar, scrollbar_width, g_list_scrollbar_height);
  lv_obj_set_style_bg_color(g_list_scrollbar, lv_color_hex(COL_MUTED), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(g_list_scrollbar, LV_OPA_40, LV_PART_MAIN);
  lv_obj_set_style_radius(g_list_scrollbar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_clear_flag(g_list_scrollbar, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(g_list_scrollbar, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(g_list_scrollbar, list_scrollbar_event, LV_EVENT_PRESSED, NULL);
  lv_obj_add_event_cb(g_list_scrollbar, list_scrollbar_event, LV_EVENT_PRESSING, NULL);
  g_list_scrollbar_thumb = lv_obj_create(g_list_scrollbar);
  lv_obj_remove_style_all(g_list_scrollbar_thumb);
  lv_obj_set_width(g_list_scrollbar_thumb, scrollbar_width);
  lv_obj_set_style_bg_color(g_list_scrollbar_thumb, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(g_list_scrollbar_thumb, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(g_list_scrollbar_thumb, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_clear_flag(g_list_scrollbar_thumb, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  archive_columns_sync_on_host();
  update_list_scrollbar();
  ensure_keyboard(screen);
  {
    g_empty_label = lv_label_create(g_list);
    const char *message = g_catalog_failed ? (g_source==SOURCE_NETWORK ? "PAX SUPPLY UNAVAILABLE - START SERVER OR CHECK URL" : "SEARCH FAILED - CHECK STATUS OR REFRESH") :
                          (g_favorites_mode ? "NO FAVORITES YET - STAR A FILE, FOLDER OR ZIP TO SAVE IT" :
                          (g_search_text[0] != '\0' ? "NO SEARCH MATCHES" :
                          (g_source == SOURCE_STORAGE ? "NO INSTALLED APPS FOUND" : "CATALOG EMPTY")));
    /* Keep the empty-state copy concise and avoid an extra nested layout. */
    lv_label_set_text(g_empty_label, message);
    lv_obj_set_style_text_color(g_empty_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_center(g_empty_label);
    if (g_view_count > 0) lv_obj_add_flag(g_empty_label, LV_OBJ_FLAG_HIDDEN);
  }

  if (g_source == SOURCE_ARCHIVE) {
    g_archive_status_label = lv_label_create(screen);
    lv_label_set_text(g_archive_status_label, g_archive_status);
    lv_label_set_long_mode(g_archive_status_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(g_archive_status_label, g_canvas_w - 2 * margin - count_w - footer_gap);
    lv_obj_set_style_text_color(g_archive_status_label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_status_label, font, LV_PART_MAIN);
    lv_obj_align(g_archive_status_label, LV_ALIGN_BOTTOM_LEFT, margin, -ui_px(18));
    g_archive_progress = lv_bar_create(screen);
    lv_obj_set_size(g_archive_progress, g_canvas_w - 2 * margin, ui_px(5));
    lv_obj_align(g_archive_progress, LV_ALIGN_BOTTOM_MID, 0, -ui_px(5));
    lv_bar_set_range(g_archive_progress, 0, 100);
    const int percent = g_install_total == 0 ? 0 :
        (int)(((uint64_t)g_install_done * 100U) / g_install_total);
    lv_bar_set_value(g_archive_progress, percent > 100 ? 100 : percent, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(g_archive_progress, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_archive_progress, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);

    g_archive_download_dialog = lv_obj_create(screen);
    lv_obj_remove_style_all(g_archive_download_dialog);
    lv_obj_set_size(g_archive_download_dialog, g_canvas_w, g_canvas_h);
    lv_obj_center(g_archive_download_dialog);
    lv_obj_set_style_bg_color(g_archive_download_dialog, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_archive_download_dialog, LV_OPA_70, LV_PART_MAIN);
    lv_obj_clear_flag(g_archive_download_dialog, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_archive_download_dialog, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *download_panel = lv_obj_create(g_archive_download_dialog);
    lv_obj_set_size(download_panel, g_canvas_w * 3 / 4, ui_px(174));
    lv_obj_center(download_panel);
    lv_obj_set_style_bg_color(download_panel, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(download_panel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(download_panel, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_border_width(download_panel, ui_px(2), LV_PART_MAIN);
    lv_obj_set_style_radius(download_panel, ui_px(8), LV_PART_MAIN);
    lv_obj_clear_flag(download_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    g_archive_download_name_label = lv_label_create(download_panel);
    lv_label_set_text(g_archive_download_name_label, g_archive_download_name);
    lv_label_set_long_mode(g_archive_download_name_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_archive_download_name_label, g_canvas_w * 3 / 4 - ui_px(28));
    lv_obj_set_style_text_color(g_archive_download_name_label, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_download_name_label, font, LV_PART_MAIN);
    lv_obj_align(g_archive_download_name_label, LV_ALIGN_TOP_MID, 0, ui_px(17));
    g_archive_download_info_label = lv_label_create(download_panel);
    lv_label_set_text(g_archive_download_info_label, g_archive_progress_info);
    lv_label_set_long_mode(g_archive_download_info_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(g_archive_download_info_label, g_canvas_w * 3 / 4 - ui_px(28));
    lv_obj_set_height(g_archive_download_info_label, ui_px(40));
    lv_obj_set_style_text_color(g_archive_download_info_label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_download_info_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(g_archive_download_info_label, LV_ALIGN_TOP_MID, 0, ui_px(53));
    g_archive_download_path_label = lv_label_create(download_panel);
    lv_label_set_long_mode(g_archive_download_path_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_archive_download_path_label, g_canvas_w * 3 / 4 - ui_px(28));
    lv_obj_set_style_text_color(g_archive_download_path_label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_download_path_label, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_align(g_archive_download_path_label, LV_ALIGN_BOTTOM_LEFT, ui_px(8), -ui_px(42));
    {
      char path_text[PATH_BYTES + 16];
      (void)snprintf(path_text, sizeof(path_text), "Saving to: %s", g_archive_download_path);
      lv_label_set_text(g_archive_download_path_label, path_text);
    }
    g_archive_download_progress = lv_bar_create(download_panel);
    lv_obj_set_size(g_archive_download_progress, g_canvas_w * 3 / 4 - ui_px(34), ui_px(10));
    lv_obj_align(g_archive_download_progress, LV_ALIGN_BOTTOM_MID, 0, -ui_px(20));
    lv_bar_set_range(g_archive_download_progress, 0, 100);
    lv_bar_set_value(g_archive_download_progress, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(g_archive_download_progress, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_archive_download_progress, lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);
    lv_obj_add_flag(g_archive_download_dialog, LV_OBJ_FLAG_HIDDEN);

    g_archive_queue_overlay = lv_obj_create(screen);
    lv_obj_remove_style_all(g_archive_queue_overlay);
    lv_obj_set_size(g_archive_queue_overlay, g_canvas_w, g_canvas_h);
    lv_obj_center(g_archive_queue_overlay);
    lv_obj_set_style_bg_color(g_archive_queue_overlay, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_archive_queue_overlay, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(g_archive_queue_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_archive_queue_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *queue_panel = lv_obj_create(g_archive_queue_overlay);
    const int queue_panel_w = g_canvas_w;
    const int queue_panel_h = g_canvas_h;
    lv_obj_set_size(queue_panel, queue_panel_w, queue_panel_h);
    lv_obj_center(queue_panel);
    lv_obj_set_style_bg_color(queue_panel, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(queue_panel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(queue_panel, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(queue_panel, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(queue_panel, 0, LV_PART_MAIN);
    lv_obj_clear_flag(queue_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    g_archive_queue_title = lv_label_create(queue_panel);
    lv_obj_set_width(g_archive_queue_title, queue_panel_w - ui_px(24));
    lv_obj_set_style_text_font(g_archive_queue_title, g_canvas_w < 800 ? &lv_font_montserrat_14 : &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(g_archive_queue_title, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_align(g_archive_queue_title, LV_ALIGN_TOP_LEFT, ui_px(12), ui_px(8));
    const bool compact_queue = g_canvas_h < 360;
    const int rows_top = ui_px(compact_queue ? 56 : 72);
    const int bottom_h = ui_px(24);
    const int queue_rows_h = queue_panel_h - rows_top - bottom_h - ui_px(16);
    const int row_h = queue_rows_h / ARCHIVE_QUEUE_VISIBLE;
    const int margin = ui_px(8);
    const int inset = ui_px(8);
    const int scroll_width = ui_px(7);
    const int scroll_gap = ui_px(6);
    const int entry_width = queue_panel_w - 2 * margin - scroll_width - scroll_gap;
    for (int row = 0; row < ARCHIVE_QUEUE_VISIBLE; row++) {
      lv_obj_t *entry = lv_button_create(queue_panel);
      g_archive_queue_rows[row] = entry;
      const int entry_height = row_h - ui_px(2);
      lv_obj_set_size(entry, entry_width, entry_height);
      lv_obj_set_pos(entry, margin, rows_top + row * row_h);
      lv_obj_set_style_pad_hor(entry, 0, LV_PART_MAIN);
      lv_obj_set_style_pad_ver(entry, ui_px(2), LV_PART_MAIN);
      lv_obj_add_event_cb(entry, archive_queue_item_event, LV_EVENT_CLICKED,
                          (void *)(intptr_t)row);
      const int title_width = (entry_width - 2 * inset - ui_px(3) * 5) * 32 / 100;
      g_archive_queue_names[row] = lv_label_create(entry);
      lv_label_set_long_mode(g_archive_queue_names[row], LV_LABEL_LONG_DOT);
      lv_obj_set_width(g_archive_queue_names[row], title_width);
      lv_obj_set_style_text_font(g_archive_queue_names[row],
          compact_queue ? &lv_font_montserrat_12 : &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_set_style_text_color(g_archive_queue_names[row], lv_color_hex(COL_TEXT), LV_PART_MAIN);
      lv_obj_set_pos(g_archive_queue_names[row], inset, ui_px(1));
      g_archive_queue_states[row] = lv_label_create(entry);
      lv_label_set_long_mode(g_archive_queue_states[row], LV_LABEL_LONG_CLIP);
      lv_obj_set_width(g_archive_queue_states[row], entry_width - 2 * inset - title_width);
      lv_obj_set_style_text_font(g_archive_queue_states[row], &lv_font_montserrat_12, LV_PART_MAIN);
      lv_obj_set_style_text_color(g_archive_queue_states[row], lv_color_hex(COL_ACCENT), LV_PART_MAIN);
      lv_obj_set_style_text_align(g_archive_queue_states[row], LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
      lv_obj_align(g_archive_queue_states[row], LV_ALIGN_TOP_RIGHT, -inset, ui_px(1));

      const int content_width = entry_width - 2 * inset;
      const int column_gap = ui_px(3);
      const int available_width = content_width - column_gap * 5;
      const int name_width = available_width * 32 / 100;
      const int progress_width = available_width * 23 / 100;
      const int percent_width = available_width * 7 / 100;
      const int amount_width = available_width * 18 / 100;
      const int eta_width = available_width * 10 / 100;
      const int speed_width = available_width - name_width - progress_width -
                              percent_width - amount_width - eta_width;
      const int name_x = inset;
      const int progress_x = name_x + name_width + column_gap;
      const int percent_x = progress_x + progress_width + column_gap;
      const int amount_x = percent_x + percent_width + column_gap;
      const int eta_x = amount_x + amount_width + column_gap;
      const int speed_x = eta_x + eta_width + column_gap;
      const int detail_y = compact_queue ? ui_px(1) : entry_height * 52 / 100;
      const int metric_height = compact_queue ? 12 : 14;
      const int metric_y = (entry_height - metric_height) / 2;
      const int bar_height = compact_queue ? 5 : 8;
      const int progress_y = (entry_height - bar_height) / 2;
      lv_obj_t **metric_labels[] = {&g_archive_queue_amounts[row], &g_archive_queue_percents[row],
                                    &g_archive_queue_etas[row], &g_archive_queue_speeds[row]};
      const int metric_widths[] = {amount_width, percent_width, eta_width, speed_width};
      const int metric_xs[] = {amount_x, percent_x, eta_x, speed_x};
      const int metric_ys[] = {metric_y, metric_y, metric_y, metric_y};
      const int metric_aligns[] = {LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_CENTER,
                                   LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_CENTER};
      for (int metric = 0; metric < 4; metric++) {
        lv_obj_t *label = lv_label_create(entry);
        *metric_labels[metric] = label;
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(label, metric_widths[metric]);
        const lv_font_t *metric_font = metric == 1 ? &lv_font_montserrat_14 :
                                                       &lv_font_montserrat_12;
        lv_obj_set_style_text_font(label, metric_font, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
        lv_obj_set_style_text_align(label, metric_aligns[metric], LV_PART_MAIN);
        lv_obj_set_pos(label, metric_xs[metric], metric_ys[metric]);
      }
      g_archive_queue_paths[row] = lv_label_create(entry);
      lv_label_set_long_mode(g_archive_queue_paths[row], LV_LABEL_LONG_DOT);
      lv_obj_set_width(g_archive_queue_paths[row], name_width);
      lv_obj_set_style_text_font(g_archive_queue_paths[row], &lv_font_montserrat_12, LV_PART_MAIN);
      lv_obj_set_style_text_color(g_archive_queue_paths[row], lv_color_hex(COL_MUTED), LV_PART_MAIN);
      lv_obj_set_pos(g_archive_queue_paths[row], name_x, detail_y);
      if (compact_queue) lv_obj_add_flag(g_archive_queue_paths[row], LV_OBJ_FLAG_HIDDEN);
      lv_obj_add_flag(g_archive_queue_states[row], LV_OBJ_FLAG_HIDDEN);
      g_archive_queue_row_bars[row] = lv_bar_create(entry);
      lv_obj_set_size(g_archive_queue_row_bars[row], progress_width, bar_height);
      lv_obj_set_pos(g_archive_queue_row_bars[row], progress_x, progress_y);
      lv_bar_set_range(g_archive_queue_row_bars[row], 0, 100);
      lv_bar_set_value(g_archive_queue_row_bars[row], 0, LV_ANIM_OFF);
      lv_obj_set_style_bg_color(g_archive_queue_row_bars[row], lv_color_hex(COL_BG), LV_PART_MAIN);
      lv_obj_set_style_bg_color(g_archive_queue_row_bars[row], lv_color_hex(COL_ACCENT), LV_PART_INDICATOR);
      lv_obj_add_flag(entry, LV_OBJ_FLAG_HIDDEN);
    }
    g_archive_queue_scroll_track = lv_obj_create(queue_panel);
    lv_obj_remove_style_all(g_archive_queue_scroll_track);
    lv_obj_set_size(g_archive_queue_scroll_track, scroll_width, queue_rows_h);
    lv_obj_set_pos(g_archive_queue_scroll_track,
                   queue_panel_w - margin - scroll_width, rows_top);
    lv_obj_set_style_bg_color(g_archive_queue_scroll_track, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_archive_queue_scroll_track, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(g_archive_queue_scroll_track, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(g_archive_queue_scroll_track, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    g_archive_queue_scroll_thumb = lv_obj_create(g_archive_queue_scroll_track);
    lv_obj_remove_style_all(g_archive_queue_scroll_thumb);
    lv_obj_set_size(g_archive_queue_scroll_thumb, scroll_width, queue_rows_h);
    lv_obj_set_pos(g_archive_queue_scroll_thumb, 0, 0);
    lv_obj_set_style_bg_color(g_archive_queue_scroll_thumb, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_archive_queue_scroll_thumb, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(g_archive_queue_scroll_thumb, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(g_archive_queue_scroll_thumb, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    if (!compact_queue) {
      const int content_width = entry_width - 2 * inset;
      const int column_gap = ui_px(3);
      const int available_width = content_width - column_gap * 5;
      const int name_width = available_width * 32 / 100;
      const int progress_width = available_width * 23 / 100;
      const int percent_width = available_width * 7 / 100;
      const int amount_width = available_width * 18 / 100;
      const int eta_width = available_width * 10 / 100;
      const int speed_width = available_width - name_width - progress_width -
                              percent_width - amount_width - eta_width;
      const int column_widths[] = {name_width, progress_width, percent_width,
                                   amount_width, eta_width, speed_width};
      const int column_xs[] = {margin + inset,
          margin + inset + name_width + column_gap,
          margin + inset + name_width + progress_width + column_gap * 2,
          margin + inset + name_width + progress_width + percent_width + column_gap * 3,
          margin + inset + name_width + progress_width + percent_width + amount_width + column_gap * 4,
          margin + inset + name_width + progress_width + percent_width + amount_width + eta_width + column_gap * 5};
      const char *column_names[] = {"NAME / DESTINATION", "PROGRESS", "%",
                                    "SIZE", "EST. TIME", "SPEED"};
      const int column_aligns[] = {LV_TEXT_ALIGN_LEFT, LV_TEXT_ALIGN_CENTER,
                                   LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_CENTER,
                                   LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_CENTER};
      for (int column = 0; column < 6; column++) {
        lv_obj_t *label = lv_label_create(queue_panel);
        lv_label_set_text(label, column_names[column]);
        lv_obj_set_width(label, column_widths[column]);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, lv_color_hex(COL_MUTED), LV_PART_MAIN);
        lv_obj_set_style_text_align(label, column_aligns[column], LV_PART_MAIN);
        lv_obj_set_pos(label, column_xs[column], rows_top - ui_px(17));
      }
    }
    g_archive_queue_empty = lv_label_create(queue_panel);
    lv_label_set_text(g_archive_queue_empty, "Nothing downloading yet\nNew downloads will appear here");
    lv_obj_set_style_text_align(g_archive_queue_empty, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_queue_empty, g_canvas_w < 800 ? &lv_font_montserrat_14 : &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(g_archive_queue_empty, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_center(g_archive_queue_empty);
    g_archive_queue_hint = lv_label_create(queue_panel);
    lv_obj_set_width(g_archive_queue_hint, queue_panel_w - ui_px(24));
    lv_obj_set_style_text_font(g_archive_queue_hint, g_canvas_w < 800 ? &lv_font_montserrat_12 : &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(g_archive_queue_hint, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_align(g_archive_queue_hint, LV_ALIGN_TOP_LEFT, ui_px(12), ui_px(32));
    const int queue_button_widths[] = {
      queue_panel_w * 16 / 100, queue_panel_w * 13 / 100,
      queue_panel_w * 20 / 100, queue_panel_w * 16 / 100,
      queue_panel_w * 12 / 100
    };
    lv_obj_t **queue_button_slots[] = {
      &g_archive_queue_remove_button, &g_archive_queue_play_button,
      &g_archive_queue_pause_button, &g_archive_queue_clear_button,
      &g_archive_queue_close_button
    };
    const intptr_t queue_button_actions[] = {
      ARCHIVE_ACTION_QUEUE_REMOVE, ARCHIVE_ACTION_QUEUE_PLAY,
      ARCHIVE_ACTION_QUEUE_TOGGLE_PAUSE, ARCHIVE_ACTION_QUEUE_CLEAR,
      ARCHIVE_ACTION_QUEUE_CLOSE
    };
    const char *queue_button_text[] = {
      "Remove", "Play", g_archive_queue_paused ? "Resume queue" : "Pause queue",
      "Clear done", "Back"
    };
    const int queue_button_focus[] = {1, 2, 3, 4, 5};
    int right_offset = ui_px(6);
    for (int button = 4; button >= 0; button--) {
      lv_obj_t *control = lv_button_create(queue_panel);
      *queue_button_slots[button] = control;
      lv_obj_set_size(control, queue_button_widths[button], bottom_h);
      lv_obj_align(control, LV_ALIGN_BOTTOM_RIGHT, -right_offset, -ui_px(4));
      style_button(control, g_archive_queue_focus == queue_button_focus[button]);
      lv_obj_add_event_cb(control, toolbar_button_event, LV_EVENT_CLICKED,
                          (void *)queue_button_actions[button]);
      lv_obj_t *label = lv_label_create(control);
      if (button == 2) g_archive_queue_pause_label = label;
      lv_label_set_text(label, queue_button_text[button]);
      lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
      lv_obj_set_width(label, queue_button_widths[button] - ui_px(8));
      lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
      lv_obj_set_style_text_font(label, g_canvas_w < 800 ? &lv_font_montserrat_12 : &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_center(label);
      right_offset += queue_button_widths[button] + ui_px(6);
    }
    /* A row tap opens an explicit action sheet. It is also reachable with
     * the controller: D-pad chooses an action, A confirms, and B dismisses. */
    g_archive_queue_action_overlay = lv_obj_create(g_archive_queue_overlay);
    lv_obj_remove_style_all(g_archive_queue_action_overlay);
    lv_obj_set_size(g_archive_queue_action_overlay, queue_panel_w, queue_panel_h);
    lv_obj_center(g_archive_queue_action_overlay);
    lv_obj_set_style_bg_color(g_archive_queue_action_overlay, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_archive_queue_action_overlay, LV_OPA_60, LV_PART_MAIN);
    lv_obj_clear_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_archive_queue_action_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *action_panel = lv_obj_create(g_archive_queue_action_overlay);
    const int action_panel_w = queue_panel_w * 72 / 100;
    const int action_panel_h = g_canvas_h < 360 ? ui_px(142) : ui_px(176);
    lv_obj_set_size(action_panel, action_panel_w, action_panel_h);
    lv_obj_center(action_panel);
    lv_obj_set_style_bg_color(action_panel, lv_color_hex(COL_PANEL), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(action_panel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(action_panel, lv_color_hex(COL_ACCENT), LV_PART_MAIN);
    lv_obj_set_style_border_width(action_panel, ui_px(2), LV_PART_MAIN);
    lv_obj_set_style_radius(action_panel, ui_px(12), LV_PART_MAIN);
    lv_obj_clear_flag(action_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *action_title = lv_label_create(action_panel);
    lv_label_set_text(action_title, "Download actions");
    lv_obj_set_style_text_color(action_title, lv_color_hex(COL_TEXT), LV_PART_MAIN);
    lv_obj_set_style_text_font(action_title, g_canvas_w < 800 ? &lv_font_montserrat_14 : &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_align(action_title, LV_ALIGN_TOP_MID, 0, ui_px(10));
    g_archive_queue_action_name = lv_label_create(action_panel);
    lv_label_set_long_mode(g_archive_queue_action_name, LV_LABEL_LONG_DOT);
    lv_obj_set_width(g_archive_queue_action_name, action_panel_w - ui_px(24));
    lv_obj_set_style_text_color(g_archive_queue_action_name, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_obj_set_style_text_font(g_archive_queue_action_name, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(g_archive_queue_action_name, LV_ALIGN_TOP_MID, 0, ui_px(36));
    const char *action_labels[] = {"Play", "Remove from list", "Cancel"};
    const intptr_t action_codes[] = {ARCHIVE_ACTION_QUEUE_PLAY, ARCHIVE_ACTION_QUEUE_REMOVE,
                                     ARCHIVE_ACTION_QUEUE_POPUP_CANCEL};
    const int action_gap = ui_px(8);
    const int action_button_w = (action_panel_w - ui_px(24) - action_gap * 2) / 3;
    const int action_button_h = g_canvas_h < 360 ? ui_px(30) : ui_px(38);
    for (int button = 0; button < 3; button++) {
      lv_obj_t *control = lv_button_create(action_panel);
      g_archive_queue_action_buttons[button] = control;
      lv_obj_set_size(control, action_button_w, action_button_h);
      lv_obj_align(control, LV_ALIGN_BOTTOM_LEFT,
                   ui_px(8) + button * (action_button_w + action_gap), -ui_px(10));
      style_button(control, button == g_archive_queue_action_focus);
      lv_obj_add_event_cb(control, archive_queue_action_button_event, LV_EVENT_CLICKED,
                          (void *)action_codes[button]);
      lv_obj_t *label = lv_label_create(control);
      lv_label_set_text(label, action_labels[button]);
      lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
      lv_obj_set_width(label, action_button_w - ui_px(8));
      lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
      lv_obj_set_style_text_font(label, g_canvas_w < 800 ? &lv_font_montserrat_12 : &lv_font_montserrat_14, LV_PART_MAIN);
      lv_obj_center(label);
    }
    (void)update_archive_download_dialog_on_host(NULL);
    if (!g_archive_queue_open) lv_obj_add_flag(g_archive_queue_overlay, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_t *status = lv_label_create(screen);g_footer_label=status;
    lv_label_set_text_fmt(status, "%s   L/R SOURCE   %s   START FAV   SELECT SETTINGS",
                          g_favorites_mode ? "FAVORITES" : source_label(g_source),
                          archive_context_favorite_path() != NULL ? "X STAR FOLDER  Y QUEUE" : "Y STAR");
    lv_obj_set_style_text_color(status, lv_color_hex(COL_MUTED), LV_PART_MAIN);
    lv_label_set_long_mode(status, LV_LABEL_LONG_DOT);
    lv_obj_set_width(status, g_canvas_w - 2 * margin - count_w - footer_gap);
    lv_obj_align(status, LV_ALIGN_BOTTOM_LEFT, margin, -ui_px(8));
  }
  g_count_label = lv_label_create(screen);
  lv_label_set_text_fmt(g_count_label, "%d%s ITEMS", g_view_count,
                        g_catalog_limited ? "+" : "");
  lv_label_set_long_mode(g_count_label, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(g_count_label, count_w);
  lv_obj_set_style_text_color(g_count_label, lv_color_hex(COL_OK), LV_PART_MAIN);
  lv_obj_set_style_text_font(g_count_label, &lv_font_montserrat_14, LV_PART_MAIN);
  lv_obj_set_style_text_align(g_count_label, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
  lv_obj_align(g_count_label, LV_ALIGN_BOTTOM_RIGHT, -margin,
               g_source == SOURCE_ARCHIVE ? -ui_px(18) : -ui_px(8));
  sync_keyboard_layout();
  if (g_rom_picker_active) (void)build_rom_picker_overlay(screen);
  /* Ensure the first worker-side timer pass has a dirty screen to render. */
  (void)update_archive_download_dialog_on_host(NULL);
  lv_obj_invalidate(screen);
  tooltip_configure();
  if (g_mouse_cursor != NULL) lv_obj_move_foreground(g_mouse_cursor);
  return 0;
}
