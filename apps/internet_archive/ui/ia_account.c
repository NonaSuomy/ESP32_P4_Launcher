/* Internet Archive app: Archive settings kept on the card: collection, start folder, login, S3 keys, search options.
 * Part of ui/main.c (included there, one translation unit). */

static bool archive_collection_id_valid(const char *identifier)
{
  if (identifier == NULL || identifier[0] == '\0') return false;
  size_t length = 0;
  for (; identifier[length] != '\0'; length++) {
    const char c = identifier[length];
    if (length >= sizeof(g_archive_collection) - 1 ||
        !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
      return false;
  }
  return length > 0;
}

static bool archive_collection_equal(const char *left, const char *right)
{
  size_t i = 0;
  while (left[i] != '\0' && right[i] != '\0' && left[i] == right[i]) i++;
  return left[i] == '\0' && right[i] == '\0';
}

static bool archive_startup_url_valid(const char *url)
{
  static const char prefix[] = "https://archive.org/download/";
  if (url == NULL || url[0] == '\0') return false;
  const size_t length = strlen(url);
  if (length >= sizeof(g_archive_startup_url) ||
      !has_prefix_ascii_case_insensitive(url, prefix) ||
      length <= sizeof(prefix) || url[length - 1] != '/' ||
      contains_substring(url, "..") || contains_substring(url, "?") ||
      contains_substring(url, "#"))
    return false;
  for (size_t i = 0; i < length; i++) {
    const unsigned char c = (unsigned char)url[i];
    if (c <= 0x20 || c == 0x7f) return false;
  }
  return true;
}

/* Folder URLs are commonly copied without their final slash. Normalize that
 * harmless form before validation and persistence so the setting does not
 * silently remain disabled for an otherwise valid Archive.org folder. */
static bool archive_startup_url_normalize(const char *url, char *out, size_t capacity)
{
  if (url == NULL || out == NULL || capacity == 0) return false;
  out[0] = '\0';
  const size_t length = strlen(url);
  if (length == 0 || length >= capacity) return false;
  memcpy(out, url, length + 1);
  if (out[length - 1] != '/') {
    if (length + 1 >= capacity) {
      out[0] = '\0';
      return false;
    }
    out[length] = '/';
    out[length + 1] = '\0';
  }
  if (!archive_startup_url_valid(out)) {
    out[0] = '\0';
    return false;
  }
  return true;
}

static bool save_archive_startup_url(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_write == NULL ||
      g_svc->file_close == NULL ||
      (g_archive_startup_url[0] != '\0' &&
       !archive_startup_url_valid(g_archive_startup_url)))
    return false;
  void *file = g_svc->file_open(ARCHIVE_STARTUP_FILE, "w");
  if (file == NULL) {
    if (g_svc->log_printf != NULL)
      g_svc->log_printf("internet_archive: cannot open startup listing file for write (%s)\n",
                        ARCHIVE_STARTUP_FILE);
    return false;
  }
  const size_t length = strlen(g_archive_startup_url);
  const bool saved = (length == 0 || g_svc->file_write(g_archive_startup_url, 1, length, file) == length) &&
                     g_svc->file_write("\n", 1, 1, file) == 1;
  const int close_result = g_svc->file_close(file);
  if ((!saved || close_result != 0) && g_svc->log_printf != NULL)
    g_svc->log_printf("internet_archive: failed to save startup listing (%s, write=%d, close=%d)\n",
                      ARCHIVE_STARTUP_FILE, saved ? 1 : 0, close_result);
  return saved && close_result == 0;
}

static void load_archive_startup_url(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_read == NULL ||
      g_svc->file_close == NULL)
    return;
  void *file = g_svc->file_open(ARCHIVE_STARTUP_FILE, "r");
  if (file == NULL) return;
  char candidate[sizeof(g_archive_startup_url)];
  size_t used = 0;
  while (used + 1 < sizeof(candidate) &&
         g_svc->file_read(&candidate[used], 1, 1, file) == 1) {
    if (candidate[used] == '\n' || candidate[used] == '\r') break;
    used++;
  }
  candidate[used] = '\0';
  (void)g_svc->file_close(file);
  char normalized[sizeof(g_archive_startup_url)];
  if (archive_startup_url_normalize(candidate, normalized, sizeof(normalized)))
    copy_text(g_archive_startup_url, sizeof(g_archive_startup_url), normalized);
}

static bool save_archive_collection(void)
{
  if (!archive_collection_id_valid(g_archive_collection) || g_svc == NULL ||
      g_svc->file_open == NULL || g_svc->file_write == NULL || g_svc->file_close == NULL)
    return false;
  void *file = g_svc->file_open(ARCHIVE_COLLECTION_FILE, "w");
  if (file == NULL) {
    g_svc->log_printf("launcher_ui: could not save Archive.org collection (%s)\n",
                      ARCHIVE_COLLECTION_FILE);
    return false;
  }
  const size_t length = strlen(g_archive_collection);
  const bool wrote = g_svc->file_write(g_archive_collection, 1, length, file) == length &&
                     g_svc->file_write("\n", 1, 1, file) == 1;
  const int close_result = g_svc->file_close(file);
  return wrote && close_result == 0;
}

