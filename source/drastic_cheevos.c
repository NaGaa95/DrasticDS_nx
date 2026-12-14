#include "drastic_cheevos.h"

#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <switch.h>
#include <sys/stat.h>

#include "config.h"
#include "drastic_background_files.h"
#include "drastic_http.h"
#include "overlay.h"
#include "prefs.h"
#include "pthr.h"
#include "rc_client_internal.h"
#include "rc_consoles.h"

#ifndef DRASTIC_NX_VERSION
#define DRASTIC_NX_VERSION "unknown"
#endif

#define MAIN_RAM_SIZE 0x400000u
#define DTCM_ADDRESS  0x1000000u
#define DTCM_SIZE     0x4000u

/* rc_client.c: a server's warning that looks like an achievement. */
#define WARNING_ID 101000001u

enum {
  BADGE_SIZE = 64,
  POPUP_LIMIT = 12,
  CHALLENGE_LIMIT = 4,
  POPUP_MS = 4000,
  REDRAW_MS = 200,
  START_ATTEMPTS = 3,
  START_RETRY_MS = 5000,
  UNSENT_UNLOCK_MS = 4000,
};

typedef struct Request {
  struct Request *next;
  char *url;
  char *post_data;
  rc_client_server_callback_t callback;
  void *callback_data;
  char badge[32]; /* the picture to get instead of calling back */
} Request;

typedef struct {
  char name[32];
  bool ready;
  uint32_t pixels[BADGE_SIZE * BADGE_SIZE];
} Badge;

typedef struct {
  char heading[64];
  char title[128];
  char text[256];
  Badge badge;
} Popup;

typedef struct {
  uint32_t id;
  char title[128];
  char progress[24];
  Badge badge;
} Indicator;

typedef struct {
  char magic[8];
  uint64_t state_size;
  int64_t state_time;
  uint64_t size;
} ProgressHeader;

static const char progress_magic[8] = "DRNXRA1";

static bool g_show_popups;
static bool g_show_indicators;
static char g_rom_path[1024];
static char g_rom_name[256];
static char g_user_agent[128];

/* rc_client has no locks of its own here: g_client_lock is held for every use
 * of g_client, and so in all of its callbacks. */
static pthread_mutex_t g_client_lock = PTHREAD_MUTEX_INITIALIZER;
static rc_client_t *g_client;
static bool g_loaded;
static const uint8_t *g_main_ram;
static const uint8_t *g_dtcm;

static struct {
  enum { PENDING_NONE, PENDING_RESET, PENDING_STATE } kind;
  int frames;
  uint8_t *progress;
  size_t size;
} g_pending;

static pthread_t g_thread;
static pthread_mutex_t g_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_queue_wake = PTHREAD_COND_INITIALIZER;
static Request *g_queue;
static Request **g_queue_end = &g_queue;
static bool g_stopping;
static uint64_t g_stop_deadline;
static bool g_sending_unlock; /* the thread's own */

static pthread_mutex_t g_popup_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_popup_visible;
static Popup g_popups[POPUP_LIMIT];
static int g_popup_first;
static int g_popup_count;
static uint64_t g_popup_until;
static Indicator g_progress;
static Indicator g_challenges[CHALLENGE_LIMIT];
static int g_challenge_count;
static bool g_popup_changed;
static uint64_t g_redraw_at;
static unsigned g_popup_version;

static uint64_t now_ms(void) {
  return armTicksToNs(armGetSystemTick()) / 1000000u;
}

static void copy_text(char *output, size_t size, const char *text) {
  snprintf(output, size, "%s", text ? text : "");
}

/* Requests */

static void free_request(Request *request) {
  if (!request) return;
  free(request->url);
  free(request->post_data);
  free(request);
}

static Request *new_request(const char *url, const char *post_data) {
  Request *request = calloc(1, sizeof(*request));
  if (!request) return NULL;
  request->url = strdup(url);
  if (post_data) request->post_data = strdup(post_data);
  if (request->url && (!post_data || request->post_data)) return request;
  free_request(request);
  return NULL;
}

static void queue_request(Request *request) {
  pthread_mutex_lock(&g_queue_lock);
  *g_queue_end = request;
  g_queue_end = &request->next;
  pthread_cond_signal(&g_queue_wake);
  pthread_mutex_unlock(&g_queue_lock);
}

