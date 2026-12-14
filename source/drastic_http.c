#include "drastic_http.h"

#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "switch/SwitchStorageBridge.h"

#define HTTP_BODY_LIMIT (16u * 1024u * 1024u)

static CURL *g_curl;
static bool g_own_sockets;

bool drastic_http_open(void) {
  /* An SMB game's storage has the sockets open already. */
  if (!switchStorageSocketReady()) {
    if (R_FAILED(socketInitializeDefault())) return false;
    g_own_sockets = true;
  }
  /* The TLS backend is the console's own, with its certificates. */
  if (curl_global_init(CURL_GLOBAL_ALL) == CURLE_OK) {
    g_curl = curl_easy_init();
    if (g_curl) return true;
    curl_global_cleanup();
  }
  if (g_own_sockets) socketExit();
  g_own_sockets = false;
  return false;
}

void drastic_http_close(void) {
  if (!g_curl) return;
  curl_easy_cleanup(g_curl);
  g_curl = NULL;
  curl_global_cleanup();
  if (g_own_sockets) socketExit();
  g_own_sockets = false;
}

static size_t receive_body(char *data, size_t size, size_t count,
                           void *opaque) {
  DrasticHttpResponse *response = (DrasticHttpResponse *)opaque;
  const size_t received = size * count;
  if (received > HTTP_BODY_LIMIT - response->size) return 0;
  char *body = realloc(response->body, response->size + received + 1);
  if (!body) return 0;
  memcpy(body + response->size, data, received);
  response->body = body;
  response->size += received;
  body[response->size] = '\0';
  return received;
}

static int transfer_progress(void *opaque, curl_off_t total, curl_off_t now,
                             curl_off_t upload_total, curl_off_t upload_now) {
  (void)total;
  (void)now;
  (void)upload_total;
  (void)upload_now;
  bool (*const *cancelled)(void) = opaque;
  return (*cancelled)();
}

static void set_failure(DrasticHttpResponse *response, const char *reason) {
  free(response->body);
  response->status = 0;
  response->body = strdup(reason);
  response->size = response->body ? strlen(response->body) : 0;
}

void drastic_http_request(const char *url, const char *post_data,
                          const char *user_agent, bool (*cancelled)(void),
                          DrasticHttpResponse *response) {
  memset(response, 0, sizeof(*response));
  if (!g_curl) {
    set_failure(response, "The network service is unavailable.");
    return;
  }
  if (cancelled()) {
    set_failure(response, "Cancelled");
    return;
  }

  /* The connection stays open for the next request. */
  curl_easy_reset(g_curl);
  curl_easy_setopt(g_curl, CURLOPT_URL, url);
  curl_easy_setopt(g_curl, CURLOPT_USERAGENT, user_agent);
  if (post_data) curl_easy_setopt(g_curl, CURLOPT_POSTFIELDS, post_data);
  curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, receive_body);
  curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, response);
  curl_easy_setopt(g_curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(g_curl, CURLOPT_XFERINFOFUNCTION, transfer_progress);
  curl_easy_setopt(g_curl, CURLOPT_XFERINFODATA, &cancelled);
  curl_easy_setopt(g_curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(g_curl, CURLOPT_MAXREDIRS, 5L);
  curl_easy_setopt(g_curl, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(g_curl, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(g_curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYHOST, 2L);
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(g_curl, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(g_curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(g_curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
  curl_easy_setopt(g_curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif

  const CURLcode result = curl_easy_perform(g_curl);
  if (result != CURLE_OK) {
    set_failure(response, curl_easy_strerror(result));
    return;
  }
  long status = 0;
  curl_easy_getinfo(g_curl, CURLINFO_RESPONSE_CODE, &status);
  response->status = (int)status;
}