static void load_archive_collection(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_read == NULL ||
      g_svc->file_close == NULL)
    return;
  void *file = g_svc->file_open(ARCHIVE_COLLECTION_FILE, "r");
  const bool migrate = file == NULL;
  if (migrate) file = g_svc->file_open(ARCHIVE_COLLECTION_LEGACY_FILE, "r");
  if (file == NULL) return;
  char candidate[sizeof(g_archive_collection)];
  size_t used = 0;
  while (used + 1 < sizeof(candidate) && g_svc->file_read(&candidate[used], 1, 1, file) == 1) {
    if (candidate[used] == '\n' || candidate[used] == '\r') break;
    used++;
  }
  candidate[used] = '\0';
  (void)g_svc->file_close(file);
  if (archive_collection_id_valid(candidate)) {
    copy_text(g_archive_collection, sizeof(g_archive_collection), candidate);
    if (migrate && save_archive_collection() && g_svc->file_remove != NULL)
      (void)g_svc->file_remove(ARCHIVE_COLLECTION_LEGACY_FILE);
  }
}

static bool archive_credential_field_valid(const char *value, size_t capacity)
{
  if (value == NULL || value[0] == '\0') return false;
  for (size_t i = 0; i < capacity; i++) {
    const unsigned char c = (unsigned char)value[i];
    if (c == '\0') return true;
    /* The simple on-card format uses one field per line. Reject control
     * characters so a credential cannot escape its field in that file. */
    if (c < 0x20 || c == 0x7f) return false;
  }
  return false;
}

static bool save_archive_credentials(void)
{
  if (!archive_credential_field_valid(g_archive_email, sizeof(g_archive_email)) ||
      !archive_credential_field_valid(g_archive_password, sizeof(g_archive_password)) ||
      g_svc == NULL || g_svc->file_open == NULL || g_svc->file_write == NULL ||
      g_svc->file_close == NULL)
    return false;
  void *file = g_svc->file_open(ARCHIVE_LOGIN_FILE, "w");
  if (file == NULL) return false;
  const size_t email_length = strlen(g_archive_email);
  const size_t password_length = strlen(g_archive_password);
  const bool wrote_email = g_svc->file_write(g_archive_email, 1, email_length, file) == email_length;
  const bool wrote_separator = g_svc->file_write("\n", 1, 1, file) == 1;
  const bool wrote_password = g_svc->file_write(g_archive_password, 1, password_length, file) == password_length;
  const bool wrote_end = g_svc->file_write("\n", 1, 1, file) == 1;
  const int close_result = g_svc->file_close(file);
  return wrote_email && wrote_separator && wrote_password && wrote_end && close_result == 0;
}

static void load_archive_credentials(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_read == NULL ||
      g_svc->file_close == NULL)
    return;
  void *file = g_svc->file_open(ARCHIVE_LOGIN_FILE, "r");
  const bool migrate = file == NULL;
  if (migrate) file = g_svc->file_open(ARCHIVE_LOGIN_LEGACY_FILE, "r");
  if (file == NULL) return;  /* Keep the in-memory values if SD is ejected. */
  char serialized[sizeof(g_archive_email) + sizeof(g_archive_password) + 2] = {};
  size_t used = 0;
  while (used + 1 < sizeof(serialized) &&
         g_svc->file_read(&serialized[used], 1, 1, file) == 1)
    used++;
  (void)g_svc->file_close(file);
  size_t separator = 0;
  while (separator < used && serialized[separator] != '\n' && serialized[separator] != '\r')
    separator++;
  if (separator == 0 || separator >= used) {
    secure_clear(serialized, sizeof(serialized));
    return;
  }
  size_t password_start = separator + 1;
  while (password_start < used &&
         (serialized[password_start] == '\n' || serialized[password_start] == '\r'))
    password_start++;
  size_t password_end = password_start;
  while (password_end < used && serialized[password_end] != '\n' &&
         serialized[password_end] != '\r')
    password_end++;
  const size_t password_length = password_end - password_start;
  if (separator < sizeof(g_archive_email) && password_length > 0 &&
      password_length < sizeof(g_archive_password)) {
    serialized[separator] = '\0';
    serialized[password_end] = '\0';
    if (archive_credential_field_valid(serialized, sizeof(g_archive_email)) &&
        archive_credential_field_valid(serialized + password_start,
                                       sizeof(g_archive_password))) {
      copy_text(g_archive_email, sizeof(g_archive_email), serialized);
      copy_text(g_archive_password, sizeof(g_archive_password), serialized + password_start);
      if (migrate && save_archive_credentials() && g_svc->file_remove != NULL)
        (void)g_svc->file_remove(ARCHIVE_LOGIN_LEGACY_FILE);
    }
  }
  secure_clear(serialized, sizeof(serialized));
}

