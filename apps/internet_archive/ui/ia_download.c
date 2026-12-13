/* Internet Archive app: Downloads: which app opens a file, emulator hand-off, the download queue.
 * Part of ui/main.c (included there, one translation unit). */

/* Map downloaded documents and media to installed PAPP2 viewers. Keep this
 * extension list aligned with muEdit and Media Player support. */
static bool archive_content_app_for_path(const char *path, char *app, size_t app_capacity)
{
  if (path == NULL || app == NULL || app_capacity == 0) return false;
  const char *extension = find_last_char(path, '.');
  if (extension == NULL || strlen(extension) >= 12) return false;
  char normalized[12];
  copy_text(normalized, sizeof(normalized), extension);
  for (size_t i = 0; normalized[i] != '\0'; ++i)
    if (normalized[i] >= 'A' && normalized[i] <= 'Z')
      normalized[i] = (char)(normalized[i] + ('a' - 'A'));

  static const char *const text_extensions[] = {
    ".txt", ".text", ".md", ".markdown", ".rst", ".csv", ".json", ".xml",
    ".html", ".htm", ".css", ".js", ".log", ".ini", ".cfg", ".yaml", ".yml", ".nfo"
  };
  static const char *const media_extensions[] = {
    ".mp4", ".mov", ".m4v", ".m4a", ".mp3", ".aac"
  };
  for (size_t i = 0; i < sizeof(text_extensions) / sizeof(text_extensions[0]); ++i) {
    if (strcmp(normalized, text_extensions[i]) == 0) {
      copy_text(app, app_capacity, TEXT_EDITOR_APP_ID);
      return true;
    }
  }
  for (size_t i = 0; i < sizeof(media_extensions) / sizeof(media_extensions[0]); ++i) {
    if (strcmp(normalized, media_extensions[i]) == 0) {
      copy_text(app, app_capacity, MEDIA_PLAYER_APP_ID);
      return true;
    }
  }
  return false;
}

static const char *archive_rom_folder(const char *id)
{
  if (strcmp(id, "nes") == 0 || strcmp(id, "nesplus") == 0) return "/sd/roms/nes/";
  if (strcmp(id, "gb") == 0) return "/sd/roms/gb/";
  if (strcmp(id, "gbc") == 0) return "/sd/roms/gbc/";
  if (strcmp(id, "gba") == 0) return "/sd/roms/gba/";
  if (strcmp(id, "snes") == 0) return "/sd/roms/snes/";
  if (strcmp(id, "sms") == 0) return "/sd/roms/sms/";
  if (strcmp(id, "gg") == 0) return "/sd/roms/gg/";
  if (strcmp(id, "genesis") == 0) return "/sd/roms/gen/";
  if (strcmp(id, "pce") == 0) return "/sd/roms/pce/";
  if (strcmp(id, "stella") == 0) return "/sd/roms/a26/";
  if (strcmp(id, "prosystem") == 0) return "/sd/roms/a78/";
  if (strcmp(id, "handy") == 0) return "/sd/roms/lynx/";
  if (strcmp(id, "ws") == 0) return "/sd/roms/ws/";
  if (strcmp(id, "ngp") == 0) return "/sd/roms/ngp/";
  if (strcmp(id, "atari800") == 0) return "/sd/roms/a800/";
  if (strcmp(id, "msx") == 0) return "/sd/roms/msx/";
  if (strcmp(id, "c64") == 0) return "/sd/roms/c64/";
  if (strcmp(id, "spectrum") == 0) return "/sd/roms/zx/";
  if (strcmp(id, "neogeo") == 0) return "/sd/roms/neogeo/";
  return "/sd/roms/archive/";
}

static bool archive_emulator_app_id(const pax_rom_profile_t *profile, char *out, size_t capacity)
{
  if (profile == NULL || out == NULL || capacity == 0) return false;
  const char *id = profile->id;
  if (strcmp(id, "stella") == 0) id = "a26";
  else if (strcmp(id, "prosystem") == 0) id = "a78";
  else if (strcmp(id, "atari800") == 0) id = "a800";
  else if (strcmp(id, "handy") == 0) id = "lynx";
  const int n = snprintf(out, capacity, "emu.%s", id);
  return n > 0 && (size_t)n < capacity;
}

static bool archive_offer_emulator_store(const char *app_id)
{
  if (app_id == NULL || strncmp(app_id, "emu.", 4) != 0 || app_id[4] == '\0') return false;

  char prompt[112];
  (void)snprintf(prompt, sizeof(prompt), "No %s emulator is installed. Open it in Store?",
                 strcmp(app_id, "emu.gbc") == 0 ? "Game Boy Color" : "matching");
  static const char *const choices[] = { "Open in Store", "Cancel" };
  if (papp_ui_menu(prompt, choices, 2, 0) != 0) return false;
  if (papp_ui_open_store(app_id) == 0) return true;
  copy_text(g_archive_status, sizeof(g_archive_status),
            "Could not open Store. Update P4 Launcher firmware and try again.");
  return false;
}