static void server_call(const rc_api_request_t *api_request,
                        rc_client_server_callback_t callback,
                        void *callback_data, rc_client_t *client) {
  (void)client;
  Request *request = new_request(api_request->url, api_request->post_data);
  if (!request) {
    const rc_api_server_response_t response = {
      .body = "Out of memory",
      .body_length = strlen("Out of memory"),
      .http_status_code = RC_API_SERVER_RESPONSE_CLIENT_ERROR,
    };
    callback(&response, callback_data);
    return;
  }
  request->callback = callback;
  request->callback_data = callback_data;
  queue_request(request);
}

static bool transfer_cancelled(void) {
  return __atomic_load_n(&g_stopping, __ATOMIC_ACQUIRE) &&
         (!g_sending_unlock || now_ms() >= g_stop_deadline);
}

static void run_request(const Request *request) {
  g_sending_unlock = request->post_data &&
                     strstr(request->post_data, "r=awardachievement");
  DrasticHttpResponse answer;
  for (int attempt = 1;; attempt++) {
    drastic_http_request(request->url, request->post_data, g_user_agent,
                         transfer_cancelled, &answer);
    /* rc_client only tries unlocks again. Right after the console wakes up
     * it may take a moment until it is online. */
    if (answer.status || attempt == START_ATTEMPTS ||
        __atomic_load_n(&g_loaded, __ATOMIC_ACQUIRE))
      break;
    for (int waited = 0; waited < START_RETRY_MS && !transfer_cancelled();
         waited += 100)
      svcSleepThread(100 * 1000 * 1000LL);
    if (transfer_cancelled()) break;
    free(answer.body);
  }
  const rc_api_server_response_t response = {
    .body = answer.body,
    .body_length = answer.size,
    .http_status_code = answer.status ? answer.status
        : __atomic_load_n(&g_stopping, __ATOMIC_ACQUIRE)
            ? RC_API_SERVER_RESPONSE_CLIENT_ERROR
            : RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR,
  };
  pthread_mutex_lock(&g_client_lock);
  request->callback(&response, request->callback_data);
  pthread_mutex_unlock(&g_client_lock);
  free(answer.body);
}

/* Badges */

static bool download_badge(const char *url, const char *path) {
  char temporary[160];
  snprintf(temporary, sizeof(temporary), "%s.tmp", path);
  DrasticHttpResponse answer;
  g_sending_unlock = false;
  drastic_http_request(url, NULL, g_user_agent, transfer_cancelled, &answer);
  bool saved = false;
  FILE *file = answer.status == 200 && answer.size
                   ? fopen(temporary, "wb") : NULL;
  if (file) {
    saved = fwrite(answer.body, 1, answer.size, file) == answer.size;
    if (fclose(file) != 0) saved = false;
    if (!saved || rename(temporary, path) != 0) {
      remove(temporary);
      saved = false;
    }
  }
  free(answer.body);
  return saved;
}

static void fill_badge(Badge *badge, const char *name, const uint32_t *pixels) {
  if (badge->ready || strcmp(badge->name, name)) return;
  memcpy(badge->pixels, pixels, sizeof(badge->pixels));
  badge->ready = true;
  g_popup_changed = true;
}

static void load_badge(const Request *request) {
  static uint32_t pixels[BADGE_SIZE * BADGE_SIZE];
  char path[128];
  snprintf(path, sizeof(path), CACHE_DIR "/badges/%s.png", request->badge);
  struct stat status;
  if (stat(path, &status) != 0) {
    mkdir(CACHE_DIR "/badges", 0777);
    if (!download_badge(request->url, path)) return;
  }
  SDL_Surface *image = drastic_background_image_load(path, NULL, 0);
  SDL_Surface *badge = SDL_CreateRGBSurfaceWithFormatFrom(
      pixels, BADGE_SIZE, BADGE_SIZE, 32, BADGE_SIZE * sizeof(*pixels),
      SDL_PIXELFORMAT_ARGB8888);
  if (image) SDL_SetSurfaceBlendMode(image, SDL_BLENDMODE_NONE);
  const bool scaled = image && badge &&
                      SDL_BlitScaled(image, NULL, badge, NULL) == 0;
  SDL_FreeSurface(badge);
  SDL_FreeSurface(image);
  if (!scaled) {
    remove(path);
    return;
  }

  pthread_mutex_lock(&g_popup_lock);
  for (int index = 0; index < g_popup_count; index++)
    fill_badge(&g_popups[(g_popup_first + index) % POPUP_LIMIT].badge,
               request->badge, pixels);
  fill_badge(&g_progress.badge, request->badge, pixels);
  for (int index = 0; index < g_challenge_count; index++)
    fill_badge(&g_challenges[index].badge, request->badge, pixels);
  pthread_mutex_unlock(&g_popup_lock);
}

