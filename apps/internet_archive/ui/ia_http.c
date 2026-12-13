/* Internet Archive app: Network helpers: IPv4 parsing, archive.org host checks, HTTP(S) requests on NET.
 * Part of ui/main.c (included there, one translation unit). */

static bool parse_ipv4(const char *text, uint32_t *ip)
{
  if (text == NULL || ip == NULL) return false;
  uint32_t value = 0;
  int octet = 0;
  int digits = 0;
  int position = 0;
  for (position = 0; ; position++) {
    char c = text[position];
    if (c >= '0' && c <= '9') {
      octet = octet * 10 + (c - '0');
      if (octet > 255) return false;
      digits++;
    } else if (c == '.' || c == '\0') {
      if (digits == 0) return false;
      value = (value << 8) | (uint32_t)octet;
      octet = 0;
      digits = 0;
      if (c == '\0') break;
    } else {
      return false;
    }
  }
  if (position == 0) return false;
  /* Four octets are required; the top byte is non-zero for the common LAN
   * address, but zero is valid, so count separators rather than infer it. */
  int dots = 0;
  for (int i = 0; text[i] != '\0'; i++) if (text[i] == '.') dots++;
  if (dots != 3) return false;
  *ip = value;
  return true;
}

static bool archive_host_name_allowed(const char *host)
{
  if (host == NULL) return false;
  const size_t length = strlen(host);
  const size_t suffix = length == 11 ? 0 : length > 12 ? length - 12 : length;
  if (length != 11 && (length <= 12 || host[suffix] != '.')) return false;
  const char *domain = host + (length == 11 ? 0 : suffix + 1);
  for (size_t i = 0; i < 11; i++) {
    char c = domain[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
    if (c != "archive.org"[i]) return false;
  }
  return domain[11] == '\0';
}

static bool is_archive_plain_http_url(const char *url)
{
  if (!has_prefix(url, "http://")) return false;
  char host[96];
  size_t used = 0;
  const char *cursor = url + 7;
  while (*cursor != '\0' && *cursor != '/' && *cursor != ':' &&
         *cursor != '?' && *cursor != '#') {
    if (used + 1 >= sizeof(host)) return false;
    char c = *cursor++;
    if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
    host[used++] = c;
  }
  host[used] = '\0';
  return archive_host_name_allowed(host);
}

static int build_http_request(char *request, int capacity, const char *host, const char *path,
                              const char *method, const char *cookie,
                              const char *authorization, const char *post_body)
{
  if (request == NULL || capacity <= 0 || host == NULL || path == NULL || method == NULL) return -1;
  char content_length[16] = "";
  const size_t body_length = post_body != NULL ? strlen(post_body) : 0;
  append_uint(content_length, sizeof(content_length), (uint32_t)body_length);
  const char *parts[] = {
    method, " ", path,
    " HTTP/1.1\r\nHost: ", host,
    "\r\nAccept: application/json, text/html\r\nAccept-Encoding: identity\r\nConnection: close\r\n",
    authorization != NULL && authorization[0] != '\0' ? "Authorization: " : "",
    authorization != NULL && authorization[0] != '\0' ? authorization : "",
    authorization != NULL && authorization[0] != '\0' ? "\r\n" : "",
    cookie != NULL && cookie[0] != '\0' ? "Cookie: " : "",
    cookie != NULL && cookie[0] != '\0' ? cookie : "",
    cookie != NULL && cookie[0] != '\0' ? "\r\n" : ""
  };
  int written = 0;
  for (size_t p = 0; p < sizeof(parts) / sizeof(parts[0]); p++) {
    for (int i = 0; parts[p][i] != '\0'; i++) {
      if (written + 1 >= capacity) return -1;
      request[written++] = parts[p][i];
    }
  }
  if (post_body != NULL) {
    const char *post_parts[] = {"Content-Type: application/x-www-form-urlencoded\r\nContent-Length: ",
                                content_length, "\r\n"};
    for (size_t p = 0; p < sizeof(post_parts) / sizeof(post_parts[0]); p++) {
      for (int i = 0; post_parts[p][i] != '\0'; i++) {
        if (written + 1 >= capacity) return -1;
        request[written++] = post_parts[p][i];
      }
    }
  }
  if (written + 2 >= capacity) return -1;
  request[written++] = '\r';
  request[written++] = '\n';
  if (post_body != NULL) {
    for (size_t i = 0; i < body_length; i++) {
      if (written + 1 >= capacity) return -1;
      request[written++] = post_body[i];
    }
  }
  request[written] = '\0';
  return written;
}

static void close_http_request_socket(int handle, bool tls)
{
  if (handle < 0 || g_svc == NULL) return;
  if (tls && g_svc->net_tls_close != NULL) g_svc->net_tls_close(handle);
  else if (!tls && g_svc->net_udp_close != NULL) g_svc->net_udp_close(handle);
}

static int fail_http_request(int handle, bool tls, char *request, size_t request_capacity,
                             char *cookie, size_t cookie_capacity)
{
  close_http_request_socket(handle, tls);
  secure_clear(request, request_capacity);
  secure_clear(cookie, cookie_capacity);
  return -1;
}

/* Fetch a small HTML catalog through the loader's networking ABI.  The
 * catalog pages are intentionally requested without compression so the PAX
 * only needs to find ordinary HTML hrefs. */
static int g_http_status_code;

static int http_request_redirects(const char *base_url, char *body, int capacity, int redirects,
                                  const char *method, const char *post_body)
{
  g_http_status_code = 0;
  if (__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE)) return -1;
  if (g_svc == NULL || base_url == NULL || body == NULL || capacity < 256 ||
      g_svc->net_poll == NULL) return -1;
  bool tls = has_prefix(base_url, "https://");
  const char *host_start = base_url + (tls ? 8 : 7);
  const char *path_start = NULL;
  for (const char *cursor = host_start; *cursor != '\0'; cursor++) {
    if (*cursor == '/') { path_start = cursor; break; }
  }
  if (path_start == NULL) path_start = "/";
  char host[96];
  size_t host_length = (size_t)(path_start - host_start);
  if (host_length >= sizeof(host)) return -1;
  for (size_t i = 0; i < host_length; i++) host[i] = host_start[i];
  host[host_length] = '\0';
  uint16_t port = (uint16_t)(tls ? 443 : 80);
  /* The two configured URLs have no explicit port in the TLS case and the
   * LAN URL uses :8000.  Keep parsing deliberately small and allocation-free. */
  char host_only[96];
  copy_text(host_only, sizeof(host_only), host);
  for (size_t i = 0; host_only[i] != '\0'; i++) {
    if (host_only[i] == ':') {
      int parsed = 0;
      for (size_t j = i + 1; host_only[j] >= '0' && host_only[j] <= '9'; j++)
        parsed = parsed * 10 + (host_only[j] - '0');
      if (parsed > 0 && parsed < 65536) port = (uint16_t)parsed;
      host_only[i] = '\0';
      break;
    }
  }
  char *cookie_buffer = g_http_cookie;
  char *request = g_http_request;
  char authorization[sizeof(g_archive_s3_access) + sizeof(g_archive_s3_secret) + 8] = "";
  cookie_buffer[0] = '\0';
  const char *authorization_header = NULL;
  const bool is_ia_s3_host = strcmp(host_only, "s3.us.archive.org") == 0;
  if (tls && is_ia_s3_host && g_archive_s3_access[0] != '\0' &&
      g_archive_s3_secret[0] != '\0') {
    copy_text(authorization, sizeof(authorization), "LOW ");
    if (append_text_checked(authorization, sizeof(authorization), g_archive_s3_access) &&
        append_text_checked(authorization, sizeof(authorization), ":") &&
        append_text_checked(authorization, sizeof(authorization), g_archive_s3_secret))
      authorization_header = authorization;
    else
      secure_clear(authorization, sizeof(authorization));
  }
  if (tls && !is_ia_s3_host && archive_host_name_allowed(host_only) &&
      g_svc->archive_auth_get != NULL)
    (void)g_svc->archive_auth_get(cookie_buffer, sizeof(g_http_cookie));
  int handle = -1;
  int request_length = build_http_request(request, sizeof(g_http_request), host_only, path_start, method,
                                          cookie_buffer, authorization_header, post_body);
  secure_clear(authorization, sizeof(authorization));
  if (request_length < 0)
    return fail_http_request(handle, tls, request, sizeof(g_http_request),
                             cookie_buffer, sizeof(g_http_cookie));
  if (tls) {
    if (g_svc->net_tls_connect == NULL || g_svc->net_tls_status == NULL ||
        g_svc->net_tls_send == NULL || g_svc->net_tls_recv == NULL ||
        g_svc->net_tls_close == NULL)
      return fail_http_request(handle, tls, request, sizeof(g_http_request),
                               cookie_buffer, sizeof(g_http_cookie));
    handle = g_svc->net_tls_connect(host_only, port);
  } else {
    if (g_svc->net_tcp_connect == NULL || g_svc->net_tcp_send == NULL ||
        g_svc->net_tcp_recv == NULL)
      return fail_http_request(handle, tls, request, sizeof(g_http_request),
                               cookie_buffer, sizeof(g_http_cookie));
    uint32_t ip = 0;
    if (g_svc->net_resolve != NULL) {
      if (!g_svc->net_resolve(host_only, &ip))
        return fail_http_request(handle, tls, request, sizeof(g_http_request),
                                 cookie_buffer, sizeof(g_http_cookie));
    } else if (!parse_ipv4(host_only, &ip)) {
      return fail_http_request(handle, tls, request, sizeof(g_http_request),
                               cookie_buffer, sizeof(g_http_cookie));
    }
    handle = g_svc->net_tcp_connect(ip, port);
  }
  if (handle < 0)
    return fail_http_request(handle, tls, request, sizeof(g_http_request),
                             cookie_buffer, sizeof(g_http_cookie));
  int wait_ms = 0;
  while (wait_ms < 16000) {
    if (__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE))
      return fail_http_request(handle,tls,request,sizeof(g_http_request),cookie_buffer,sizeof(g_http_cookie));
    int ready = tls ? g_svc->net_tls_status(handle) : g_svc->net_poll(handle);
    if (ready < 0 || (!tls && (ready & 4))) {
      return fail_http_request(handle, tls, request, sizeof(g_http_request),
                               cookie_buffer, sizeof(g_http_cookie));
    }
    if ((tls && ready == 1) || (!tls && (ready & 2))) break;
    g_svc->delay_ms(50);
    wait_ms += 50;
  }
  if (wait_ms >= 16000) {
    return fail_http_request(handle, tls, request, sizeof(g_http_request),
                             cookie_buffer, sizeof(g_http_cookie));
  }
  int sent = 0;
  while (sent < request_length && wait_ms < 18000) {
    if (__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE))
      return fail_http_request(handle,tls,request,sizeof(g_http_request),cookie_buffer,sizeof(g_http_cookie));
    int n = tls ? g_svc->net_tls_send(handle, request + sent, request_length - sent)
                : g_svc->net_tcp_send(handle, request + sent, request_length - sent);
    if (n < 0) {
      return fail_http_request(handle, tls, request, sizeof(g_http_request),
                               cookie_buffer, sizeof(g_http_cookie));
    }
    if (n > 0) sent += n;
    else { g_svc->delay_ms(20); wait_ms += 20; }
  }
  if (sent != request_length) {
    return fail_http_request(handle, tls, request, sizeof(g_http_request),
                             cookie_buffer, sizeof(g_http_cookie));
  }
  secure_clear(request, sizeof(g_http_request));
  secure_clear(cookie_buffer, sizeof(g_http_cookie));
  int used = 0;
  int idle_ms = 0;
  while (used + 1 < capacity && idle_ms < 12000) {
    if (__atomic_load_n(&g_io_cancel,__ATOMIC_ACQUIRE))
      return fail_http_request(handle,tls,request,sizeof(g_http_request),cookie_buffer,sizeof(g_http_cookie));
    char *destination = body + used;
    int room = capacity - used - 1;
    int n = tls ? g_svc->net_tls_recv(handle, destination, room)
                : g_svc->net_tcp_recv(handle, destination, room);
    if (n > 0) { used += n; idle_ms = 0; continue; }
    if ((tls && n < 0) || (!tls && n == 0)) break;
    /* TLS returns 0 while the decrypted record is still arriving; plain TCP
     * returns -2 for the same non-blocking condition. */
    if ((tls && n == 0) || (!tls && n == -2)) {
      g_svc->delay_ms(20);
      idle_ms += 20;
    } else {
      break;
    }
  }
  if (tls) g_svc->net_tls_close(handle);
  else if (g_svc->net_udp_close != NULL) g_svc->net_udp_close(handle);
  if (used + 1 >= capacity) return -1;  /* Do not parse a silently truncated page. */
  body[used] = '\0';
  int header_end = find_bytes(body, used, "\r\n\r\n");
  if (header_end < 0) return -1;
  const int status_end = find_bytes(body, header_end, "\r\n");
  if (status_end < 0) return -1;
  g_http_status_code = 0;
  for (int i = status_end - 3; i < status_end; i++) {
    if (i >= 0 && body[i] >= '0' && body[i] <= '9')
      g_http_status_code = g_http_status_code * 10 + (body[i] - '0');
  }
  if (find_bytes(body, status_end, " 200 ") < 0) {
    const bool is_redirect = find_bytes(body, status_end, " 301 ") >= 0 ||
                             find_bytes(body, status_end, " 302 ") >= 0 ||
                             find_bytes(body, status_end, " 303 ") >= 0 ||
                             find_bytes(body, status_end, " 307 ") >= 0 ||
                             find_bytes(body, status_end, " 308 ") >= 0;
    if (!is_redirect || redirects >= 3 || (post_body != NULL && post_body[0] != '\0')) return -1;
    int location = find_ascii_case_insensitive(body, header_end, "location:");
    if (location < 0) return -1;
    location += 9;
    while (location < header_end && (body[location] == ' ' || body[location] == '\t')) location++;
    int end = location;
    while (end < header_end && body[end] != '\r' && body[end] != '\n') end++;
    if (end <= location) return -1;
    char target[PATH_BYTES];
    size_t target_length = (size_t)(end - location);
    if (target_length >= sizeof(target)) return -1;
    memcpy(target, body + location, target_length);
    target[target_length] = '\0';
    if (has_prefix(target, "//")) {
      char absolute[PATH_BYTES] = "";
      if (!append_text_checked(absolute, sizeof(absolute), has_prefix(base_url, "https://") ? "https:" : "http:") ||
          !append_text_checked(absolute, sizeof(absolute), target)) return -1;
      copy_text(target, sizeof(target), absolute);
    } else if (target[0] == '/') {
      const char *scheme_end = find_substring(base_url, "://");
      if (scheme_end == NULL) return -1;
      const char *host_end = find_char(scheme_end + 3, '/');
      const size_t origin_length = host_end == NULL ? strlen(base_url) : (size_t)(host_end - base_url);
      char absolute[PATH_BYTES] = "";
      if (!append_exact(absolute, sizeof(absolute), base_url, origin_length) ||
          !append_text_checked(absolute, sizeof(absolute), target)) return -1;
      copy_text(target, sizeof(target), absolute);
    } else if (!has_prefix(target, "http://") && !has_prefix(target, "https://")) {
      char absolute[PATH_BYTES] = "";
      const char *last_slash = find_last_char(base_url, '/');
      const size_t base_length = last_slash == NULL ? 0 : (size_t)(last_slash + 1 - base_url);
      if (!append_exact(absolute, sizeof(absolute), base_url, base_length) ||
          !append_text_checked(absolute, sizeof(absolute), target)) return -1;
      copy_text(target, sizeof(target), absolute);
    }
    return http_request_redirects(target, body, capacity, redirects + 1, method, post_body);
  }
  header_end += 4;
  int body_length = used - header_end;
  for (int i = 0; i < body_length; i++) body[i] = body[header_end + i];
  body[body_length] = '\0';
  return body_length;
}

typedef struct {const char *url,*method,*form;char *body;int capacity;} HttpJob;
static int http_job(void *argument)
{
  HttpJob *job=argument;
  return http_request_redirects(job->url,job->body,job->capacity,0,job->method,job->form);
}
static int http_fetch(const char *url,char *body,int capacity)
{
  HttpJob job={url,"GET",NULL,body,capacity};return io_run(http_job,&job);
}
static int http_post_form(const char *url,const char *form_body,char *body,int capacity)
{
  HttpJob job={url,"POST",form_body,body,capacity};return io_run(http_job,&job);
}