/* The launcher exposes ROMs inside a sibling ZIP through their virtual ROM path:
 * /dir/game.nes opens /dir/game.zip's first .nes member. */
static bool archive_play_path(const pax_rom_profile_t *profile, const char *download_path,
                              char *out, size_t capacity)
{
  if (profile == NULL || download_path == NULL || out == NULL || capacity == 0) return false;
  const size_t path_len = strlen(download_path);
  if (path_len < 4 || strcasecmp(download_path + path_len - 4, ".zip") != 0) {
    if (path_len >= capacity) return false;
    copy_text(out, capacity, download_path);
    return true;
  }

  const char *separator = strchr(profile->extensions, '|');
  if (separator == NULL || separator == profile->extensions) return false;
  const size_t ext_len = (size_t)(separator - profile->extensions);
  const size_t stem_len = path_len - 4;
  if (ext_len >= 20 || stem_len + ext_len + 1 > capacity) return false;
  memcpy(out, download_path, stem_len);
  memcpy(out + stem_len, profile->extensions, ext_len);
  out[stem_len + ext_len] = '\0';
  return true;
}

static uint16_t archive_zip_u16(const uint8_t *p)
{
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t archive_zip_u32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* A downloaded Archive.org ROM is often itself a ZIP. Pick the extension of a
 * supported ROM inside that archive instead of blindly using the first
 * extension in the profile (for example, SNES archives contain both .sfc and
 * .smc, while the launcher resolves virtual ZIP paths by exact extension). */
static bool archive_zip_member_extension(const pax_rom_profile_t *profile,
                                         const char *zip_path,
                                         char *out, size_t capacity)
{
  enum { ZIP_TAIL_MAX = 22 + 65535, ZIP_CENTRAL_MAX = 1024 * 1024 };
  if (profile == NULL || zip_path == NULL || out == NULL || capacity == 0 ||
      g_svc == NULL || g_svc->file_open == NULL || g_svc->file_close == NULL ||
      g_svc->file_read == NULL || g_svc->file_seek == NULL ||
      g_svc->file_tell == NULL || g_svc->file_stat == NULL ||
      g_svc->mem_caps_alloc == NULL || g_svc->mem_free == NULL)
    return false;

  pax_file_stat_t info = {0};
  if (g_svc->file_stat(zip_path, &info) != 0 || info.is_dir ||
      info.size < 22 || info.size > 0x7fffffffULL)
    return false;

  void *file = g_svc->file_open(zip_path, "rb");
  if (file == NULL) return false;
  uint8_t *tail = NULL, *central = NULL;
  bool found = false;
  const size_t tail_size = info.size < ZIP_TAIL_MAX ?
                           (size_t)info.size : ZIP_TAIL_MAX;
  tail = g_svc->mem_caps_alloc(tail_size, PAX_MEM_CAP_SPIRAM);
  if (tail == NULL || g_svc->file_seek(file, -(long)tail_size, SEEK_END) != 0 ||
      g_svc->file_read(tail, 1, tail_size, file) != tail_size)
    goto done;

  long eocd = -1;
  for (long i = (long)tail_size - 22; i >= 0; --i) {
    if (archive_zip_u32(tail + i) != 0x06054b50U) continue;
    const uint16_t comment_size = archive_zip_u16(tail + i + 20);
    if ((size_t)i + 22U + comment_size <= tail_size) {
      eocd = i;
      break;
    }
  }
  if (eocd < 0 || archive_zip_u16(tail + eocd + 4) != 0 ||
      archive_zip_u16(tail + eocd + 6) != 0 ||
      archive_zip_u16(tail + eocd + 8) != archive_zip_u16(tail + eocd + 10))
    goto done;

  const uint16_t entries = archive_zip_u16(tail + eocd + 10);
  const uint32_t central_size = archive_zip_u32(tail + eocd + 12);
  const uint32_t central_offset = archive_zip_u32(tail + eocd + 16);
  if (central_size == 0 || central_size > ZIP_CENTRAL_MAX ||
      central_offset == 0xffffffffU || central_size > info.size ||
      central_offset > info.size - central_size)
    goto done;

  central = g_svc->mem_caps_alloc(central_size, PAX_MEM_CAP_SPIRAM);
  if (central == NULL || g_svc->file_seek(file, (long)central_offset, SEEK_SET) != 0 ||
      g_svc->file_read(central, 1, central_size, file) != central_size)
    goto done;

  size_t offset = 0;
  for (unsigned i = 0; i < entries && offset + 46 <= central_size; ++i) {
    const uint8_t *header = central + offset;
    if (archive_zip_u32(header) != 0x02014b50U) break;
    const uint16_t flags = archive_zip_u16(header + 8);
    const uint16_t method = archive_zip_u16(header + 10);
    const uint16_t name_size = archive_zip_u16(header + 28);
    const uint16_t extra_size = archive_zip_u16(header + 30);
    const uint16_t comment_size = archive_zip_u16(header + 32);
    const size_t record_size = 46U + name_size + extra_size + comment_size;
    if (record_size > central_size - offset) break;
    offset += record_size;
    if (name_size == 0 || name_size >= 256 || (flags & 1U) != 0 ||
        (method != 0 && method != 8) || header[46 + name_size - 1] == '/')
      continue;

    char member[256];
    memcpy(member, header + 46, name_size);
    member[name_size] = '\0';
    if (memchr(member, '\0', name_size) != NULL ||
        !pax_rom_profile_accepts(profile, member))
      continue;
    const char *base = strrchr(member, '/');
    const char *extension = strrchr(base != NULL ? base + 1 : member, '.');
    if (extension == NULL || strcasecmp(extension, ".zip") == 0 ||
        strlen(extension) >= capacity)
      continue;
    copy_text(out, capacity, extension);
    found = true;
    break;
  }

done:
  if (central != NULL) g_svc->mem_free(central);
  if (tail != NULL) g_svc->mem_free(tail);
  (void)g_svc->file_close(file);
  return found;
}

static const pax_rom_profile_t *archive_profile_for_emulator_id(const char *app_id)
{
  if (app_id == NULL || strncmp(app_id, "emu.", 4) != 0 || app_id[4] == '\0') return NULL;
  const char *id = app_id + 4;
  if (strcmp(id, "a26") == 0) return archive_profile_by_id("stella");
  if (strcmp(id, "a78") == 0) return archive_profile_by_id("prosystem");
  if (strcmp(id, "a800") == 0) return archive_profile_by_id("atari800");
  if (strcmp(id, "lynx") == 0) return archive_profile_by_id("handy");
  return archive_profile_by_id(id);
}

static bool archive_resolve_queued_rom_path(const pax_rom_profile_t *profile,
                                            const char *download_path,
                                            char *out, size_t capacity)
{
  const size_t length = download_path != NULL ? strlen(download_path) : 0;
  if (profile == NULL || length < 4 || strcasecmp(download_path + length - 4, ".zip") != 0 ||
      capacity == 0)
    return false;
  char extension[16];
  if (!archive_zip_member_extension(profile, download_path, extension, sizeof(extension)))
    return false;
  const size_t stem_length = length - 4;
  const size_t extension_length = strlen(extension);
  if (stem_length + extension_length + 1 > capacity) return false;
  memcpy(out, download_path, stem_length);
  memcpy(out + stem_length, extension, extension_length + 1);
  return true;
}

static int archive_download_choice(void)
{
  static const char *const choices[] = { "Download", "Download & Play", "Cancel" };
  const int selected = papp_ui_menu("Internet Archive", choices, 3, 0);
  return selected == 2 ? -1 : selected;
}

static int archive_download_open_choice(void)
{
  static const char *const choices[] = { "Download", "Download & Open", "Cancel" };
  const int selected = papp_ui_menu("Internet Archive", choices, 3, 0);
  return selected == 2 ? -1 : selected;
}

static bool archive_confirm_game_download(void)
{
  static const char *const choices[] = { "Continue", "Cancel" };
  const int selected = papp_ui_menu(
      "Only download games you own or that are legally free to share. Please support the game makers.",
      choices, 2, 1);
  return selected == 0;
}

static void archive_format_size(char *out, size_t capacity, uint32_t bytes)
{
  if (bytes < 1024U) {
    (void)snprintf(out, capacity, "%lu B", (unsigned long)bytes);
    return;
  }
  if (bytes >= 1024U * 1024U) {
    const uint32_t whole = bytes / (1024U * 1024U);
    const uint32_t tenth = (bytes % (1024U * 1024U)) * 10U / (1024U * 1024U);
    (void)snprintf(out, capacity, "%lu.%lu MB", (unsigned long)whole, (unsigned long)tenth);
  } else {
    const uint32_t whole = bytes / 1024U;
    const uint32_t tenth = (bytes % 1024U) * 10U / 1024U;
    (void)snprintf(out, capacity, "%lu.%lu KB", (unsigned long)whole, (unsigned long)tenth);
  }
}

static void archive_format_eta(char *out, size_t capacity, uint32_t total, uint32_t done,
                              uint32_t rate)
{
  if (rate == 0 || total == 0 || done >= total) {
    copy_text(out, capacity, done >= total && total > 0 ? "Done" : "--:--");
    return;
  }
  const uint64_t remaining = (uint64_t)total - done;
  uint64_t seconds = (remaining + rate - 1U) / rate;
  if (seconds > 359999U) seconds = 359999U;
  if (seconds >= 3600U)
    (void)snprintf(out, capacity, "%02lu:%02lu:%02lu",
                   (unsigned long)(seconds / 3600U),
                   (unsigned long)((seconds / 60U) % 60U),
                   (unsigned long)(seconds % 60U));
  else
    (void)snprintf(out, capacity, "%02lu:%02lu",
                   (unsigned long)(seconds / 60U),
                   (unsigned long)(seconds % 60U));
}

static int archive_queue_pending_count(void)
{
  int count = 0;
  for (int i = 0; i < g_archive_queue_count; i++)
    if (g_archive_queue[i].state == 0 || g_archive_queue[i].state == 1) count++;
  return count;
}

static bool archive_offer_emulator_store(const char *app_id);

static bool archive_queue_save(void);

static void archive_queue_compact_finished(void)
{
  int output = 0;
  int current = -1;
  const int old_current = g_archive_queue_current;
  for (int i = 0; i < g_archive_queue_count; i++) {
    if (g_archive_queue[i].state == 2 || g_archive_queue[i].state == 3) continue;
    if (i == old_current) current = output;
    if (output != i) g_archive_queue[output] = g_archive_queue[i];
    output++;
  }
  g_archive_queue_count = output;
  g_archive_queue_current = current;
  if (g_archive_queue_selected >= output) g_archive_queue_selected = output > 0 ? output - 1 : 0;
}

static void archive_queue_remove_selected(void)
{
  const int index = g_archive_queue_selected;
  /* The active transfer owns its queue slot until it completes. Completed,
   * failed, and waiting entries can be removed from the visible queue. */
  if (index < 0 || index >= g_archive_queue_count || g_archive_queue[index].state == 1) return;
  for (int i = index; i + 1 < g_archive_queue_count; i++)
    g_archive_queue[i] = g_archive_queue[i + 1];
  g_archive_queue_count--;
  if (g_archive_queue_current > index) g_archive_queue_current--;
  if (g_archive_queue_selected >= g_archive_queue_count)
    g_archive_queue_selected = g_archive_queue_count > 0 ? g_archive_queue_count - 1 : 0;
  (void)archive_queue_save();
}

static bool archive_queue_prepare_play_selected(void)
{
  const int index = g_archive_queue_selected;
  if (index < 0 || index >= g_archive_queue_count) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Select a completed download first");
    return false;
  }
  ArchiveQueueItem *item = &g_archive_queue[index];
  if (item->state != 2) {
    copy_text(g_archive_status, sizeof(g_archive_status),
              "This item has not finished downloading");
    return false;
  }
  /* Older queue entries may predate system-profile recognition. Recover the
   * emulator mapping from Archive.org's nested ZIP URL before showing errors. */
  if (item->app[0] == '\0' || item->rom[0] == '\0') {
    const pax_rom_profile_t *profile = archive_profile_from_url(item->url);
    if (profile != NULL && archive_emulator_app_id(profile, item->app, sizeof(item->app)) &&
        archive_play_path(profile, item->path, item->rom, sizeof(item->rom))) {
      (void)archive_queue_save();
    } else if (archive_content_app_for_path(item->path, item->app, sizeof(item->app))) {
      copy_text(item->rom, sizeof(item->rom), item->path);
      (void)archive_queue_save();
    }
  }
  if (item->app[0] == '\0' || item->rom[0] == '\0') {
    copy_text(g_archive_status, sizeof(g_archive_status),
              "No matching emulator is known for this download");
    return false;
  }
  if (g_archive_download_active) {
    copy_text(g_archive_status, sizeof(g_archive_status),
              "Wait for the active download to finish before launching a game");
    return false;
  }
  if (g_svc == NULL || g_svc->file_stat == NULL) {
    copy_text(g_archive_status, sizeof(g_archive_status), "SD storage is unavailable");
    return false;
  }
  pax_file_stat_t downloaded = {0};
  if (g_svc->file_stat(item->path, &downloaded) != 0 || downloaded.is_dir || downloaded.size == 0) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Downloaded file is missing from the SD card");
    return false;
  }
  if (ends_with(item->path, ".zip")) {
    const pax_rom_profile_t *profile = archive_profile_for_emulator_id(item->app);
    char resolved_rom[PATH_BYTES];
    if (!archive_resolve_queued_rom_path(profile, item->path,
                                         resolved_rom, sizeof(resolved_rom))) {
      copy_text(g_archive_status, sizeof(g_archive_status),
                "No supported ROM was found inside this downloaded ZIP");
      return false;
    }
    if (strcmp(item->rom, resolved_rom) != 0) {
      copy_text(item->rom, sizeof(item->rom), resolved_rom);
      (void)archive_queue_save();
      if (g_svc->log_printf != NULL)
        g_svc->log_printf("launcher_ui Archive queue resolved ROM: %s\n", item->rom);
    }
  }
  copy_text(g_archive_play_app, sizeof(g_archive_play_app), item->app);
  copy_text(g_archive_play_rom, sizeof(g_archive_play_rom), item->rom);
  return true;
}