/* The name is also the file's. A badge without one is not drawn. */
static void name_badge(Badge *badge, const char *prefix, const char *name) {
  badge->ready = false;
  snprintf(badge->name, sizeof(badge->name), "%s%s", prefix, name ? name : "");
  bool valid = name && *name;
  for (const char *cursor = badge->name; *cursor; cursor++)
    valid &= isalnum((unsigned char)*cursor) || *cursor == '_' || *cursor == '-';
  if (!valid) badge->name[0] = '\0';
}

static void request_badge(const Badge *badge, const char *url) {
  const char *name = badge->name;
  if (!*name || !url || !*url) return;
  bool queued = false;
  pthread_mutex_lock(&g_queue_lock);
  for (const Request *request = g_queue; request; request = request->next)
    queued |= !strcmp(request->badge, name);
  pthread_mutex_unlock(&g_queue_lock);
  Request *request = queued ? NULL : new_request(url, NULL);
  if (!request) return;
  copy_text(request->badge, sizeof(request->badge), name);
  queue_request(request);
}

static void *network_thread(void *argument) {
  (void)argument;
  pthr_pin_bg_core();
  SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
  const bool online = drastic_http_open();
  for (;;) {
    pthread_mutex_lock(&g_queue_lock);
    while (!g_queue && !__atomic_load_n(&g_stopping, __ATOMIC_ACQUIRE))
      pthread_cond_wait(&g_queue_wake, &g_queue_lock);
    Request *request = g_queue;
    if (request) {
      g_queue = request->next;
      if (!g_queue) g_queue_end = &g_queue;
    }
    pthread_mutex_unlock(&g_queue_lock);
    if (!request) break;
    if (request->callback) run_request(request);
    else load_badge(request);
    free_request(request);
  }
  if (online) drastic_http_close();
  return NULL;
}

/* Pop-ups */

static void add_popup(const char *heading, const char *title, const char *text,
                      const char *badge_prefix, const char *badge_name,
                      const char *badge_url) {
  if (!g_show_popups) return;
  pthread_mutex_lock(&g_popup_lock);
  Popup *popup = NULL;
  if (g_popup_count < POPUP_LIMIT) {
    popup = &g_popups[(g_popup_first + g_popup_count++) % POPUP_LIMIT];
    copy_text(popup->heading, sizeof(popup->heading), heading);
    copy_text(popup->title, sizeof(popup->title), title);
    copy_text(popup->text, sizeof(popup->text), text);
    name_badge(&popup->badge, badge_prefix, badge_name);
    __atomic_store_n(&g_popup_visible, true, __ATOMIC_RELEASE);
  }
  pthread_mutex_unlock(&g_popup_lock);
  if (popup) request_badge(&popup->badge, badge_url);
}

static void add_game_popup(const char *title, const char *text) {
  const rc_client_game_t *game = rc_client_get_game_info(g_client);
  add_popup("", title, text, "game_", game ? game->badge_name : NULL,
            game ? game->badge_url : NULL);
}

static void set_indicator(Indicator *indicator,
                          const rc_client_achievement_t *achievement) {
  if (indicator->id != achievement->id)
    name_badge(&indicator->badge, "", achievement->badge_name);
  indicator->id = achievement->id;
  copy_text(indicator->title, sizeof(indicator->title), achievement->title);
  copy_text(indicator->progress, sizeof(indicator->progress),
            achievement->measured_progress);
  g_popup_changed = true;
  __atomic_store_n(&g_popup_visible, true, __ATOMIC_RELEASE);
}

static void show_progress(const rc_client_achievement_t *achievement) {
  if (!g_show_indicators) return;
  const bool update = g_progress.id == achievement->id;
  pthread_mutex_lock(&g_popup_lock);
  set_indicator(&g_progress, achievement);
  pthread_mutex_unlock(&g_popup_lock);
  if (!update) request_badge(&g_progress.badge, achievement->badge_url);
}

static void hide_progress(void) {
  pthread_mutex_lock(&g_popup_lock);
  g_progress.id = 0;
  g_popup_changed = true;
  pthread_mutex_unlock(&g_popup_lock);
}

