/* Internet Archive app: Detail page, covers, worker jobs, favorites and preferences.
 * Part of ui/main.c (included there, one translation unit). */

static void release_detail_cover(void)
{
  if (g_detail_cover_pixels != NULL && g_svc != NULL && g_svc->mem_free != NULL)
    g_svc->mem_free(g_detail_cover_pixels);
  g_detail_cover_pixels = NULL;
  g_detail_cover_width = 0;
  g_detail_cover_height = 0;
}

/* png_load_rgb565() also supports the bare-panel renderer and returns its
 * byte/channel-swizzled pixels. LVGL image descriptors need ordinary
 * little-endian RGB565, so undo that display-specific transform here. */
static void restore_lvgl_rgb565(uint16_t *pixels, size_t count)
{
  if (pixels == NULL) return;
  for (size_t i = 0; i < count; i++) {
    if((i&4095U)==0 && __atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE))return;
    const uint16_t panel_pixel = pixels[i];
    const uint16_t rgb_swapped =
        (uint16_t)(((panel_pixel & 0x001FU) << 11) |
                   (panel_pixel & 0x07E0U) |
                   ((panel_pixel >> 11) & 0x001FU));
    pixels[i] = (uint16_t)((rgb_swapped >> 8) | (rgb_swapped << 8));
  }
}

static bool replace_package_suffix(const char *path, char *out, size_t capacity,
                                   const char *suffix)
{
  if (path == NULL || out == NULL || capacity == 0) return false;
  copy_text(out, capacity, path);
  size_t length = strlen(out);
  if (length < 4 || !ends_with(out, ".pax")) return false;
  length -= 4;
  if (length + strlen(suffix) + 1 > capacity) return false;
  memcpy(out + length, suffix, strlen(suffix) + 1);
  return true;
}

typedef struct {const char *path;char *buffer;int capacity;} FileJob;
static int read_file_job(void *argument)
{
  FileJob *job=argument;
  if(!g_svc->file_open || !g_svc->file_read || !g_svc->file_close || job->capacity<2)return -1;
  void *file=g_svc->file_open(job->path,"rb");if(!file)return -1;
  int bytes=(int)g_svc->file_read(job->buffer,1,job->capacity-1,file);
  (void)g_svc->file_close(file);job->buffer[bytes]=0;return bytes ? bytes : -1;
}
static int read_json_file(const char *path)
{
  FileJob job={path,g_remote,sizeof(g_remote)};return io_run(read_file_job,&job);
}
static int list_directory_job(void *argument)
{
  FileJob *job=argument;return g_svc->file_list_dir(job->path,job->buffer,job->capacity);
}
static int list_directory_async(const char *path,char *buffer,int capacity)
{
  FileJob job={path,buffer,capacity};return io_run(list_directory_job,&job);
}
typedef struct {const char *path;pax_file_stat_t *out;} StatJob;
static int stat_job(void *argument){StatJob *job=argument;return g_svc->file_stat(job->path,job->out);}
static int stat_async(const char *path,pax_file_stat_t *out){StatJob job={path,out};return io_run(stat_job,&job);}

static bool detail_package_present(const char *name, char *path, size_t capacity)
{
  if (g_svc == NULL || g_svc->file_stat == NULL || name == NULL || name[0] == '\0') return false;
  char safe_name[NAME_BYTES];
  size_t used = 0;
  for (size_t i = 0; name[i] != '\0' && used + 1 < sizeof(safe_name); i++) {
    const char c = name[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '-')
      safe_name[used++] = c;
  }
  safe_name[used] = '\0';
  if (used == 0) return false;
  const char *roots[] = {"/sd/roms/pax/", "/usb/roms/pax/"};
  for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
    char candidate[PATH_BYTES];
    copy_text(candidate, sizeof(candidate), roots[i]);
    if (!append_text_checked(candidate, sizeof(candidate), safe_name) ||
        !append_text_checked(candidate, sizeof(candidate), ".pax")) continue;
    pax_file_stat_t info = {0};
    if (stat_async(candidate, &info) == 0 && !info.is_dir) {
      copy_text(path, capacity, candidate);
      return true;
    }
  }
  return false;
}

/* Compare the three numeric components used by our PAX package versions.
 * A zero result also means the strings were equal or not parseable; only a
 * strictly newer remote version is advertised as an update. */
static int compare_package_versions(const char *local, const char *remote)
{
  if (local == NULL || remote == NULL || local[0] == '\0' || remote[0] == '\0') return 0;
  for (int part = 0; part < 3; part++) {
    while (*local == 'v' || *local == 'V' || *local == ' ') local++;
    while (*remote == 'v' || *remote == 'V' || *remote == ' ') remote++;
    if (*local < '0' || *local > '9' || *remote < '0' || *remote > '9') return 0;
    uint32_t a = 0, b = 0;
    while (*local >= '0' && *local <= '9') {
      a = a * 10U + (uint32_t)(*local++ - '0');
      if (a > 1000000U) return 0;
    }
    while (*remote >= '0' && *remote <= '9') {
      b = b * 10U + (uint32_t)(*remote++ - '0');
      if (b > 1000000U) return 0;
    }
    if (a != b) return a < b ? -1 : 1;
    if (part < 2) {
      if (*local == '.') local++;
      else if (*local != '\0' && *local != '-') return 0;
      if (*remote == '.') remote++;
      else if (*remote != '\0' && *remote != '-') return 0;
    }
  }
  return 0;
}

static bool remove_detail_package(void)
{
  if (g_svc == NULL || g_svc->file_remove == NULL || g_detail_local_path[0] == '\0')
    return false;
  if (g_svc->file_remove(g_detail_local_path) != 0) return false;
  char sidecar[PATH_BYTES];
  if (replace_package_suffix(g_detail_local_path, sidecar, sizeof(sidecar), ".json"))
    (void)g_svc->file_remove(sidecar);
  for (int i = 0; i < g_favorite_count; i++) {
    if (strcmp(g_favorite_paths[i], g_detail_local_path) != 0) continue;
    for (int next = i + 1; next < g_favorite_count; next++)
      copy_text(g_favorite_paths[next - 1], PATH_BYTES, g_favorite_paths[next]);
    g_favorite_count--;
    save_favorites();
    break;
  }
  g_detail_local_path[0] = '\0';
  g_detail_recipe_path[0] = '\0';
  g_detail_is_installed = false;
  g_detail_uninstall_confirm = false;
  copy_text(g_install_status, sizeof(g_install_status), "App removed; its ROMs and save files were left untouched.");
  return true;
}

