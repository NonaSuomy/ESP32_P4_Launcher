/* Internet Archive app: Themes, backgrounds, network settings, storage and list loading.
 * Part of ui/main.c (included there, one translation unit). */

static void load_themes(void)
{
  g_theme_count=PAX_THEME_PRESETS;g_theme=pax_theme_presets[0];g_theme_index=0;
  memcpy(g_themes,pax_theme_presets,sizeof(pax_theme_presets));

  if(g_svc->file_list_dir){
    int entries=g_svc->file_list_dir(PAX_THEME_FOLDER,g_listing,sizeof(g_listing));
    char *entry=g_listing;
    for(int i=0;i<entries && g_theme_count<MAX_THEMES;i++){
      size_t remaining=sizeof(g_listing)-(size_t)(entry-g_listing),n=0;
      while(n<remaining && entry[n])n++;if(n==remaining)break;
      char path[PATH_BYTES];copy_text(path,sizeof(path),PAX_THEME_FOLDER);append_text(path,sizeof(path),"/");append_text(path,sizeof(path),entry);
      if(n && !strchr(entry,'/') && !strchr(entry,'\\') && ends_with(entry,".json")){
        int length=read_json_file(path);pax_theme_profile_t candidate;
        if(length>0 && length<=2048 && pax_theme_parse(g_remote,&candidate)){
          bool duplicate=false;
          for(int j=0;j<g_theme_count;j++)if(strcmp(candidate.name,g_themes[j].name)==0 && memcmp(candidate.colors,g_themes[j].colors,sizeof(candidate.colors))==0){duplicate=true;break;}
          if(!duplicate)g_themes[g_theme_count++]=candidate;
        }
      }entry+=n+1;
    }
  }
  int length=read_json_file(PAX_THEME_FILE);
  if(length>0 && length<=2048)(void)pax_theme_parse(g_remote,&g_theme);
  bool found=false;
  for(int i=0;i<g_theme_count;i++)if(strcmp(g_themes[i].name,g_theme.name)==0 && memcmp(g_themes[i].colors,g_theme.colors,sizeof(g_theme.colors))==0){g_theme_index=i;found=true;break;}
  if(!found && g_theme_count<MAX_THEMES){g_theme_index=g_theme_count;g_themes[g_theme_count++]=g_theme;}
}
static bool save_theme(void)
{
  char json[768];if(!pax_theme_serialize(&g_theme,json,sizeof(json)) || !g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return false;
  void *f=g_svc->file_open(PAX_THEME_FILE,"w");if(!f)return false;
  size_t n=strlen(json);bool saved=g_svc->file_write(json,1,n,f)==n;return g_svc->file_close(f)==0 && saved;
}

static void load_list_preferences(void)
{
  char value[12];g_hide_pax_extension=false;g_list_file_details=false;g_sort_mode=PAX_SORT_SOURCE;g_size_unit=PAX_SIZE_BYTES;
  if(read_small_file(LIST_PREF_FILE,value,sizeof(value))){
    g_hide_pax_extension=value[0]=='1';g_list_file_details=strlen(value)>1 && value[1]=='1';
    if(strlen(value)>3 && value[3]>='0' && value[3]<'0'+PAX_SIZE_COUNT)g_size_unit=value[3]-'0';
    if(strlen(value)>2 && value[2]>='0' && value[2]<'0'+PAX_SORT_COUNT)g_sort_mode=value[2]-'0';
  }
}
static bool save_list_preferences(void)
{
  if(!g_svc || !g_svc->file_open || !g_svc->file_write || !g_svc->file_close)return false;
  void *file=g_svc->file_open(LIST_PREF_FILE,"w");if(!file)return false;
  char value[5]={g_hide_pax_extension?'1':'0',g_list_file_details?'1':'0',(char)('0'+g_sort_mode),(char)('0'+g_size_unit),'\n'};
  bool saved=g_svc->file_write(value,1,sizeof(value),file)==sizeof(value);return g_svc->file_close(file)==0 && saved;
}

static void save_background_preference(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL ||
      g_svc->file_write == NULL || g_svc->file_close == NULL) return;
  void *file = g_svc->file_open(BACKGROUND_PREF_FILE, "w");
  if (file == NULL) return;
  const char *path = (g_background_index >= 0 && g_background_index < g_background_count) ?
                     g_background_paths[g_background_index] : "none";
  (void)g_svc->file_write(path, 1, strlen(path), file);
  (void)g_svc->file_write("\n", 1, 1, file);
  (void)g_svc->file_close(file);
}