static void hide_challenge(uint32_t id) {
  pthread_mutex_lock(&g_popup_lock);
  for (int index = 0; index < g_challenge_count; index++) {
    if (g_challenges[index].id != id) continue;
    memmove(&g_challenges[index], &g_challenges[index + 1],
            (size_t)(--g_challenge_count - index) * sizeof(*g_challenges));
    g_popup_changed = true;
    break;
  }
  pthread_mutex_unlock(&g_popup_lock);
}

static void show_challenge(const rc_client_achievement_t *achievement) {
  if (!g_show_indicators) return;
  hide_challenge(achievement->id);
  if (g_challenge_count == CHALLENGE_LIMIT) return;
  Indicator *indicator = &g_challenges[g_challenge_count];
  pthread_mutex_lock(&g_popup_lock);
  indicator->id = 0;
  set_indicator(indicator, achievement);
  g_challenge_count++;
  pthread_mutex_unlock(&g_popup_lock);
  request_badge(&indicator->badge, achievement->badge_url);
}

static void add_unlock_popup(const rc_client_achievement_t *achievement) {
  char heading[64] = "RetroAchievements";
  if (achievement->id < WARNING_ID)
    snprintf(heading, sizeof(heading), "Achievement unlocked  ·  %u point%s",
             achievement->points, achievement->points == 1 ? "" : "s");
  add_popup(heading, achievement->title, achievement->description, "",
            achievement->badge_name, achievement->badge_url);
}

static void add_completed_popup(const char *title) {
  rc_client_user_game_summary_t summary;
  rc_client_get_user_game_summary(g_client, &summary);
  char heading[160], text[96];
  snprintf(heading, sizeof(heading), "Completed %s", title);
  snprintf(text, sizeof(text), "%u achievements, %u points",
           summary.num_unlocked_achievements, summary.points_unlocked);
  add_game_popup(heading, text);
}

static void add_leaderboard_popup(const rc_client_leaderboard_t *leaderboard) {
  static const char *const names[] = {"time", "score", "value"};
  const unsigned format = leaderboard->format < 3 ? leaderboard->format : 2;
  char text[128];
  snprintf(text, sizeof(text), "Your %s: %s (not sent in Casual mode)",
           names[format],
           leaderboard->tracker_value ? leaderboard->tracker_value : "");
  add_game_popup(leaderboard->title, text);
}

static void handle_event(const rc_client_event_t *event, rc_client_t *client) {
  (void)client;
  switch (event->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
      add_unlock_popup(event->achievement);
      break;
    case RC_CLIENT_EVENT_GAME_COMPLETED: {
      const rc_client_game_t *game = rc_client_get_game_info(g_client);
      add_completed_popup(game->title);
      break;
    }
    case RC_CLIENT_EVENT_SUBSET_COMPLETED:
      add_completed_popup(event->subset->title);
      break;
    case RC_CLIENT_EVENT_LEADERBOARD_STARTED:
      add_game_popup(event->leaderboard->title, "Leaderboard attempt started.");
      break;
    case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
      add_game_popup(event->leaderboard->title, "Leaderboard attempt failed.");
      break;
    case RC_CLIENT_EVENT_LEADERBOARD_SUBMITTED:
      add_leaderboard_popup(event->leaderboard);
      break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
      show_challenge(event->achievement);
      break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
      hide_challenge(event->achievement->id);
      break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
      show_progress(event->achievement);
      break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE:
      hide_progress();
      break;
    case RC_CLIENT_EVENT_SERVER_ERROR:
      add_game_popup("RetroAchievements server error",
                     event->server_error->error_message);
      break;
    case RC_CLIENT_EVENT_DISCONNECTED:
      add_game_popup("Achievements disconnected",
                     "An unlock could not be sent. It is tried again until the "
                     "game is closed.");
      break;
    case RC_CLIENT_EVENT_RECONNECTED:
      add_game_popup("Achievements reconnected",
                     "All pending unlocks have been sent.");
      break;
    default:
      break;
  }
}