typedef struct {uint16_t *pixels;uint16_t width,height;} ImageResult;
static void image_release(ImageResult *image)
{
  if(image->pixels)g_svc->mem_free(image->pixels);
  *image=(ImageResult){0};
}
static lv_image_dsc_t image_descriptor(const ImageResult *image)
{
  return (lv_image_dsc_t){
    .header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_RGB565,
      .w=image->width,.h=image->height,.stride=(uint16_t)(image->width*2)},
    .data_size=(uint32_t)image->width*image->height*2,.data=(const uint8_t *)image->pixels
  };
}
static const char *g_work_text;
static int update_work_on_host(void *unused)
{
  (void)unused;
  if(!g_display)return 0;
  if(!g_work_label){
    g_work_label=lv_label_create(lv_display_get_screen_active(g_display));
    lv_obj_set_style_text_font(g_work_label,&lv_font_montserrat_14,LV_PART_MAIN);
    lv_obj_set_style_text_color(g_work_label,lv_color_hex(COL_ACCENT),LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_work_label,lv_color_hex(COL_PANEL),LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_work_label,LV_OPA_COVER,LV_PART_MAIN);
    lv_obj_set_style_pad_all(g_work_label,ui_px(2),LV_PART_MAIN);
    lv_obj_clear_flag(g_work_label,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(g_work_label,LV_ALIGN_BOTTOM_RIGHT,-ui_px(8),-ui_px(2));
  }
  if(g_work_text){
    lv_label_set_text(g_work_label,g_work_text);lv_obj_clear_flag(g_work_label,LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g_work_label);
  }else lv_obj_add_flag(g_work_label,LV_OBJ_FLAG_HIDDEN);
  return 0;
}
static void work_status(const char *text)
{
  g_work_text=text ? text : (g_transfer_busy ? g_transfer_message : NULL);
  if(g_display)(void)g_svc->ui_call_sync(update_work_on_host,NULL,1000);
}

typedef struct {int storage,mounted;} MountJob;
static int mount_job(void *argument)
{
  const MountJob *job=argument;
  return g_svc->storage_set_mounted ? g_svc->storage_set_mounted(job->storage,job->mounted) : -1;
}
static int network_apply_job(void *argument)
{
  return g_svc->network_config_set ? g_svc->network_config_set(argument) : -1;
}
static int wifi_apply_job(void *argument)
{
  if(!g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return -1;
  void *file=g_svc->file_open(PAX_WIFI_SETTINGS_FILE,"wb");
  if(!file)return -1;
  bool accepted=g_svc->file_write(argument,1,sizeof(pax_wifi_request_t),file)==sizeof(pax_wifi_request_t);
  return g_svc->file_close(file)==0 && accepted ? 0 : -2;
}
static int run_action(int (*function)(void *),void *argument,const char *message)
{
  if(mutations_busy())return -4;
  g_action_busy=true;
  /* Clear the action that started this job. A new action now represents a
   * distinct intent; keep its dispatch after this non-cancellable mutation. */
  g_open_index=-1;
  copy_text(g_settings_message,sizeof(g_settings_message),message);
  (void)g_svc->ui_call_sync(update_selection_on_host,NULL,1000);
  work_status(message);
  int result=io_run_committed(function,argument);
  g_action_busy=false;work_status(NULL);
  g_svc->log_printf("launcher_ui action finished: result=%d navigation=%d\n",result,g_discard_io);
  return result;
}

typedef struct {
  char url[PATH_BYTES],name[65],title[97],version[33],sha256[65];uint32_t size;
} InstallJob;
static int install_start_job(void *argument)
{
  const InstallJob *job=argument;
  return g_svc->store_install_start(job->url,job->name,job->title,job->version,job->size,job->sha256);
}

typedef struct {const char *json,*path;int length;ImageResult image;} CoverJob;
static int cover_job(void *argument)
{
  CoverJob *job=argument;
  const char *temporary_paths[2] = {DETAIL_COVER_TEMP_SD, DETAIL_COVER_TEMP_USB};
  if (job->path != NULL && has_prefix(job->path, "/usb/")) {
    temporary_paths[0] = DETAIL_COVER_TEMP_USB;
    temporary_paths[1] = DETAIL_COVER_TEMP_SD;
  }
  for (int attempt = 0; attempt < 2; attempt++) {
    if(__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE))break;
    const char *temporary = temporary_paths[attempt];
    if (!decode_base64_png_to_file(job->json,job->length,temporary)) {
      if (g_svc->file_remove != NULL) (void)g_svc->file_remove(temporary);
      continue;
    }
    /* PNGdec takes its composite background as 0x00BBGGRR. Blend the icon's
     * real alpha against the detail panel color so transparent artwork does
     * not reveal hidden magenta matte pixels. Keep the legacy decoder as a
     * compatibility fallback for older firmware. */
    const uint32_t panel_rgb = COL_BG;
    const uint32_t panel_bgr = ((panel_rgb & 0x0000FFU) << 16) |
                               (panel_rgb & 0x00FF00U) |
                               ((panel_rgb >> 16) & 0x0000FFU);
    if (g_svc->png_load_rgb565_blended != NULL)
      job->image.pixels = g_svc->png_load_rgb565_blended(
          temporary, &job->image.width, &job->image.height, panel_bgr);
    else if (g_svc->png_load_rgb565 != NULL)
      job->image.pixels = g_svc->png_load_rgb565(temporary, &job->image.width,
                                                      &job->image.height);
    if (g_svc->file_remove != NULL) (void)g_svc->file_remove(temporary);
    if (job->image.pixels != NULL && job->image.width > 0 &&
        job->image.height > 0) {
      restore_lvgl_rgb565(job->image.pixels,
                          (size_t)job->image.width * job->image.height);
      if(__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE)){image_release(&job->image);return -2;}
      /* Detail art is a small UI thumbnail, not a full-screen texture. Shrink
       * it once in-place to its final pixel dimensions so LVGL doesn't scale
       * a large image around its center (which made the art appear displaced
       * down and inward on the native 1024x600 canvas). */
      const uint16_t max_dim = (uint16_t)ui_px(28);
      const uint16_t src_w = job->image.width;
      const uint16_t src_h = job->image.height;
      const uint16_t largest = src_w > src_h ? src_w : src_h;
      if (largest > max_dim) {
        uint16_t dst_w = (uint16_t)(((uint32_t)src_w * max_dim) / largest);
        uint16_t dst_h = (uint16_t)(((uint32_t)src_h * max_dim) / largest);
        if (dst_w == 0) dst_w = 1;
        if (dst_h == 0) dst_h = 1;
        for (uint16_t y = 0; y < dst_h; y++) {
          const uint16_t sy = (uint16_t)(((uint32_t)y * src_h) / dst_h);
          for (uint16_t x = 0; x < dst_w; x++) {
            const uint16_t sx = (uint16_t)(((uint32_t)x * src_w) / dst_w);
            job->image.pixels[(size_t)y * dst_w + x] =
                job->image.pixels[(size_t)sy * src_w + sx];
          }
        }
        job->image.width = dst_w;
        job->image.height = dst_h;
      }
      return 0;
    }
    image_release(&job->image);
  }
  return -1;
}