static void remove_archive_credentials(void)
{
  if (g_svc != NULL && g_svc->file_remove != NULL)
    {
      (void)g_svc->file_remove(ARCHIVE_LOGIN_FILE);
      (void)g_svc->file_remove(ARCHIVE_LOGIN_LEGACY_FILE);
    }
  secure_clear(g_archive_email, sizeof(g_archive_email));
  secure_clear(g_archive_password, sizeof(g_archive_password));
}

/* IA-S3 credentials are distinct from the browser session cookies above.
 * Keep them in their own masked settings fields and only send them to the
 * exact HTTPS S3 auth-check host. This card file is plaintext (exFAT has no
 * useful per-file permissions), so the settings UI calls that out. */
static bool save_archive_s3_keys(void)
{
  if (g_archive_s3_access[0] == '\0' && g_archive_s3_secret[0] == '\0') {
    const bool removed = g_svc != NULL && g_svc->file_remove != NULL &&
                         g_svc->file_remove(ARCHIVE_S3_KEYS_FILE) == 0;
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status),
              removed ? "Keys cleared" : "Could not clear saved keys");
    return removed;
  }
  const bool access_valid = g_archive_s3_access[0] == '\0' ||
      archive_credential_field_valid(g_archive_s3_access, sizeof(g_archive_s3_access));
  const bool secret_valid = g_archive_s3_secret[0] == '\0' ||
      archive_credential_field_valid(g_archive_s3_secret, sizeof(g_archive_s3_secret));
  if (!access_valid || !secret_valid) {
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "S3 key contains an invalid character");
    return false;
  }
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_write == NULL ||
      g_svc->file_close == NULL) {
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status),
              "SD storage unavailable; keys not saved");
    return false;
  }
  void *file = g_svc->file_open(ARCHIVE_S3_KEYS_FILE, "w");
  if (file == NULL) {
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "Could not save S3 keys to SD");
    return false;
  }
  const size_t access_length = strlen(g_archive_s3_access);
  const size_t secret_length = strlen(g_archive_s3_secret);
  const bool wrote_access = g_svc->file_write(g_archive_s3_access, 1, access_length, file) == access_length;
  const bool wrote_separator = g_svc->file_write("\n", 1, 1, file) == 1;
  const bool wrote_secret = g_svc->file_write(g_archive_s3_secret, 1, secret_length, file) == secret_length;
  const bool wrote_end = g_svc->file_write("\n", 1, 1, file) == 1;
  const int close_result = g_svc->file_close(file);
  const bool saved = wrote_access && wrote_separator && wrote_secret && wrote_end && close_result == 0;
  copy_text(g_archive_s3_status, sizeof(g_archive_s3_status),
            saved ? "Saved in /sd/config (plain text)" : "Could not save S3 keys to SD");
  return saved;
}

static void load_archive_s3_keys(void)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_read == NULL ||
      g_svc->file_close == NULL)
    return;
  void *file = g_svc->file_open(ARCHIVE_S3_KEYS_FILE, "r");
  const bool migrate = file == NULL;
  if (migrate) file = g_svc->file_open(ARCHIVE_S3_KEYS_LEGACY_FILE, "r");
  if (file == NULL) return;
  char serialized[sizeof(g_archive_s3_access) + sizeof(g_archive_s3_secret) + 2] = {};
  size_t used = 0;
  while (used + 1 < sizeof(serialized) &&
         g_svc->file_read(&serialized[used], 1, 1, file) == 1)
    used++;
  (void)g_svc->file_close(file);
  size_t separator = 0;
  while (separator < used && serialized[separator] != '\n' && serialized[separator] != '\r')
    separator++;
  size_t secret_start = separator + 1;
  while (secret_start < used &&
         (serialized[secret_start] == '\n' || serialized[secret_start] == '\r'))
    secret_start++;
  size_t secret_end = secret_start;
  while (secret_end < used && serialized[secret_end] != '\n' && serialized[secret_end] != '\r')
    secret_end++;
  const size_t access_length = separator;
  const size_t secret_length = secret_end - secret_start;
  if (separator < sizeof(g_archive_s3_access) && secret_length < sizeof(g_archive_s3_secret) &&
      (access_length > 0 || secret_length > 0)) {
    serialized[separator] = '\0';
    serialized[secret_end] = '\0';
    const bool access_valid = access_length == 0 ||
        archive_credential_field_valid(serialized, sizeof(g_archive_s3_access));
    const bool secret_valid = secret_length == 0 ||
        archive_credential_field_valid(serialized + secret_start, sizeof(g_archive_s3_secret));
    if (access_valid && secret_valid) {
      copy_text(g_archive_s3_access, sizeof(g_archive_s3_access), serialized);
      copy_text(g_archive_s3_secret, sizeof(g_archive_s3_secret), serialized + secret_start);
      copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "Saved in /sd/config (plain text)");
      if (migrate && save_archive_s3_keys() && g_svc->file_remove != NULL)
        (void)g_svc->file_remove(ARCHIVE_S3_KEYS_LEGACY_FILE);
    }
  }
  secure_clear(serialized, sizeof(serialized));
}