unsigned drastic_cheevos_popup_version(void) {
  if (!__atomic_load_n(&g_popup_visible, __ATOMIC_ACQUIRE)) return 0;
  const uint64_t now = now_ms();
  pthread_mutex_lock(&g_popup_lock);
  if (g_popup_count) {
    if (!g_popup_until) {
      g_popup_until = now + POPUP_MS;
      g_popup_changed = true;
    } else if (now >= g_popup_until) {
      g_popup_first = (g_popup_first + 1) % POPUP_LIMIT;
      g_popup_count--;
      g_popup_until = g_popup_count ? now + POPUP_MS : 0;
      g_popup_changed = true;
    }
  }
  const bool visible = g_popup_count || g_progress.id || g_challenge_count;
  if (!visible) __atomic_store_n(&g_popup_visible, false, __ATOMIC_RELEASE);
  /* A progress can change with every frame. */
  if (g_popup_changed && now >= g_redraw_at) {
    g_popup_changed = false;
    g_redraw_at = now + REDRAW_MS;
    if (!++g_popup_version) g_popup_version = 1;
  }
  const unsigned version = visible ? g_popup_version : 0;
  pthread_mutex_unlock(&g_popup_lock);
  return version;
}

static const uint32_t COLOR_BACKGROUND = 0xf20c1422u;
static const uint32_t COLOR_ACCENT = 0xff63c7ffu;
static const uint32_t COLOR_TEXT = 0xfff2f7fbu;
static const uint32_t COLOR_MUTED = 0xffa9bfd0u;
static const uint32_t COLOR_NO_BADGE = 0xff234f70u;

static void draw_badge(const Badge *badge, int x, int y, int size) {
  if (!badge->ready) {
    overlay_fill_round_rect(x, y, size, size, 6, COLOR_NO_BADGE);
    return;
  }
  for (int row = 0; row < size; row++)
    for (int column = 0; column < size; column++)
      overlay_fill_rect(x + column, y + row, 1, 1,
                        badge->pixels[row * BADGE_SIZE / size * BADGE_SIZE +
                                      column * BADGE_SIZE / size]);
}

static void draw_popup(const Popup *popup) {
  enum { MARGIN = 18, WIDTH = 500, PADDING = 12 };
  const bool pictured = popup->badge.name[0] != '\0';
  const int left = MARGIN + PADDING + (pictured ? BADGE_SIZE + 14 : 6);
  const int width = MARGIN + WIDTH - PADDING - left;
  const int small_height = overlay_text_height(OVERLAY_TEXT_SMALL);
  const int lines = !popup->text[0] ? 0 :
      overlay_text_width(OVERLAY_TEXT_SMALL, popup->text) > width ? 2 : 1;
  const int content = (popup->heading[0] ? small_height : 0) +
                      overlay_text_height(OVERLAY_TEXT_BODY) +
                      lines * small_height;
  const int inside = pictured && content < BADGE_SIZE ? BADGE_SIZE : content;

  overlay_fill_round_rect(MARGIN, MARGIN, WIDTH, inside + 2 * PADDING, 10,
                          COLOR_BACKGROUND);
  if (pictured)
    draw_badge(&popup->badge, MARGIN + PADDING,
               MARGIN + PADDING + (inside - BADGE_SIZE) / 2, BADGE_SIZE);
  int y = MARGIN + PADDING + (inside - content) / 2;
  if (popup->heading[0]) {
    overlay_draw_text_clipped(left, y, width, OVERLAY_TEXT_SMALL, COLOR_ACCENT,
                              popup->heading);
    y += small_height;
  }
  overlay_draw_text_clipped(left, y, width, OVERLAY_TEXT_BODY, COLOR_TEXT,
                            popup->title);
  overlay_draw_wrapped(left, y + overlay_text_height(OVERLAY_TEXT_BODY), width,
                       lines, OVERLAY_TEXT_SMALL, COLOR_MUTED, popup->text);
}

/* Returns where the one above it ends. */
static int draw_indicator(const Indicator *indicator, int bottom) {
  enum { HEIGHT = 44, BADGE = 32, PADDING = 6, TITLE_WIDTH = 320, GAP = 8 };
  int title_width = overlay_text_width(OVERLAY_TEXT_SMALL, indicator->title);
  if (title_width > TITLE_WIDTH) title_width = TITLE_WIDTH;
  const int progress_width =
      overlay_text_width(OVERLAY_TEXT_SMALL, indicator->progress);
  const int width = PADDING + BADGE + 10 + title_width +
                    (progress_width ? 14 + progress_width : 0) + 16;
  const int right = overlay_width() - 18;
  const int x = right - width;
  const int y = bottom - HEIGHT;
  const int text_y = y + (HEIGHT - overlay_text_height(OVERLAY_TEXT_SMALL)) / 2;
  overlay_fill_round_rect(x, y, width, HEIGHT, 10, COLOR_BACKGROUND);
  draw_badge(&indicator->badge, x + PADDING, y + PADDING, BADGE);
  overlay_draw_text_clipped(x + PADDING + BADGE + 10, text_y, title_width,
                            OVERLAY_TEXT_SMALL, COLOR_TEXT, indicator->title);
  overlay_draw_text_right(right - 16, text_y, OVERLAY_TEXT_SMALL, COLOR_ACCENT,
                          indicator->progress);
  return y - GAP;
}

