/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* The server inside app_process: draws into a SurfaceFlinger layer that
 * Screen.java made. */
#include "../include/control.h"
#include "layer.h"
#include "server.h"
#include "speaker.h"

#include <android/choreographer.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_window_jni.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "zygone", __VA_ARGS__)

void server_log(const char *format, ...) {
  va_list args;
  va_start(args, format);
  __android_log_vprint(ANDROID_LOG_INFO, "zygone", format, args);
  va_end(args);
}

struct screen {
  struct panel panel; /* first, so a panel is a screen */
  ANativeWindow *window;
  struct server *server;
  int control_fd;
  JNIEnv *env;
  jclass java;
  jmethodID show, hide, power, pin, touched, brightness;
  int clip_fd;
  uint8_t clip_hdr[4];
  size_t clip_hdr_used;
  uint8_t *clip_msg;
  size_t clip_msg_size, clip_msg_used;
  bool clipboard_on;
  long long active_at, touched_at; /* ms */
};

static uint32_t *lock(struct panel *panel, struct rect *damage, int *stride) {
  struct screen *screen = (struct screen *)panel;
  const int top = panel->top;
  ANativeWindow_Buffer buffer;
  /* Waits for a free buffer, so this also keeps us at the panel's pace.
   * All of it is drawn again: else Android copies the rest from the picture
   * before, and on the Galaxy M14 that costs 22 ms where drawing costs 2. */
  const int error = ANativeWindow_lock(screen->window, &buffer, NULL);
  if (error || buffer.width != panel->width ||
      buffer.height != panel->height + top) {
    LOGE("cannot draw: error %d, buffer %dx%d", error, buffer.width,
         buffer.height);
    return NULL;
  }
  uint32_t *pixels = buffer.bits;
  for (int y = 0; y < top; y++) /* next to the camera it stays black */
    for (int x = 0; x < buffer.width; x++)
      pixels[(size_t)y * (size_t)buffer.stride + (size_t)x] = 0xff000000u;
  *damage = (struct rect){0, 0, panel->width, panel->height};
  *stride = buffer.stride;
  return pixels + (size_t)top * (size_t)buffer.stride;
}

static void post(struct panel *panel) {
  ANativeWindow_unlockAndPost(((struct screen *)panel)->window);
}

/* Never waits: zygone may be waiting for us to read, and with both waiting
 * nobody would hear Volume Down or `zygone stop` again. The kernel holds some
 * 200 KB, 270 messages. While zygone is busy ACTIVE gets a little of that, and
 * a guest that floods us with settings a third, so that the picture and "Back
 * to Android", which come once, always find room. */
static bool tell(const struct screen *screen, struct screen_message message) {
  const int most = message.type == SCREEN_ACTIVE    ? 16384
                   : message.type == SCREEN_SETTING ? 65536
                                                    : INT_MAX;
  int waiting = 0;
  if (ioctl(screen->control_fd, TIOCOUTQ, &waiting) == 0 && waiting > most)
    return false;
  return send(screen->control_fd, &message, sizeof(message),
              MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)sizeof(message);
}

static void picture(void *data) {
  const struct screen *screen = data;
  if (!tell(screen, (struct screen_message){.type = SCREEN_PICTURE}))
    server_stop(screen->server);
}

static void gpu_user(void *data, int pid) {
  tell(data, (struct screen_message){.type = SCREEN_GPU, .pid = pid});
}

/* Sets the panel's brightness in percent, or with 0 only reads it, and tells
 * the menu. Java answers 0 when it cannot, and the visit goes on. */
static void brightness(struct screen *screen, int percent) {
  JNIEnv *env = screen->env;
  const jint now = (*env)->CallStaticIntMethod(env, screen->java,
                                               screen->brightness, percent);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    return;
  }
  server_brightness(screen->server, now);
}

