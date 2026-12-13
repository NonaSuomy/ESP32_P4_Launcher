/* Internet Archive app: Icon glyphs, catalogue memory and the small JSON readers.
 * Part of ui/main.c (included there, one translation unit). */

static void set_fa_glyph(lv_obj_t *label, uint32_t codepoint)
{
  if (label == NULL) return;
  char utf8[5];
  if (codepoint <= 0x7fU) {
    utf8[0] = (char)codepoint;
    utf8[1] = '\0';
  } else if (codepoint <= 0x7ffU) {
    utf8[0] = (char)(0xc0U | (codepoint >> 6));
    utf8[1] = (char)(0x80U | (codepoint & 0x3fU));
    utf8[2] = '\0';
  } else {
    utf8[0] = (char)(0xe0U | (codepoint >> 12));
    utf8[1] = (char)(0x80U | ((codepoint >> 6) & 0x3fU));
    utf8[2] = (char)(0x80U | (codepoint & 0x3fU));
    utf8[3] = '\0';
  }
  lv_label_set_text(label, utf8);
}

static lv_obj_t *create_fa_label(lv_obj_t *parent, uint32_t codepoint, lv_color_t color)
{
  lv_obj_t *label = lv_label_create(parent);
  set_fa_glyph(label, codepoint);
  lv_obj_set_style_text_color(label, color, LV_PART_MAIN);
  lv_obj_set_style_text_font(label, &launcher_fa_icons, LV_PART_MAIN);
  return label;
}

static void *catalog_allocate(size_t bytes)
{ return g_svc->mem_caps_alloc(bytes,PAX_MEM_CAP_SPIRAM); }
static bool catalog_reserve(int needed)
{
  if(!catalog_memory_reserve(&g_catalog_memory,needed,catalog_allocate,g_svc->mem_free)){
    g_catalog_limited=true;return false;
  }
  g_names=g_catalog_memory.names;g_titles=g_catalog_memory.titles;
  g_paths=g_catalog_memory.paths;g_archive_filenames=g_catalog_memory.files;
  g_list_stats=g_catalog_memory.stats;return true;
}

static int parse_pax_links(const char *html, int length,
                            char names[MAX_APPS][NAME_BYTES],
                            char paths[MAX_APPS][PATH_BYTES],
                            const char *base_url)
{
  int count = 0;
  int cursor = 0;
  while (cursor < length && count < MAX_APPS) {
    int start = -1;
    for (int i = cursor; i + 9 < length; i++) {
      if (html[i] == 'h' && html[i + 1] == 'r' && html[i + 2] == 'e' &&
          html[i + 3] == 'f' && html[i + 4] == '=' &&
          (html[i + 5] == '"' || html[i + 5] == '\'')) { start = i + 6; break; }
    }
    if (start < 0) break;
    char quote = html[start - 1];
    int end = start;
    while (end < length && html[end] != quote) end++;
    if (end >= length) break;
    int href_length = end - start;
    if (href_length > 0 && href_length < PATH_BYTES &&
        range_ends_with(html + start, href_length, ".pax")) {
      bool duplicate = false;
      for (int i = 0; i < count; i++) {
        size_t j = 0;
        while (names[i][j] != '\0' && html[start + (int)j] != '\0' &&
               j < NAME_BYTES - 1 && names[i][j] == html[start + (int)j]) j++;
        if (j == (size_t)href_length || (names[i][j] == '\0' && j == (size_t)href_length)) {
          duplicate = true; break;
        }
      }
      if (!duplicate) {
        if(!catalog_reserve(count+1))break;
        names=g_names;paths=g_paths;
        int name_start = start;
        for (int i = start; i < end; i++) if (html[i] == '/') name_start = i + 1;
        int name_length = end - name_start;
        if (name_length >= NAME_BYTES) name_length = NAME_BYTES - 1;
        for (int i = 0; i < name_length; i++) names[count][i] = html[name_start + i];
        names[count][name_length] = '\0';
        if (base_url != NULL && !has_prefix(html + start, "http://") &&
            !has_prefix(html + start, "https://")) {
          copy_text(paths[count], PATH_BYTES, base_url);
          size_t used = 0;
          while (used + 1 < PATH_BYTES && paths[count][used] != '\0') used++;
          for (int i = 0; i < href_length && used + 1 < PATH_BYTES; i++)
            paths[count][used++] = html[start + i];
          paths[count][used] = '\0';
        } else {
          int copied = href_length < PATH_BYTES - 1 ? href_length : PATH_BYTES - 1;
          for (int i = 0; i < copied; i++) paths[count][i] = html[start + i];
          paths[count][copied] = '\0';
        }
        int tag_start=start-6;while(tag_start>0 && html[tag_start]!='<')tag_start--;
        int tag_end=end;while(tag_end<length && html[tag_end]!='>')tag_end++;
        if(tag_end<length) {
          g_list_stats_valid[count]=pax_network_file_info(html+tag_start,(size_t)(tag_end-tag_start+1),&g_list_stats[count]);
          (void)pax_network_title(html+tag_start,(size_t)(tag_end-tag_start+1),g_titles[count],NAME_BYTES);
        }
        count++;
      }
    }
    cursor = end + 1;
  }
  return count;
}