static void add_background_folder(const char *folder)
{
  if (g_background_count >= MAX_BACKGROUNDS || g_svc->file_list_dir == NULL) return;
  for (int i = 0; i < LIST_BYTES; i++) g_listing[i] = '\0';
  const int written = g_svc->file_list_dir(folder, g_listing, LIST_BYTES);
  if (written < 0 || g_discard_io) return;
  int offset = 0;
  while (offset < LIST_BYTES && g_background_count < MAX_BACKGROUNDS) {
    const char *name = g_listing + offset;
    size_t length = 0;
    while (offset + (int)length < LIST_BYTES && name[length] != '\0') length++;
    if (offset + (int)length >= LIST_BYTES) break;
    offset += (int)length + 1;
    if (length == 0 || name[length - 1] == '/' || !ends_with(name, ".png")) continue;
    char path[PATH_BYTES];
    copy_text(path, sizeof(path), folder);
    const size_t folder_length = strlen(path);
    if (folder_length > 0 && path[folder_length - 1] != '/' && name[0] != '/')
      append_text(path, sizeof(path), "/");
    append_text(path, sizeof(path), name);
    bool duplicate = false;
    for (int i = 0; i < g_background_count; i++) {
      size_t j = 0;
      while (g_background_paths[i][j] != '\0' && path[j] != '\0' &&
             g_background_paths[i][j] == path[j]) j++;
      if (g_background_paths[i][j] == '\0' && path[j] == '\0') duplicate = true;
    }
    if (!duplicate) copy_text(g_background_paths[g_background_count++], PATH_BYTES, path);
  }
}

static void load_backgrounds(void)
{
  g_background_count = 0;
  g_background_index = -1;
  for (int i = 0; i < MAX_BACKGROUNDS; i++) g_background_paths[i][0] = '\0';
  add_background_folder("/sd/backgrounds/");
  add_background_folder("/usb/backgrounds/");
  char preferred[PATH_BYTES];
  bool preferred_none = false;
  if (read_small_file(BACKGROUND_PREF_FILE, preferred, sizeof(preferred))) {
    if (strcmp(preferred, "none") == 0) {
      g_background_index = -1;
      preferred_none = true;
    } else {
      for (int i = 0; i < g_background_count; i++) {
        size_t j = 0;
        while (g_background_paths[i][j] != '\0' && preferred[j] != '\0' &&
               g_background_paths[i][j] == preferred[j]) j++;
        if (g_background_paths[i][j] == '\0' && preferred[j] == '\0') {
          g_background_index = i;
          break;
        }
      }
    }
  }
  if (!preferred_none && g_background_index < 0 && g_background_count > 0)
    g_background_index = 0;
  g_background_choice = g_background_index + 1;
}

static void build_background_options(void)
{
  size_t used = 0;
  copy_text(g_background_options, sizeof(g_background_options), "None");
  used = strlen(g_background_options);
  for (int i = 0; i < g_background_count; i++) {
    const char *name = g_background_paths[i];
    for (const char *p = name; *p != '\0'; p++) if (*p == '/') name = p + 1;
    const size_t length = strlen(name);
    if (used + length + 2 > sizeof(g_background_options)) break;
    g_background_options[used++] = '\n';
    memcpy(g_background_options + used, name, length);
    used += length;
    g_background_options[used] = '\0';
  }
}

