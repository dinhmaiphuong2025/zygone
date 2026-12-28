/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Follows the phone as it is turned. Android's own rotation stays held: only
 * the sensor is read, five times a second. In a takeover the sensor service is
 * the one that takeover.c starts. */
#include "tilt.h"

#include <android/log.h>
#include <android/looper.h>
#include <android/sensor.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <unistd.h>

#define PERIOD_US 200000
/* Android 12 and later ask the package manager, gone in a takeover, about
 * every name but one that begins like this, and wait 5 seconds for it. */
#define NAME "android.frameworks.sensorservice@1.0::ISensorManager"

static atomic_bool wanted;
static ALooper *looper;
static struct tilt_events ask;

/* Until nobody wants it, or the sensor service ends with Android's UI. */
static void watch(void) {
  ASensorManager *manager = ASensorManager_getInstanceForPackage(NAME);
  const ASensor *sensor =
      manager
          ? ASensorManager_getDefaultSensor(manager, ASENSOR_TYPE_ACCELEROMETER)
          : NULL;
  ASensorEventQueue *queue =
      sensor ? ASensorManager_createEventQueue(manager, looper, 1, NULL, NULL)
             : NULL;
  struct tilt tilt = {0};
  int told = -1, events = 0;
  if (!queue || ASensorEventQueue_enableSensor(queue, sensor) < 0) {
    __android_log_print(ANDROID_LOG_ERROR, "zygone",
                        "no accelerometer: the picture does not turn itself");
    events = ALOOPER_EVENT_ERROR;
  } else {
    ASensorEventQueue_setEventRate(queue, sensor, PERIOD_US);
  }
  while (wanted && !(events & (ALOOPER_EVENT_HANGUP | ALOOPER_EVENT_ERROR))) {
    ASensorEvent event;
    ALooper_pollOnce(-1, NULL, &events, NULL);
    while (ASensorEventQueue_getEvents(queue, &event, 1) > 0) {
      const int turn =
          tilt_turn(&tilt, event.acceleration.x, event.acceleration.y,
                    event.acceleration.z, event.timestamp);
      if (turn >= 0 && turn != told)
        ask.turned(ask.data, told = turn);
    }
  }
  /* Which switches the sensor off too: when the service has ended, sensor
   * points at nothing any more. */
  if (queue)
    ASensorManager_destroyEventQueue(manager, queue);
}

static void *follow(void *ready) {
  looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  sem_post(ready);
  for (;;) {
    if (!wanted) {
      ALooper_pollOnce(-1, NULL, NULL, NULL);
      continue;
    }
    /* Asked first: the NDK waits for the service, and after some minutes
     * without one it ends the whole process, and the desktop with it. */
    if (ask.service(ask.data))
      watch();
    if (wanted)
      sleep(1); /* the service is gone, or has nothing: not in a busy loop */
  }
  return NULL;
}

bool tilt_follow(bool on, struct tilt_events events) {
  if (wanted == on)
    return true;
  if (!looper) {
    sem_t ready;
    pthread_t thread;
    ask = events;
    if (sem_init(&ready, 0, 0) < 0 ||
        pthread_create(&thread, NULL, follow, &ready) != 0)
      return false;
    pthread_detach(thread);
    sem_wait(&ready);
    sem_destroy(&ready);
  }
  wanted = on;
  ALooper_wake(looper);
  return true;
}