void drastic_cheevos_draw_popups(void) {
  pthread_mutex_lock(&g_popup_lock);
  if (g_popup_count) draw_popup(&g_popups[g_popup_first]);
  int bottom = overlay_height() - 18;
  if (g_progress.id) bottom = draw_indicator(&g_progress, bottom);
  for (int index = 0; index < g_challenge_count; index++)
    bottom = draw_indicator(&g_challenges[index], bottom);
  pthread_mutex_unlock(&g_popup_lock);
}

/* The game */

static uint32_t read_memory(uint32_t address, uint8_t *buffer, uint32_t count,
                            rc_client_t *client) {
  (void)client;
  const uint8_t *memory = __atomic_load_n(&g_main_ram, __ATOMIC_ACQUIRE);
  uint32_t size = MAIN_RAM_SIZE;
  if (address >= DTCM_ADDRESS) {
    memory = __atomic_load_n(&g_dtcm, __ATOMIC_ACQUIRE);
    address -= DTCM_ADDRESS;
    size = DTCM_SIZE;
  }
  if (!memory || address >= size || count > size - address) return 0;
  memcpy(buffer, memory + address, count);
  return count;
}

static void game_loaded(int result, const char *error, rc_client_t *client,
                        void *userdata) {
  (void)userdata;
  if (result == RC_NO_GAME_LOADED) {
    add_popup("", "RetroAchievements",
              "This copy of the game is not known to RetroAchievements.", "",
              NULL, NULL);
    return;
  }
  if (result != RC_OK) {
    add_popup("", "Achievements could not be loaded", error, "", NULL, NULL);
    return;
  }
  __atomic_store_n(&g_loaded, true, __ATOMIC_RELEASE);
  const rc_client_game_t *game = rc_client_get_game_info(client);
  rc_client_user_game_summary_t summary;
  rc_client_get_user_game_summary(client, &summary);
  char text[192] = "This game has no achievements.";
  if (summary.num_core_achievements)
    snprintf(text, sizeof(text),
             "You have unlocked %u of %u achievements and earned %u of %u "
             "points.",
             summary.num_unlocked_achievements, summary.num_core_achievements,
             summary.points_unlocked, summary.points_core);
  add_game_popup(game->title, text);
}

static void signed_in(int result, const char *error, rc_client_t *client,
                      void *userdata) {
  (void)userdata;
  if (result == RC_OK) {
    rc_client_begin_identify_and_load_game(client, RC_CONSOLE_NINTENDO_DS,
                                           g_rom_path, NULL, 0, game_loaded,
                                           NULL);
    return;
  }
  const bool rejected = result == RC_INVALID_CREDENTIALS ||
                        result == RC_EXPIRED_TOKEN ||
                        result == RC_ACCESS_DENIED;
  add_popup("", "RetroAchievements sign-in failed",
            rejected ? "Sign in again from the launcher." : error, "", NULL,
            NULL);
}