static void ipv4_to_text(uint32_t address, char *out, size_t capacity)
{
  if (out == NULL || capacity == 0) return;
  out[0] = '\0';
  append_uint(out, capacity, (address >> 24) & 0xffU); append_text(out, capacity, ".");
  append_uint(out, capacity, (address >> 16) & 0xffU); append_text(out, capacity, ".");
  append_uint(out, capacity, (address >> 8) & 0xffU); append_text(out, capacity, ".");
  append_uint(out, capacity, address & 0xffU);
}

static bool ipv4_from_text(const char *text, uint32_t *out)
{
  if (text == NULL || out == NULL) return false;
  uint32_t address = 0;
  const char *cursor = text;
  for (int octet = 0; octet < 4; octet++) {
    if (*cursor < '0' || *cursor > '9') return false;
    unsigned value = 0;
    int digits = 0;
    while (*cursor >= '0' && *cursor <= '9') {
      value = value * 10U + (unsigned)(*cursor++ - '0');
      if (value > 255U || ++digits > 3) return false;
    }
    address = (address << 8) | value;
    if (octet < 3) {
      if (*cursor++ != '.') return false;
    } else if (*cursor != '\0') {
      return false;
    }
  }
  *out = address;
  return true;
}

static int update_selection_on_host(void *arg);
typedef struct {
  pax_storage_status_t status[PAX_STORAGE_COUNT];
  int count[PAX_STORAGE_COUNT];
  bool inferred[PAX_STORAGE_COUNT],accessible[PAX_STORAGE_COUNT];
} StorageSnapshot;
static int storage_scan_job(void *argument)
{
  StorageSnapshot *job=argument;
  static char listing[LIST_BYTES]; /* private to the sole I/O worker */
  static const char *const app_dirs[PAX_STORAGE_COUNT] = {
    "/sd/roms/pax/", "/usb/roms/pax/"
  };
  static const char *const root_dirs[PAX_STORAGE_COUNT] = {"/sd/", "/usb/"};
  for (int storage = 0; storage < PAX_STORAGE_COUNT; storage++) {
    if(__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE))return -2;
    job->count[storage] = 0;
    job->inferred[storage] = false;
    job->accessible[storage] = false;
    const bool have_status_service = g_svc->storage_status_get != NULL &&
        g_svc->storage_status_get(storage, &job->status[storage]) == 0;
    if (!have_status_service) {
      memset(&job->status[storage], 0, sizeof(job->status[storage]));
      job->inferred[storage] = true;
    }
    if (g_svc->file_list_dir == NULL) continue;
    memset(listing, 0, sizeof(listing));
    int bytes = g_svc->file_list_dir(app_dirs[storage], listing, sizeof(listing));
    if (bytes < 0) {
      /* The mount may be live even when the status service is absent or
       * stale, and a freshly formatted volume may not have roms/pax yet.
       * Probe the root before reporting it as unmounted. */
      memset(listing, 0, sizeof(listing));
      bytes = g_svc->file_list_dir(root_dirs[storage], listing, sizeof(listing));
      if (bytes >= 0) {
        job->accessible[storage] = true;
        job->inferred[storage] = true;
        job->status[storage].available = 1;
        job->status[storage].mounted = 1;
        copy_text(job->status[storage].mount_path,
                  sizeof(job->status[storage].mount_path), root_dirs[storage]);
      }
      continue;
    }
    if (bytes < 0) continue;
    job->accessible[storage] = true;
    if (job->inferred[storage] || !job->status[storage].mounted) {
      job->inferred[storage] = true;
      job->status[storage].available = 1;
      job->status[storage].mounted = 1;
      copy_text(job->status[storage].mount_path,
                sizeof(job->status[storage].mount_path), root_dirs[storage]);
    }
    if (!job->status[storage].available || !job->status[storage].mounted) continue;
    int offset = 0;
    const int limit=sizeof(listing); /* file_list_dir returns an entry count. */
    while (offset < limit) {
      const char *name = listing + offset;
      size_t length = 0;
      while (offset + (int)length < limit && name[length] != '\0') length++;
      if (!length || offset + (int)length >= limit) break;
      offset += (int)length + 1;
      if (length >= 4 && name[length - 1] != '/' && ends_with(name, ".pax"))
        job->count[storage]++;
    }
  }
  return 0;
}