static bool load_detail_cover(const char *json,int length,const char *json_path)
{
  release_detail_cover();
  if(!g_svc->png_load_rgb565 && !g_svc->png_load_rgb565_blended)return false;
  CoverJob job={.json=json,.path=json_path,.length=length};
  work_status("Loading artwork...");uint64_t start=timing_now();
  int result=io_run(cover_job,&job);
  timing_record(&g_image_time,timing_now()-start);work_status(NULL);
  if(result!=0){image_release(&job.image);return false;}
  g_detail_cover_pixels=job.image.pixels;g_detail_cover_width=job.image.width;g_detail_cover_height=job.image.height;
  g_detail_cover_descriptor=image_descriptor(&job.image);
  return true;
}

static bool fetch_app_detail(int index)
{
  if (index < 0 || index >= g_app_count) return false;
  release_detail_cover();
  const int source = g_item_source[index];
  g_detail_is_remote = source == SOURCE_NETWORK || source == SOURCE_STORE;
  g_detail_is_installed = false;
  g_detail_uninstall_confirm = false;
  g_detail_local_path[0] = '\0';
  g_detail_name[0] = '\0';
  g_detail_title[0] = '\0';
  g_detail_version[0] = '\0';
  g_detail_local_version[0] = '\0';
  g_detail_description[0] = '\0';
  g_detail_author[0] = '\0';
  g_detail_category[0] = '\0';
  g_detail_license[0] = '\0';
  g_detail_controls[0] = '\0';
  g_detail_file_count = 0;
  memset(&g_detail_extract_recipe, 0, sizeof(g_detail_extract_recipe));
  g_detail_action_count = DETAIL_ACTIONS_DEFAULT;
  g_detail_sha256[0] = '\0';
  g_detail_size = 0;
  g_detail_install_valid = false;
  g_detail_update_available = false;
  g_install_state = 0;
  g_install_done = 0;
  g_install_total = 0;
  copy_text(g_install_status, sizeof(g_install_status), "Reading app information...");

  const char *base = g_paths[index];
  for (const char *p = g_paths[index]; *p != '\0'; p++) if (*p == '/') base = p + 1;
  copy_text(g_detail_name, sizeof(g_detail_name), base);
  if (ends_with(g_detail_name, ".pax")) g_detail_name[strlen(g_detail_name) - 4] = '\0';
  copy_text(g_detail_title, sizeof(g_detail_title), display_name_for(index));
  if (!g_titles[index][0] && ends_with(g_detail_title, ".pax")) g_detail_title[strlen(g_detail_title) - 4] = '\0';

  if (g_detail_is_remote) {
    g_detail_is_installed = detail_package_present(g_detail_name, g_detail_local_path,
                                                    sizeof(g_detail_local_path));
    if (g_detail_is_installed) {
      char local_json[PATH_BYTES];
      if (replace_package_suffix(g_detail_local_path, local_json, sizeof(local_json), ".json")) {
        const int local_length = read_json_file(local_json);
        if (local_length > 0)
          (void)json_string_field(g_remote, local_length, "version", g_detail_local_version,
                                  sizeof(g_detail_local_version));
      }
    }
  } else {
    copy_text(g_detail_local_path, sizeof(g_detail_local_path), g_paths[index]);
    g_detail_is_installed = true;
  }

  copy_text(g_detail_file_info,sizeof(g_detail_file_info),"File: ");
  append_text(g_detail_file_info,sizeof(g_detail_file_info),g_paths[index]);
  pax_file_stat_t actual={0};
  bool have_stat=g_detail_local_path[0] && g_svc->file_stat &&
                 stat_async(g_detail_local_path,&actual)==0 && !actual.is_dir;
  if(have_stat){
    if(g_detail_is_remote){append_text(g_detail_file_info,sizeof(g_detail_file_info),"\nInstalled file: ");append_text(g_detail_file_info,sizeof(g_detail_file_info),g_detail_local_path);}
    append_text(g_detail_file_info,sizeof(g_detail_file_info),"\nSize: ");pax_info_number(g_detail_file_info,sizeof(g_detail_file_info),actual.size,1);
    append_text(g_detail_file_info,sizeof(g_detail_file_info)," bytes\nModified: ");pax_info_date(g_detail_file_info,sizeof(g_detail_file_info),actual.mtime);
  }else if(g_list_stats_valid[index]){
    append_text(g_detail_file_info,sizeof(g_detail_file_info),"\nServer size: ");
    pax_info_number(g_detail_file_info,sizeof(g_detail_file_info),g_list_stats[index].size,1);
    append_text(g_detail_file_info,sizeof(g_detail_file_info)," bytes\nServer modified: ");
    pax_info_date(g_detail_file_info,sizeof(g_detail_file_info),g_list_stats[index].mtime);
  }else append_text(g_detail_file_info,sizeof(g_detail_file_info),"\nModified: Unavailable");

  char info_path[PATH_BYTES];
  if (!replace_package_suffix(g_paths[index], info_path, sizeof(info_path), ".json")) {
    copy_text(g_install_status, sizeof(g_install_status), "No JSON sidecar for this entry; launch remains available.");
    return false;
  }
  if (g_discard_io) return false;
  if (!g_detail_is_remote) {
    copy_text(g_detail_recipe_path, sizeof(g_detail_recipe_path), info_path);
  }
  int length = g_detail_is_remote ? http_fetch(info_path, g_remote, REMOTE_BYTES) :
                                   read_json_file(info_path);
  if (length <= 0) {
    copy_text(g_install_status, sizeof(g_install_status),
              "JSON unavailable; this app can still be launched.");
    return false;
  }

  char value[DETAIL_TEXT_BYTES];
  if (json_string_field(g_remote, length, "name", value, sizeof(value)) && value[0] != '\0')
    copy_text(g_detail_name, sizeof(g_detail_name), value);
  if (json_string_field(g_remote, length, "title", value, sizeof(value)) && value[0] != '\0')
    copy_text(g_detail_title, sizeof(g_detail_title), value);
  if (!json_string_field(g_remote, length, "version", g_detail_version,
                         sizeof(g_detail_version))) g_detail_version[0] = '\0';
  if (!json_string_field(g_remote, length, "description", g_detail_description,
                         sizeof(g_detail_description)) || g_detail_description[0] == '\0')
    (void)json_string_field(g_remote, length, "about", g_detail_description,
                            sizeof(g_detail_description));
  (void)json_string_field(g_remote, length, "author", g_detail_author, sizeof(g_detail_author));
  (void)json_string_field(g_remote, length, "category", g_detail_category, sizeof(g_detail_category));
  (void)json_string_field(g_remote, length, "license", g_detail_license, sizeof(g_detail_license));
  json_string_array_field(g_remote, length, "controls", g_detail_controls,
                          sizeof(g_detail_controls));
  detail_collect_required_files(g_remote, length);
  detail_load_extract_recipe(g_remote, length);
  (void)json_string_field(g_remote, length, "sha256", g_detail_sha256, sizeof(g_detail_sha256));
  (void)json_uint_field(g_remote, length, "size", &g_detail_size);
  if (!g_detail_is_remote)
    copy_text(g_detail_local_version, sizeof(g_detail_local_version), g_detail_version);
  else {
    if (!g_detail_is_installed)
      g_detail_is_installed = detail_package_present(g_detail_name, g_detail_local_path,
                                                      sizeof(g_detail_local_path));
    if (g_detail_is_installed && g_detail_local_version[0] != '\0' &&
        g_detail_version[0] != '\0')
      g_detail_update_available = compare_package_versions(g_detail_local_version,
                                                           g_detail_version) < 0;
  }
  g_detail_install_valid = g_detail_is_remote && g_detail_size > 0 &&
                           g_detail_sha256[0] != '\0' && strlen(g_detail_sha256) == 64 &&
                           g_detail_version[0] != '\0' && g_detail_name[0] != '\0' &&
                           g_svc->store_install_start != NULL;
  (void)load_detail_cover(g_remote, length, info_path);
  if (!g_detail_is_remote) {
    copy_text(g_install_status, sizeof(g_install_status),
              "Local app information loaded; CHECK STORE for the latest version.");
  } else if (g_detail_install_valid) {
    if (!g_detail_is_installed)
      copy_text(g_install_status, sizeof(g_install_status), "Verified network package; choose INSTALL to save it.");
    else if (g_detail_update_available)
      copy_text(g_install_status, sizeof(g_install_status), "A newer network version is available to install.");
    else if (g_detail_local_version[0] != '\0')
      copy_text(g_install_status, sizeof(g_install_status), "Installed app is already at this version.");
    else
      copy_text(g_install_status, sizeof(g_install_status), "Installed package found; version comparison is unavailable.");
  } else {
    copy_text(g_install_status, sizeof(g_install_status), "Listing loaded; install metadata is incomplete.");
  }
  return true;
}

