/* Internet Archive app: Archive browsing: search, metadata, folder and ZIP listings, system profiles.
 * Part of ui/main.c (included there, one translation unit). */

static int archive_add_record(const char *name, const char *path, const char *filename, int type,
                              uint32_t estimated_size, const pax_file_stat_t *metadata)
{
  if (name == NULL || path == NULL) return -1;
  /* Archive listings can contain the same href more than once (and search
   * responses can repeat an item). Keep one row per canonical URL. */
  for (int i = 0; i < g_app_count; ++i)
    if (g_item_source[i] == SOURCE_ARCHIVE && strcmp(g_paths[i], path) == 0) {
      if (g_archive_estimated_sizes[i] == 0 && estimated_size > 0)
        g_archive_estimated_sizes[i] = estimated_size;
      if (metadata != NULL && g_list_stats != NULL && !g_list_stats_valid[i]) {
        g_list_stats[i] = *metadata;
        g_list_stats_valid[i] = true;
      }
      return i;
    }
  if (!catalog_reserve(g_app_count + 1)) return -1;
  const int slot = g_app_count++;
  copy_text(g_names[slot], NAME_BYTES, name);
  fold_to_ascii(g_names[slot]);   /* shown with ASCII-only fonts */
  copy_text(g_paths[slot], PATH_BYTES, path);
  copy_text(g_archive_filenames[slot], sizeof(g_archive_filenames[slot]), filename);
  g_item_source[slot] = SOURCE_ARCHIVE;
  g_archive_record_type[slot] = type;
  g_archive_estimated_sizes[slot] = estimated_size;
  g_list_stats_valid[slot] = metadata != NULL && g_list_stats != NULL;
  if (g_list_stats != NULL) {
    if (metadata != NULL) g_list_stats[slot] = *metadata;
    else memset(&g_list_stats[slot], 0, sizeof(g_list_stats[slot]));
  }
  return slot;
}

static void archive_directory_load(void);
static int sync_search_context_on_host(void *unused);

