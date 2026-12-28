/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* What auto-rotate makes of the accelerometer: no flicker between two ways up,
 * and nothing from a phone that lies on a table. */
#include "../src/server/tilt.h"

#include <stdio.h>

static struct tilt tilt;
static int64_t clock_ns = 1;

/* A second held at degrees, with the screen leaning back from upright. */
static int held(double degrees, double lean) {
  int last = -1;
  for (int i = 0; i < 5; i++, clock_ns += 200000000) {
    const double up = 9.81 * cos(lean * M_PI / 180);
    last = tilt_turn(&tilt, up * sin(degrees * M_PI / 180),
                     up * cos(degrees * M_PI / 180),
                     9.81 * sin(lean * M_PI / 180), clock_ns);
  }
  return last;
}

static int failed;
static void expect(const char *what, int got, int want) {
  if (got != want)
    printf("%s: %d, not %d\n", what, got, want), failed = 1;
}

int main(void) {
  expect("upright", held(0, 20), 0);
  expect("turned left", held(90, 20), 90);
  expect("upside down", held(180, 0), 180);
  expect("turned right", held(-90, 45), 270);
  expect("a little off", held(-70, 45), 270);
  expect("between two", held(45, 0), -1);
  expect("on a table", held(90, 85), -1);
  expect("picked up again", held(0, 60), 0);
  /* Through a quarter in less than it has to last. */
  expect("one reading of another", tilt_turn(&tilt, 9.81, 0, 0, clock_ns), -1);
  clock_ns += 200000000;
  expect("and the next", tilt_turn(&tilt, 9.81, 0, 0, clock_ns), -1);
  clock_ns += 200000000;
  expect("until it lasts", tilt_turn(&tilt, 9.81, 0, 0, clock_ns), 90);
  return failed;
}