static void clear_archive_s3_keys(void)
{
  secure_clear(g_archive_s3_access, sizeof(g_archive_s3_access));
  secure_clear(g_archive_s3_secret, sizeof(g_archive_s3_secret));
  g_archive_s3_access_revealed = false;
  g_archive_s3_secret_revealed = false;
  const bool removed = g_svc != NULL && g_svc->file_remove != NULL &&
                       g_svc->file_remove(ARCHIVE_S3_KEYS_FILE) == 0;
  if (g_svc != NULL && g_svc->file_remove != NULL)
    (void)g_svc->file_remove(ARCHIVE_S3_KEYS_LEGACY_FILE);
  copy_text(g_archive_s3_status, sizeof(g_archive_s3_status),
            removed ? "Keys cleared" : "Could not clear saved keys");
}

/* A collection can be changed from the keyboard using the familiar IA query
 * form: "collection:open_source_software AND ultimate rom collection". Only
 * the collection token is accepted as configuration; the rest remains a
 * normal text search, so user input can never inject arbitrary Solr syntax. */
static void archive_apply_collection_query(char *phrase, size_t capacity)
{
  if (!has_prefix_ascii_case_insensitive(phrase, "collection:")) return;
  const char *cursor = phrase + 11;
  if (*cursor == '\0') {
    phrase[0] = '\0';
    return;
  }
  while (*cursor == ' ' || *cursor == '\t') cursor++;
  const char *collection_end = cursor + strlen(cursor);
  const char *remainder_start = NULL;
  const size_t phrase_length = strlen(cursor);
  for (size_t i = 0; i + 5 <= phrase_length; i++) {
    const char *p = cursor + i;
    if ((p[0] == ' ' || p[0] == '\t') &&
        (p[1] == 'A' || p[1] == 'a') &&
        (p[2] == 'N' || p[2] == 'n') &&
        (p[3] == 'D' || p[3] == 'd') &&
        (p[4] == ' ' || p[4] == '\t')) {
      collection_end = p;
      remainder_start = p + 5;
      break;
    }
  }
  while (collection_end > cursor &&
         (collection_end[-1] == ' ' || collection_end[-1] == '\t')) collection_end--;
  char candidate[sizeof(g_archive_collection)];
  size_t used = 0;
  bool previous_separator = false;
  for (const char *p = cursor; p < collection_end; p++) {
    char c = *p;
    if (c == ' ' || c == '\t') {
      if (used == 0 || previous_separator) continue;
      c = '_';
      previous_separator = true;
    } else {
      previous_separator = false;
      if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
    }
    if (used + 1 >= sizeof(candidate)) return;
    candidate[used++] = c;
  }
  while (used > 0 && candidate[used - 1] == '_') used--;
  candidate[used] = '\0';
  if (!archive_collection_id_valid(candidate)) return;
  if (remainder_start != NULL) {
    cursor = remainder_start;
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    char remainder[96];
    copy_text(remainder, sizeof(remainder), cursor);
    copy_text(phrase, capacity, remainder);
  } else {
    phrase[0] = '\0';
  }
  if (!archive_collection_equal(candidate, g_archive_collection)) {
    copy_text(g_archive_collection, sizeof(g_archive_collection), candidate);
    save_archive_collection();
    g_svc->log_printf("launcher_ui Archive.org default collection: %s\n", g_archive_collection);
  }
}

typedef struct {
  char phrase[96];
  char mediatype[24];
  char year[5];
  const char *sort_arg;
} archive_search_options_t;

static bool archive_copy_allowed_value(char *out, size_t capacity, const char *value,
                                       const char *const *allowed, size_t allowed_count)
{
  if (!out || !capacity || !value) return false;
  for (size_t i = 0; i < allowed_count; i++) {
    if (strcmp(value, allowed[i]) == 0) {
      copy_text(out, capacity, value);
      return true;
    }
  }
  return false;
}

/* Archive.org advanced search has a large web-only filter panel. Expose its
 * most useful portable filters as compact search tokens so they work on the
 * P4 touch screen and through the on-screen keyboard too:
 *   doom type:software year:1993 sort:downloads
 */