static const char *display_name_for(int index);

static bool json_hex4(const char *json, int length, int at, uint32_t *out)
{
  if (at + 4 > length) return false;
  uint32_t value = 0;
  for (int i = 0; i < 4; i++) {
    const char h = json[at + i];
    value <<= 4;
    if (h >= '0' && h <= '9') value |= (uint32_t)(h - '0');
    else if (h >= 'a' && h <= 'f') value |= (uint32_t)(h - 'a' + 10);
    else if (h >= 'A' && h <= 'F') value |= (uint32_t)(h - 'A' + 10);
    else return false;
  }
  *out = value;
  return true;
}

static bool json_string_field(const char *json, int length, const char *key,
                              char *out, size_t capacity)
{
  if (json == NULL || key == NULL || out == NULL || capacity == 0) return false;
  out[0] = '\0';
  char quoted_key[48];
  size_t key_length = 0;
  while (key[key_length] != '\0' && key_length + 3 < sizeof(quoted_key)) {
    quoted_key[key_length + 1] = key[key_length];
    key_length++;
  }
  if (key[key_length] != '\0') return false;
  quoted_key[0] = '"';
  quoted_key[key_length + 1] = '"';
  quoted_key[key_length + 2] = '\0';
  const int found = find_bytes(json, length, quoted_key);
  if (found < 0) return false;
  int cursor = found + (int)key_length + 2;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  if (cursor >= length || json[cursor++] != ':') return false;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  if (cursor >= length || json[cursor++] != '"') return false;
  size_t used = 0;
  while (cursor < length) {
    char c = json[cursor++];
    if (c == '"') {
      out[used] = '\0';
      return true;
    }
    if (c == '\\') {
      if (cursor >= length) break;
      c = json[cursor++];
      if (c == 'n') c = ' ';
      else if (c == 'r' || c == 't') c = ' ';
      else if (c == 'u') {
        uint32_t cp = 0;
        if (!json_hex4(json, length, cursor, &cp)) break;
        cursor += 4;
        /* A surrogate pair is one code point; a lone surrogate is U+FFFD. */
        if (cp >= 0xD800 && cp <= 0xDBFF) {
          uint32_t low = 0;
          if (cursor + 6 <= length && json[cursor] == '\\' && json[cursor + 1] == 'u' &&
              json_hex4(json, length, cursor + 2, &low) && low >= 0xDC00 && low <= 0xDFFF) {
            cursor += 6;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
          } else cp = 0xFFFD;
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) cp = 0xFFFD;
        char bytes[4];
        size_t n = 0;
        if (cp < 0x80) bytes[n++] = (char)cp;
        else if (cp < 0x800) { bytes[n++] = (char)(0xC0 | (cp >> 6)); bytes[n++] = (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
          bytes[n++] = (char)(0xE0 | (cp >> 12)); bytes[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
          bytes[n++] = (char)(0x80 | (cp & 0x3F));
        } else {
          bytes[n++] = (char)(0xF0 | (cp >> 18)); bytes[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
          bytes[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = (char)(0x80 | (cp & 0x3F));
        }
        if (cp == 0 || used + n >= capacity) continue;   /* never cut a character in half */
        memcpy(out + used, bytes, n);
        used += n;
        continue;
      }
    }
    if (used + 1 < capacity) out[used++] = c;
  }
  out[used] = '\0';
  return false;
}

static bool json_string_span(const char *json, int length, const char *key,
                             const char **value, int *value_length)
{
  if (json == NULL || key == NULL || value == NULL || value_length == NULL) return false;
  char quoted_key[48];
  size_t key_length = 0;
  while (key[key_length] != '\0' && key_length + 3 < sizeof(quoted_key)) {
    quoted_key[key_length + 1] = key[key_length];
    key_length++;
  }
  if (key[key_length] != '\0') return false;
  quoted_key[0] = '"';
  quoted_key[key_length + 1] = '"';
  quoted_key[key_length + 2] = '\0';
  const int found = find_bytes(json, length, quoted_key);
  if (found < 0) return false;
  int cursor = found + (int)key_length + 2;
  while (cursor < length && json[cursor] != ':') cursor++;
  if (cursor >= length) return false;
  cursor++;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  if (cursor >= length || json[cursor++] != '"') return false;
  const int start = cursor;
  bool escaped = false;
  while (cursor < length) {
    const char c = json[cursor];
    if (!escaped && c == '"') {
      *value = json + start;
      *value_length = cursor - start;
      return true;
    }
    if (!escaped && c == '\\') escaped = true;
    else escaped = false;
    cursor++;
  }
  return false;
}

static bool decode_base64_png_to_file(const char *json, int length, const char *path)
{
  if (g_svc == NULL || g_svc->file_open == NULL || g_svc->file_write == NULL ||
      g_svc->file_close == NULL) return false;
  const char *encoded = NULL;
  int encoded_length = 0;
  if (!json_string_span(json, length, "base64", &encoded, &encoded_length) ||
      encoded_length < 16) return false;
  void *file = g_svc->file_open(path, "wb");
  if (file == NULL) return false;
  uint8_t output[384];
  size_t output_used = 0;
  uint32_t accumulator = 0;
  int bits = 0;
  bool valid = true;
  for (int i = 0; i < encoded_length; i++) {
    const unsigned char c = (unsigned char)encoded[i];
    int value = -1;
    if (c >= 'A' && c <= 'Z') value = c - 'A';
    else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
    else if (c >= '0' && c <= '9') value = c - '0' + 52;
    else if (c == '+') value = 62;
    else if (c == '/') value = 63;
    else if (c == '=') break;
    else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    else { valid = false; break; }
    accumulator = (accumulator << 6) | (uint32_t)value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      output[output_used++] = (uint8_t)(accumulator >> bits);
      if (output_used == sizeof(output)) {
        if (g_svc->file_write(output, 1, output_used, file) != output_used) {
          valid = false;
          break;
        }
        output_used = 0;
      }
    }
  }
  if (valid && output_used > 0 &&
      g_svc->file_write(output, 1, output_used, file) != output_used) valid = false;
  if (g_svc->file_close(file) != 0) valid = false;
  return valid;
}

static bool json_uint_field(const char *json, int length, const char *key, uint32_t *out)
{
  if (json == NULL || key == NULL || out == NULL) return false;
  char quoted_key[48];
  size_t key_length = 0;
  while (key[key_length] != '\0' && key_length + 3 < sizeof(quoted_key)) {
    quoted_key[key_length + 1] = key[key_length];
    key_length++;
  }
  if (key[key_length] != '\0') return false;
  quoted_key[0] = '"';
  quoted_key[key_length + 1] = '"';
  quoted_key[key_length + 2] = '\0';
  const int found = find_bytes(json, length, quoted_key);
  if (found < 0) return false;
  int cursor = found + (int)key_length + 2;
  while (cursor < length && json[cursor] != ':') cursor++;
  if (cursor >= length) return false;
  cursor++;
  while (cursor < length && (json[cursor] == ' ' || json[cursor] == '\t' ||
                             json[cursor] == '\r' || json[cursor] == '\n')) cursor++;
  if (cursor >= length || json[cursor] < '0' || json[cursor] > '9') return false;
  uint32_t value = 0;
  while (cursor < length && json[cursor] >= '0' && json[cursor] <= '9') {
    const uint32_t digit = (uint32_t)(json[cursor++] - '0');
    if (value > (UINT32_MAX - digit) / 10U) return false;
    value = value * 10U + digit;
  }
  *out = value;
  return true;
}

static bool ends_with(const char *text, const char *suffix);
static int selected_record_index(void);