void drastic_cheevos_init(const DrasticRuntimeConfig *config,
                          const char *rom_path) {
  const char *name = strrchr(rom_path, '/');
  copy_text(g_rom_name, sizeof(g_rom_name), name ? name + 1 : rom_path);
  char *extension = strrchr(g_rom_name, '.');
  const bool archive = extension && !strcasecmp(extension, ".rar");
  if (extension) *extension = '\0';

  const char *user = prefs_get_string("Achievements/Username", "");
  const char *token = prefs_get_string("Achievements/Token", "");
  if (!config->achievements || !*user || !*token) return;
  g_show_popups = config->achievement_popups;
  g_show_indicators = config->achievement_indicators;
  if (archive) {
    add_popup("", "RetroAchievements",
              "Games in RAR archives have no achievements. Unpack the game or "
              "use a ZIP archive.", "", NULL, NULL);
    return;
  }
  copy_text(g_rom_path, sizeof(g_rom_path), rom_path);

  rc_client_t *client = rc_client_create(read_memory, server_call);
  if (!client) return;
  char clause[64];
  rc_client_get_user_agent_clause(client, clause, sizeof(clause));
  snprintf(g_user_agent, sizeof(g_user_agent), "DrasticDS_nx/%s %s",
           DRASTIC_NX_VERSION, clause);
  rc_client_set_event_handler(client, handle_event);
  rc_client_set_hardcore_enabled(client, 0);
  rc_client_set_encore_mode_enabled(client, config->achievement_encore);
  /* Has no function of its own. Attempts are only shown: rc_client does not
   * send scores in Casual mode. */
  client->state.allow_leaderboards_in_softcore =
      config->achievement_leaderboards != 0;
  /* The game's memory is only read by drastic_cheevos_frame() and _idle(). */
  rc_client_set_allow_background_memory_reads(client, 0);
  g_client = client;
  rc_client_begin_login_with_token(client, user, token, signed_in, NULL);

  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, 512 * 1024);
  if (pthread_create(&g_thread, &attributes, network_thread, NULL) != 0) {
    g_client = NULL;
    rc_client_destroy(client);
  }
  pthread_attr_destroy(&attributes);
}

static void clear_pending(void) {
  free(g_pending.progress);
  memset(&g_pending, 0, sizeof(g_pending));
}

void drastic_cheevos_shutdown(void) {
  if (!g_client) return;
  pthread_mutex_lock(&g_queue_lock);
  g_stop_deadline = now_ms() + UNSENT_UNLOCK_MS;
  __atomic_store_n(&g_stopping, true, __ATOMIC_RELEASE);
  pthread_cond_signal(&g_queue_wake);
  pthread_mutex_unlock(&g_queue_lock);
  pthread_join(g_thread, NULL);
  __atomic_store_n(&g_loaded, false, __ATOMIC_RELEASE);
  clear_pending();
  rc_client_destroy(g_client);
  g_client = NULL;
}

void drastic_cheevos_set_memory(const void *main_ram, const void *dtcm) {
  __atomic_store_n(&g_dtcm, (const uint8_t *)dtcm, __ATOMIC_RELEASE);
  __atomic_store_n(&g_main_ram, (const uint8_t *)main_ram, __ATOMIC_RELEASE);
}

static void apply_pending(void) {
  if (g_pending.kind == PENDING_RESET) {
    rc_client_reset(g_client);
  } else if (g_pending.kind == PENDING_STATE &&
             (!g_pending.progress ||
              rc_client_deserialize_progress_sized(
                  g_client, g_pending.progress, g_pending.size) != RC_OK)) {
    rc_client_deserialize_progress(g_client, NULL);
  }
  clear_pending();
}

/* Until the game is loaded there is nothing to miss, and the network thread
 * can have the lock for as long as it takes to read the game's data. */
static bool lock_client(void) {
  if (!g_client || !__atomic_load_n(&g_main_ram, __ATOMIC_ACQUIRE))
    return false;
  if (!__atomic_load_n(&g_loaded, __ATOMIC_ACQUIRE))
    return pthread_mutex_trylock(&g_client_lock) == 0;
  pthread_mutex_lock(&g_client_lock);
  return true;
}

void drastic_cheevos_frame(void) {
  if (!lock_client()) return;
  if (g_pending.kind == PENDING_NONE || !--g_pending.frames) {
    apply_pending();
    rc_client_do_frame(g_client);
  }
  pthread_mutex_unlock(&g_client_lock);
}

void drastic_cheevos_idle(void) {
  if (!lock_client()) return;
  rc_client_idle(g_client);
  pthread_mutex_unlock(&g_client_lock);
}

static void set_pending(int kind, uint8_t *progress, size_t size) {
  pthread_mutex_lock(&g_client_lock);
  clear_pending();
  g_pending.kind = kind;
  g_pending.frames = 2;
  g_pending.progress = progress;
  g_pending.size = size;
  pthread_mutex_unlock(&g_client_lock);
}

void drastic_cheevos_reset(void) {
  if (drastic_cheevos_available()) set_pending(PENDING_RESET, NULL, 0);
}

static void state_path(int slot, const char *extension, char *path,
                       size_t size) {
  snprintf(path, size, SAVESTATES_DIR "/%s_%d.%s", g_rom_name, slot, extension);
}

