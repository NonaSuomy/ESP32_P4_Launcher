/* Internet Archive app: Item details: required files and the extraction recipe parser.
 * Part of ui/main.c (included there, one translation unit). */

static int json_array_start(const char *json, int length, const char *key)
{
  char quoted[48];
  size_t key_length = 0;
  while (key[key_length] != '\0' && key_length + 3 < sizeof(quoted)) {
    quoted[key_length + 1] = key[key_length];
    key_length++;
  }
  if (key[key_length] != '\0') return -1;
  quoted[0] = '"'; quoted[key_length + 1] = '"'; quoted[key_length + 2] = '\0';
  int cursor = find_bytes(json, length, quoted);
  if (cursor < 0) return -1;
  cursor += (int)key_length + 2;
  while (cursor < length && json[cursor] != ':') cursor++;
  if (cursor >= length) return -1;
  cursor++;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  return cursor < length && json[cursor] == '[' ? cursor : -1;
}

static void json_string_array_field(const char *json, int length, const char *key,
                                    char *out, size_t capacity)
{
  if (out == NULL || capacity == 0) return;
  out[0] = '\0';
  int cursor = json_array_start(json, length, key);
  if (cursor < 0) return;
  cursor++;
  while (cursor < length && json[cursor] != ']') {
    while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                               json[cursor] == '\r' || json[cursor] == '\n' ||
                               json[cursor] == ',')) cursor++;
    if (cursor >= length || json[cursor] == ']') break;
    if (json[cursor++] != '"') {
      while (cursor < length && json[cursor] != ',' && json[cursor] != ']') cursor++;
      continue;
    }
    char item[96];
    size_t used = 0;
    while (cursor < length && json[cursor] != '"') {
      char c = json[cursor++];
      if (c == '\\' && cursor < length) {
        c = json[cursor++];
        if (c == 'n' || c == 'r' || c == 't') c = ' ';
      }
      if (used + 1 < sizeof(item)) item[used++] = c;
    }
    if (cursor < length && json[cursor] == '"') cursor++;
    item[used] = '\0';
    if (used == 0) continue;
    /* Keep control bindings one per line in the information view. The long
     * pipe-separated form was hard to scan and often made the JSON detail
     * page look like a single clipped line instead of a scrollable document. */
    if (out[0] != '\0') append_text(out, capacity, "\n  - ");
    append_text(out, capacity, item);
  }
}

static int json_object_end(const char *json, int length, int start)
{
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (int i = start; i < length; i++) {
    const char c = json[i];
    if (in_string) {
      if (escaped) escaped = false;
      else if (c == '\\') escaped = true;
      else if (c == '"') in_string = false;
      continue;
    }
    if (c == '"') in_string = true;
    else if (c == '{') depth++;
    else if (c == '}' && --depth == 0) return i + 1;
  }
  return -1;
}

static bool json_bool_field(const char *json, int length, const char *key)
{
  char quoted[48];
  size_t key_length = 0;
  while (key[key_length] != '\0' && key_length + 3 < sizeof(quoted)) {
    quoted[key_length + 1] = key[key_length];
    key_length++;
  }
  if (key[key_length] != '\0') return false;
  quoted[0] = '"'; quoted[key_length + 1] = '"'; quoted[key_length + 2] = '\0';
  int cursor = find_bytes(json, length, quoted);
  if (cursor < 0) return false;
  cursor += (int)key_length + 2;
  while (cursor < length && json[cursor] != ':') cursor++;
  if (cursor >= length) return false;
  cursor++;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  return cursor + 4 <= length && memcmp(json + cursor, "true", 4) == 0;
}

static bool detail_glob_match(const char *pattern, const char *name)
{
  const char *star = NULL;
  const char *resume = NULL;
  while (*name != '\0') {
    char p = *pattern, n = *name;
    if (p >= 'A' && p <= 'Z') p = (char)(p + ('a' - 'A'));
    if (n >= 'A' && n <= 'Z') n = (char)(n + ('a' - 'A'));
    if (*pattern == '*') {
      star = pattern++;
      resume = name;
    } else if (*pattern == '?' || (p != '\0' && p == n)) {
      pattern++;
      name++;
    } else if (star != NULL) {
      pattern = star + 1;
      name = ++resume;
    } else {
      return false;
    }
  }
  while (*pattern == '*') pattern++;
  return *pattern == '\0';
}