static void archive_search_load(void)
{
  g_app_count = 0;
  g_view_count = 0;
  g_catalog_failed = false;
  const char *direct_url = g_search_text;
  const char *embedded_download_url = find_substring(direct_url, "https://archive.org/download/");
  if (has_prefix_ascii_case_insensitive(direct_url, "url:")) {
    direct_url += 4;
    while (*direct_url == ' ' || *direct_url == '\t') direct_url++;
  } else if (embedded_download_url != NULL) {
    /* Let users paste the Archive download URL directly; the on-screen
     * keyboard does not make punctuation such as the ':' prefix easy to enter. */
    direct_url = embedded_download_url;
  }
  if (has_prefix_ascii_case_insensitive(direct_url, "https://archive.org/download/")) {
    char folder[PATH_BYTES];
    copy_text(folder, sizeof(folder), direct_url);
    size_t folder_length = strlen(folder);
    while (folder_length > 0 &&
           (folder[folder_length - 1] == ' ' || folder[folder_length - 1] == '\t'))
      folder[--folder_length] = '\0';
    if (has_prefix_ascii_case_insensitive(folder, "https://archive.org/download/") &&
        folder_length > strlen("https://archive.org/download/") &&
        folder[folder_length - 1] == '/' && !contains_substring(folder, "..") &&
        !contains_substring(folder, "?")) {
      copy_text(g_archive_directory_url, sizeof(g_archive_directory_url), folder);
      g_archive_directory_parent_url[0] = '\0';
      g_archive_zip_parent_is_directory = false;
      g_archive_level = ARCHIVE_LEVEL_DIRECTORY;
      /* The URL selects the folder; it must not remain as a text filter on
       * the directory's ZIP and file rows. */
      g_search_text[0] = '\0';
      if (g_svc != NULL && g_svc->ui_call_sync != NULL)
        (void)g_svc->ui_call_sync(sync_search_context_on_host, NULL, 1000);
      archive_directory_load();
      return;
    }
    copy_text(g_archive_status, sizeof(g_archive_status),
              "Use an Archive.org download folder URL ending in /");
    g_catalog_failed = true;
    return;
  }
  copy_text(g_archive_status, sizeof(g_archive_status), "Searching collection: ");
  append_text(g_archive_status, sizeof(g_archive_status), g_archive_collection);
  append_text(g_archive_status, sizeof(g_archive_status), "...");
  char phrase[96];
  copy_text(phrase, sizeof(phrase), g_search_text);
  archive_apply_collection_query(phrase, sizeof(phrase));
  archive_search_options_t options;
  archive_parse_search_options(phrase, &options);
  char query[SEARCH_QUERY_BYTES] = {0};
  bool query_ok = append_text_checked(query, sizeof(query), "collection:") &&
                  append_text_checked(query, sizeof(query), g_archive_collection);
  if (query_ok && options.mediatype[0])
    query_ok = append_text_checked(query, sizeof(query), " AND mediatype:") &&
               append_text_checked(query, sizeof(query), options.mediatype);
  if (query_ok && options.year[0])
    query_ok = append_text_checked(query, sizeof(query), " AND year:") &&
               append_text_checked(query, sizeof(query), options.year);
  if (query_ok && options.phrase[0]) {
    char clean[96];
    copy_text(clean, sizeof(clean), options.phrase);
    for (size_t i = 0; clean[i] != '\0'; i++)
      if (clean[i] == '"' || clean[i] == '\\') clean[i] = ' ';
    query_ok = append_text_checked(query, sizeof(query), " AND (identifier:");
    bool slug_started = false;
    for (size_t i = 0; clean[i] != '\0'; i++) {
      char c = clean[i];
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_') {
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        char character[2] = {c, '\0'};
        query_ok = query_ok && append_text_checked(query, sizeof(query), character);
        slug_started = true;
      } else if (slug_started && clean[i] == ' ') {
        query_ok = query_ok && append_text_checked(query, sizeof(query), "-");
        slug_started = false;
      }
    }
    query_ok = query_ok && append_text_checked(query, sizeof(query), " OR title:\"") &&
               append_text_checked(query, sizeof(query), clean) &&
               append_text_checked(query, sizeof(query), "\" OR description:\"") &&
               append_text_checked(query, sizeof(query), clean) &&
               append_text_checked(query, sizeof(query), "\")");
  }
  if (!query_ok) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive search query is too long");
    return;
  }
  char encoded[SEARCH_ENCODED_BYTES];
  if (!archive_url_encode(encoded, sizeof(encoded), query, false)) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive search encoding is too long");
    return;
  }
  /* Archive.org query URLs grow quickly because the search phrase is
   * percent-encoded and the API fields are appended after it.  PATH_BYTES is
   * intended for on-card paths; keep the network URL in its own larger buffer. */
  char url[SEARCH_URL_BYTES] = "https://archive.org/advancedsearch.php?q=";
  if (!append_text_checked(url, sizeof(url), encoded) ||
      !append_text_checked(url, sizeof(url), "&fl%5B%5D=identifier&fl%5B%5D=title&rows=40&page=1&output=json") ||
      (options.sort_arg && !append_text_checked(url, sizeof(url), "&sort%5B%5D=")) ||
      (options.sort_arg && !append_text_checked(url, sizeof(url), options.sort_arg))) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Search URL too long; try a shorter query");
    return;
  }
  g_svc->log_printf("launcher_ui Archive.org search request: %u URL bytes, collection='%s'\n",
                    (unsigned)strlen(url), g_archive_collection);
  const int length = http_fetch(url, g_remote, REMOTE_BYTES);
  if (length < 0) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive.org search unavailable");
    return;
  }
  const int docs = json_array_start(g_remote, length, "docs");
  if (docs < 0) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive.org response was not valid search JSON");
    return;
  }
  int cursor = docs + 1;
  while (cursor < length && g_app_count < 40) {
    if (g_remote[cursor] == ']') break;
    if (g_remote[cursor] != '{') { cursor++; continue; }
    const int end = json_object_end(g_remote, length, cursor);
    if (end < 0) break;
    char identifier[128], title[NAME_BYTES];
    if (json_string_field(g_remote + cursor, end - cursor, "identifier", identifier, sizeof(identifier)) &&
        identifier[0] != '\0') {
      (void)json_string_field(g_remote + cursor, end - cursor, "title", title, sizeof(title));
      if (title[0] == '\0') copy_text(title, sizeof(title), identifier);
      (void)archive_add_record(title, identifier, "", ARCHIVE_RECORD_ITEM, 0, NULL);
    }
    cursor = end;
  }
  if (g_app_count == 0) {
    copy_text(g_archive_status, sizeof(g_archive_status), "No matching items in ");
    append_text(g_archive_status, sizeof(g_archive_status), g_archive_collection);
  }
  else {
    copy_text(g_archive_status, sizeof(g_archive_status), "Collection: ");
    append_text(g_archive_status, sizeof(g_archive_status), g_archive_collection);
    append_text(g_archive_status, sizeof(g_archive_status), "  |  A OPEN  |  B BACK");
    g_svc->log_printf("launcher_ui Archive.org search: %d results for '%s' type=%s year=%s sort=%s\n",
                      g_app_count, options.phrase[0] ? options.phrase : "*",
                      options.mediatype[0] ? options.mediatype : "all",
                      options.year[0] ? options.year : "all",
                      options.sort_arg ? options.sort_arg : "relevance");
  }
}

static bool archive_item_url(char *out, size_t capacity, const char *identifier, const char *file)
{
  char safe_identifier[128];
  char safe_file[256];
  archive_url_encode(safe_identifier, sizeof(safe_identifier), identifier, true);
  archive_url_encode(safe_file, sizeof(safe_file), file, true);
  copy_text(out, capacity, "https://archive.org/download/");
  return append_text_checked(out, capacity, safe_identifier) && append_text_checked(out, capacity, "/") &&
         append_text_checked(out, capacity, safe_file);
}

static void archive_metadata_load(void)
{
  g_app_count = 0;
  g_view_count = 0;
  g_catalog_failed = false;
  copy_text(g_archive_status, sizeof(g_archive_status), "Loading item files...");
  char safe_identifier[128], url[PATH_BYTES] = "https://archive.org/metadata/";
  archive_url_encode(safe_identifier, sizeof(safe_identifier), g_archive_identifier, true);
  if (!append_text_checked(url, sizeof(url), safe_identifier)) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Item identifier is too long");
    return;
  }
  const int length = http_fetch(url, g_remote, REMOTE_BYTES);
  if (length < 0) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive.org item files unavailable");
    return;
  }
  const int files = json_array_start(g_remote, length, "files");
  if (files < 0) {
    g_catalog_failed = true;
    copy_text(g_archive_status, sizeof(g_archive_status), "Item response has no file list");
    return;
  }
  int cursor = files + 1;
  while (cursor < length && g_app_count < MAX_APPS) {
    if (g_remote[cursor] == ']') break;
    if (g_remote[cursor] != '{') { cursor++; continue; }
    const int end = json_object_end(g_remote, length, cursor);
    if (end < 0) break;
    char filename[PATH_BYTES];
    if (json_string_field(g_remote + cursor, end - cursor, "name", filename, sizeof(filename)) &&
        filename[0] != '\0' && archive_extension_supported(filename)) {
      char item_url[PATH_BYTES];
      if (archive_item_url(item_url, sizeof(item_url), g_archive_identifier, filename)) {
        const int type = ends_with(filename, ".zip") ? ARCHIVE_RECORD_ZIP : ARCHIVE_RECORD_FILE;
        (void)archive_add_record(filename, item_url, filename, type, 0, NULL);
      }
    }
    cursor = end;
  }
  if (g_app_count == 0) copy_text(g_archive_status, sizeof(g_archive_status), "No supported ROM/archive files listed");
  else {
    char status[128];
    copy_text(status, sizeof(status), g_archive_title);
    append_text(status, sizeof(status), "  |  A OPEN  |  B BACK  |  Y QUEUE");
    copy_text(g_archive_status, sizeof(g_archive_status), status);
  }
}