/* Keep the live lease separate from editable network values. A DHCP renewal
 * may update the page, but must never replace an address being typed/staged. */
static void refresh_network_live(bool load)
{
  if(!g_svc->network_config_get)return;
  pax_network_config_t current={0};
  if(g_svc->network_config_get(&current)!=0)return;
  g_network_live=current;
  bool editing_address=g_network_edit_field>=0 && g_network_edit_field<4;
  if(load || (!g_network_config_dirty && !editing_address))g_network_config=current;
  if(load)g_network_config_dirty=false;
}
static void poll_settings_connection(void)
{
  if(!g_settings_mode)return;
  uint32_t now=(uint32_t)(g_svc->get_time_us()/1000U);
  if((uint32_t)(now-g_connection_poll_ms)<1000U)return;
  g_connection_poll_ms=now;
  pax_network_config_t previous_live=g_network_live,previous_config=g_network_config;
  pax_wifi_status_t previous_wifi=g_wifi_status;bool previous_available=g_wifi_available;
  refresh_network_live(false);
  refresh_wifi_settings(false);
  bool changed=memcmp(&previous_live,&g_network_live,sizeof(g_network_live)) ||
    memcmp(&previous_config,&g_network_config,sizeof(g_network_config)) ||
    memcmp(&previous_wifi,&g_wifi_status,sizeof(g_wifi_status)) || previous_available!=g_wifi_available;
  if(changed && !g_discard_io)(void)g_svc->ui_call_sync(update_selection_on_host,NULL,1000);
}

static void refresh_settings_snapshot(bool load_network_config)
{
  refresh_wifi_settings(load_network_config);
  refresh_network_live(load_network_config);
  StorageSnapshot snapshot={0};g_settings_scan_busy=true;
  (void)g_svc->ui_call_sync(update_selection_on_host,NULL,1000);
  work_status("Checking storage...");uint64_t start=timing_now();
  int result=io_run(storage_scan_job,&snapshot);
  timing_record(&g_scan_time,timing_now()-start);work_status(NULL);g_settings_scan_busy=false;
  if(result!=0)g_settings_scan_pending=true;
  if(result==0){
    memcpy(g_storage_status,snapshot.status,sizeof(g_storage_status));
    memcpy(g_storage_app_count,snapshot.count,sizeof(g_storage_app_count));
    memcpy(g_storage_status_inferred,snapshot.inferred,sizeof(g_storage_status_inferred));
    memcpy(g_storage_path_accessible,snapshot.accessible,sizeof(g_storage_path_accessible));
  }
  (void)g_svc->ui_call_sync(update_selection_on_host,NULL,1000);
}

static void refresh_pending_settings_scan(void)
{
  if(!g_settings_mode || !g_settings_scan_pending || g_settings_scan_busy ||
     mutations_busy() || g_discard_io || __atomic_load_n(&g_io_state,__ATOMIC_ACQUIRE)!=0)return;
  g_settings_scan_pending=false;
  refresh_settings_snapshot(false);
}

typedef struct {char path[PATH_BYTES];ImageResult image;} BackgroundJob;
static int background_job(void *argument)
{
  BackgroundJob *job=argument;
  job->image.pixels=g_svc->png_load_rgb565(job->path,&job->image.width,&job->image.height);
  return job->image.pixels && job->image.width && job->image.height ? 0 : -1;
}
/* Swap the image on the UI owner and invalidate caches before releasing the
 * previous allocation. A failed/cancelled job never touches the live image. */