/* zygone keeps it, as its commands would, and sends it back like those. */
static void setting(void *data, int kind, int value) {
  struct screen *screen = data;
  if (kind == CONTROL_BRIGHTNESS) { /* Android keeps it, or nobody needs to */
    brightness(screen, value);
    return;
  }
  tell(screen, (struct screen_message){
                   .type = SCREEN_SETTING, .setting = kind, .value = value});
}

static void leave(void *data) {
  tell(data, (struct screen_message){.type = SCREEN_LEAVE});
}

static void menu_screenshot(void *data) {
  tell(data, (struct screen_message){.type = SCREEN_TAKE_SHOT});
}

static long long now_ms(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * 1000LL + now.tv_nsec / 1000000;
}

/* zygone holds the GPU's clock up while these come. Android's own boosts never
 * see the guest. */
static void active(void *data, bool touch) {
  struct screen *screen = data;
  const long long now = now_ms();
  if (now - screen->active_at >= ACTIVE_MS) {
    screen->active_at = now;
    tell(screen, (struct screen_message){.type = SCREEN_ACTIVE});
  }
  if (touch && now - screen->touched_at >= ACTIVE_MS) {
    screen->touched_at = now;
    (*screen->env)
        ->CallStaticVoidMethod(screen->env, screen->java, screen->touched);
    if ((*screen->env)->ExceptionCheck(screen->env)) { /* Power catches all */
      (*screen->env)->ExceptionDescribe(screen->env);
      (*screen->env)->ExceptionClear(screen->env);
    }
  }
}

static void clip_close(struct screen *screen) {
  if (screen->clip_fd >= 0) {
    server_unwatch(screen->server, screen->clip_fd);
    close(screen->clip_fd);
    screen->clip_fd = -1;
  }
  screen->clip_hdr_used = 0;
  free(screen->clip_msg);
  screen->clip_msg = NULL;
  screen->clip_msg_size = 0;
  screen->clip_msg_used = 0;
}

/* The helper socket is nonblocking so the event loop can drain it; a text
 * frame is at most 256 KiB, so wait a little for room instead of dropping
 * the guest's copy. */
static bool clip_write_all(int fd, const uint8_t *bytes, size_t size) {
  size_t sent = 0;
  while (sent < size) {
    const ssize_t n = send(fd, bytes + sent, size - sent, MSG_NOSIGNAL);
    if (n > 0) {
      sent += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      struct pollfd out = {.fd = fd, .events = POLLOUT};
      if (poll(&out, 1, 1000) > 0)
        continue;
    }
    return false;
  }
  return true;
}

/* The guest copied text: send it to the helper, which sets Android's
 * clipboard. */
static void clipboard_to_host(void *data, const uint8_t *bytes, size_t size) {
  struct screen *screen = data;
  if (!screen->clipboard_on || screen->clip_fd < 0 || !bytes || !size ||
      size > ZG_CLIP_MAX)
    return;
  const uint8_t header[4] = {(uint8_t)(size >> 24), (uint8_t)(size >> 16),
                             (uint8_t)(size >> 8), (uint8_t)size};
  if (!clip_write_all(screen->clip_fd, header, sizeof(header)) ||
      !clip_write_all(screen->clip_fd, bytes, size))
    server_log("clipboard: the helper did not take the copied text");
}