static bool detail_directory_has_match(const char *folder, const char *pattern,
                                       const pax_rom_profile_t *profile)
{
  if (g_svc == NULL || g_svc->file_list_dir == NULL) return false;
  memset(g_listing, 0, sizeof(g_listing));
  const int entries = g_svc->file_list_dir(folder, g_listing, sizeof(g_listing));
  if (entries < 0) return false;
  const int limit = (int)sizeof(g_listing);
  int cursor = 0;
  for (int entry = 0; entry < entries && cursor < limit; ++entry) {
    const char *name = g_listing + cursor;
    size_t length = 0;
    while (cursor + (int)length < limit && name[length] != '\0') length++;
    if (cursor + (int)length >= limit) break;
    cursor += (int)length + 1;
    if (length == 0 || name[length - 1] == '/') continue;
    if (detail_glob_match(pattern, name) &&
        (profile == NULL || pax_rom_profile_accepts(profile, name))) return true;
  }
  return false;
}

static bool detail_file_exists(const char *path)
{
  if (path == NULL || path[0] == '\0' || g_svc == NULL) return false;
  const size_t length = strlen(path);
  if (length == 0 || length >= PATH_BYTES) return false;

  if (path[length - 1] == '/') {
    if (g_svc->file_list_dir == NULL) return false;
    memset(g_listing, 0, sizeof(g_listing));
    return g_svc->file_list_dir(path, g_listing, sizeof(g_listing)) >= 0;
  }

  const char *leaf = NULL;
  bool has_pattern = false;
  for (const char *p = path; *p != '\0'; p++) {
    if (*p == '/') leaf = p;
  }
  if (leaf != NULL) {
    for (const char *p = leaf + 1; *p != '\0'; p++)
      if (*p == '*' || *p == '?') has_pattern = true;
  }
  if (leaf != NULL && has_pattern) {
    char folder[PATH_BYTES];
    size_t folder_length = (size_t)(leaf - path) + 1;
    if (folder_length >= sizeof(folder)) return false;
    memcpy(folder, path, folder_length);
    folder[folder_length] = '\0';
    /* Emulator recipes use a wildcard within their ROM folder; check SD/USB and
     * legacy folders and extensions as the game picker. Other requirements
     * remain tied to their explicitly configured path and glob. */
    if (strcmp(leaf + 1, "*") == 0 && strncmp(folder, "/sd/roms/", 9) == 0) {
      for (size_t i = 0; i < sizeof(pax_rom_profiles) / sizeof(pax_rom_profiles[0]); ++i) {
        const pax_rom_profile_t *profile = &pax_rom_profiles[i];
        char primary[PATH_BYTES];
        copy_text(primary, sizeof(primary), "/sd/roms/");
        append_text(primary, sizeof(primary), profile->id);
        append_text(primary, sizeof(primary), "/");
        if (strcmp(folder, primary) != 0) continue;
        const char *roots[] = {"/sd/roms/", "/usb/roms/"};
        for (size_t root = 0; root < sizeof(roots) / sizeof(roots[0]); ++root) {
          copy_text(primary, sizeof(primary), roots[root]);
          append_text(primary, sizeof(primary), profile->id);
          append_text(primary, sizeof(primary), "/");
          if (detail_directory_has_match(primary, "*", profile)) return true;
          for (size_t alias = 0; alias < sizeof(pax_rom_aliases) / sizeof(pax_rom_aliases[0]); ++alias) {
            if (strcmp(profile->id, pax_rom_aliases[alias].id) != 0) continue;
            copy_text(primary, sizeof(primary), roots[root]);
            append_text(primary, sizeof(primary), pax_rom_aliases[alias].folder);
            append_text(primary, sizeof(primary), "/");
            if (detail_directory_has_match(primary, "*", profile)) return true;
          }
        }
        return false;
      }
    }
    return detail_directory_has_match(folder, leaf + 1, NULL);
  }

  if (g_svc->file_open == NULL || g_svc->file_close == NULL) return false;
  void *file = g_svc->file_open(path, "rb");
  if (file == NULL) return false;
  (void)g_svc->file_close(file);
  return true;
}

static void detail_add_required_file(const char *path, const char *note,
                                     bool optional, bool download)
{
  if (path == NULL || path[0] == '\0') return;
  for (int i = 0; i < g_detail_file_count; i++)
    if (strcmp(g_detail_files[i].path, path) == 0) return;
  if (g_detail_file_count >= MAX_DETAIL_FILES) return;
  detail_file_t *file = &g_detail_files[g_detail_file_count++];
  memset(file, 0, sizeof(*file));
  copy_text(file->path, sizeof(file->path), path);
  copy_text(file->note, sizeof(file->note), note != NULL ? note : "");
  file->optional = optional;
  file->download = download;
  file->found = detail_file_exists(path);
}