static void archive_parse_search_options(char *phrase, archive_search_options_t *options)
{
  static const char *const media_types[] = {
    "software", "texts", "movies", "audio", "web", "image", "data", "collection"
  };
  static const char *const sort_modes[] = {
    "relevance", "downloads", "week", "month", "date", "oldest", "title"
  };
  char input[sizeof(options->phrase)];
  copy_text(input, sizeof(input), phrase);
  memset(options, 0, sizeof(*options));
  options->sort_arg = NULL;
  size_t output_length = 0;
  const char *cursor = input;
  while (*cursor) {
    while (*cursor == ' ' || *cursor == '\t') cursor++;
    if (!*cursor) break;
    char token[sizeof(input)];
    size_t token_length = 0;
    while (*cursor && *cursor != ' ' && *cursor != '\t') {
      if (token_length + 1 < sizeof(token)) token[token_length++] = *cursor;
      cursor++;
    }
    token[token_length] = '\0';
    bool consumed = false;
    const char *value = NULL;
    if (has_prefix_ascii_case_insensitive(token, "type:")) {
      value = token + 5;
      consumed = archive_copy_allowed_value(options->mediatype,
          sizeof(options->mediatype), value, media_types,
          sizeof(media_types) / sizeof(media_types[0]));
    } else if (has_prefix_ascii_case_insensitive(token, "mediatype:")) {
      value = token + 10;
      consumed = archive_copy_allowed_value(options->mediatype,
          sizeof(options->mediatype), value, media_types,
          sizeof(media_types) / sizeof(media_types[0]));
    } else if (has_prefix_ascii_case_insensitive(token, "sort:")) {
      value = token + 5;
      char sort[16];
      if (archive_copy_allowed_value(sort, sizeof(sort), value, sort_modes,
                                     sizeof(sort_modes) / sizeof(sort_modes[0]))) {
        consumed = true;
        if (strcmp(sort, "downloads") == 0) options->sort_arg = "downloads+desc";
        else if (strcmp(sort, "week") == 0) options->sort_arg = "week+desc";
        else if (strcmp(sort, "month") == 0) options->sort_arg = "month+desc";
        else if (strcmp(sort, "date") == 0) options->sort_arg = "publicdate+desc";
        else if (strcmp(sort, "oldest") == 0) options->sort_arg = "publicdate+asc";
        else if (strcmp(sort, "title") == 0) options->sort_arg = "titleSorter+asc";
      }
    } else if (has_prefix_ascii_case_insensitive(token, "year:") &&
               strlen(token + 5) == 4) {
      const char *year = token + 5;
      bool valid = true;
      for (size_t i = 0; i < 4; i++)
        if (year[i] < '0' || year[i] > '9') valid = false;
      if (valid) {
        copy_text(options->year, sizeof(options->year), year);
        consumed = true;
      }
    }
    if (consumed) continue;
    if (output_length && output_length + 1 < sizeof(options->phrase))
      options->phrase[output_length++] = ' ';
    for (size_t i = 0; i < token_length && output_length + 1 < sizeof(options->phrase); i++)
      options->phrase[output_length++] = token[i];
    options->phrase[output_length] = '\0';
  }
  copy_text(phrase, 96, options->phrase);
}

static void archive_url_decode(char *out, size_t capacity, const char *value, int length);

static bool archive_extension_supported(const char *name)
{
  static const char *extensions[] = {
    ".zip", ".7z", ".nes", ".fds", ".sfc", ".smc", ".gb", ".gbc", ".gba", ".agb",
    ".pce", ".d64", ".t64", ".tap", ".crt", ".md", ".gen", ".sms", ".gg",
    ".a26", ".a78", ".lnx", ".ws", ".wsc", ".ngp", ".ngc", ".rom", ".iso",
    ".cue", ".chd", ".adf", ".dsk", ".woz", ".wad", ".pak", ".grp", ".mix",
    /* Keep these aligned with archive_content_app_for_path() so ordinary
     * Archive.org folders can expose files that open in muEdit or Media Player. */
    ".txt", ".text", ".md", ".markdown", ".rst", ".csv", ".json", ".xml", ".html", ".htm",
    ".css", ".js", ".log", ".ini", ".cfg", ".yaml", ".yml", ".nfo",
    ".mp4", ".mov", ".m4v", ".m4a", ".mp3", ".aac"
  };
  for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++)
    if (ends_with(name, extensions[i])) return true;
  return false;
}

static bool archive_favorite_url_valid(const char *url)
{
  static const char https_prefix[] = "https://archive.org/download/";
  static const char http_prefix[] = "http://archive.org/download/";
  if (url == NULL) return false;
  const char *prefix = has_prefix_ascii_case_insensitive(url, https_prefix) ? https_prefix :
                       has_prefix_ascii_case_insensitive(url, http_prefix) ? http_prefix : NULL;
  if (prefix == NULL ||
      contains_substring(url, "..") || contains_substring(url, "?") ||
      contains_substring(url, "#")) return false;
  const size_t length = strlen(url);
  if (length <= strlen(prefix) || length >= PATH_BYTES) return false;
  for (size_t i = 0; i < length; i++) {
    const unsigned char c = (unsigned char)url[i];
    if (c <= 0x20 || c == 0x7f) return false;
  }
  if (url[length - 1] == '/') return true;
  const char *last = find_last_char(url, '/');
  if (last == NULL || last[1] == '\0') return false;
  char filename[NAME_BYTES];
  archive_url_decode(filename, sizeof(filename), last + 1, (int)strlen(last + 1));
  return archive_extension_supported(filename);
}