static bool archive_queue_write_field(void *file, const char *value)
{
  static const char hex[] = "0123456789ABCDEF";
  char encoded[PATH_BYTES * 3];
  size_t used = 0;
  for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
    const bool safe = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                      (*p >= '0' && *p <= '9') || *p == '/' || *p == '.' ||
                      *p == '_' || *p == '-';
    if (safe) {
      if (used + 1 >= sizeof(encoded)) return false;
      encoded[used++] = (char)*p;
    } else {
      if (used + 3 >= sizeof(encoded)) return false;
      encoded[used++] = '%';
      encoded[used++] = hex[*p >> 4];
      encoded[used++] = hex[*p & 15];
    }
  }
  return g_svc->file_write(encoded, 1, used, file) == used;
}

static bool archive_queue_decode_field(char *value)
{
  static const char hex[] = "0123456789abcdef";
  char *read = value, *write = value;
  while (*read) {
    if (*read == '%') {
      const char a = read[1], b = read[2];
      const char *hi = strchr(hex, (char)(a >= 'A' && a <= 'F' ? a + 32 : a));
      const char *lo = strchr(hex, (char)(b >= 'A' && b <= 'F' ? b + 32 : b));
      if (!a || !b || !hi || !lo) return false;
      *write++ = (char)(((unsigned)(hi - hex) << 4) | (unsigned)(lo - hex));
      read += 3;
    } else *write++ = *read++;
  }
  *write = '\0';
  return true;
}