/* Read committed local metadata only; keep the Store listing and artwork in place. */
static void refresh_installed_detail(void)
{
  g_detail_is_installed = detail_package_present(g_detail_name, g_detail_local_path,
                                                sizeof(g_detail_local_path));
  g_detail_local_version[0] = '\0';
  g_detail_update_available = false;
  g_detail_uninstall_confirm = false;
  char path[PATH_BYTES];
  if (!g_detail_is_installed ||
      !replace_package_suffix(g_detail_local_path, path, sizeof(path), ".json")) return;
  const int length = read_json_file(path);
  if (length > 0)
    (void)json_string_field(g_remote, length, "version", g_detail_local_version,
                            sizeof(g_detail_local_version));
  if (g_detail_local_version[0] && g_detail_version[0])
    g_detail_update_available = compare_package_versions(g_detail_local_version,
                                                         g_detail_version) < 0;
}

static void detail_version_text(char *version_text, size_t capacity)
{
  if (g_detail_version[0] != '\0') {
    copy_text(version_text, capacity, g_detail_is_remote ? "STORE " : "VERSION ");
    append_text(version_text, capacity, g_detail_version);
    if (g_detail_is_remote && g_detail_is_installed && g_detail_local_version[0] != '\0') {
      append_text(version_text, capacity, "  |  LOCAL ");
      append_text(version_text, capacity, g_detail_local_version);
      append_text(version_text, capacity,
                  g_detail_update_available ? "  |  UPDATE AVAILABLE" : "  |  CURRENT");
    } else if (g_detail_size > 0) {
      append_text(version_text, capacity, "  |  ");
      append_uint(version_text, capacity, g_detail_size / 1024U);
      append_text(version_text, capacity, " KB");
    }
  } else {
    copy_text(version_text, capacity, g_detail_is_installed ?
              "INSTALLED APP" : "NETWORK APP");
    if (g_detail_size > 0) {
      append_text(version_text, capacity, "  |  ");
      append_uint(version_text, capacity, g_detail_size / 1024U);
      append_text(version_text, capacity, " KB");
    }
  }
}

static const char *detail_action_text(int action)
{
  if(action==1 && g_detail_is_remote && (g_action_busy || g_transfer_busy))return "INSTALLING...";
  if (action == 0) return "LAUNCH";
  if (action == 1)
    return g_detail_is_remote ? (g_detail_is_installed ?
           (g_detail_update_available ? "UPDATE" : "REINSTALL") : "INSTALL") : "CHECK STORE";
  if (action == 2) {
    if (!g_detail_is_installed) return "REMOVE";
    return g_detail_uninstall_confirm ? "CONFIRM REMOVE" : "UNINSTALL";
  }
  if (action == 3)
    return g_detail_extract_recipe.valid ? "GET GAME DATA" : "BACK";
  return "BACK";
}

