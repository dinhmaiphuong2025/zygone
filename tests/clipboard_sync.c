/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Clipboard sync, without Android: the fake panel plays Android's clipboard
 * through HOST_OUT and HOST_IN.
 * usage: clipboard_sync SOCKET HOST_OUT HOST_IN */
#include "../src/include/control.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xdg-shell-client-protocol.h>

#define UTF8 "text/plain;charset=utf-8"
#define GUEST "from guest"
#define ANDROID "from android"
#define BRIDGE "from bridge"

struct client {
  struct wl_display *display;
  struct wl_compositor *compositor;
  struct wl_shm *shm;
  struct wl_seat *seat;
  struct xdg_wm_base *base;
  struct wl_data_device_manager *manager;
  struct wl_data_device *device;
  struct wl_data_offer *offer, *selection;
  char mimes[512];
  int selections;
};

static int failed;
static const char *guest_text = GUEST;
static int sends;

static void expect(bool ok, const char *what) {
  if (!ok) {
    fprintf(stderr, "FAILED: %s\n", what);
    failed = 1;
  }
}

static void global(void *data, struct wl_registry *registry, uint32_t name,
                   const char *interface, uint32_t version) {
  (void)version;
  struct client *c = data;
  if (!strcmp(interface, wl_compositor_interface.name))
    c->compositor =
        wl_registry_bind(registry, name, &wl_compositor_interface, 4);
  else if (!strcmp(interface, wl_shm_interface.name))
    c->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
  else if (!strcmp(interface, wl_seat_interface.name))
    c->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
  else if (!strcmp(interface, xdg_wm_base_interface.name))
    c->base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
  else if (!strcmp(interface, wl_data_device_manager_interface.name))
    c->manager =
        wl_registry_bind(registry, name, &wl_data_device_manager_interface, 3);
}
static void global_remove(void *data, struct wl_registry *registry,
                          uint32_t name) {
  (void)data;
  (void)registry;
  (void)name;
}
static const struct wl_registry_listener registry_listener = {global,
                                                              global_remove};

static void mime(void *data, struct wl_data_offer *offer, const char *type) {
  (void)offer;
  struct client *c = data;
  const size_t used = strlen(c->mimes);
  snprintf(c->mimes + used, sizeof(c->mimes) - used, " %s", type);
}
static const struct wl_data_offer_listener offer_listener = {.offer = mime};

static void data_offer(void *data, struct wl_data_device *device,
                       struct wl_data_offer *offer) {
  (void)device;
  struct client *c = data;
  c->offer = offer;
  c->mimes[0] = '\0';
  wl_data_offer_add_listener(offer, &offer_listener, c);
}
static void selection(void *data, struct wl_data_device *device,
                      struct wl_data_offer *offer) {
  (void)device;
  struct client *c = data;
  c->selection = offer;
  c->selections++;
}
static const struct wl_data_device_listener device_listener = {
    .data_offer = data_offer, .selection = selection};

static void configure(void *data, struct xdg_surface *surface,
                      uint32_t serial) {
  (void)data;
  xdg_surface_ack_configure(surface, serial);
}
static const struct xdg_surface_listener surface_listener = {configure};

static void roundtrip(struct client *c) {
  if (wl_display_roundtrip(c->display) < 0)
    exit(1);
}

static struct client *connect_to(const char *socket) {
  struct client *c = calloc(1, sizeof(*c));
  c->display = wl_display_connect(socket);
  if (!c->display)
    exit(1);
  wl_registry_add_listener(wl_display_get_registry(c->display),
                           &registry_listener, c);
  roundtrip(c);
  c->device = wl_data_device_manager_get_data_device(c->manager, c->seat);
  wl_data_device_add_listener(c->device, &device_listener, c);
  roundtrip(c);
  return c;
}