static bool archive_queue_save(void)
{
  if (!g_svc || !g_svc->file_open || !g_svc->file_write || !g_svc->file_close ||
      !g_svc->file_rename) return false;
  char temporary[sizeof(ARCHIVE_QUEUE_FILE) + 5];
  (void)snprintf(temporary, sizeof(temporary), "%s.tmp", ARCHIVE_QUEUE_FILE);
  void *file = g_svc->file_open(temporary, "wb");
  if (!file) return false;
  bool ok = g_svc->file_write("IAQ4\n", 1, 5, file) == 5;
  const char pause_state[2] = {g_archive_queue_paused ? '1' : '0', '\n'};
  if (ok) ok = g_svc->file_write(pause_state, 1, sizeof(pause_state), file) == sizeof(pause_state);
  for (int i = 0; ok && i < g_archive_queue_count; i++) {
    const ArchiveQueueItem *item = &g_archive_queue[i];
    const unsigned state = item->state == 1 ? 0U : item->state;
    char prefix[40];
    int n = snprintf(prefix, sizeof(prefix), "%u|%u|%lu|%u|%lu|", state,
                     item->play ? 1U : 0U, (unsigned long)item->total,
                     item->total_estimated ? 1U : 0U, (unsigned long)item->done);
    ok = n > 0 && g_svc->file_write(prefix, 1, (size_t)n, file) == (size_t)n &&
         archive_queue_write_field(file, item->url) &&
         g_svc->file_write("|", 1, 1, file) == 1 &&
         archive_queue_write_field(file, item->path) &&
         g_svc->file_write("|", 1, 1, file) == 1 &&
         archive_queue_write_field(file, item->name) &&
         g_svc->file_write("|", 1, 1, file) == 1 &&
         archive_queue_write_field(file, item->app) &&
         g_svc->file_write("|", 1, 1, file) == 1 &&
         archive_queue_write_field(file, item->rom) &&
         g_svc->file_write("\n", 1, 1, file) == 1;
  }
  const bool closed = g_svc->file_close(file) == 0;
  if (!ok || !closed) {
    if (g_svc->file_remove) (void)g_svc->file_remove(temporary);
    return false;
  }
  if (g_svc->file_remove != NULL) (void)g_svc->file_remove(ARCHIVE_QUEUE_FILE);
  if (g_svc->file_rename(temporary, ARCHIVE_QUEUE_FILE) != 0) {
    if (g_svc->file_remove) (void)g_svc->file_remove(temporary);
    return false;
  }
  return true;
}