static bool archive_url_encode(char *out, size_t capacity, const char *value, bool keep_slashes)
{
  static const char hex[] = "0123456789ABCDEF";
  size_t used = 0;
  if (out == NULL || capacity == 0) return false;
  out[0] = '\0';
  if (value == NULL) return true;
  for (size_t i = 0; value[i] != '\0'; i++) {
    const unsigned char c = (unsigned char)value[i];
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
                       c == '~' || (keep_slashes && c == '/');
    const size_t needed = plain ? 1 : 3;
    if (used + needed >= capacity) return false;
    if (plain) out[used++] = (char)c;
    else {
      out[used++] = '%';
      out[used++] = hex[c >> 4];
      out[used++] = hex[c & 0x0f];
    }
  }
  out[used] = '\0';
  return true;
}

static void refresh_archive_auth_state(void)
{
  char cookie[1100] = "";
  g_archive_authenticated = g_svc != NULL && g_svc->archive_auth_get != NULL &&
                            g_svc->archive_auth_get(cookie, sizeof(cookie)) > 0;
  copy_text(g_archive_auth_status, sizeof(g_archive_auth_status),
            g_archive_authenticated ? "Signed in (this boot)" : "Not signed in");
  secure_clear(cookie, sizeof(cookie));
}

static void begin_archive_auth_edit(int field)
{
  if (field < 0 || field > 3) return;
  copy_text(g_search_before_settings_edit, sizeof(g_search_before_settings_edit), g_search_text);
  const char *value = field == 0 ? g_archive_email :
                      field == 1 ? g_archive_password :
                      field == 2 ? g_archive_s3_access : g_archive_s3_secret;
  copy_text(g_search_text, sizeof(g_search_text), value);
  g_archive_auth_edit_field = field;
  g_network_edit_field = -1;
  g_keyboard_focus = 0;
  g_keyboard_open = true;
  g_toolbar_focus = 7;
}

static void begin_archive_startup_edit(void)
{
  copy_text(g_search_before_settings_edit, sizeof(g_search_before_settings_edit), g_search_text);
  copy_text(g_search_text, sizeof(g_search_text), g_archive_startup_url);
  g_archive_startup_edit_active = true;
  g_archive_auth_edit_field = -1;
  g_network_edit_field = -1;
  g_keyboard_focus = 0;
  g_keyboard_open = true;
  g_toolbar_focus = 7;
}

static bool commit_archive_startup_edit(void)
{
  char previous[sizeof(g_archive_startup_url)];
  char normalized[sizeof(g_archive_startup_url)];
  copy_text(previous, sizeof(previous), g_archive_startup_url);
  const bool valid = g_search_text[0] == '\0' ||
      archive_startup_url_normalize(g_search_text, normalized, sizeof(normalized));
  if (valid) {
    copy_text(g_archive_startup_url, sizeof(g_archive_startup_url),
              g_search_text[0] == '\0' ? "" : normalized);
    if (!save_archive_startup_url()) {
      copy_text(g_archive_startup_url, sizeof(g_archive_startup_url), previous);
      copy_text(g_settings_message, sizeof(g_settings_message),
                "Listing applied, but could not save it on SD");
    } else
      copy_text(g_settings_message, sizeof(g_settings_message), g_archive_startup_url[0] ?
                "Startup listing saved; blank disables it" : "Startup listing cleared");
  } else {
    copy_text(g_settings_message, sizeof(g_settings_message),
              "Use an https://archive.org/download/... folder URL, or leave blank");
  }
  secure_clear(g_search_text, sizeof(g_search_text));
  copy_text(g_search_text, sizeof(g_search_text), g_search_before_settings_edit);
  secure_clear(g_search_before_settings_edit, sizeof(g_search_before_settings_edit));
  g_archive_startup_edit_active = false;
  g_toolbar_focus = -1;
  return valid;
}