static bool archive_query_value(const char *href, const char *key, char *out, size_t capacity)
{
  const char *query = find_char(href, '?');
  if (query == NULL) return false;
  query++;
  const size_t key_length = strlen(key);
  while (*query != '\0') {
    const char *end = find_char(query, '&');
    size_t length = end == NULL ? strlen(query) : (size_t)(end - query);
    if (length > key_length && memcmp(query, key, key_length) == 0 && query[key_length] == '=') {
      archive_url_decode(out, capacity, query + key_length + 1, (int)(length - key_length - 1));
      return out[0] != '\0';
    }
    if (end == NULL) break;
    query = end + 1;
  }
  return false;
}

static bool archive_resolve_href(const char *base, const char *href, char *label, size_t label_capacity,
                                 char *url, size_t url_capacity)
{
  char clean_href[PATH_BYTES];
  copy_text(clean_href, sizeof(clean_href), href);
  for (size_t i = 0; clean_href[i] != '\0'; i++) {
    if (clean_href[i] == '#') { clean_href[i] = '\0'; break; }
    if (clean_href[i] == '&' && clean_href[i + 1] == 'a' && clean_href[i + 2] == 'm' &&
        clean_href[i + 3] == 'p' && clean_href[i + 4] == ';') {
      clean_href[i] = '&';
      size_t j = i + 1;
      while (clean_href[j + 4] != '\0') { clean_href[j] = clean_href[j + 4]; j++; }
      clean_href[j] = '\0';
    }
  }
  char archive[PATH_BYTES], member[PATH_BYTES];
  if (has_prefix(clean_href, "view_archive.php") &&
      archive_query_value(clean_href, "archive", archive, sizeof(archive)) &&
      archive_query_value(clean_href, "file", member, sizeof(member))) {
    const char *items = find_substring(archive, "/items/");
    if (items == NULL) return false;
    items += 7;
    char encoded_archive[PATH_BYTES], encoded_member[PATH_BYTES];
    archive_url_encode(encoded_archive, sizeof(encoded_archive), items, true);
    archive_url_encode(encoded_member, sizeof(encoded_member), member, true);
    copy_text(url, url_capacity, "https://archive.org/download/");
    const bool url_ok = append_text_checked(url, url_capacity, encoded_archive) &&
                        append_text_checked(url, url_capacity, "/") &&
                        append_text_checked(url, url_capacity, encoded_member);
    archive_url_decode(label, label_capacity, member, (int)strlen(member));
    return url_ok;
  }
  const char *plain_end = find_first_of(clean_href, "?&");
  if (plain_end != NULL) clean_href[(size_t)(plain_end - clean_href)] = '\0';
  size_t href_length = strlen(clean_href);
  /* Archive.org exposes ZIP contents at "file.zip/". Keep those as ZIP
   * records while still ignoring ordinary directory links ending in '/'. */
  if (href_length > 1 && clean_href[href_length - 1] == '/') {
    clean_href[--href_length] = '\0';
    if (!ends_with(clean_href, ".zip")) return false;
  }
  if (href_length == 0 || has_prefix(clean_href, "../") ||
      has_prefix(clean_href, "javascript:")) return false;
  const char *last = find_last_char(clean_href, '/');
  const char *raw_name = last != NULL ? last + 1 : clean_href;
  if (*raw_name == '\0') return false;
  archive_url_decode(label, label_capacity, raw_name, (int)strlen(raw_name));
  if (!archive_extension_supported(label)) return false;
  url[0] = '\0';
  if (is_archive_plain_http_url(clean_href)) {
    copy_text(url, url_capacity, "https://");
    return append_text_checked(url, url_capacity, clean_href + 7);
  }
  if (has_prefix(clean_href, "http://") || has_prefix(clean_href, "https://"))
    return append_text_checked(url, url_capacity, clean_href);
  if (has_prefix(clean_href, "//")) {
    copy_text(url, url_capacity, "https:");
    return append_text_checked(url, url_capacity, clean_href);
  }
  if (clean_href[0] == '/')
    return append_text_checked(url, url_capacity, "https://archive.org") &&
           append_text_checked(url, url_capacity, clean_href);
  return append_text_checked(url, url_capacity, base) && append_text_checked(url, url_capacity, clean_href);
}

static const char *archive_find_html_ci(const char *start, const char *end, const char *needle);