static const char *display_name_for(int index)
{
  if (index < 0 || index >= MAX_APPS) return "PAX";
  if (g_titles[index][0] != '\0') return g_titles[index];
  if (g_names[index][0] != '\0') return g_names[index];

  /* Older loader builds and a partially populated directory buffer can leave
   * the short name empty even though the full path is valid.  The path is
   * authoritative, so derive the visible filename from it rather than
   * exposing an unhelpful placeholder. */
  const char *path = g_paths[index];
  const char *base = path;
  for (const char *cursor = path; cursor != NULL && *cursor != '\0'; cursor++) {
    if (*cursor == '/') base = cursor + 1;
  }
  if (*base != '\0') return base;
  return "PAX";
}

static bool path_is_favorite(const char *path)
{
  for (int i = 0; i < g_favorite_count; i++) {
    size_t j = 0;
    while (g_favorite_paths[i][j] != '\0' && path[j] != '\0' &&
           g_favorite_paths[i][j] == path[j]) j++;
    if (g_favorite_paths[i][j] == '\0' && path[j] == '\0') return true;
  }
  return false;
}

static void save_favorites(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_write == NULL ||
      g_svc->file_close == NULL) return;
  void *file = g_svc->file_open(FAVORITES_FILE, "w");
  if (file == NULL) {
    g_svc->log_printf("launcher_ui: could not save favorites (%s)\n", FAVORITES_FILE);
    return;
  }
  for (int i = 0; i < g_favorite_count; i++) {
    const size_t length = strlen(g_favorite_paths[i]);
    if (length > 0) (void)g_svc->file_write(g_favorite_paths[i], 1, length, file);
    (void)g_svc->file_write("\n", 1, 1, file);
  }
  (void)g_svc->file_close(file);
}

static void load_favorites(void)
{
  g_favorite_count = 0;
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_read == NULL ||
      g_svc->file_close == NULL) return;
  void *file = g_svc->file_open(FAVORITES_FILE, "r");
  if (file == NULL) return;
  char path[PATH_BYTES];
  size_t used = 0;
  while (g_favorite_count < MAX_FAVORITES) {
    char c = '\0';
    if (g_svc->file_read(&c, 1, 1, file) != 1) break;
    if (c == '\n' || c == '\r') {
      if (used > 0) {
        path[used] = '\0';
        if (ends_with(path, ".pax") || archive_favorite_url_valid(path)) {
          copy_text(g_favorite_paths[g_favorite_count], PATH_BYTES, path);
          g_favorite_count++;
        }
        used = 0;
      }
    } else if (used + 1 < sizeof(path)) {
      path[used++] = c;
    }
  }
  if (used > 0 && g_favorite_count < MAX_FAVORITES) {
    path[used] = '\0';
    if (ends_with(path, ".pax") || archive_favorite_url_valid(path)) {
      copy_text(g_favorite_paths[g_favorite_count], PATH_BYTES, path);
      g_favorite_count++;
    }
  }
  (void)g_svc->file_close(file);
}

static int source_for_path(const char *path)
{
  if (has_prefix_ascii_case_insensitive(path, "http://archive.org/download/") ||
      has_prefix_ascii_case_insensitive(path, "https://archive.org/download/")) return SOURCE_ARCHIVE;
  if (has_prefix(path, "https://")) return SOURCE_STORE;
  if (has_prefix(path, "http://")) return SOURCE_NETWORK;
  return SOURCE_STORAGE;
}

static void load_favorites_as_catalog(void)
{
  g_app_count = 0;
  load_favorites();
  for (int i = 0; i < g_favorite_count && i < MAX_FAVORITES; i++) {
    if(!catalog_reserve(i+1))break;
    copy_text(g_paths[i], PATH_BYTES, g_favorite_paths[i]);
    g_item_source[i] = source_for_path(g_paths[i]);
    const char *base = g_paths[i];
    for (const char *p = g_paths[i]; *p != '\0'; p++)
      if (*p == '/') base = p + 1;
    if (g_item_source[i] == SOURCE_ARCHIVE) {
      if (g_paths[i][strlen(g_paths[i]) - 1] == '/') {
        char folder_name[NAME_BYTES];
        size_t folder_length = strlen(g_paths[i]);
        while (folder_length > 0 && g_paths[i][folder_length - 1] == '/') folder_length--;
        size_t start = folder_length;
        while (start > 0 && g_paths[i][start - 1] != '/') start--;
        const size_t count = folder_length - start < sizeof(folder_name) - 1 ?
                             folder_length - start : sizeof(folder_name) - 1;
        memcpy(folder_name, g_paths[i] + start, count);
        folder_name[count] = '\0';
        archive_url_decode(g_names[i], NAME_BYTES, folder_name, (int)count);
        g_archive_filenames[i][0] = '\0';
        g_archive_record_type[i] = ARCHIVE_RECORD_DIRECTORY;
      } else {
        archive_url_decode(g_archive_filenames[i], sizeof(g_archive_filenames[i]), base,
                           (int)strlen(base));
        copy_text(g_names[i], NAME_BYTES, g_archive_filenames[i]);
        g_archive_record_type[i] = ends_with(g_archive_filenames[i], ".zip") ?
                                   ARCHIVE_RECORD_ZIP : ARCHIVE_RECORD_MEMBER;
      }
      g_archive_estimated_sizes[i] = 0;
    } else {
      copy_text(g_names[i], NAME_BYTES, base);
      g_archive_filenames[i][0] = '\0';
      g_archive_record_type[i] = 0;
      g_archive_estimated_sizes[i] = 0;
    }
    g_app_count++;
  }
}

static bool contains_case_insensitive(const char *text, const char *query)
{
  if (query == NULL || query[0] == '\0') return true;
  if (text == NULL) return false;
  for (size_t start = 0; text[start] != '\0'; start++) {
    size_t i = 0;
    while (query[i] != '\0' && text[start + i] != '\0') {
      char a = text[start + i];
      char b = query[i];
      if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
      if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
      if (a != b) break;
      i++;
    }
    if (query[i] == '\0') return true;
  }
  return false;
}