static void show_window(struct client *c) {
  struct wl_surface *surface = wl_compositor_create_surface(c->compositor);
  struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(c->base, surface);
  xdg_surface_add_listener(xdg, &surface_listener, NULL);
  xdg_surface_get_toplevel(xdg);
  wl_surface_commit(surface);
  roundtrip(c);
  const int fd = memfd_create("clipboard-sync", MFD_CLOEXEC);
  if (fd < 0 || ftruncate(fd, 64 * 64 * 4) < 0)
    exit(1);
  struct wl_shm_pool *pool = wl_shm_create_pool(c->shm, fd, 64 * 64 * 4);
  wl_surface_attach(surface,
                    wl_shm_pool_create_buffer(pool, 0, 64, 64, 64 * 4,
                                              WL_SHM_FORMAT_XRGB8888),
                    0, 0);
  wl_surface_commit(surface);
  close(fd);
  roundtrip(c);
}

static void target(void *data, struct wl_data_source *source,
                   const char *mime) {
  (void)data;
  (void)source;
  (void)mime;
}
static void send_data(void *data, struct wl_data_source *source,
                      const char *mime, int fd) {
  (void)source;
  sends++;
  expect(!strcmp(mime, UTF8), "the source was asked for its UTF-8 type");
  const size_t size = strlen(data); /* data is the text to send */
  const ssize_t n = write(fd, data, size);
  (void)n;
  close(fd);
}
static void cancelled(void *data, struct wl_data_source *source) {
  (void)data;
  (void)source;
}
static const struct wl_data_source_listener source_listener = {
    .target = target, .send = send_data, .cancelled = cancelled};

static struct wl_data_source *copy(struct client *c, const char *text) {
  struct wl_data_source *source =
      wl_data_device_manager_create_data_source(c->manager);
  wl_data_source_add_listener(source, &source_listener, (void *)text);
  wl_data_source_offer(source, UTF8);
  wl_data_device_set_selection(c->device, source, 0);
  roundtrip(c);
  return source;
}

static bool file_is(const char *path, const char *want) {
  char got[64] = "";
  FILE *file = fopen(path, "re");
  if (file) {
    if (!fgets(got, sizeof(got), file))
      got[0] = '\0';
    fclose(file);
  }
  return !strcmp(got, want);
}

static void write_fifo(const char *path, const char *text) {
  int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
    fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) {
    perror(path);
    return;
  }
  const size_t size = strlen(text);
  if (write(fd, text, size) != (ssize_t)size)
    perror("write host clipboard");
  close(fd);
}

static int open_peer(const char *path) {
  for (int i = 0; i < 100; i++) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un at = {.sun_family = AF_UNIX};
    snprintf(at.sun_path, sizeof(at.sun_path), "%s", path);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&at, sizeof(at)) == 0)
      return fd;
    if (fd >= 0)
      close(fd);
    usleep(20000);
  }
  return -1;
}

static bool read_all(int fd, void *out, size_t size) {
  uint8_t *bytes = out;
  size_t used = 0;
  while (used < size) {
    struct pollfd ready = {.fd = fd, .events = POLLIN};
    if (poll(&ready, 1, 2000) <= 0)
      return false;
    const ssize_t n = read(fd, bytes + used, size - used);
    if (n <= 0)
      return false;
    used += (size_t)n;
  }
  return true;
}

static bool read_frame(int fd, char *out, size_t size) {
  uint8_t hdr[4];
  if (!read_all(fd, hdr, sizeof(hdr)))
    return false;
  const size_t length = ((size_t)hdr[0] << 24) | ((size_t)hdr[1] << 16) |
                        ((size_t)hdr[2] << 8) | hdr[3];
  if (!length || length >= size)
    return false;
  if (!read_all(fd, out, length))
    return false;
  out[length] = '\0';
  return true;
}