static void archive_queue_load(void)
{
  if (!g_svc || !g_svc->file_open || !g_svc->file_read || !g_svc->file_close) return;
  void *file = g_svc->file_open(ARCHIVE_QUEUE_FILE, "rb");
  if (!file) {
    char temporary[sizeof(ARCHIVE_QUEUE_FILE) + 5];
    (void)snprintf(temporary, sizeof(temporary), "%s.tmp", ARCHIVE_QUEUE_FILE);
    file = g_svc->file_open(temporary, "rb");
  }
  if (!file) return;
  char header[5];
  if (g_svc->file_read(header, 1, sizeof(header), file) != sizeof(header) ||
      (memcmp(header, "IAQ1\n", sizeof(header)) != 0 &&
       memcmp(header, "IAQ2\n", sizeof(header)) != 0 &&
       memcmp(header, "IAQ3\n", sizeof(header)) != 0 &&
       memcmp(header, "IAQ4\n", sizeof(header)) != 0)) {
    (void)g_svc->file_close(file);
    return;
  }
  const bool has_estimates = memcmp(header, "IAQ1\n", sizeof(header)) != 0;
  const bool has_done = memcmp(header, "IAQ3\n", sizeof(header)) == 0 ||
                        memcmp(header, "IAQ4\n", sizeof(header)) == 0;
  const bool has_pause_state = memcmp(header, "IAQ4\n", sizeof(header)) == 0;
  g_archive_queue_paused = false;
  if (has_pause_state) {
    char paused = '\0', newline = '\0';
    if (g_svc->file_read(&paused, 1, 1, file) != 1 ||
        g_svc->file_read(&newline, 1, 1, file) != 1 || newline != '\n' ||
        (paused != '0' && paused != '1')) {
      (void)g_svc->file_close(file);
      return;
    }
    g_archive_queue_paused = paused == '1';
  }
  char line[PATH_BYTES * 16];
  bool repaired_legacy_app_ids = false;
  while (g_archive_queue_count < ARCHIVE_QUEUE_MAX) {
    size_t used = 0;
    while (used + 1 < sizeof(line)) {
      char c;
      if (g_svc->file_read(&c, 1, 1, file) != 1 || c == '\n') break;
      if (c != '\r') line[used++] = c;
    }
    if (used == 0) break;
    line[used] = '\0';
    char *fields[10];
    fields[0] = line;
    int count = 1;
    for (char *p = line; *p && count < 10; p++) {
      if (*p == '|') { *p = '\0'; fields[count++] = p + 1; }
    }
    if (count != (has_done ? 10 : has_estimates ? 9 : 7)) continue;
    char *end = NULL;
    long state = strtol(fields[0], &end, 10);
    if (end == fields[0] || *end || state < 0 || state > 3) continue;
    long play = strtol(fields[1], &end, 10);
    if (end == fields[1] || *end || (play != 0 && play != 1)) continue;
    ArchiveQueueItem item = {0};
    int field_offset = 2;
    if (has_estimates) {
      unsigned long total = strtoul(fields[2], &end, 10);
      if (end == fields[2] || *end || total > UINT32_MAX) continue;
      long estimated = strtol(fields[3], &end, 10);
      if (end == fields[3] || *end || (estimated != 0 && estimated != 1)) continue;
      item.total = (uint32_t)total;
      item.total_estimated = estimated != 0;
      field_offset = 4;
    }
    if (has_done) {
      unsigned long done = strtoul(fields[4], &end, 10);
      if (end == fields[4] || *end || done > UINT32_MAX) continue;
      item.done = (uint32_t)done;
      field_offset = 5;
    }
    char *destinations[] = {item.url, item.path, item.name, item.app, item.rom};
    const size_t capacities[] = {sizeof(item.url), sizeof(item.path), sizeof(item.name),
                                 sizeof(item.app), sizeof(item.rom)};
    bool valid = true;
    for (int i = 0; i < 5; i++)
      if (!archive_queue_decode_field(fields[i + field_offset]) ||
          strlen(fields[i + field_offset]) >= capacities[i]) valid = false;
      else copy_text(destinations[i], capacities[i], fields[i + field_offset]);
    if (!valid || !(has_prefix(item.url, "https://") || has_prefix(item.url, "http://")) ||
        !has_prefix(item.path, "/sd/roms/") || contains_substring(item.path, "..") ||
        item.name[0] == '\0') continue;
    /* Convert stored package paths to launcher-owned app IDs. Queue files
     * from prior releases remain usable after emulator packages move folders. */
    if (has_prefix(item.app, "/sd/apps/Emulators/")) {
      const char *folder = item.app + strlen("/sd/apps/Emulators/");
      const char *slash = strchr(folder, '/');
      if (slash != NULL && slash > folder && (size_t)(slash - folder) < 24) {
        char app_id[40];
        const size_t id_len = (size_t)(slash - folder);
        memcpy(app_id, "emu.", 4);
        memcpy(app_id + 4, folder, id_len);
        app_id[id_len + 4] = '\0';
        copy_text(item.app, sizeof(item.app), app_id);
        repaired_legacy_app_ids = true;
      }
    }
    /* Repair the brief 1.1.28 Game Boy Color mapping regression. */
    if (strcmp(item.app, "emu.gb") == 0 && ends_with(item.rom, ".gbc")) {
      copy_text(item.app, sizeof(item.app), "emu.gbc");
      repaired_legacy_app_ids = true;
    }
    item.play = play != 0;
    item.state = state == 1 ? 0 : (uint8_t)state; /* restart interrupted jobs from the beginning */
    if (item.state == 2 && g_svc->file_stat != NULL) {
      pax_file_stat_t downloaded = {0};
      if (g_svc->file_stat(item.path, &downloaded) == 0 && !downloaded.is_dir &&
          downloaded.size <= UINT32_MAX) {
        item.done = (uint32_t)downloaded.size;
        if (item.total == 0 || item.total_estimated) {
          item.total = item.done;
          item.total_estimated = false;
        }
      }
    }
    g_archive_queue[g_archive_queue_count++] = item;
  }
  (void)g_svc->file_close(file);
  if (repaired_legacy_app_ids) (void)archive_queue_save();
}