static bool archive_cell_text(const char *start, const char *end, char *out, size_t capacity)
{
  size_t used = 0;
  bool pending_space = false;
  for (const char *p = start; p < end && used + 1 < capacity;) {
    if (*p == '<') {
      const char *tag_end = p;
      while (tag_end < end && *tag_end != '>') tag_end++;
      p = tag_end < end ? tag_end + 1 : end;
      pending_space = used != 0;
      continue;
    }
    if (*p == '&') {
      if ((size_t)(end - p) >= 6 && memcmp(p, "&nbsp;", 6) == 0) {
        p += 6;
        pending_space = used != 0;
        continue;
      }
      if ((size_t)(end - p) >= 5 && memcmp(p, "&#39;", 5) == 0) {
        if (pending_space && used + 1 < capacity) out[used++] = ' ';
        pending_space = false;
        out[used++] = '\'';
        p += 5;
        continue;
      }
      if ((size_t)(end - p) >= 6 && memcmp(p, "&quot;", 6) == 0) {
        if (pending_space && used + 1 < capacity) out[used++] = ' ';
        pending_space = false;
        out[used++] = '"';
        p += 6;
        continue;
      }
    }
    const char c = *p++;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      pending_space = used != 0;
      continue;
    }
    if (pending_space && used + 1 < capacity) out[used++] = ' ';
    pending_space = false;
    out[used++] = c;
  }
  if (!capacity) return false;
  while (used && out[used - 1] == ' ') used--;
  out[used] = '\0';
  return used != 0;
}

static bool archive_parse_u32(const char **cursor, int *value)
{
  const char *p = *cursor;
  int number = 0, digits = 0;
  while (*p >= '0' && *p <= '9') {
    if (number > (INT32_MAX - (*p - '0')) / 10) return false;
    number = number * 10 + (*p++ - '0');
    digits++;
  }
  if (!digits) return false;
  *cursor = p;
  *value = number;
  return true;
}

static int64_t archive_days_from_civil(int year, unsigned month, unsigned day)
{
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned year_of_era = (unsigned)(year - era * 400);
  const unsigned shifted_month = month > 2 ? month - 3U : month + 9U;
  const unsigned day_of_year = (153U * shifted_month + 2U) / 5U + day - 1U;
  const unsigned day_of_era = year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
  return (int64_t)era * 146097 + (int64_t)day_of_era - 719468;
}