/* Android copied text, from the helper: four length bytes, then UTF-8. */
static void clipboard_readable(int fd, void *data) {
  struct screen *screen = data;
  for (;;) {
    if (screen->clip_hdr_used < sizeof(screen->clip_hdr)) {
      const ssize_t n = read(fd, screen->clip_hdr + screen->clip_hdr_used,
                             sizeof(screen->clip_hdr) - screen->clip_hdr_used);
      if (n > 0) {
        screen->clip_hdr_used += (size_t)n;
        if (screen->clip_hdr_used < sizeof(screen->clip_hdr))
          continue;
        const size_t length = ((size_t)screen->clip_hdr[0] << 24) |
                              ((size_t)screen->clip_hdr[1] << 16) |
                              ((size_t)screen->clip_hdr[2] << 8) |
                              screen->clip_hdr[3];
        if (!length || length > ZG_CLIP_MAX) {
          server_log("clipboard: the helper sent a bad frame");
          clip_close(screen);
          return;
        }
        screen->clip_msg = malloc(length);
        if (!screen->clip_msg) {
          clip_close(screen);
          return;
        }
        screen->clip_msg_size = length;
        screen->clip_msg_used = 0;
      } else if (n == 0) {
        clip_close(screen);
        return;
      } else if (errno == EINTR) {
        continue;
      } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
        clip_close(screen);
        return;
      } else {
        return;
      }
    }
    const ssize_t n = read(fd, screen->clip_msg + screen->clip_msg_used,
                           screen->clip_msg_size - screen->clip_msg_used);
    if (n > 0) {
      screen->clip_msg_used += (size_t)n;
      if (screen->clip_msg_used < screen->clip_msg_size)
        continue;
      server_clipboard_from_host(screen->server, screen->clip_msg,
                                 screen->clip_msg_size);
      free(screen->clip_msg);
      screen->clip_msg = NULL;
      screen->clip_msg_size = 0;
      screen->clip_msg_used = 0;
      screen->clip_hdr_used = 0;
      continue;
    }
    if (n == 0) {
      clip_close(screen);
      return;
    }
    if (errno == EINTR)
      continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) {
      clip_close(screen);
      return;
    }
    return;
  }
}

/* Calls one of Screen's static methods. Without it nobody could see the panel,
 * so a failure ends the visit. */
static void call(struct screen *screen, jmethodID method, jint value) {
  (*screen->env)
      ->CallStaticVoidMethod(screen->env, screen->java, method, value);
  if ((*screen->env)->ExceptionCheck(screen->env)) {
    (*screen->env)->ExceptionDescribe(screen->env);
    (*screen->env)->ExceptionClear(screen->env);
    server_stop(screen->server);
  }
}