static void apply_filter(void)
{
  g_view_count = 0;
  /* Top-level Archive search has already been applied server-side; filtering
   * those results again locally would hide matches for IA query syntax. Item,
   * folder and ZIP member lists are local catalogs and must remain searchable. */
  const bool apply_search = g_source != SOURCE_ARCHIVE ||
                            g_archive_level != ARCHIVE_LEVEL_SEARCH;
  for (int i = 0; i < g_app_count; i++) {
    if (g_favorites_mode && !path_is_favorite(g_paths[i])) continue;
    if (apply_search && !contains_case_insensitive(display_name_for(i), g_search_text) &&
        !contains_case_insensitive(g_names[i], g_search_text) &&
        !contains_case_insensitive(g_paths[i], g_search_text)) continue;
    g_visible_indices[g_view_count++] = i;
  }
  /* Stable index-only merge sort stays responsive with thousands of records.
   * Scratch is PAX data/PSRAM, never an 8 KiB task-stack allocation. */
  if(g_sort_mode!=PAX_SORT_SOURCE){
    static int scratch[MAX_APPS];
    for(int width=1;width<g_view_count;width*=2){
      for(int first=0;first<g_view_count;first+=width*2){
        int mid=first+width,end=first+width*2;
        if(mid>g_view_count)mid=g_view_count;if(end>g_view_count)end=g_view_count;
        int left=first,right=mid,out=first;
        while(left<mid && right<end){
          int a=g_visible_indices[left],b=g_visible_indices[right];
          int order=pax_sort_compare(g_sort_mode,display_name_for(a),g_paths[a],g_list_stats_valid[a] ? &g_list_stats[a]:NULL,
              display_name_for(b),g_paths[b],g_list_stats_valid[b] ? &g_list_stats[b]:NULL);
          scratch[out++]=order<=0 ? g_visible_indices[left++]:g_visible_indices[right++];
        }
        while(left<mid)scratch[out++]=g_visible_indices[left++];
        while(right<end)scratch[out++]=g_visible_indices[right++];
      }
      memcpy(g_visible_indices,scratch,(size_t)g_view_count*sizeof(int));
    }
  }
  if (g_selected >= g_view_count) g_selected = g_view_count > 0 ? g_view_count - 1 : 0;
  if (g_selected < 0) g_selected = 0;
  g_first_visible = g_selected >= VISIBLE_ROWS ? g_selected - VISIBLE_ROWS + 1 : 0;
  const int max_first = g_view_count > VISIBLE_ROWS ? g_view_count - VISIBLE_ROWS : 0;
  if (g_first_visible > max_first) g_first_visible = max_first;
}

static int selected_record_index(void)
{
  if (g_selected < 0 || g_selected >= g_view_count) return -1;
  return g_visible_indices[g_selected];
}

static const char *archive_context_favorite_path(void)
{
  if (g_source != SOURCE_ARCHIVE || g_favorites_mode) return NULL;
  if (g_archive_level == ARCHIVE_LEVEL_DIRECTORY && g_archive_directory_url[0] != '\0')
    return g_archive_directory_url;
  if (g_archive_level == ARCHIVE_LEVEL_ZIP && g_archive_zip_url[0] != '\0')
    return g_archive_zip_url;
  return NULL;
}

static bool favorite_allowed(int record)
{
  if (record < 0 || record >= g_app_count) return false;
  return g_item_source[record] != SOURCE_ARCHIVE ||
         g_archive_record_type[record] == ARCHIVE_RECORD_FILE ||
         g_archive_record_type[record] == ARCHIVE_RECORD_MEMBER ||
         g_archive_record_type[record] == ARCHIVE_RECORD_DIRECTORY ||
         g_archive_record_type[record] == ARCHIVE_RECORD_ZIP;
}

static void toggle_favorite_path(const char *path)
{
  if (path == NULL || path[0] == '\0') return;
  if ((has_prefix(path, "http://archive.org/download/") ||
       has_prefix(path, "https://archive.org/download/")) &&
      !archive_favorite_url_valid(path)) return;
  for (int i = 0; i < g_favorite_count; i++) {
    if (strcmp(g_favorite_paths[i], path) == 0) {
      for (int next = i + 1; next < g_favorite_count; next++)
        copy_text(g_favorite_paths[next - 1], PATH_BYTES, g_favorite_paths[next]);
      g_favorite_count--;
      save_favorites();
      apply_filter();
      return;
    }
  }
  if (g_favorite_count < MAX_FAVORITES) {
    copy_text(g_favorite_paths[g_favorite_count++], PATH_BYTES, path);
    save_favorites();
  }
  apply_filter();
}

static void toggle_selected_favorite(void)
{
  const int record = selected_record_index();
  if (!favorite_allowed(record)) return;
  toggle_favorite_path(g_paths[record]);
}

static void toggle_archive_context_favorite(void)
{
  const char *path = archive_context_favorite_path();
  if (path == NULL) return;
  toggle_favorite_path(path);
  copy_text(g_archive_status, sizeof(g_archive_status),
            path_is_favorite(path) ? "Folder saved to Favorites" : "Folder removed from Favorites");
}

static bool read_small_file(const char *path, char *out, size_t capacity)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_read == NULL ||
      g_svc->file_close == NULL || out == NULL || capacity < 2) return false;
  void *file = g_svc->file_open(path, "r");
  if (file == NULL) return false;
  size_t used = 0;
  while (used + 1 < capacity && g_svc->file_read(&out[used], 1, 1, file) == 1) {
    if (out[used] == '\n' || out[used] == '\r') break;
    used++;
  }
  out[used] = '\0';
  (void)g_svc->file_close(file);
  return used > 0;
}

static void load_app_details_preference(void)
{
  char enabled[12];
  /* This is a new option, so a missing preference intentionally keeps the
   * improved details-first behavior enabled by default. */
  g_app_details_enabled = !read_small_file(APP_DETAILS_PREF_FILE, enabled, sizeof(enabled)) ||
                          (enabled[0] != '0' && enabled[0] != 'n' && enabled[0] != 'N');
}

static bool save_app_details_preference(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_write == NULL ||
      g_svc->file_close == NULL) return false;
  void *file = g_svc->file_open(APP_DETAILS_PREF_FILE, "w");
  if (file == NULL) return false;
  const char *value = g_app_details_enabled ? "1\n" : "0\n";
  const bool saved = g_svc->file_write(value, 1, 2, file) == 2;
  return g_svc->file_close(file) == 0 && saved;
}