static bool archive_parse_listing_date(const char *text, int64_t *stamp)
{
  static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const char *p = text;
  int first, second, third, hour, minute;
  if (!archive_parse_u32(&p, &first)) return false;
  int year, month, day;
  if (*p == '-') {
    p++;
    if (strlen(p) >= 3 && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'))) {
      int month_index = -1;
      for (int i = 0; i < 12; i++) {
        char a = p[0], b = p[1], c = p[2];
        if (a >= 'a' && a <= 'z') a = (char)(a - ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        if (a == months[i][0] && b == months[i][1] && c == months[i][2]) { month_index = i; break; }
      }
      if (month_index < 0) return false;
      p += 3;
      if (*p++ != '-') return false;
      if (!archive_parse_u32(&p, &year)) return false;
      day = first;
      month = month_index + 1;
    } else {
      if (!archive_parse_u32(&p, &second) || *p++ != '-') return false;
      if (!archive_parse_u32(&p, &third)) return false;
      year = first;
      month = second;
      day = third;
    }
  } else return false;
  while (*p == ' ' || *p == '\t') p++;
  if (!archive_parse_u32(&p, &hour) || *p++ != ':' || !archive_parse_u32(&p, &minute)) return false;
  if (year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31 ||
      hour > 23 || minute > 59) return false;
  const int64_t days = archive_days_from_civil(year, (unsigned)month, (unsigned)day);
  if (days < 0 || days > (253402300799LL / 86400)) return false;
  *stamp = days * 86400 + hour * 3600 + minute * 60;
  return true;
}

static bool archive_parse_listing_size(const char *text, uint64_t *size)
{
  const char *p = text;
  uint64_t whole = 0, fraction = 0, fraction_scale = 1;
  bool digits = false;
  while ((*p >= '0' && *p <= '9') || *p == ',') {
    if (*p == ',') { p++; continue; }
    const unsigned digit = (unsigned)(*p++ - '0');
    if (whole > (UINT64_MAX - digit) / 10U) return false;
    whole = whole * 10U + digit;
    digits = true;
  }
  if (*p == '.') {
    p++;
    while (*p >= '0' && *p <= '9') {
      if (fraction_scale < 1000000U) {
        fraction = fraction * 10U + (unsigned)(*p - '0');
        fraction_scale *= 10U;
      }
      p++;
      digits = true;
    }
  }
  while (*p == ' ' || *p == '\t') p++;
  if (!digits) return false;
  unsigned power = 0;
  if (*p == 'K' || *p == 'k') power = 1;
  else if (*p == 'M' || *p == 'm') power = 2;
  else if (*p == 'G' || *p == 'g') power = 3;
  else if (*p == 'T' || *p == 't') power = 4;
  if (power) p++;
  if ((p[0] == 'i' || p[0] == 'I') && (p[1] == 'B' || p[1] == 'b')) p += 2;
  else if (*p == 'B' || *p == 'b') p++;
  while (*p == ' ' || *p == '\t') p++;
  if (*p != '\0') return false;
  uint64_t multiplier = 1;
  while (power--) {
    if (multiplier > UINT64_MAX / 1024U) return false;
    multiplier *= 1024U;
  }
  if (whole > UINT64_MAX / multiplier) return false;
  uint64_t value = whole * multiplier;
  if (fraction_scale > 1) {
    if (fraction > UINT64_MAX / multiplier) return false;
    const uint64_t fractional_bytes = (fraction * multiplier) / fraction_scale;
    if (value > UINT64_MAX - fractional_bytes) return false;
    value += fractional_bytes;
  }
  *size = value;
  return true;
}

static bool archive_listing_metadata(const char *html, int length, int href_offset,
                                     pax_file_stat_t *metadata)
{
  const char *base = html, *limit = html + length, *href = html + href_offset;
  const char *row = NULL;
  for (const char *p = base; p < href;) {
    const char *next_row = archive_find_html_ci(p, href, "<tr");
    const char *end_row = archive_find_html_ci(p, href, "</tr");
    if (end_row != NULL && (next_row == NULL || end_row < next_row)) {
      row = NULL;
      p = end_row + 4;
    } else if (next_row != NULL) {
      row = next_row;
      p = next_row + 3;
    } else break;
  }
  if (row == NULL) return false;
  const char *row_end = archive_find_html_ci(href, limit, "</tr");
  if (row_end == NULL) return false;
  const char *cell = row;
  char date_text[64] = "", size_text[48] = "";
  int cell_index = 0;
  while (cell < row_end) {
    const char *open = archive_find_html_ci(cell, row_end, "<td");
    if (open == NULL) break;
    const char *open_end = open;
    while (open_end < row_end && *open_end != '>') open_end++;
    if (open_end >= row_end) break;
    const char *close = archive_find_html_ci(open_end + 1, row_end, "</td");
    if (close == NULL) break;
    if (cell_index == 1)
      (void)archive_cell_text(open_end + 1, close, date_text, sizeof(date_text));
    else if (cell_index == 2)
      (void)archive_cell_text(open_end + 1, close, size_text, sizeof(size_text));
    cell_index++;
    cell = close + 4;
  }
  uint64_t bytes = 0;
  int64_t mtime = 0;
  if (!archive_parse_listing_size(size_text, &bytes) ||
      !archive_parse_listing_date(date_text, &mtime)) return false;
  memset(metadata, 0, sizeof(*metadata));
  metadata->size = bytes;
  metadata->mtime = mtime;
  return true;
}

static void archive_directory_load(void)
{
  g_app_count = 0;
  g_view_count = 0;
  g_catalog_failed = false;
  memset(g_list_stats_valid, 0, sizeof(g_list_stats_valid));
  copy_text(g_archive_status, sizeof(g_archive_status), "Loading Archive.org folder...");
  int length = http_fetch(g_archive_directory_url, g_remote, REMOTE_BYTES);
  if (length < 0) {
    g_catalog_failed = true;
    g_svc->log_printf("launcher_ui Archive.org folder fetch failed (HTTP %d): %s\n",
                      g_http_status_code, g_archive_directory_url);
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive.org folder unavailable");
    return;
  }
  /* Archive.org's directory HTML includes stylesheet/script links before the
   * actual file table. Restrict href parsing to its <pre><table> listing when
   * present, otherwise adding .html/.css/.js support would surface page chrome
   * as downloadable files. */
  int cursor = 0;
  for (int i = 0; i + 4 <= length; ++i) {
    if (memcmp(g_remote + i, "<pre", 4) == 0) {
      cursor = i;
      for (int j = i + 4; j + 6 <= length; ++j) {
        if (memcmp(g_remote + j, "</pre>", 6) == 0) {
          length = j;
          break;
        }
      }
      break;
    }
  }
  int href_count = 0, resolved_count = 0;
  char first_href[128] = "";
  while (cursor < length && g_app_count < MAX_APPS) {
    int href = -1;
    for (int i = cursor; i + 5 < length; i++) {
      if ((g_remote[i] == 'h' || g_remote[i] == 'H') &&
          (g_remote[i + 1] == 'r' || g_remote[i + 1] == 'R') &&
          (g_remote[i + 2] == 'e' || g_remote[i + 2] == 'E') &&
          (g_remote[i + 3] == 'f' || g_remote[i + 3] == 'F')) { href = i + 4; break; }
    }
    if (href < 0) break;
    while (href < length && (g_remote[href] == ' ' || g_remote[href] == '\t')) href++;
    if (href >= length || g_remote[href++] != '=') { cursor = href; continue; }
    while (href < length && (g_remote[href] == ' ' || g_remote[href] == '\t')) href++;
    if (href >= length || (g_remote[href] != '\'' && g_remote[href] != '"')) { cursor = href; continue; }
    const char quote = g_remote[href++];
    int end = href;
    while (end < length && g_remote[end] != quote) end++;
    if (end >= length) break;
    char href_value[PATH_BYTES];
    const int href_length = end - href < PATH_BYTES - 1 ? end - href : PATH_BYTES - 1;
    memcpy(href_value, g_remote + href, (size_t)href_length);
    href_value[href_length] = '\0';
    href_count++;
    if (first_href[0] == '\0') copy_text(first_href, sizeof(first_href), href_value);
    char label[128], url[PATH_BYTES];
    const bool resolved = archive_resolve_href(g_archive_directory_url, href_value, label,
                                                sizeof(label), url, sizeof(url));
    if (resolved) {
      resolved_count++;
      const int type = ends_with(label, ".zip") ? ARCHIVE_RECORD_ZIP : ARCHIVE_RECORD_FILE;
      pax_file_stat_t metadata = {0};
      const bool has_metadata = archive_listing_metadata(g_remote, length, href, &metadata);
      const uint32_t estimate = has_metadata && metadata.size <= UINT32_MAX ? (uint32_t)metadata.size : 0;
      (void)archive_add_record(label, url, label, type, estimate, has_metadata ? &metadata : NULL);
    }
    cursor = end + 1;
  }
  if (g_app_count == 0) {
    g_catalog_failed = true;
    g_svc->log_printf("launcher_ui Archive.org folder has no supported files (%d bytes, %d hrefs, %d resolved, first='%s'): %s\n",
                      length, href_count, resolved_count, first_href, g_archive_directory_url);
    copy_text(g_archive_status, sizeof(g_archive_status), "No supported files in this Archive.org folder");
  } else {
    const char *folder_name = g_archive_directory_url;
    const char *last = find_last_char(folder_name, '/');
    if (last != NULL && last > folder_name && last[-1] == '/') {
      const char *end = last - 1;
      const char *start = end;
      while (start > folder_name && start[-1] != '/') start--;
      char name[64];
      const size_t n = (size_t)(end - start) < sizeof(name) - 1 ? (size_t)(end - start) : sizeof(name) - 1;
      memcpy(name, start, n);name[n] = '\0';
      copy_text(g_archive_status, sizeof(g_archive_status), "Folder: ");
      append_text(g_archive_status, sizeof(g_archive_status), name);
    } else copy_text(g_archive_status, sizeof(g_archive_status), "Archive.org folder");
    append_text(g_archive_status, sizeof(g_archive_status), "  |  A OPEN  |  B BACK  |  Y QUEUE");
    g_svc->log_printf("launcher_ui Archive.org folder: %d supported files from '%s' (%d bytes)\n",
                      g_app_count, g_archive_directory_url, length);
  }
}

static const char *archive_find_html_ci(const char *start, const char *end, const char *needle)
{
  const size_t needle_length = strlen(needle);
  for (const char *p = start; p + needle_length <= end; p++) {
    size_t i = 0;
    for (; i < needle_length; i++) {
      char a = p[i], b = needle[i];
      if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
      if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
      if (a != b) break;
    }
    if (i == needle_length) return p;
  }
  return NULL;
}

/* Archive.org's zipview table uses unclosed <td> cells and includes an empty
 * second column before the modified date. Parse cells up to the next <td>
 * rather than looking for </td>, which this page does not emit. */
static bool archive_zip_row_metadata(const char *row_start, const char *row_end,
                                     pax_file_stat_t *metadata)
{
  if (row_start == NULL || row_end == NULL || metadata == NULL) return false;
  char date_text[64] = "", size_text[48] = "";
  int cell_index = 0;
  const char *cell = row_start;
  while ((cell = archive_find_html_ci(cell, row_end, "<td")) != NULL) {
    const char *content = memchr(cell, '>', (size_t)(row_end - cell));
    if (content == NULL) break;
    content++;
    const char *next_cell = archive_find_html_ci(content, row_end, "<td");
    const char *content_end = next_cell != NULL ? next_cell : row_end;
    if (cell_index == 2)
      (void)archive_cell_text(content, content_end, date_text, sizeof(date_text));
    else if (cell_index == 3)
      (void)archive_cell_text(content, content_end, size_text, sizeof(size_text));
    cell_index++;
    if (next_cell == NULL) break;
    cell = next_cell;
  }
  memset(metadata, 0, sizeof(*metadata));
  uint64_t size = 0;
  int64_t mtime = 0;
  const bool has_size = archive_parse_listing_size(size_text, &size);
  const bool has_mtime = archive_parse_listing_date(date_text, &mtime);
  if (!has_size && !has_mtime) return false;
  if (has_size) metadata->size = size;
  if (has_mtime) metadata->mtime = mtime;
  return true;
}

static void archive_zip_load(void)
{
  g_app_count = 0;
  g_view_count = 0;
  g_catalog_failed = false;
  copy_text(g_archive_status, sizeof(g_archive_status), "Loading ZIP contents...");
  char listing_url[PATH_BYTES];
  copy_text(listing_url, sizeof(listing_url), g_archive_zip_url);
  size_t used = strlen(listing_url);
  if (used + 2 < sizeof(listing_url) && listing_url[used - 1] != '/') {
    listing_url[used++] = '/'; listing_url[used] = '\0';
  }
  const int length = http_fetch(listing_url, g_remote, REMOTE_BYTES);
  if (length < 0) {
    g_catalog_failed = true;
    if (g_svc != NULL && g_svc->log_printf != NULL)
      g_svc->log_printf("launcher_ui Archive.org ZIP listing fetch failed (HTTP %d): %s\n",
                        g_http_status_code, listing_url);
    copy_text(g_archive_status, sizeof(g_archive_status),
              g_http_status_code != 0 ? "ZIP listing request failed; check Archive.org response" :
                                        "ZIP listing fetch failed; check network or response size");
    return;
  }
  int cursor = 0;
  while (cursor < length && g_app_count < MAX_APPS) {
    int href = -1;
    for (int i = cursor; i + 5 < length; i++) {
      if ((g_remote[i] == 'h' || g_remote[i] == 'H') &&
          (g_remote[i + 1] == 'r' || g_remote[i + 1] == 'R') &&
          (g_remote[i + 2] == 'e' || g_remote[i + 2] == 'E') &&
          (g_remote[i + 3] == 'f' || g_remote[i + 3] == 'F')) { href = i + 4; break; }
    }
    if (href < 0) break;
    while (href < length && (g_remote[href] == ' ' || g_remote[href] == '\t')) href++;
    if (href >= length || g_remote[href++] != '=') { cursor = href; continue; }
    while (href < length && (g_remote[href] == ' ' || g_remote[href] == '\t')) href++;
    if (href >= length || (g_remote[href] != '\'' && g_remote[href] != '"')) { cursor = href; continue; }
    const char quote = g_remote[href++];
    int end = href;
    while (end < length && g_remote[end] != quote) end++;
    if (end >= length) break;
    const char *href_start = g_remote + href;
    const char *row_start = g_remote + cursor;
    for (const char *p = row_start; p + 3 <= href_start; p++)
      if (p[0] == '<' && (p[1] == 't' || p[1] == 'T') &&
          (p[2] == 'r' || p[2] == 'R') &&
          (p[3] == ' ' || p[3] == '\t' || p[3] == '\r' || p[3] == '\n' || p[3] == '>'))
        row_start = p;
    const char *row_end = archive_find_html_ci(g_remote + end + 1, g_remote + length, "</tr>");
    pax_file_stat_t metadata = {0};
    const bool has_metadata = row_end != NULL &&
        archive_zip_row_metadata(row_start, row_end, &metadata);
    /* The transfer's Content-Length remains authoritative when available. */
    const uint32_t estimated_size = metadata.size <= UINT32_MAX ? (uint32_t)metadata.size : 0;
    char href_value[PATH_BYTES];
    const int href_length = end - href < PATH_BYTES - 1 ? end - href : PATH_BYTES - 1;
    memcpy(href_value, g_remote + href, (size_t)href_length);
    href_value[href_length] = '\0';
    char label[128], url[PATH_BYTES];
    if (archive_resolve_href(listing_url, href_value, label, sizeof(label), url, sizeof(url))) {
      /* A ZIP found inside another ZIP is a game file, not another Archive.org
       * zipview directory. The remote zipview endpoint cannot recursively list
       * these nested archives; download the member itself instead. */
      (void)archive_add_record(label, url, label, ARCHIVE_RECORD_MEMBER, estimated_size,
                               has_metadata ? &metadata : NULL);
    }
    cursor = end + 1;
  }
  if (g_app_count == 0) copy_text(g_archive_status, sizeof(g_archive_status), "No supported files in this ZIP");
  else copy_text(g_archive_status, sizeof(g_archive_status),
                 "ZIP contents  |  A DOWNLOAD  |  B BACK  |  Y QUEUE");
}

static void archive_load_current(void)
{
  if (g_archive_level == ARCHIVE_LEVEL_ITEM) archive_metadata_load();
  else if (g_archive_level == ARCHIVE_LEVEL_ZIP) archive_zip_load();
  else if (g_archive_level == ARCHIVE_LEVEL_DIRECTORY) archive_directory_load();
  else archive_search_load();
}

static const char *archive_destination(const char *filename)
{
  if (ends_with(filename, ".nes") || ends_with(filename, ".fds")) return "/sd/roms/nes/";
  if (ends_with(filename, ".sfc") || ends_with(filename, ".smc")) return "/sd/roms/snes/";
  if (ends_with(filename, ".gbc")) return "/sd/roms/gbc/";
  if (ends_with(filename, ".gb")) return "/sd/roms/gb/";
  if (ends_with(filename, ".gba") || ends_with(filename, ".agb")) return "/sd/roms/gba/";
  if (ends_with(filename, ".pce")) return "/sd/roms/pce/";
  if (ends_with(filename, ".d64") || ends_with(filename, ".t64") || ends_with(filename, ".tap") ||
      ends_with(filename, ".crt")) return "/sd/roms/c64/";
  if (ends_with(filename, ".md") || ends_with(filename, ".gen")) return "/sd/roms/genesis/";
  if (ends_with(filename, ".gg")) return "/sd/roms/gg/";
  if (ends_with(filename, ".sms")) return "/sd/roms/sms/";
  if (ends_with(filename, ".a26")) return "/sd/roms/stella/";
  if (ends_with(filename, ".a78")) return "/sd/roms/prosystem/";
  if (ends_with(filename, ".lnx")) return "/sd/roms/handy/";
  if (ends_with(filename, ".ws") || ends_with(filename, ".wsc")) return "/sd/roms/ws/";
  if (ends_with(filename, ".ngp") || ends_with(filename, ".ngc")) return "/sd/roms/ngp/";
  if (ends_with(filename, ".wad")) return "/sd/roms/doom/";
  if (ends_with(filename, ".pak")) return "/sd/roms/quake/id1/";
  if (ends_with(filename, ".grp")) return "/sd/roms/duke3d/";
  if (ends_with(filename, ".mix")) return "/sd/roms/redalert/";
  return "/sd/roms/archive/";
}

static bool archive_text_has_ci(const char *text, const char *needle)
{
  if (text == NULL || needle == NULL || needle[0] == '\0') return false;
  const size_t n = strlen(needle);
  for (const char *p = text; *p != '\0'; ++p) {
    size_t i = 0;
    while (i < n) {
      char a = p[i], b = needle[i];
      if (a == '\0') break;
      if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
      if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
      if (a != b) break;
      ++i;
    }
    if (i == n) return true;
  }
  return false;
}

static const pax_rom_profile_t *archive_profile_by_id(const char *id)
{
  static const pax_rom_profile_t gbc_profile = { "gbc", "Game Boy Color", ".gbc|" };
  static const pax_rom_profile_t game_gear_profile = { "gg", "Game Gear", ".gg|" };
  if (strcmp(id, "gbc") == 0) return &gbc_profile;
  if (strcmp(id, "gg") == 0) return &game_gear_profile;
  for (size_t i = 0; i < sizeof(pax_rom_profiles) / sizeof(pax_rom_profiles[0]); ++i)
    if (strcmp(id, pax_rom_profiles[i].id) == 0) return &pax_rom_profiles[i];
  return NULL;
}

static const pax_rom_profile_t *archive_profile_from_label(const char *label)
{
  if (archive_text_has_ci(label, "game boy advance")) return archive_profile_by_id("gba");
  if (archive_text_has_ci(label, "game boy color")) return archive_profile_by_id("gbc");
  if (archive_text_has_ci(label, "game boy")) return archive_profile_by_id("gb");
  if (archive_text_has_ci(label, "super nintendo") || archive_text_has_ci(label, "snes"))
    return archive_profile_by_id("snes");
  if (archive_text_has_ci(label, "nintendo entertainment system") ||
      archive_text_has_ci(label, "nintendo nes") || archive_text_has_ci(label, "nintendo - nes") ||
      archive_text_has_ci(label, "nes collection") || strcmp(label, "NES") == 0 ||
      archive_text_has_ci(label, "nes rom")) return archive_profile_by_id("nes");
  if (archive_text_has_ci(label, "game gear")) return archive_profile_by_id("gg");
  if (archive_text_has_ci(label, "master system")) return archive_profile_by_id("sms");
  if (archive_text_has_ci(label, "genesis") || archive_text_has_ci(label, "mega drive"))
    return archive_profile_by_id("genesis");
  if (archive_text_has_ci(label, "pc engine") || archive_text_has_ci(label, "turbografx"))
    return archive_profile_by_id("pce");
  if (archive_text_has_ci(label, "atari 2600") ||
      archive_text_has_ci(label, "atari - 2600"))
    return archive_profile_by_id("stella");
  if (archive_text_has_ci(label, "atari 7800")) return archive_profile_by_id("prosystem");
  if (archive_text_has_ci(label, "atari lynx")) return archive_profile_by_id("handy");
  if (archive_text_has_ci(label, "wonderswan")) return archive_profile_by_id("ws");
  if (archive_text_has_ci(label, "neo geo pocket")) return archive_profile_by_id("ngp");
  if (archive_text_has_ci(label, "commodore 64") || archive_text_has_ci(label, "c64"))
    return archive_profile_by_id("c64");
  if (archive_text_has_ci(label, "zx spectrum")) return archive_profile_by_id("spectrum");
  return NULL;
}

static const pax_rom_profile_t *archive_profile_from_url(const char *url)
{
  if (url == NULL) return NULL;
  const char *cursor = strstr(url, "/download/");
  if (cursor != NULL) cursor += sizeof("/download/") - 1;
  else cursor = url;

  while (*cursor != '\0') {
    while (*cursor == '/') cursor++;
    if (*cursor == '\0') break;
    const char *end = cursor;
    while (*end != '\0' && *end != '/' && *end != '?' && *end != '#') end++;
    const size_t length = (size_t)(end - cursor);
    if (length != 0 && length < PATH_BYTES) {
      char decoded[PATH_BYTES], decoded_twice[PATH_BYTES];
      archive_url_decode(decoded, sizeof(decoded), cursor, (int)length);
      const pax_rom_profile_t *profile = archive_profile_from_label(decoded);
      if (profile != NULL) return profile;
      archive_url_decode(decoded_twice, sizeof(decoded_twice), decoded,
                         (int)strlen(decoded));
      profile = archive_profile_from_label(decoded_twice);
      if (profile != NULL) return profile;
    }
    if (*end != '/') break;
    cursor = end + 1;
  }
  return NULL;
}

static const pax_rom_profile_t *archive_profile_for_record(int index)
{
  if (index < 0 || index >= g_app_count) return NULL;
  const char *filename = g_archive_filenames[index][0] != '\0' ?
                         g_archive_filenames[index] : g_names[index];
  const char *extension = find_last_char(filename, '.');
  char normalized_extension[20] = "";
  if (extension != NULL && strlen(extension) < sizeof(normalized_extension)) {
    copy_text(normalized_extension, sizeof(normalized_extension), extension);
    for (size_t i = 0; normalized_extension[i] != '\0'; ++i)
      if (normalized_extension[i] >= 'A' && normalized_extension[i] <= 'Z')
        normalized_extension[i] = (char)(normalized_extension[i] + ('a' - 'A'));
  }
  if (normalized_extension[0] != '\0' && strcmp(normalized_extension, ".zip") != 0 &&
      strcmp(normalized_extension, ".md") != 0) {
    if (strcmp(normalized_extension, ".nes") == 0) return archive_profile_by_id("nes");
    if (strcmp(normalized_extension, ".gbc") == 0) return archive_profile_by_id("gbc");
    if (strcmp(normalized_extension, ".gg") == 0) return archive_profile_by_id("gg");
    const pax_rom_profile_t *match = NULL;
    unsigned matches = 0;
    for (size_t i = 0; i < sizeof(pax_rom_profiles) / sizeof(pax_rom_profiles[0]); ++i) {
      const char *p = pax_rom_profiles[i].extensions;
      while ((p = find_substring(p, normalized_extension)) != NULL) {
        if (p[strlen(normalized_extension)] == '|') {
          match = &pax_rom_profiles[i];
          ++matches;
          break;
        }
        ++p;
      }
    }
    if (matches == 1) return match;
  }

  if (g_favorites_mode) {
    const pax_rom_profile_t *saved_url_profile = archive_profile_from_url(g_paths[index]);
    if (saved_url_profile != NULL) return saved_url_profile;
  }

  char parent_name[128] = "";
  const char *directory_end = g_archive_directory_url + strlen(g_archive_directory_url);
  while (directory_end > g_archive_directory_url && directory_end[-1] == '/') directory_end--;
  const char *parent = directory_end;
  while (parent > g_archive_directory_url && parent[-1] != '/') parent--;
  if (parent < directory_end) {
    archive_url_decode(parent_name, sizeof(parent_name), parent,
                       (int)(directory_end - parent));
  }
  const pax_rom_profile_t *parent_profile = archive_profile_from_label(parent_name);
  if (parent_profile != NULL) return parent_profile;

  char outer_name[128] = "";
  const char *outer = find_last_char(g_archive_zip_url, '/');
  if (outer != NULL) {
    ++outer;
    archive_url_decode(outer_name, sizeof(outer_name), outer, (int)strlen(outer));
  }
  const pax_rom_profile_t *outer_profile = archive_profile_from_label(outer_name);
  if (outer_profile != NULL) return outer_profile;
  /* Favorites are restored without the browsing context that originally
   * identified the system ZIP. Recover the mapping from the saved download
   * URL, which includes the collection/archive path and outer ZIP name. */
  return archive_profile_from_url(g_paths[index]);
}