static int publish_background_on_host(void *argument)
{
  BackgroundJob *job=argument;
  lv_image_cache_drop(&g_background_descriptor);
  lv_image_header_cache_drop(&g_background_descriptor);
  uint16_t *previous=g_background_pixels;
  g_background_pixels=job->image.pixels;g_background_width=job->image.width;g_background_height=job->image.height;
  g_background_descriptor=image_descriptor(&job->image);
  if(g_background_widget){
    if(g_background_pixels){
      lv_image_set_src(g_background_widget,&g_background_descriptor);
      lv_image_set_scale_x(g_background_widget,(uint32_t)(((uint64_t)g_canvas_w*256U)/g_background_width));
      lv_image_set_scale_y(g_background_widget,(uint32_t)(((uint64_t)g_canvas_h*256U)/g_background_height));
      lv_obj_center(g_background_widget);lv_obj_clear_flag(g_background_widget,LV_OBJ_FLAG_HIDDEN);
    }else lv_obj_add_flag(g_background_widget,LV_OBJ_FLAG_HIDDEN);
  }
  job->image=(ImageResult){0};
  if(previous)g_svc->mem_free(previous);
  lv_obj_invalidate(lv_display_get_screen_active(g_display));
  return 0;
}
static void load_background_image(void)
{
  static char loaded_path[PATH_BYTES];
  const char *wanted=g_background_count && g_background_index>=0 && g_background_index<g_background_count ? g_background_paths[g_background_index] : "";
  if(!g_display || !strcmp(wanted,loaded_path) || g_discard_io)return;
  BackgroundJob job={0};copy_text(job.path,sizeof(job.path),wanted);
  if(wanted[0]){
    if(!g_svc->png_load_rgb565)return;
    work_status("Loading background...");uint64_t start=timing_now();
    int result=io_run(background_job,&job);
    timing_record(&g_image_time,timing_now()-start);work_status(NULL);
    if(result!=0){image_release(&job.image);return;}
  }
  if(g_svc->ui_call_sync(publish_background_on_host,&job,2000)==0)copy_text(loaded_path,sizeof(loaded_path),wanted);
  image_release(&job.image);
}