static void load_tooltips_preference(void)
{
  char value[12];
  g_tooltips_enabled = !read_small_file(TOOLTIPS_PREF_FILE,value,sizeof(value)) || value[0]!='0';
}

static bool save_tooltips_preference(void)
{
  if(!g_svc || !g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return false;
  void *file=g_svc->file_open(TOOLTIPS_PREF_FILE,"w");if(!file)return false;
  const char *value=g_tooltips_enabled ? "1\n" : "0\n";
  bool saved=g_svc->file_write(value,1,2,file)==2;
  return g_svc->file_close(file)==0 && saved;
}

static bool normalize_network_url(const char *input, char *out, size_t capacity)
{
  if(!input || !out || capacity<2)return false;
  size_t n=strlen(input);
  while(n && (input[n-1]=='\n' || input[n-1]=='\r' || input[n-1]==' '))n--;
  const int prefix=has_prefix(input,"http://") ? 7 : has_prefix(input,"https://") ? 8 : 0;
  if(!prefix || n<=(size_t)prefix || n+2>capacity)return false;
  for(size_t i=0;i<n;i++)if((unsigned char)input[i]<=32 || (unsigned char)input[i]>126 || input[i]=='[' || input[i]==']' || input[i]=='@' || input[i]=='#' || input[i]=='?')return false;
  size_t authority_end=(size_t)prefix;
  while(authority_end<n && input[authority_end]!='/')authority_end++;
  size_t host_end=(size_t)prefix;
  while(host_end<authority_end && input[host_end]!=':')host_end++;
  if(host_end==(size_t)prefix)return false;
  for(size_t i=(size_t)prefix;i<host_end;i++){
    const char ch=input[i];
    if(!((ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||(ch>='0'&&ch<='9')||ch=='.'||ch=='-'))return false;
  }
  if(host_end<authority_end){
    unsigned port=0;
    if(host_end+1==authority_end)return false;
    for(size_t i=host_end+1;i<authority_end;i++){
      if(input[i]<'0'||input[i]>'9')return false;
      port=port*10u+(unsigned)(input[i]-'0');if(port>65535u)return false;
    }
    if(!port)return false;
  }
  memcpy(out,input,n);if(out[n-1]!='/')out[n++]='/';out[n]=0;return true;
}
static void load_network_url(void)
{
  char value[PATH_BYTES],mode[16];
  if(read_small_file(PAX_SUPPLY_AUTO_FILE,mode,sizeof(mode)))g_network_auto=strncmp(mode,"manual",6)!=0;
  if(read_small_file("/sd/config/internet_archive_network_url.txt",value,sizeof(value)))
    (void)normalize_network_url(value,g_network_url,sizeof(g_network_url));
}
static bool save_network_url(const char *value)
{
  char normalized[PATH_BYTES];
  if(!normalize_network_url(value,normalized,sizeof(normalized)))return false;
  if(!g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return false;
  void *f=g_svc->file_open("/sd/config/internet_archive_network_url.txt","wb");if(!f)return false;
  size_t n=strlen(normalized);bool saved=g_svc->file_write(normalized,1,n,f)==n;
  saved=g_svc->file_close(f)==0 && saved;
  if(saved)copy_text(g_network_url,sizeof(g_network_url),normalized);
  return saved;
}
static bool save_network_mode(bool automatic)
{
  if(!g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return false;
  void *file=g_svc->file_open(PAX_SUPPLY_AUTO_FILE,"wb");if(!file)return false;
  const char *mode=automatic ? "auto" : "manual";size_t length=strlen(mode);
  bool ok=g_svc->file_write(mode,1,length,file)==length;
  ok=g_svc->file_close(file)==0 && ok;
  if(ok)g_network_auto=automatic;return ok;
}
static void discover_supply_server(void)
{
  if(!g_network_auto)return;
  PaxSupplyResult result={0};work_status("Finding PAX Supply on this network...");
  int status=io_run(pax_supply_discovery_job,&result);work_status(NULL);
  if(status==0 && !g_discard_io){
    // Cache the address for older/non-advertising servers and temporary packet loss.
    if(strcmp(g_network_url,result.url)!=0){
      (void)save_network_url(result.url);copy_text(g_network_url,sizeof(g_network_url),result.url);
    }
  }
}

static void refresh_wifi_settings(bool load)
{
  g_wifi_available=false;
  if(g_svc->file_open && g_svc->file_read && g_svc->file_close){
    void *f=g_svc->file_open(PAX_WIFI_SETTINGS_FILE,"rb");
    if(f){pax_wifi_status_t status={0};size_t n=g_svc->file_read(&status,1,sizeof(status),f);g_svc->file_close(f);
      if(n>=PAX_WIFI_STATUS_BASE_BYTES && status.magic==PAX_WIFI_SETTINGS_MAGIC && status.ssid[32]==0){status.security[sizeof(status.security)-1]=0;g_wifi_status=status;g_wifi_available=true;}
    }
  }
  if(load){copy_text(g_wifi_ssid,sizeof(g_wifi_ssid),g_wifi_available ? g_wifi_status.ssid : "");secure_clear(g_wifi_password,sizeof(g_wifi_password));g_wifi_password_changed=false;}
}
static void apply_wifi_settings(void)
{
  if(g_wifi_scan.state==1){copy_text(g_settings_message,sizeof(g_settings_message),"Wait for the Wi-Fi scan to finish");return;}
  if(g_wifi_needs_password && !g_wifi_password[0]){copy_text(g_settings_message,sizeof(g_settings_message),"Enter the selected network's Wi-Fi password first");return;}
  pax_wifi_request_t request={0};request.magic=PAX_WIFI_SETTINGS_MAGIC;request.replace_password=g_wifi_password_changed;
  copy_text(request.ssid,sizeof(request.ssid),g_wifi_ssid);copy_text(request.password,sizeof(request.password),g_wifi_password);
  if(!pax_wifi_request_valid(&request)){copy_text(g_settings_message,sizeof(g_settings_message),"SSID required; password must be 8-63 characters, 64 hex digits, or blank for open Wi-Fi");secure_clear(&request,sizeof(request));return;}
  int result=run_action(wifi_apply_job,&request,"Applying Wi-Fi... Please wait");
  bool accepted=result==0;secure_clear(&request,sizeof(request));
  if(accepted){secure_clear(g_wifi_password,sizeof(g_wifi_password));g_wifi_password_changed=false;g_wifi_needs_password=false;}
  copy_text(g_settings_message,sizeof(g_settings_message),accepted ? "Connecting; the previous Wi-Fi is restored only if it was connected" : "Wi-Fi request rejected; another connection may be in progress");
}

/* The scan endpoint is a bounded memory snapshot, never an SD read. Poll on
 * the entry task so Wi-Fi discovery cannot block or rebuild Settings widgets. */
static bool read_wifi_scan(void)
{
  if(!g_svc->file_open || !g_svc->file_read || !g_svc->file_close)return false;
  void *file=g_svc->file_open(PAX_WIFI_SCAN_FILE,"rb");if(!file)return false;
  pax_wifi_scan_status_t result={0};size_t n=g_svc->file_read(&result,1,sizeof(result),file);
  g_svc->file_close(file);
  if(n!=sizeof(result) || !pax_wifi_scan_valid(&result))return false;
  bool changed=!g_wifi_scan_available || result.generation!=g_wifi_scan.generation || result.state!=g_wifi_scan.state;
  g_wifi_scan=result;g_wifi_scan_available=true;return changed;
}
static int wifi_scan_start_job(void *unused)
{
  (void)unused;pax_wifi_scan_request_t request={PAX_WIFI_SCAN_MAGIC};
  void *file=g_svc->file_open(PAX_WIFI_SCAN_FILE,"wb");if(!file)return -1;
  bool ok=g_svc->file_write(&request,1,sizeof(request),file)==sizeof(request);
  return g_svc->file_close(file)==0 && ok ? 0 : -1;
}
typedef struct {pax_controller_status_t status;int result;} ControllerRead;
static int controller_read_job(void *arg){
 ControllerRead *r=arg;void *f=g_svc->file_open(PAX_CONTROLLER_FILE,"rb");if(!f)return -1;
 size_t n=g_svc->file_read(&r->status,1,sizeof(r->status),f);g_svc->file_close(f);return n==sizeof(r->status)?0:-1;
}
static int controller_write_job(void *arg){
 void *f=g_svc->file_open(PAX_CONTROLLER_FILE,"wb");if(!f)return -1;
 size_t n=g_svc->file_write(arg,1,sizeof(pax_controller_map_t),f);int result=g_svc->file_close(f);return n==sizeof(pax_controller_map_t) && result==0?0:-1;
}
static int controller_open_on_host(void *arg){(void)arg;controller_open();return 0;}
static int controller_tick_on_host(void *arg){ControllerRead *r=arg;controller_tick(&r->status,r->result);return 0;}
static int controller_request_on_host(void *arg){
 pax_controller_map_t *out=arg;if(!controller_command)return 0;*out=controller_draft;controller_command=0;return 1;
}
static void poll_controller_setup(void){
 static uint32_t last;
 if(!controller_root)return;
 uint32_t now=(uint32_t)(g_svc->get_time_us()/1000U);if(now-last<100)return;last=now;
 pax_controller_map_t request;
 if(g_svc->ui_call_sync(controller_request_on_host,&request,1000)==1){
  if(io_run(controller_write_job,&request)!=0){ControllerRead bad={0};bad.result=-1;(void)g_svc->ui_call_sync(controller_tick_on_host,&bad,1000);return;}
 }
 ControllerRead read={0};read.result=io_run(controller_read_job,&read);
 (void)g_svc->ui_call_sync(controller_tick_on_host,&read,1000);
}
static void request_wifi_scan(void)
{
  if(mutations_busy() || g_wifi_scan.state==1)return;
  if(!g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return;
  g_wifi_scan_started_ms=(uint32_t)(g_svc->get_time_us()/1000U);
  if(run_action(wifi_scan_start_job,NULL,"Starting Wi-Fi scan...")==0){
    g_wifi_scan.state=1;g_wifi_scan.count=0;g_wifi_choice=0;
    g_wifi_scan_started_ms=(uint32_t)(g_svc->get_time_us()/1000U);
    copy_text(g_wifi_scan.message,sizeof(g_wifi_scan.message),"Scanning nearby networks...");
  }else {
    g_wifi_scan.state=-1;g_wifi_scan.count=0;
    copy_text(g_wifi_scan.message,sizeof(g_wifi_scan.message),"Scan unavailable; enter manually or update firmware");
  }
  copy_text(g_settings_message,sizeof(g_settings_message),g_wifi_scan.message);
  if(!g_discard_io)(void)g_svc->ui_call_sync(update_wifi_picker_on_host,NULL,1000);
}
static void poll_wifi_scan(void)
{
  if(!g_settings_mode)return;
  uint32_t now=(uint32_t)(g_svc->get_time_us()/1000U);
  if((uint32_t)(now-g_wifi_scan_poll_ms)<500U)return;
  g_wifi_scan_poll_ms=now;
  bool changed=read_wifi_scan();
  if(g_wifi_scan.state==1 && (uint32_t)(now-g_wifi_scan_started_ms)>25000U){
    g_wifi_scan.state=-1;copy_text(g_wifi_scan.message,sizeof(g_wifi_scan.message),"Scan timed out; retry or enter manually");changed=true;
  }
  if(changed && g_display){copy_text(g_settings_message,sizeof(g_settings_message),g_wifi_scan.message);(void)g_svc->ui_call_sync(update_wifi_picker_on_host,NULL,1000);}
}
static bool select_wifi_network(int index)
{
  if(g_wifi_scan.state!=2 || index<0 || (uint32_t)index>=g_wifi_scan.count)return false;
  const pax_wifi_scan_ap_t *ap=&g_wifi_scan.aps[index];
  bool current=g_wifi_available && !strcmp(ap->ssid,g_wifi_status.ssid);
  copy_text(g_wifi_ssid,sizeof(g_wifi_ssid),ap->ssid);
  g_wifi_needs_password=ap->secured && !current;
  if(!current || !ap->secured){secure_clear(g_wifi_password,sizeof(g_wifi_password));g_wifi_password_changed=true;}
  copy_text(g_settings_message,sizeof(g_settings_message),g_wifi_needs_password ?
    "Network selected; enter its password, then APPLY WI-FI" : "Network selected; choose APPLY WI-FI when ready");
  return true;
}
