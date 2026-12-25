/* error.c -- error handler
 *
 * Copyright (C) 2021 fgsfds, Andy Nguyen
 *
 * This software may be modified and distributed under the terms
 * of the MIT license.  See the LICENSE file for details.
 */

#include <switch.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "util.h"
#include "error.h"

static int g_graphics_active;

void fatal_error_set_graphics_active(int active) {
  g_graphics_active = active != 0;
}

void fatal_error(const char *fmt, ...) {
  // Format once before switching the display over to the console.
  char msg[1024];
  va_list list;
  va_start(list, fmt);
  vsnprintf(msg, sizeof(msg), fmt, list);
  va_end(list);

  /* consoleInit reclaims VI/framebuffer state and cannot safely run after a
   * renderer owns the display: the system shows the message then. */
  if (g_graphics_active) {
    ErrorApplicationConfig config;
    if (R_SUCCEEDED(errorApplicationCreate(&config, msg, NULL)))
      errorApplicationShow(&config);
    svcExitProcess();
  }

  PadState pad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad);

  consoleInit(NULL);

  printf("DrasticDS_nx - fatal error\n\n%s", msg);

  printf("\n\nPress A to exit.");

  consoleUpdate(NULL);

  while (appletMainLoop()) {
    padUpdate(&pad);
    const u64 keys = padGetButtonsDown(&pad);
    if (keys & HidNpadButton_A) break;
  }

  consoleExit(NULL);
  /* Not back to hbloader: it would take the code away from the threads that
     still run. */
  svcExitProcess();
}
