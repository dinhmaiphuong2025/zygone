/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ZG_TILT_H
#define ZG_TILT_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* Which way up the phone is held, from its accelerometer. */

#define TILT_NEAR 22.5         /* degrees: between two quarters it stays */
#define TILT_HOLD_NS 300000000 /* and a quarter has to last this long */

struct tilt {
  int quarter; /* the one it is near, in degrees */
  int64_t since;
};

/* The turn that CONTROL_TURN takes for a reading in m/s2, once it lasts, else
 * -1. Lying on a table, no way is up. */
static inline int tilt_turn(struct tilt *t, double x, double y, double z,
                            int64_t ns) {
  const double angle = atan2(x, y) * 180 / M_PI,
               quarter = round(angle / 90) * 90;
  const bool near =
      hypot(x, y) >= fabs(z) / 2 && fabs(angle - quarter) <= TILT_NEAR;
  const int now = near ? ((int)quarter + 360) % 360 : -1;
  if (now != t->quarter || !t->since) {
    t->quarter = now;
    t->since = ns;
  }
  return ns - t->since >= TILT_HOLD_NS ? now : -1;
}

/* Both are called on a thread of tilt.c's own. */
struct tilt_events {
  bool (*service)(void *data);          /* the sensor service is there */
  void (*turned)(void *data, int turn); /* each new turn, while on */
  void *data;
};
/* False when there is no thread for it. */
bool tilt_follow(bool on, struct tilt_events events);

#endif