static bool archive_queue_start_next(void)
{
  if (g_archive_queue_paused || g_archive_download_active || g_svc == NULL ||
      g_svc->archive_download_start == NULL) return false;
  for (int i = 0; i < g_archive_queue_count; i++) {
    ArchiveQueueItem *item = &g_archive_queue[i];
    if (item->state != 0) continue;
    const int result = g_svc->archive_download_start(item->url, item->path);
    if (result != 0) {
      item->state = 3;
      copy_text(g_archive_status, sizeof(g_archive_status), "Could not start queued download; check SD/network");
      continue;
    }
    g_archive_queue_current = i;
    item->state = 1;
    g_archive_download_active = true;
    g_archive_play_requested = item->play;
    g_archive_rate_bytes_per_second = 0;
    g_archive_rate_sample_ms = (uint32_t)(g_svc->get_time_us() / 1000U);
    g_archive_rate_sample_done = 0;
    copy_text(g_archive_download_name, sizeof(g_archive_download_name), item->name);
    copy_text(g_archive_download_path, sizeof(g_archive_download_path), item->path);
    copy_text(g_archive_progress_info, sizeof(g_archive_progress_info), "Connecting…");
    copy_text(g_archive_play_app, sizeof(g_archive_play_app), item->app);
    copy_text(g_archive_play_rom, sizeof(g_archive_play_rom), item->rom);
    g_install_done = 0;
    g_install_total = 0;
    (void)archive_queue_save();
    copy_text(g_archive_status, sizeof(g_archive_status), "Download in progress");
    if (g_svc->log_printf != NULL)
      g_svc->log_printf("launcher_ui Archive.org queued download: %s -> %s\n", item->url, item->path);
    return true;
  }
  g_archive_queue_current = -1;
  (void)archive_queue_save();
  return false;
}