/* One message of zygone's, false when none waits. */
static bool obey(int control_fd, struct screen *screen) {
  struct control_message message;
  struct iovec iov = {&message, sizeof(message)};
  union {
    char bytes[CMSG_SPACE(sizeof(int))];
    struct cmsghdr align;
  } ancillary;
  struct msghdr header = {.msg_iov = &iov,
                          .msg_iovlen = 1,
                          .msg_control = &ancillary,
                          .msg_controllen = sizeof(ancillary)};
  const ssize_t size =
      recvmsg(control_fd, &header, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
  if (size < 0 && (errno == EAGAIN || errno == EINTR))
    return false;
  if (size != (ssize_t)sizeof(message)) {
    server_stop(screen->server); /* zygone is gone */
    return false;
  }
  int fd = -1;
  const struct cmsghdr *extra = CMSG_FIRSTHDR(&header);
  if (extra && extra->cmsg_level == SOL_SOCKET &&
      extra->cmsg_type == SCM_RIGHTS)
    memcpy(&fd, CMSG_DATA(extra), sizeof(fd));
  switch (message.type) {
  case CONTROL_SHOW:
    if (fd >= 0 &&
        !server_add_touch(screen->server, fd, message.touch_max_x,
                          message.touch_max_y, message.touch_pressure))
      close(fd);
    call(screen, screen->show, message.backlight);
    brightness(screen, 0);
    server_show(screen->server);
    break;
  case CONTROL_DEVICE:
    if (fd >= 0 && message.pad.width > 0)
      server_add_pad(screen->server, fd, &message.pad);
    else if (fd >= 0 && message.pen.width > 0)
      server_add_pen(screen->server, fd, &message.pen);
    else if (fd >= 0)
      server_add_device(screen->server, fd, message.keyboard, message.mouse);
    break;
  case CONTROL_MOUSE:
    server_mouse_speed(screen->server, message.speed);
    break;
  case CONTROL_TOUCHPAD:
    server_touchpad(screen->server, message.touchpad != 0);
    break;
  case CONTROL_TURN:
    if (message.turn % 90 == 0 && message.turn >= 0 && message.turn < 360 &&
        message.turn != screen->panel.turn) {
      layer_view(&screen->panel, message.turn, screen->panel.zoom);
      server_resized(screen->server);
    }
    break;
  case CONTROL_ZOOM:
    if (message.zoom >= ZOOM_LEAST && message.zoom <= ZOOM_MOST &&
        message.zoom != screen->panel.zoom) {
      layer_view(&screen->panel, screen->panel.turn, message.zoom);
      server_resized(screen->server);
    }
    break;
  case CONTROL_BUTTON:
    server_menu_place(screen->server, message.button);
    break;
  case CONTROL_CUTOUT:
    if (screen->panel.camera > 0 &&
        (message.cutout != 0) != (screen->panel.top == 0)) {
      panel_camera(&screen->panel, message.cutout != 0);
      layer_view(&screen->panel, screen->panel.turn, screen->panel.zoom);
      server_resized(screen->server);
    }
    break;
  case CONTROL_VOLUME:
    server_volume(screen->server, message.louder > 0);
    break;
  case CONTROL_PIN:
    call(screen, screen->pin, message.pin);
    break;
  case CONTROL_GPU:
    if (fd >= 0)
      server_add_gpu(screen->server, message.pid, fd);
    break;
  case CONTROL_CLIENT:
    if (fd >= 0)
      server_add_client(screen->server, fd);
    else
      server_log("a client came without its connection");
    break;
  case CONTROL_SCREENSHOT: {
    const bool ok = fd >= 0 && server_screenshot(screen->server, fd);
    tell(screen, (struct screen_message){.type = SCREEN_SCREENSHOT,
                                         .pid = message.pid,
                                         .value = ok});
    break;
  }
  case CONTROL_CLIPBOARD_CLIENT:
    server_clipboard_peer(screen->server, fd);
    break;
  case CONTROL_CLIPBOARD: {
    const bool on = message.clipboard != 0;
    if (on != screen->clipboard_on) {
      screen->clipboard_on = on;
      server_clipboard(screen->server, on);
    }
    if (!on) {
      if (fd >= 0)
        close(fd);
      clip_close(screen);
    } else if (fd >= 0) {
      clip_close(screen);
      const int flags = fcntl(fd, F_GETFL);
      if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
      screen->clip_fd = fd;
      server_watch(screen->server, fd, clipboard_readable, screen);
    } else {
      server_log("clipboard: no helper connection");
    }
    break;
  }
  case CONTROL_EMPTY:
    server_empty_ms(screen->server, message.empty_ms);
    break;
  case CONTROL_HIDE:
    server_hide(screen->server);
    call(screen, screen->hide, 0);
    break;
  case CONTROL_SLEEP:
    server_sleep(screen->server);
    call(screen, screen->power, -1);
    break;
  case CONTROL_WAKE:
    call(screen, screen->power, message.backlight);
    server_show(screen->server);
    break;
  }
  return true;
}

/* All that waits. One each time round the loop, "hide" would come seconds late
 * behind the answers to a guest that turns the picture again and again. */
static void control(int control_fd, void *data) {
  for (int i = 0; i < 300 && obey(control_fd, data); i++) {
  }
}

/* Android tells a thread that has a looper when a refresh starts, and ours
 * has none: it waits for clients. So one thread only listens for that. */
static AChoreographer *choreographer;
static int vsync_write;

static void refreshed(int64_t time, void *data) {
  (void)time;
  (void)data;
  const char one = 1;
  /* A full pipe means the server has more of them waiting than it can use. */
  if (write(vsync_write, &one, 1) != 1 && errno != EAGAIN)
    LOGE("a refresh went unseen: %s", strerror(errno));
}

static void *listen_for_vsync(void *ready) {
  ALooper_prepare(0);
  choreographer = AChoreographer_getInstance();
  sem_post(ready);
  while (choreographer)
    ALooper_pollOnce(-1, NULL, NULL, NULL);
  return NULL;
}

/* Called from the server's thread: Android passes it on to the other one. */
static void vsync(struct panel *panel) {
  (void)panel;
  AChoreographer_postFrameCallback64(choreographer, refreshed, NULL);
}

static bool vsync_init(struct panel *panel) {
  int ends[2];
  sem_t ready;
  pthread_t thread;
  if (pipe2(ends, O_CLOEXEC | O_NONBLOCK) < 0 || sem_init(&ready, 0, 0) < 0)
    return false;
  panel->vsync_fd = ends[0];
  vsync_write = ends[1];
  if (pthread_create(&thread, NULL, listen_for_vsync, &ready) != 0)
    return false;
  pthread_detach(thread);
  sem_wait(&ready);
  sem_destroy(&ready);
  return choreographer != NULL;
}

JNIEXPORT jboolean JNICALL Java_zygone_Screen_serve(
    JNIEnv *env, jclass java, jobject surface, jint listen_fd, jint control_fd,
    jint width, jint height, jint hz, jint width_mm, jint height_mm,
    jint empty_ms, jint top, jint speaker_fd, jint turn, jint zoom,
    jint settings_fd, jint cutout) {
  struct stat gpu;
  struct screen screen = {
      .panel = {.glass = {width, height, width_mm, height_mm},
                .hz = hz,
                .camera = top,
                .gpu = stat("/dev/dri/renderD128", &gpu) == 0 ? gpu.st_rdev : 0,
                .lock = lock,
                .post = post,
                .vsync = vsync},
      .window = ANativeWindow_fromSurface(env, surface),
      .control_fd = control_fd,
      .env = env,
      .java = java,
      .show = (*env)->GetStaticMethodID(env, java, "show", "(I)V"),
      .hide = (*env)->GetStaticMethodID(env, java, "hide", "()V"),
      .power = (*env)->GetStaticMethodID(env, java, "power", "(I)V"),
      .pin = (*env)->GetStaticMethodID(env, java, "pin", "(I)V"),
      .touched = (*env)->GetStaticMethodID(env, java, "touched", "()V"),
      .brightness = (*env)->GetStaticMethodID(env, java, "brightness", "(I)I"),
      .clip_fd = -1,
  };
  panel_camera(&screen.panel, cutout != 0 || top <= 0);
  if (!screen.window || !screen.show || !screen.hide || !screen.power ||
      !screen.pin || !screen.touched || !screen.brightness ||
      ANativeWindow_setBuffersGeometry(screen.window, width, height,
                                       WINDOW_FORMAT_RGBA_8888) != 0)
    return JNI_FALSE;
  if (!vsync_init(&screen.panel)) {
    LOGE("Android does not say when the panel refreshes");
    return JNI_FALSE;
  }
  panel_view(&screen.panel, turn == 90 || turn == 180 || turn == 270 ? turn : 0,
             zoom >= ZOOM_LEAST && zoom <= ZOOM_MOST ? zoom : 100);
  layer_init(&screen.panel, screen.window);
  screen.server =
      server_create(listen_fd, &screen.panel,
                    &(struct server_events){.picture = picture,
                                            .gpu_user = gpu_user,
                                            .active = active,
                                            .setting = setting,
                                            .leave = leave,
                                            .screenshot = menu_screenshot,
                                            .clipboard = clipboard_to_host,
                                            .data = &screen,
                                            .empty_ms = empty_ms});
  if (!screen.server)
    return JNI_FALSE;
  server_watch(screen.server, control_fd, control, &screen);
  server_settings(screen.server, settings_fd);
  if (!speaker_start(speaker_fd))
    LOGE("no sound: no thread for it");
  server_run(screen.server);
  clip_close(&screen);
  call(&screen, screen.pin, 0); /* Android's media volume as it was */
  server_destroy(screen.server);
  ANativeWindow_release(screen.window);
  return JNI_TRUE;
}
