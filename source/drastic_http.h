#ifndef DRASTIC_NX_HTTP_H
#define DRASTIC_NX_HTTP_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  int status;  /* the HTTP status, or 0 when no answer arrived */
  char *body;  /* 0-terminated, or why no answer arrived. free() it. */
  size_t size;
} DrasticHttpResponse;

/* HTTPS requests, all from one thread. */
bool drastic_http_open(void);
void drastic_http_close(void);

/* A GET without post_data. Waits for the answer, or until cancelled() is true. */
void drastic_http_request(const char *url, const char *post_data,
                          const char *user_agent, bool (*cancelled)(void),
                          DrasticHttpResponse *response);

#endif