static void commit_archive_auth_edit(void)
{
  if (g_archive_auth_edit_field == 0) {
    copy_text(g_archive_email, sizeof(g_archive_email), g_search_text);
  } else if (g_archive_auth_edit_field == 1) {
    copy_text(g_archive_password, sizeof(g_archive_password), g_search_text);
  } else if (g_archive_auth_edit_field == 2) {
    copy_text(g_archive_s3_access, sizeof(g_archive_s3_access), g_search_text);
    g_archive_s3_access_revealed = false;
  } else if (g_archive_auth_edit_field == 3) {
    copy_text(g_archive_s3_secret, sizeof(g_archive_s3_secret), g_search_text);
    g_archive_s3_secret_revealed = false;
  }
  const bool s3_edit = g_archive_auth_edit_field == 2 || g_archive_auth_edit_field == 3;
  secure_clear(g_search_text, sizeof(g_search_text));
  copy_text(g_search_text, sizeof(g_search_text), g_search_before_settings_edit);
  secure_clear(g_search_before_settings_edit, sizeof(g_search_before_settings_edit));
  g_archive_auth_edit_field = -1;
  g_toolbar_focus = -1;
  if (s3_edit) (void)save_archive_s3_keys();
}

static void archive_account_action(void)
{
  if (g_svc == NULL || g_svc->archive_auth_set == NULL || g_svc->archive_auth_get == NULL) {
    copy_text(g_settings_message, sizeof(g_settings_message),
              "Archive.org login needs the latest firmware; update the device first");
    secure_clear(g_archive_password, sizeof(g_archive_password));
    return;
  }
  if (g_archive_authenticated) {
    (void)g_svc->archive_auth_set("", "");
    g_archive_authenticated = false;
    remove_archive_credentials();
    copy_text(g_archive_auth_status, sizeof(g_archive_auth_status), "Signed out");
    copy_text(g_settings_message, sizeof(g_settings_message), "Archive.org session and saved login cleared");
    return;
  }
  if (g_archive_email[0] == '\0' || g_archive_password[0] == '\0') {
    copy_text(g_settings_message, sizeof(g_settings_message), "Enter your Archive.org email and password first");
    return;
  }
  if (!archive_url_encode(g_archive_encoded_email, sizeof(g_archive_encoded_email),
                          g_archive_email, false) ||
      !archive_url_encode(g_archive_encoded_password, sizeof(g_archive_encoded_password),
                          g_archive_password, false)) {
    copy_text(g_settings_message, sizeof(g_settings_message), "Archive.org login details are too long");
    secure_clear(g_archive_password, sizeof(g_archive_password));
    return;
  }
  g_archive_form_body[0] = '\0';
  copy_text(g_archive_form_body, sizeof(g_archive_form_body), "email=");
  append_text(g_archive_form_body, sizeof(g_archive_form_body), g_archive_encoded_email);
  append_text(g_archive_form_body, sizeof(g_archive_form_body), "&password=");
  append_text(g_archive_form_body, sizeof(g_archive_form_body), g_archive_encoded_password);
  const int length = http_post_form("https://archive.org/services/xauthn/?op=login",
                                    g_archive_form_body, g_remote, REMOTE_BYTES);
  secure_clear(g_archive_encoded_email, sizeof(g_archive_encoded_email));
  secure_clear(g_archive_encoded_password, sizeof(g_archive_encoded_password));
  secure_clear(g_archive_form_body, sizeof(g_archive_form_body));
  if (length <= 0) {
    secure_clear(g_archive_password, sizeof(g_archive_password));
    copy_text(g_archive_auth_status, sizeof(g_archive_auth_status), "Sign-in failed");
    if (g_http_status_code == 401 || g_http_status_code == 403)
      copy_text(g_settings_message, sizeof(g_settings_message),
                "Archive.org denied sign-in; check credentials or account access");
    else
      copy_text(g_settings_message, sizeof(g_settings_message), "Archive.org sign-in request failed; check network");
    secure_clear(g_remote, REMOTE_BYTES);
    return;
  }
  const int success_key = find_bytes(g_remote, length, "\"success\"");
  int success_value = success_key < 0 ? -1 : success_key + 9;
  while (success_value >= 0 && success_value < length &&
         (g_remote[success_value] == ' ' || g_remote[success_value] == '\t' ||
          g_remote[success_value] == '\r' || g_remote[success_value] == '\n')) success_value++;
  if (success_value < 0 || success_value >= length || g_remote[success_value] != ':') {
    /* The key scan may land before the colon if whitespace follows the name. */
    success_value = success_key < 0 ? -1 : success_key + 8;
    while (success_value >= 0 && success_value < length && g_remote[success_value] != ':') success_value++;
    if (success_value >= 0 && success_value < length) success_value++;
  } else {
    success_value++;
  }
  while (success_value >= 0 && success_value < length &&
         (g_remote[success_value] == ' ' || g_remote[success_value] == '\t' ||
          g_remote[success_value] == '\r' || g_remote[success_value] == '\n')) success_value++;
  if (success_value < 0 || success_value + 4 > length ||
      memcmp(g_remote + success_value, "true", 4) != 0) {
    secure_clear(g_archive_password, sizeof(g_archive_password));
    copy_text(g_archive_auth_status, sizeof(g_archive_auth_status), "Sign-in failed");
    copy_text(g_settings_message, sizeof(g_settings_message),
              "Archive.org rejected the login; verify the account and try again");
    secure_clear(g_remote, REMOTE_BYTES);
    return;
  }
  g_archive_logged_in_user[0] = '\0';
  g_archive_logged_in_sig[0] = '\0';
  const bool have_cookies = json_string_field(g_remote, length, "logged-in-user",
                                               g_archive_logged_in_user,
                                               sizeof(g_archive_logged_in_user)) &&
                            json_string_field(g_remote, length, "logged-in-sig",
                                               g_archive_logged_in_sig,
                                               sizeof(g_archive_logged_in_sig));
  const bool credentials_saved = save_archive_credentials();
  if (!have_cookies || g_svc->archive_auth_set(g_archive_logged_in_user,
                                                g_archive_logged_in_sig) != 0) {
    copy_text(g_archive_auth_status, sizeof(g_archive_auth_status), "Sign-in could not be saved");
    copy_text(g_settings_message, sizeof(g_settings_message), "Login succeeded but the device could not keep the session");
  } else {
    g_archive_authenticated = true;
    copy_text(g_archive_auth_status, sizeof(g_archive_auth_status), "Signed in (this boot)");
    copy_text(g_settings_message, sizeof(g_settings_message),
              credentials_saved ? "Signed in; login saved on SD card" :
                                  "Signed in; mount SD to save the login");
  }
  secure_clear(g_archive_logged_in_user, sizeof(g_archive_logged_in_user));
  secure_clear(g_archive_logged_in_sig, sizeof(g_archive_logged_in_sig));
  secure_clear(g_archive_password, sizeof(g_archive_password));
  secure_clear(g_remote, REMOTE_BYTES);
}