static bool ends_with(const char *text, const char *suffix)
{
  size_t text_len = 0, suffix_len = 0;
  while (text != NULL && text[text_len] != '\0') text_len++;
  while (suffix != NULL && suffix[suffix_len] != '\0') suffix_len++;
  if (suffix_len > text_len) return false;
  for (size_t i = 0; i < suffix_len; i++) {
    char a = text[text_len - suffix_len + i];
    char b = suffix[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
    if (a != b) return false;
  }
  return true;
}

static bool already_listed(const char *name)
{
  for (int i = 0; i < g_app_count; i++) {
    size_t j = 0;
    while (g_names[i][j] != '\0' && name[j] != '\0' && g_names[i][j] == name[j]) j++;
    if (g_names[i][j] == '\0' && name[j] == '\0') return true;
  }
  return false;
}

static void add_folder_entries(const char *folder)
{
  if (!g_svc->file_list_dir || g_app_count >= MAX_APPS) return;
  uint32_t cursor=0;bool paged=true;
  do {
    char request[PATH_BYTES+48];
    copy_text(request,sizeof(request),PAX_DIRECTORY_PREFIX);
    append_uint(request,sizeof(request),cursor);append_text(request,sizeof(request),":");
    if(!append_text_checked(request,sizeof(request),folder))return;
    memset(g_listing,0,LIST_BYTES);
    int count=list_directory_async(paged ? request : folder,g_listing,LIST_BYTES);
    if(g_discard_io)return;
    if(count<0){
      if(paged && cursor==0){paged=false;continue;} /* ABI-1 older host. */
      return;
    }
    const char *names=g_listing;size_t bytes=LIST_BYTES;
    struct pax_directory_page page={0};
    if(paged){
      memcpy(&page,g_listing,sizeof(page));
      if(page.magic!=PAX_DIRECTORY_MAGIC || page.count!=(uint32_t)count ||
         page.bytes>LIST_BYTES-sizeof(page) || (page.more && page.next_offset<=cursor))return;
      names+=sizeof(page);bytes=page.bytes;
    }
    size_t offset=0;
    for(int entry=0;entry<count && offset<bytes;entry++){
      const char *name=names+offset;size_t length=0;
      while(length<bytes-offset && name[length])length++;
      if(length==bytes-offset)return;
      offset+=length+1;
      if(!length || name[length-1]=='/' || !ends_with(name,".pax") || already_listed(name))continue;
      char full[PATH_BYTES];copy_text(full,sizeof(full),folder);
      if(folder[strlen(folder)-1]!='/' && !append_text_checked(full,sizeof(full),"/"))continue;
      if(!append_text_checked(full,sizeof(full),name))continue; /* Never launch a truncated path. */
      if(!catalog_reserve(g_app_count+1))return;
      int slot=g_app_count++;
      copy_text(g_names[slot],NAME_BYTES,name);copy_text(g_paths[slot],PATH_BYTES,full);
      g_item_source[slot]=SOURCE_STORAGE;
    }
    if(!paged || !page.more)break;
    cursor=page.next_offset;
  }while(!g_discard_io && g_app_count<MAX_APPS);
  if(g_app_count==MAX_APPS)g_catalog_limited=true;
}

typedef struct {char path[PATH_BYTES],title[NAME_BYTES];pax_file_stat_t stat;uint32_t expires;bool local,used;} TitleCache;
#define TITLE_CACHE_SIZE 192
static TitleCache g_title_cache[TITLE_CACHE_SIZE];
static unsigned g_title_cache_next;
static bool g_title_attempted[MAX_APPS];
static uint32_t g_catalog_generation;

static void load_list_title(int index)
{
  if(g_title_attempted[index])return;
  g_title_attempted[index]=true;
  if(g_titles[index][0] || !ends_with(g_paths[index],".pax"))return;
  char sidecar[PATH_BYTES];if(!replace_package_suffix(g_paths[index],sidecar,sizeof(sidecar),".json"))return;
  const bool remote=has_prefix(sidecar,"http://") || has_prefix(sidecar,"https://");
  pax_file_stat_t info={0};
  const bool local_ok=!remote && g_svc->file_stat && stat_async(sidecar,&info)==0;
  if(g_discard_io)return;
  uint32_t now=(uint32_t)(g_svc->get_time_us()/1000U);
  for(int i=0;i<TITLE_CACHE_SIZE;i++)if(g_title_cache[i].used && !strcmp(g_title_cache[i].path,sidecar)){
    TitleCache *cache=&g_title_cache[i];
    if((remote && (int32_t)(cache->expires-now)>0) ||
       (local_ok && cache->local && cache->stat.size==info.size && cache->stat.mtime==info.mtime && (int32_t)(cache->expires-now)>0)){
      copy_text(g_titles[index],NAME_BYTES,cache->title);return;
    }
    break;
  }
  int length=remote ? http_fetch(sidecar,g_remote,REMOTE_BYTES) : read_json_file(sidecar);
  if(g_discard_io)return;
  if(length>0 && (!json_string_field(g_remote,length,"title",g_titles[index],NAME_BYTES) || !pax_list_title_valid(g_titles[index])))g_titles[index][0]=0;
  if(length>0){
    TitleCache *cache=&g_title_cache[g_title_cache_next++%TITLE_CACHE_SIZE];
    copy_text(cache->path,sizeof(cache->path),sidecar);copy_text(cache->title,sizeof(cache->title),g_titles[index]);
    cache->stat=info;cache->local=local_ok;cache->expires=now+30000;cache->used=true;
  }
}

/* Prefer visible rows, then finish the rest so title searches cover the
 * whole catalog without delaying the first usable list. */
static bool g_metadata_pending;
static uint32_t g_metadata_last_flush;
static bool load_visible_metadata(void)
{
  if(g_catalog_loading || g_settings_mode || g_detail_index>=0 || g_source==SOURCE_ARCHIVE)return false;
  int index=-1;
  for(int row=0;row<VISIBLE_ROWS;row++){
    int view=g_first_visible+row;if(view>=g_view_count)break;
    int candidate=g_visible_indices[view];
    if(!g_title_attempted[candidate]){index=candidate;break;}
  }
  if(index<0)for(int i=0;i<g_app_count;i++)if(!g_title_attempted[i]){index=i;break;}
  if(index<0)return false;
  if(g_item_source[index]==SOURCE_STORAGE && g_svc->file_stat)
    g_list_stats_valid[index]=stat_async(g_paths[index],&g_list_stats[index])==0 && !g_list_stats[index].is_dir;
  if(g_discard_io)return false;
  load_list_title(index);
  if(g_discard_io)return false;
  return true;
}

static void load_apps(void)
{
  g_metadata_pending=false;
  memset(g_list_stats_valid,0,sizeof(g_list_stats_valid));
  memset(g_title_attempted,0,sizeof(g_title_attempted));
  g_catalog_generation=__atomic_load_n(&g_navigation_generation,__ATOMIC_ACQUIRE);
  g_app_count = 0;g_view_count=0;
  catalog_memory_release(&g_catalog_memory,g_svc->mem_free);
  g_names=NULL;g_titles=NULL;g_paths=NULL;g_archive_filenames=NULL;g_list_stats=NULL;
  g_catalog_limited=false;
  if(!catalog_reserve(1)){g_catalog_failed=true;return;}
  g_catalog_failed = false;
  for (int i = 0; i < g_catalog_memory.capacity; i++) {
    g_names[i][0] = '\0';
    g_titles[i][0] = '\0';
    g_paths[i][0] = '\0';
    g_archive_filenames[i][0] = '\0';
    g_archive_record_type[i] = 0;
    g_archive_estimated_sizes[i] = 0;
  }
  if (g_favorites_mode) {
    load_favorites_as_catalog();
  } else if (g_source == SOURCE_STORAGE) {
    add_folder_entries("/sd/roms/pax/");
    add_folder_entries("/usb/roms/pax/");
  } else if (g_source == SOURCE_ARCHIVE) {
    archive_load_current();
  } else {
    if(g_source==SOURCE_NETWORK)discover_supply_server();
    if(g_discard_io)return;
    const char *url = source_url(g_source);
    int length = url[0] ? http_fetch(url, g_remote, REMOTE_BYTES) : -1;
    if (length >= 0)
      g_app_count = parse_pax_links(g_remote, length, g_names, g_paths, url);
    else
      g_catalog_failed = true;
    g_svc->log_printf("launcher_ui %s catalog: bytes=%d apps=%d\n",
                      source_label(g_source), length, g_app_count);
    if (g_app_count == MAX_APPS)
      g_svc->log_printf("launcher_ui %s catalog reached the %d-entry safety cap\n",
                        source_label(g_source), MAX_APPS);
    for (int i = 0; i < g_app_count; i++) g_item_source[i] = g_source;
  }
  if(g_discard_io || g_catalog_generation!=__atomic_load_n(&g_navigation_generation,__ATOMIC_ACQUIRE)){g_app_count=0;g_view_count=0;return;}
  if(g_app_count==MAX_APPS)g_catalog_limited=true;
  g_svc->log_printf("launcher_ui catalog: entries=%d capacity=%d limited=%d\n",g_app_count,g_catalog_memory.capacity,g_catalog_limited);
  /* Publish filenames first. File stats and titles arrive progressively. */
  apply_filter();
}