static void detail_parse_required_array(const char *json, int length,
                                        const char *path_key, bool data_files)
{
  int cursor = json_array_start(json, length, data_files ? "files" : "requires");
  if (cursor < 0) return;
  cursor++;
  while (cursor < length && json[cursor] != ']') {
    while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                               json[cursor] == '\r' || json[cursor] == '\n' ||
                               json[cursor] == ',')) cursor++;
    if (cursor >= length || json[cursor] == ']') break;
    if (json[cursor] != '{') {
      while (cursor < length && json[cursor] != ',' && json[cursor] != ']') cursor++;
      continue;
    }
    const int end = json_object_end(json, length, cursor);
    if (end <= cursor) break;
    char path[PATH_BYTES];
    char note[128];
    path[0] = note[0] = '\0';
    (void)json_string_field(json + cursor, end - cursor, path_key, path, sizeof(path));
    (void)json_string_field(json + cursor, end - cursor, "note", note, sizeof(note));
    if (data_files && path[0] != '\0') {
      char target[PATH_BYTES];
      copy_text(target, sizeof(target), path);
      copy_text(path, sizeof(path), "/sd/");
      append_text(path, sizeof(path), target);
    }
    if (path[0] != '\0')
      detail_add_required_file(path, note,
                               json_bool_field(json + cursor, end - cursor, "optional"),
                               data_files || json_bool_field(json + cursor, end - cursor, "download"));
    cursor = end;
  }
}

static void detail_collect_required_files(const char *json, int length)
{
  g_detail_file_count = 0;
  memset(g_detail_files, 0, sizeof(g_detail_files));
  detail_parse_required_array(json, length, "path", false);

  /* The previous launcher also included data.files as store-managed files.
   * Scope the lookup to the data object so an unrelated top-level "files"
   * field can never be mistaken for requirements. */
  int data = find_bytes(json, length, "\"data\"");
  if (data >= 0) {
    while (data < length && json[data] != ':') data++;
    while (data < length && json[data] != '{' && json[data] != '[') data++;
    if (data < length && json[data] == '{') {
      const int end = json_object_end(json, length, data);
      if (end > data) detail_parse_required_array(json + data, end - data, "target", true);
    }
  }
}

static bool extract_relative_path_valid(const char *path)
{
  if (path == NULL || path[0] == '\0' || path[0] == '/' || path[0] == '\\') return false;
  size_t segment = 0;
  bool dot = true;
  bool dotdot = true;
  for (const char *p = path; ; ++p) {
    const char c = *p;
    if (c == '\\') return false;
    if (c == '/' || c == '\0') {
      if (segment == 0 || dot || dotdot) return false;
      if (c == '\0') return true;
      segment = 0;
      dot = true;
      dotdot = true;
      continue;
    }
    if (segment >= 127) return false;
    if (segment == 0) {
      dot = c == '.';
      dotdot = c == '.';
    } else if (segment == 1) {
      dot = false;
      dotdot = dotdot && c == '.';
    } else {
      dot = false;
      dotdot = false;
    }
    segment++;
  }
}

static bool extract_target_path_valid(const char *path)
{
  if (path == NULL ||
      !(has_prefix(path, "/sd/roms/") || has_prefix(path, "/usb/roms/")))
    return false;
  for (const char *p = path; *p; ++p) {
    if (*p == '\\') return false;
    if (p[0] == '.' && p[1] == '.' && (p == path || p[-1] == '/') &&
        (p[2] == '\0' || p[2] == '/')) return false;
    if (p[0] == '/' && p[1] == '/') return false;
  }
  return path[strlen(path) - 1] != '/';
}

static bool extract_archive_dir_valid(const char *path)
{
  if (path == NULL ||
      !(has_prefix(path, "/sd/roms/") || has_prefix(path, "/usb/roms/")))
    return false;
  for (const char *p = path; *p; ++p) {
    if (*p == '\\') return false;
    if (p[0] == '.' && p[1] == '.' && (p == path || p[-1] == '/') &&
        (p[2] == '\0' || p[2] == '/')) return false;
    if (p[0] == '/' && p[1] == '/') return false;
  }
  return path[strlen(path) - 1] != '/';
}