static void archive_s3_check_action(void)
{
  if (g_archive_s3_access[0] == '\0' || g_archive_s3_secret[0] == '\0') {
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "Enter both S3 keys first");
    copy_text(g_settings_message, sizeof(g_settings_message), "Enter and save both Archive S3 keys first");
    return;
  }
  const int length = http_fetch("https://s3.us.archive.org/?check_auth=1", g_remote, REMOTE_BYTES);
  if (length <= 0) {
    if (g_http_status_code == 401 || g_http_status_code == 403) {
      copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "S3 keys rejected");
      copy_text(g_settings_message, sizeof(g_settings_message), "Archive S3 rejected the key pair");
    } else {
      copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "S3 key check failed (network)");
      copy_text(g_settings_message, sizeof(g_settings_message), "Could not reach Archive S3 key-check endpoint");
    }
    secure_clear(g_remote, REMOTE_BYTES);
    return;
  }
  char username[64] = "";
  if (g_http_status_code == 200 &&
      json_string_field(g_remote, length, "username", username, sizeof(username)) &&
      username[0] != '\0') {
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "S3 keys verified");
    copy_text(g_settings_message, sizeof(g_settings_message), "Archive S3 keys verified successfully");
    g_svc->log_printf("launcher_ui: Archive S3 key pair verified\n");
  } else {
    copy_text(g_archive_s3_status, sizeof(g_archive_s3_status), "S3 key check was not accepted");
    copy_text(g_settings_message, sizeof(g_settings_message),
              g_http_status_code == 200 ? "Archive S3 response did not include an account" :
                                           "Archive S3 key check failed; review network/status");
  }
  secure_clear(username, sizeof(username));
  secure_clear(g_remote, REMOTE_BYTES);
}

static void archive_url_decode(char *out, size_t capacity, const char *value, int length)
{
  size_t used = 0;
  if (capacity == 0) return;
  for (int i = 0; i < length && used + 1 < capacity; i++) {
    char c = value[i];
    if (c == '+' ) c = ' ';
    else if (c == '%' && i + 2 < length) {
      int hi = value[i + 1] >= '0' && value[i + 1] <= '9' ? value[i + 1] - '0' :
               value[i + 1] >= 'a' && value[i + 1] <= 'f' ? value[i + 1] - 'a' + 10 :
               value[i + 1] >= 'A' && value[i + 1] <= 'F' ? value[i + 1] - 'A' + 10 : -1;
      int lo = value[i + 2] >= '0' && value[i + 2] <= '9' ? value[i + 2] - '0' :
               value[i + 2] >= 'a' && value[i + 2] <= 'f' ? value[i + 2] - 'a' + 10 :
               value[i + 2] >= 'A' && value[i + 2] <= 'F' ? value[i + 2] - 'A' + 10 : -1;
      if (hi >= 0 && lo >= 0) { c = (char)((hi << 4) | lo); i += 2; }
    }
    if (c == '\0' || c == '/' || c == '\\' || c == ':') {
      /* A member filename is a single safe path component. */
      if (c == '/' || c == '\\' || c == ':') c = '_';
      else continue;
    }
    out[used++] = c;
  }
  out[used] = '\0';
}