/* The core's own file, which tells whether the progress belongs to it. */
static bool state_header(int slot, ProgressHeader *header) {
  char path[512];
  struct stat status;
  state_path(slot, "dss", path, sizeof(path));
  if (stat(path, &status) != 0) return false;
  memset(header, 0, sizeof(*header));
  memcpy(header->magic, progress_magic, sizeof(header->magic));
  header->state_size = (uint64_t)status.st_size;
  header->state_time = (int64_t)status.st_mtime;
  return true;
}

void drastic_cheevos_state_saved(int slot) {
  char path[512];
  state_path(slot, "cheevos", path, sizeof(path));
  remove(path);
  ProgressHeader header;
  if (!drastic_cheevos_available() || !state_header(slot, &header)) return;

  pthread_mutex_lock(&g_client_lock);
  apply_pending();
  header.size = rc_client_progress_size(g_client);
  uint8_t *progress = header.size ? malloc(header.size) : NULL;
  const bool valid = progress &&
      rc_client_serialize_progress_sized(g_client, progress, header.size) ==
          RC_OK;
  pthread_mutex_unlock(&g_client_lock);

  FILE *file = valid ? fopen(path, "wb") : NULL;
  if (file) {
    bool written = fwrite(&header, sizeof(header), 1, file) == 1 &&
                   fwrite(progress, header.size, 1, file) == 1;
    if (fclose(file) != 0) written = false;
    if (!written) remove(path);
  }
  free(progress);
}

void drastic_cheevos_state_loaded(int slot) {
  ProgressHeader state, header;
  if (!drastic_cheevos_available() || !state_header(slot, &state)) return;
  char path[512];
  state_path(slot, "cheevos", path, sizeof(path));
  struct stat status;
  uint8_t *progress = NULL;
  FILE *file = fopen(path, "rb");
  if (file && fread(&header, sizeof(header), 1, file) == 1 &&
      stat(path, &status) == 0) {
    state.size = header.size;
    if (!memcmp(&header, &state, sizeof(header)) &&
        (uint64_t)status.st_size == sizeof(header) + header.size)
      progress = malloc(header.size);
    if (progress && fread(progress, header.size, 1, file) != 1) {
      free(progress);
      progress = NULL;
    }
  }
  if (file) fclose(file);
  set_pending(PENDING_STATE, progress, progress ? header.size : 0);
}

/* The quick menu */

bool drastic_cheevos_available(void) {
  return __atomic_load_n(&g_loaded, __ATOMIC_ACQUIRE);
}

DrasticCheevoList *drastic_cheevos_list(void) {
  if (!drastic_cheevos_available()) return NULL;
  pthread_mutex_lock(&g_client_lock);
  rc_client_achievement_list_t *source = rc_client_create_achievement_list(
      g_client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE,
      RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
  size_t total = 0;
  for (uint32_t index = 0; index < source->num_buckets; index++)
    total += source->buckets[index].num_achievements;
  DrasticCheevoList *list =
      calloc(1, sizeof(*list) + total * sizeof(*list->cheevos));
  if (list) {
    const rc_client_user_t *user = rc_client_get_user_info(g_client);
    copy_text(list->player, sizeof(list->player), user->display_name);
    list->player_points = user->score_softcore;
    for (uint32_t index = 0; index < source->num_buckets; index++) {
      const rc_client_achievement_bucket_t *bucket = &source->buckets[index];
      for (uint32_t item = 0; item < bucket->num_achievements; item++) {
        const rc_client_achievement_t *achievement = bucket->achievements[item];
        if (achievement->id >= WARNING_ID) continue;
        DrasticCheevo *cheevo = &list->cheevos[list->count++];
        copy_text(cheevo->title, sizeof(cheevo->title), achievement->title);
        copy_text(cheevo->description, sizeof(cheevo->description),
                  achievement->description);
        copy_text(cheevo->progress, sizeof(cheevo->progress),
                  achievement->measured_progress);
        cheevo->points = achievement->points;
        cheevo->unlocked =
            achievement->unlocked != RC_CLIENT_ACHIEVEMENT_UNLOCKED_NONE;
        list->points += achievement->points;
        if (!cheevo->unlocked) continue;
        list->unlocked++;
        list->points_unlocked += achievement->points;
      }
    }
  }
  rc_client_destroy_achievement_list(source);
  pthread_mutex_unlock(&g_client_lock);
  return list;
}