static bool extract_recipe_parse_object(const char *json, int length,
                                        extract_recipe_t *recipe)
{
  memset(recipe, 0, sizeof(*recipe));
  int cursor = find_bytes(json, length, "\"extract\"");
  if (cursor < 0) return false;
  cursor += 9;
  while (cursor < length && json[cursor] != ':') cursor++;
  if (cursor >= length) return false;
  cursor++;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  if (cursor >= length || json[cursor] != '{') return false;
  const int extract_start = cursor;
  const int extract_end = json_object_end(json, length, extract_start);
  if (extract_end <= extract_start) return false;
  const char *extract_json = json + extract_start;
  const int extract_length = extract_end - extract_start;
  uint32_t version = 0;
  if (!json_uint_field(extract_json, extract_length, "version", &version) || (version != 1 && version != 2) ||
      !json_string_field(extract_json, extract_length, "archive_dir",
                         recipe->archive_dir, sizeof(recipe->archive_dir)) ||
      !extract_archive_dir_valid(recipe->archive_dir)) return false;

  /* Version 2 setup and ZIP recipes are interpreted by the separate recipe app.
   * The launcher keeps only enough state to expose its handoff action. */
  if (version == 2) {
    /* Entry-task parsing is serial. Keep this validation scratch in the
     * PAX's PSRAM data instead of consuming half of pax_main's 8 KiB stack. */
    static char instructions[4096];
    if (!json_string_field(extract_json, extract_length, "instructions", instructions, sizeof(instructions))) return false;
    recipe->valid = true;
    return true;
  }
  cursor = json_array_start(extract_json, extract_length, "media");
  if (cursor < 0) return false;
  cursor++;
  while (cursor < extract_length && extract_json[cursor] != ']') {
    while (cursor < extract_length && (extract_json[cursor] == ' ' ||
           extract_json[cursor] == '\t' || extract_json[cursor] == '\r' ||
           extract_json[cursor] == '\n' || extract_json[cursor] == ',')) cursor++;
    if (cursor >= extract_length || extract_json[cursor] == ']') break;
    if (extract_json[cursor] != '{') return false;
    const int media_end = json_object_end(extract_json, extract_length, cursor);
    if (media_end <= cursor || recipe->media_count >= MAX_EXTRACT_MEDIA) return false;
    extract_media_t *media = &recipe->media[recipe->media_count];
    const char *media_json = extract_json + cursor;
    const int media_length = media_end - cursor;
    if (!json_string_field(media_json, media_length, "format",
                           media->format, sizeof(media->format))) return false;
    media->auto_entry = json_bool_field(media_json, media_length, "auto_entry");
    const bool has_entry = json_string_field(media_json, media_length, "entry",
                                              media->entry, sizeof(media->entry));
    if (media->auto_entry) {
      if (strcmp(media->format, "zip-iso9660") != 0 || has_entry) return false;
    } else if (!has_entry || !extract_relative_path_valid(media->entry)) {
      return false;
    }
    (void)json_string_field(media_json, media_length, "zip_name",
                            media->zip_name, sizeof(media->zip_name));
    if (media->zip_name[0] != '\0' &&
        (extract_has_char(media->zip_name, '/') ||
         extract_has_char(media->zip_name, '\\') ||
         !extract_ends_with_ci(media->zip_name, ".zip"))) return false;
    const bool iso = strcmp(media->format, "zip-iso9660") == 0 &&
                     (media->auto_entry || ends_with(media->entry, ".iso"));
    const bool cue = strcmp(media->format, "zip-cue-bin") == 0 &&
                     ends_with(media->entry, ".cue");
    if (!iso && !cue) return false;

    int files_cursor = json_array_start(media_json, media_length, "files");
    if (files_cursor < 0) return false;
    files_cursor++;
    media->first_file = recipe->file_count;
    while (files_cursor < media_length && media_json[files_cursor] != ']') {
      while (files_cursor < media_length && (media_json[files_cursor] == ' ' ||
             media_json[files_cursor] == '\t' || media_json[files_cursor] == '\r' ||
             media_json[files_cursor] == '\n' || media_json[files_cursor] == ','))
        files_cursor++;
      if (files_cursor >= media_length || media_json[files_cursor] == ']') break;
      if (media_json[files_cursor] != '{' || recipe->file_count >= MAX_EXTRACT_FILES)
        return false;
      const int file_end = json_object_end(media_json, media_length, files_cursor);
      if (file_end <= files_cursor) return false;
      extract_file_t *file = &recipe->files[recipe->file_count];
      const char *file_json = media_json + files_cursor;
      const int file_length = file_end - files_cursor;
      if (!json_string_field(file_json, file_length, "source",
                             file->source, sizeof(file->source)) ||
          !json_string_field(file_json, file_length, "target",
                             file->target, sizeof(file->target)) ||
          !extract_relative_path_valid(file->source) ||
          !extract_target_path_valid(file->target)) return false;
      file->optional = json_bool_field(file_json, file_length, "optional");
      for (int previous = 0; previous < recipe->file_count; previous++)
        if (strcmp(recipe->files[previous].target, file->target) == 0) return false;

      bool listed = false;
      for (int required = 0; required < g_detail_file_count; required++)
        if (strcmp(g_detail_files[required].path, file->target) == 0) listed = true;
      if (!listed) {
        if (g_detail_file_count >= MAX_DETAIL_FILES) return false;
        detail_add_required_file(file->target, "Extracted from game installation media",
                                 file->optional, false);
      }
      recipe->file_count++;
      media->file_count++;
      files_cursor = file_end;
    }
    if (media->file_count == 0) return false;
    recipe->media_count++;
    cursor = media_end;
  }
  if (recipe->media_count == 0 || recipe->file_count == 0) return false;
  recipe->valid = true;
  return true;
}