static bool send_frame(int fd, const char *text) {
  const size_t size = strlen(text);
  const uint8_t hdr[4] = {(uint8_t)(size >> 24), (uint8_t)(size >> 16),
                          (uint8_t)(size >> 8), (uint8_t)size};
  return write(fd, hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
         write(fd, text, size) == (ssize_t)size;
}

static bool read_offer(struct client *c, char *out, size_t size) {
  for (int i = 0; i < 100; i++) {
    if (c->selection && strstr(c->mimes, "UTF8_STRING"))
      break;
    if (wl_display_dispatch_pending(c->display) < 0)
      return false;
    if (wl_display_roundtrip(c->display) < 0)
      return false;
    usleep(20000);
  }
  if (!c->selection || !strstr(c->mimes, UTF8))
    return false;
  int fds[2];
  if (pipe(fds) < 0)
    return false;
  wl_data_offer_receive(c->selection, UTF8, fds[1]);
  close(fds[1]);
  roundtrip(c);
  struct pollfd ready = {.fd = fds[0], .events = POLLIN};
  size_t used = 0;
  while (used + 1 < size && poll(&ready, 1, 2000) > 0) {
    const ssize_t n = read(fds[0], out + used, size - 1 - used);
    if (n <= 0)
      break;
    used += (size_t)n;
  }
  close(fds[0]);
  out[used] = '\0';
  return used > 0;
}

int main(int argc, char **argv) {
  if (argc != 4 && argc != 5)
    return 2;
  struct client *c = connect_to(argv[1]);
  show_window(c);

  /* Guest copies: the server should ask its source and write HOST_OUT. */
  struct wl_data_source *source = copy(c, guest_text);
  bool reached = false;
  for (int i = 0; i < 100 && !reached; i++) {
    roundtrip(c);
    reached = file_is(argv[2], GUEST);
    if (!reached)
      usleep(20000);
  }
  expect(sends >= 1, "the server read the guest's selection");
  expect(reached, "the guest's text reached the host clipboard");

  int peer = -1;
  char from_peer[64] = "";
  if (argc == 5) {
    peer = open_peer(argv[4]);
    expect(peer >= 0, "the guest clipboard bridge connected");
    expect(peer >= 0 && read_frame(peer, from_peer, sizeof(from_peer)) &&
               !strcmp(from_peer, GUEST),
           "the clipboard bridge got the guest's latest text");
  }

  /* Android copies: the server should offer it as a selection, and the guest
   * should be able to paste it. */
  write_fifo(argv[3], ANDROID);
  char got[64] = "";
  expect(read_offer(c, got, sizeof(got)),
         "the guest heard Android's selection");
  expect(!strcmp(got, ANDROID), "the guest pasted Android's text");
  expect(file_is(argv[2], GUEST), "the host's own text did not echo back");
  if (peer >= 0)
    expect(read_frame(peer, from_peer, sizeof(from_peer)) &&
               !strcmp(from_peer, ANDROID),
           "the clipboard bridge got Android's text");

  /* A selection larger than the limit is dropped, not written to Android. */
  signal(SIGPIPE, SIG_IGN);
  static char huge[ZG_CLIP_MAX + 64];
  memset(huge, 'x', sizeof(huge) - 1);
  huge[sizeof(huge) - 1] = '\0';
  source = copy(c, huge);
  usleep(100000);
  roundtrip(c);
  expect(file_is(argv[2], GUEST), "an oversized selection reached the host");
  if (peer >= 0) {
    expect(send_frame(peer, BRIDGE), "the clipboard bridge sent its text");
    bool bridged = false;
    for (int i = 0; i < 100 && !bridged; i++) {
      roundtrip(c);
      bridged = file_is(argv[2], BRIDGE);
      if (!bridged)
        usleep(20000);
    }
    expect(bridged, "the clipboard bridge's text reached the host clipboard");
    close(peer);
  }
  wl_data_source_destroy(source);
  wl_display_disconnect(c->display);
  if (!failed)
    printf("clipboard synced\n");
  return failed;
}