static void archive_start_download(int index, bool play,
                                   const pax_rom_profile_t *profile)
{
  if (index < 0 || index >= g_app_count || g_svc->archive_download_start == NULL) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Archive download is not supported by this firmware");
    return;
  }
  const char *filename = g_archive_filenames[index];
  if (filename[0] == '\0') filename = g_names[index];
  const pax_rom_profile_t *game_profile = profile != NULL ? profile :
                                           archive_profile_for_record(index);
  if (game_profile != NULL && !pax_rom_profile_accepts(game_profile, filename))
    game_profile = NULL;
  if (game_profile != NULL && !archive_confirm_game_download()) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Game download cancelled");
    return;
  }
  char safe_name[128];
  copy_text(safe_name, sizeof(safe_name), filename);
  for (size_t i = 0; safe_name[i] != '\0'; i++) {
    const char c = safe_name[i];
    if (c == '/' || c == '\\' || c == ':' || c == '\0') safe_name[i] = '_';
    else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ' ')) safe_name[i] = '_';
  }
  if (safe_name[0] == '\0' || contains_substring(safe_name, "..")) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Unsafe filename; refusing download");
    return;
  }
  char destination[PATH_BYTES];
  const char *destination_folder = game_profile != NULL ? archive_rom_folder(game_profile->id) :
                                  archive_destination(filename);
  if (g_archive_level == ARCHIVE_LEVEL_ZIP && ends_with(filename, ".zip")) {
    const char *outer_name = find_last_char(g_archive_zip_url, '/');
    char decoded_outer[128] = "";
    if (outer_name != NULL) {
      outer_name++;
      archive_url_decode(decoded_outer, sizeof(decoded_outer), outer_name,
                         (int)strlen(outer_name));
    }
    if (strcmp(decoded_outer, "Nintendo - Game Boy.zip") == 0)
      destination_folder = "/sd/roms/gb/";
    else if (strcmp(decoded_outer, "Nintendo - Game Boy Color.zip") == 0)
      destination_folder = "/sd/roms/gbc/";
    else if (strcmp(decoded_outer, "Nintendo - Game Boy Advance.zip") == 0)
      destination_folder = "/sd/roms/gba/";
  }
  copy_text(destination, sizeof(destination), destination_folder);
  if (!append_text_checked(destination, sizeof(destination), safe_name)) {
    copy_text(g_archive_status, sizeof(g_archive_status), "Download path is too long");
    return;
  }
  if (play && (archive_queue_pending_count() != 0 || g_archive_download_active)) {
    copy_text(g_archive_status, sizeof(g_archive_status),
              "Open after queued downloads finish");
    return;
  }
  if (g_archive_queue_count >= ARCHIVE_QUEUE_MAX) archive_queue_compact_finished();
  if (g_archive_queue_count >= ARCHIVE_QUEUE_MAX) {
    copy_text(g_archive_status, sizeof(g_archive_status),
              "Download queue is full; clear finished items from Downloads");
    return;
  }
  ArchiveQueueItem *item = &g_archive_queue[g_archive_queue_count++];
  memset(item, 0, sizeof(*item));
  copy_text(item->url, sizeof(item->url), g_paths[index]);
  copy_text(item->path, sizeof(item->path), destination);
  copy_text(item->name, sizeof(item->name), safe_name);
  item->total = g_archive_estimated_sizes[index];
  item->total_estimated = item->total > 0;
  item->play = play;
  item->state = 0;
  const pax_rom_profile_t *queue_profile = game_profile;
  if (queue_profile != NULL) {
    (void)archive_emulator_app_id(queue_profile, item->app, sizeof(item->app));
    if (!archive_play_path(queue_profile, destination, item->rom, sizeof(item->rom)) && play) {
      g_archive_queue_count--;
      copy_text(g_archive_status, sizeof(g_archive_status),
                "Could not determine the ROM path inside this ZIP");
      return;
    }
  } else if (archive_content_app_for_path(destination, item->app, sizeof(item->app))) {
    copy_text(item->rom, sizeof(item->rom), destination);
  } else if (play) {
    g_archive_queue_count--;
    copy_text(g_archive_status, sizeof(g_archive_status),
              "No compatible app is available to open this download");
    return;
  }
  (void)archive_queue_save();
  (void)archive_queue_start_next();
  (void)snprintf(g_archive_progress_info, sizeof(g_archive_progress_info), "%d item%s in queue",
                 archive_queue_pending_count(), archive_queue_pending_count() == 1 ? "" : "s");
  if (g_svc->ui_call_sync != NULL)
    (void)g_svc->ui_call_sync(update_archive_download_dialog_on_host, NULL, 1000);
  copy_text(g_archive_status, sizeof(g_archive_status),
            g_archive_download_active ? "Downloading in background; keep browsing" : "Download queued");
  if (g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui Archive.org selected download: level=%d type=%d queue=%d url='%s' destination='%s'\n",
                      g_archive_level, g_archive_record_type[index], g_archive_queue_count,
                      g_paths[index], destination);
}