static void detail_load_extract_recipe(const char *json, int length)
{
  memset(&g_detail_extract_recipe, 0, sizeof(g_detail_extract_recipe));
  (void)extract_recipe_parse_object(json, length, &g_detail_extract_recipe);
  /* Existing cards may still have the first Red Alert recipe, which only
   * mapped Allied MAIN.MIX.  Keep that card's detail page useful by exposing
   * the missing base REDALERT.MIX target until its JSON sidecar is refreshed. */
  if (g_detail_extract_recipe.valid &&
      ends_with(g_detail_recipe_path, "/redalert.json")) {
    const char *base_target = "/sd/roms/redalert/REDALERT.MIX";
    bool mapped = false;
    for (int i = 0; i < g_detail_extract_recipe.file_count; ++i)
      if (strcmp(g_detail_extract_recipe.files[i].target, base_target) == 0)
        mapped = true;
    if (!mapped && g_detail_extract_recipe.file_count < MAX_EXTRACT_FILES) {
      for (int i = 0; i < g_detail_extract_recipe.media_count; ++i) {
        extract_media_t *media = &g_detail_extract_recipe.media[i];
        if (strcmp(media->format, "zip-iso9660") != 0 || !media->auto_entry ||
            strcmp(media->zip_name, "cncredalertalliedcd1.zip") != 0 ||
            media->first_file + media->file_count != g_detail_extract_recipe.file_count)
          continue;
        extract_file_t *file =
            &g_detail_extract_recipe.files[g_detail_extract_recipe.file_count++];
        memset(file, 0, sizeof(*file));
        copy_text(file->source, sizeof(file->source), "INSTALL/REDALERT.MIX");
        copy_text(file->target, sizeof(file->target), base_target);
        detail_add_required_file(base_target, "Required Red Alert base game data",
                                 false, false);
        media->file_count++;
        if (g_svc != NULL && g_svc->log_printf != NULL)
          g_svc->log_printf("launcher_ui: added legacy Red Alert extraction mapping for %s\n",
                            base_target);
        break;
      }
    }
  }
  /* The separate installer accepts a local JSON path, not remote JSON bytes.
   * Keep the extraction action hidden unless its recipe can be reopened from
   * storage after the launcher unloads. */
  if (g_detail_recipe_path[0] == '\0')
    g_detail_extract_recipe.valid = false;
  g_detail_action_count = g_detail_extract_recipe.valid ? DETAIL_ACTION_COUNT :
                                                          DETAIL_ACTIONS_DEFAULT;
}

static bool extract_char_equal(char a, char b)
{
  if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
  if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
  return a == b;
}

static bool extract_ends_with_ci(const char *text, const char *suffix)
{
  if (!text || !suffix) return false;
  const size_t text_len = strlen(text);
  const size_t suffix_len = strlen(suffix);
  if (text_len < suffix_len) return false;
  for (size_t i = 0; i < suffix_len; ++i)
    if (!extract_char_equal(text[text_len - suffix_len + i], suffix[i])) return false;
  return true;
}

static bool extract_has_char(const char *text, char wanted)
{
  if (text == NULL) return false;
  for (const char *p = text; *p != '\0'; ++p)
    if (*p == wanted) return true;
  return false;
}

typedef struct {
  const internet_archive_services_t *svc;
  void *stream;
} extract_io_context_t;