static void archive_open_selected(void)
{
  const int record = selected_record_index();
  if (record < 0 || record >= g_app_count || g_item_source[record] != SOURCE_ARCHIVE) return;
  const int type = g_archive_record_type[record];
  if (g_svc != NULL && g_svc->log_printf != NULL)
    g_svc->log_printf("launcher_ui Archive.org open: level=%d record=%d type=%d name='%s' path='%s'\n",
                      g_archive_level, record, type, g_names[record], g_paths[record]);
  if (type == ARCHIVE_RECORD_ITEM) {
    copy_text(g_archive_identifier, sizeof(g_archive_identifier), g_paths[record]);
    copy_text(g_archive_title, sizeof(g_archive_title), g_names[record]);
    g_archive_level = ARCHIVE_LEVEL_ITEM;
    g_search_text[0] = '\0';
    g_selected = 0;
    copy_text(g_archive_status, sizeof(g_archive_status), "Loading item files...");
  } else if (type == ARCHIVE_RECORD_DIRECTORY) {
    if (g_favorites_mode) g_archive_return_to_favorites = true;
    g_favorites_mode = false;
    copy_text(g_archive_directory_parent_url, sizeof(g_archive_directory_parent_url),
              g_archive_directory_url);
    copy_text(g_archive_directory_url, sizeof(g_archive_directory_url), g_paths[record]);
    g_archive_level = ARCHIVE_LEVEL_DIRECTORY;
    g_search_text[0] = '\0';
    g_selected = 0;
    copy_text(g_archive_status, sizeof(g_archive_status), "Loading Archive.org folder...");
  } else if (type == ARCHIVE_RECORD_ZIP) {
    if (g_favorites_mode) g_archive_return_to_favorites = true;
    g_favorites_mode = false;
    copy_text(g_archive_zip_url, sizeof(g_archive_zip_url), g_paths[record]);
    g_archive_zip_parent_is_directory = g_archive_level == ARCHIVE_LEVEL_DIRECTORY;
    g_archive_level = ARCHIVE_LEVEL_ZIP;
    g_search_text[0] = '\0';
    g_selected = 0;
    copy_text(g_archive_status, sizeof(g_archive_status), "Loading ZIP contents...");
  } else {
    const char *filename = g_archive_filenames[record][0] != '\0' ?
                           g_archive_filenames[record] : g_names[record];
    const pax_rom_profile_t *profile = archive_profile_for_record(record);
    if (profile != NULL && !pax_rom_profile_accepts(profile, filename)) profile = NULL;
    if (profile != NULL) {
      const int choice = archive_download_choice();
      if (choice < 0) return;
      archive_start_download(record, choice == 1, profile);
    } else {
      char target[PATH_BYTES];
      if (archive_content_app_for_path(filename, target, sizeof(target))) {
        const int choice = archive_download_open_choice();
        if (choice < 0) return;
        archive_start_download(record, choice == 1, NULL);
      } else {
        archive_start_download(record, false, NULL);
      }
    }
    return;
  }
  g_archive_search_pending = false;
  if (g_svc != NULL && g_svc->ui_call_sync != NULL)
    (void)g_svc->ui_call_sync(sync_search_context_on_host, NULL, 1000);
  g_open_index = -3;
}
