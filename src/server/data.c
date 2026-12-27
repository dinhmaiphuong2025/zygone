/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Copy and paste between the guest's clients, wl_data_device_manager. foot
 * does not start without it. The server only passes the mime types and the
 * pipe along: the bytes go from client to client.
 *
 * Drag and drop is not here. Each window has the whole panel, so a drag from
 * one client has no other window to land on, and a desktop drags between its
 * own windows without us. A source given to start_drag is cancelled at once. */
#include "../include/control.h"
#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_MIME 256 /* bytes of one mime type, with its end */
#define MAX_MIMES 64 /* of one source */
/* Of one client that hear of a selection, the newest. One is enough. A client
 * that leaves hands the keyboard from each of its windows to the next, and
 * thousands of windows times thousands of devices are millions of offers. */
#define MAX_DEVICES 16
#define ALL_ACTIONS                                                            \
  (WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |                                    \
   WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE |                                    \
   WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK)

struct clip_data {
  int refs;
  size_t size;
  uint8_t bytes[];
};

struct data_source {
  struct server *server;
  struct wl_resource *resource;
  struct wl_array mimes; /* each ends in a 0 */
  int count;
  bool used, actions_set;
  struct wl_list offers;  /* wl_data_offer resources that read from it */
  struct clip_data *clip; /* our own selection, from Android, or NULL */
};

#define FOR_EACH_MIME(m, source)                                               \
  for (const char *m = (source)->mimes.data;                                   \
       m < (const char *)(source)->mimes.data + (source)->mimes.size;          \
       m += strlen(m) + 1)

/* Clipboard sync reads at most ZG_CLIP_MAX bytes from the guest. One transfer
 * is enough: a newer selection cancels the one before it. */
struct clip_reader {
  struct server *server;
  int fd;
  struct wl_event_source *watch, *timer;
  uint8_t *bytes;
  size_t size, cap;
  uint64_t gen;
};
static struct clip_reader reader = {.fd = -1};

struct clip_sending {
  struct wl_event_source *source;
  struct wl_list link;
  struct clip_data *clip;
  int fd;
  size_t sent;
};
#define MAX_CLIP_SENDS 16

/* A desktop whose compositor is itself a Wayland client (KWin under Zygone)
 * does not carry the outer selection to its apps. Its clipboard bridge
 * connects to /run/zygone/clipboard and speaks the same length-prefixed UTF-8
 * frames as the Android helper, in both directions. */
struct clip_peer {
  struct server *server;
  int fd;
  struct wl_event_source *watch;
  uint8_t hdr[4];
  size_t hdr_used;
  uint8_t *msg;
  size_t msg_size, msg_used;
  uint8_t *out, *next;
  size_t out_size, out_used, next_size;
};

static void clip_peer_close(struct server *server) {
  struct clip_peer *peer = server->clip_peer;
  if (!peer)
    return;
  server->clip_peer = NULL;
  if (peer->watch)
    wl_event_source_remove(peer->watch);
  close(peer->fd);
  free(peer->msg);
  free(peer->out);
  free(peer->next);
  free(peer);
}

static void clip_peer_mask(struct clip_peer *peer) {
  if (!peer->watch)
    return;
  wl_event_source_fd_update(
      peer->watch, WL_EVENT_READABLE | (peer->out ? WL_EVENT_WRITABLE : 0));
}

static bool clip_peer_flush(struct clip_peer *peer) {
  for (;;) {
    while (peer->out && peer->out_used < peer->out_size) {
      const ssize_t n = send(peer->fd, peer->out + peer->out_used,
                             peer->out_size - peer->out_used, MSG_NOSIGNAL);
      if (n > 0) {
        peer->out_used += (size_t)n;
        continue;
      }
      if (n < 0 && errno == EINTR)
        continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        clip_peer_mask(peer);
        return true;
      }
      return false;
    }
    if (!peer->out) {
      clip_peer_mask(peer);
      return true;
    }
    free(peer->out);
    peer->out = peer->next;
    peer->out_size = peer->next_size;
    peer->out_used = 0;
    peer->next = NULL;
    peer->next_size = 0;
  }
}

static void clip_peer_send(struct server *server, const void *bytes,
                           size_t size) {
  struct clip_peer *peer = server->clip_peer;
  if (!peer || !bytes || !size || size > ZG_CLIP_MAX)
    return;
  uint8_t *frame = malloc(size + 4);
  if (!frame)
    return;
  frame[0] = (uint8_t)(size >> 24);
  frame[1] = (uint8_t)(size >> 16);
  frame[2] = (uint8_t)(size >> 8);
  frame[3] = (uint8_t)size;
  memcpy(frame + 4, bytes, size);
  if (peer->out) {
    free(peer->next);
    peer->next = frame;
    peer->next_size = size + 4;
    return;
  }
  peer->out = frame;
  peer->out_size = size + 4;
  peer->out_used = 0;
  if (!clip_peer_flush(peer))
    clip_peer_close(server);
}

static int clip_peer_ready(int fd, uint32_t mask, void *data) {
  (void)fd;
  struct clip_peer *peer = data;
  if (mask & WL_EVENT_ERROR) {
    clip_peer_close(peer->server);
    return 0;
  }
  if ((mask & WL_EVENT_WRITABLE) && peer->server->clip_peer == peer &&
      !clip_peer_flush(peer)) {
    clip_peer_close(peer->server);
    return 0;
  }
  if (mask & WL_EVENT_READABLE) {
    for (;;) {
      if (peer->hdr_used < sizeof(peer->hdr)) {
        const ssize_t n = read(peer->fd, peer->hdr + peer->hdr_used,
                               sizeof(peer->hdr) - peer->hdr_used);
        if (n > 0) {
          peer->hdr_used += (size_t)n;
          if (peer->hdr_used < sizeof(peer->hdr))
            continue;
          const size_t length = ((size_t)peer->hdr[0] << 24) |
                                ((size_t)peer->hdr[1] << 16) |
                                ((size_t)peer->hdr[2] << 8) | peer->hdr[3];
          if (!length || length > ZG_CLIP_MAX) {
            clip_peer_close(peer->server);
            return 0;
          }
          peer->msg = malloc(length);
          if (!peer->msg) {
            clip_peer_close(peer->server);
            return 0;
          }
          peer->msg_size = length;
          peer->msg_used = 0;
        } else if (n == 0) {
          clip_peer_close(peer->server);
          return 0;
        } else if (errno == EINTR) {
          continue;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
          clip_peer_close(peer->server);
          return 0;
        } else {
          break;
        }
      }
      const ssize_t n = read(peer->fd, peer->msg + peer->msg_used,
                             peer->msg_size - peer->msg_used);
      if (n > 0) {
        peer->msg_used += (size_t)n;
        if (peer->msg_used < peer->msg_size)
          continue;
        server_clipboard_from_guest(peer->server, peer->msg, peer->msg_size);
        free(peer->msg);
        peer->msg = NULL;
        peer->msg_size = 0;
        peer->msg_used = 0;
        peer->hdr_used = 0;
        continue;
      }
      if (n == 0) {
        clip_peer_close(peer->server);
        return 0;
      }
      if (errno == EINTR)
        continue;
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        clip_peer_close(peer->server);
        return 0;
      }
      break;
    }
  }
  if (mask & WL_EVENT_HANGUP)
    clip_peer_close(peer->server);
  return 0;
}

void server_clipboard_peer(struct server *server, int fd) {
  clip_peer_close(server);
  if (fd < 0)
    return;
  const int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    close(fd);
    return;
  }
  struct clip_peer *peer = calloc(1, sizeof(*peer));
  if (!peer) {
    close(fd);
    return;
  }
  peer->server = server;
  peer->fd = fd;
  peer->watch = wl_event_loop_add_fd(server->loop, fd, WL_EVENT_READABLE,
                                     clip_peer_ready, peer);
  if (!peer->watch) {
    close(fd);
    free(peer);
    return;
  }
  server->clip_peer = peer;
  if (server->clipboard_on && server->clip_hist_count)
    clip_peer_send(server, server->clip_hist[0].bytes,
                   server->clip_hist[0].size);
}

static uint64_t clip_hash(const uint8_t *bytes, size_t size) {
  uint64_t hash = 1469598103934665603ULL;
  for (size_t i = 0; i < size; i++) {
    hash ^= bytes[i];
    hash *= 1099511628211ULL;
  }
  return hash;
}

static struct clip_data *clip_new(const void *bytes, size_t size) {
  if (!bytes || !size || size > ZG_CLIP_MAX)
    return NULL;
  struct clip_data *clip = malloc(sizeof(*clip) + size);
  if (!clip)
    return NULL;
  clip->refs = 1;
  clip->size = size;
  memcpy(clip->bytes, bytes, size);
  return clip;
}

static void clip_unref(struct clip_data *clip) {
  if (clip && --clip->refs <= 0)
    free(clip);
}

static void clip_reader_cancel(struct server *server) {
  if (reader.server != server)
    return;
  if (reader.watch)
    wl_event_source_remove(reader.watch);
  if (reader.timer)
    wl_event_source_remove(reader.timer);
  if (reader.fd >= 0)
    close(reader.fd);
  free(reader.bytes);
  memset(&reader, 0, sizeof(reader));
  reader.fd = -1;
}

static void clip_history_add(struct server *server, const uint8_t *bytes,
                             size_t size);
static void clip_reader_finish(struct clip_reader *r, bool ok) {
  struct server *server = r->server;
  uint8_t *bytes = r->bytes;
  const size_t size = r->size;
  const uint64_t gen = r->gen;
  r->bytes = NULL; /* clip_reader_cancel() frees only what is still here */
  clip_reader_cancel(server);
  if (!ok || gen != server->clip_gen || !size) {
    free(bytes);
    return;
  }
  clip_history_add(server, bytes, size);
  if (!server->clipboard_on) {
    free(bytes);
    return;
  }
  const uint64_t hash = clip_hash(bytes, size);
  if (server->clip_have && server->clip_hash == hash) {
    free(bytes);
    return;
  }
  server->clip_hash = hash;
  server->clip_have = true;
  if (server->events.clipboard)
    server->events.clipboard(server->events.data, bytes, size);
  free(bytes);
}

static int clip_readable(int fd, uint32_t mask, void *data) {
  (void)mask;
  struct clip_reader *r = data;
  for (;;) {
    if (r->size >= ZG_CLIP_MAX) {
      /* Exactly the limit is fine; one more byte drops the whole text. */
      uint8_t extra;
      const ssize_t n = read(fd, &extra, 1);
      if (n == 0) {
        clip_reader_finish(r, true);
        return 0;
      }
      if (n > 0) {
        clip_reader_finish(r, false);
        return 0;
      }
      if (errno == EINTR)
        continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK)
        return 0;
      clip_reader_finish(r, false);
      return 0;
    }
    if (r->size == r->cap) {
      size_t cap = r->cap ? r->cap * 2 : 4096;
      if (cap > ZG_CLIP_MAX)
        cap = ZG_CLIP_MAX;
      uint8_t *grown = realloc(r->bytes, cap);
      if (!grown) {
        clip_reader_finish(r, false);
        return 0;
      }
      r->bytes = grown;
      r->cap = cap;
    }
    const ssize_t n = read(fd, r->bytes + r->size, r->cap - r->size);
    if (n > 0) {
      r->size += (size_t)n;
      continue;
    }
    if (n == 0) {
      clip_reader_finish(r, true);
      return 0;
    }
    if (errno == EINTR)
      continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
      return 0;
    clip_reader_finish(r, false);
    return 0;
  }
}

static int clip_timeout(void *data) {
  clip_reader_finish(data, false);
  return 0;
}

static const char *clip_mime(const struct data_source *source) {
  static const char *const prefer[] = {"text/plain;charset=utf-8", "text/plain",
                                       "UTF8_STRING"};
  for (size_t i = 0; i < sizeof(prefer) / sizeof(prefer[0]); i++)
    FOR_EACH_MIME(m, source) if (!strcmp(m, prefer[i])) return prefer[i];
  return NULL;
}

static void start_clip_read(struct server *server, struct data_source *source) {
  clip_reader_cancel(server);
  if (!server->clipboard_on || !source || source->clip)
    return;
  const char *mime = clip_mime(source);
  if (!mime)
    return;
  int fds[2];
  if (pipe2(fds, O_CLOEXEC) < 0)
    return;
  wl_data_source_send_send(source->resource, mime, fds[1]);
  close(fds[1]);
  const int flags = fcntl(fds[0], F_GETFL);
  if (flags < 0 || fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
    close(fds[0]);
    return;
  }
  reader = (struct clip_reader){
      .server = server, .fd = fds[0], .gen = server->clip_gen};
  reader.watch = wl_event_loop_add_fd(server->loop, fds[0], WL_EVENT_READABLE,
                                      clip_readable, &reader);
  reader.timer = wl_event_loop_add_timer(server->loop, clip_timeout, &reader);
  if (!reader.watch || !reader.timer ||
      wl_event_source_timer_update(reader.timer, 1000) < 0)
    clip_reader_finish(&reader, false);
}

static void forget_offers(struct data_source *source);

static int sending_writable(int fd, uint32_t mask, void *data) {
  (void)fd;
  (void)mask;
  struct clip_sending *sending = data;
  while (sending->sent < sending->clip->size) {
    const ssize_t n = write(sending->fd, sending->clip->bytes + sending->sent,
                            sending->clip->size - sending->sent);
    if (n > 0)
      sending->sent += (size_t)n;
    else if (n < 0 && errno == EINTR)
      continue;
    else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      return 0;
    else
      break;
  }
  wl_event_source_remove(sending->source);
  wl_list_remove(&sending->link);
  close(sending->fd);
  clip_unref(sending->clip);
  free(sending);
  return 0;
}

/* A server-owned selection goes to a guest's pipe without blocking the loop:
 * a client may ask for it and never read. */
static void deliver(struct server *server, struct data_source *source, int fd) {
  if (!source->clip || !source->clip->size) {
    close(fd);
    return;
  }
  int active = 0;
  struct clip_sending *other;
  wl_list_for_each(other, &server->clip_sends, link) active++;
  if (active >= MAX_CLIP_SENDS) {
    close(fd);
    return;
  }
  const int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    close(fd);
    return;
  }
  struct clip_sending *sending = calloc(1, sizeof(*sending));
  if (!sending) {
    close(fd);
    return;
  }
  sending->clip = source->clip;
  sending->clip->refs++;
  sending->fd = fd;
  sending->source = wl_event_loop_add_fd(server->loop, fd, WL_EVENT_WRITABLE,
                                         sending_writable, sending);
  if (!sending->source) {
    clip_unref(sending->clip);
    close(fd);
    free(sending);
    return;
  }
  wl_list_insert(&server->clip_sends, &sending->link);
}

static void owned_free(struct data_source *source) {
  if (!source)
    return;
  forget_offers(source);
  wl_array_release(&source->mimes);
  clip_unref(source->clip);
  free(source);
}

static void destroy_resource(struct wl_client *client,
                             struct wl_resource *resource) {
  (void)client;
  wl_resource_destroy(resource);
}

static void unlink_resource(struct wl_resource *resource) {
  wl_list_remove(wl_resource_get_link(resource));
}

/* wl_data_offer. Its data is the source, NULL once that is gone or no longer
 * the selection: a receive then gets nothing. */

static void offer_accept(struct wl_client *client, struct wl_resource *resource,
                         uint32_t serial, const char *mime) {
  (void)client;
  (void)resource;
  (void)serial;
  (void)mime; /* for drag and drop only */
}

static void offer_receive(struct wl_client *client,
                          struct wl_resource *resource, const char *mime,
                          int32_t fd) {
  (void)client;
  struct data_source *source = wl_resource_get_user_data(resource);
  bool taken = false;
  if (source)
    FOR_EACH_MIME(m, source) {
      if (!strcmp(m, mime)) {
        if (source->clip) {
          deliver(source->server, source, fd);
          taken = true;
        } else {
          /* sends a duplicate of the guest's own descriptor */
          wl_data_source_send_send(source->resource, mime, fd);
        }
        break;
      }
    }
  if (!taken)
    close(fd);
}

/* Every offer here is a selection's, and these two are for drag and drop. */
static void offer_finish(struct wl_client *client,
                         struct wl_resource *resource) {
  (void)client;
  wl_resource_post_error(resource, WL_DATA_OFFER_ERROR_INVALID_FINISH,
                         "finish on a selection");
}

static void offer_set_actions(struct wl_client *client,
                              struct wl_resource *resource, uint32_t actions,
                              uint32_t preferred) {
  (void)client;
  (void)actions;
  (void)preferred;
  wl_resource_post_error(resource, WL_DATA_OFFER_ERROR_INVALID_OFFER,
                         "set_actions on a selection");
}

static const struct wl_data_offer_interface offer_impl = {
    .accept = offer_accept,
    .receive = offer_receive,
    .destroy = destroy_resource,
    .finish = offer_finish,
    .set_actions = offer_set_actions};

static void forget_offers(struct data_source *source) {
  struct wl_resource *offer, *next;
  wl_resource_for_each_safe(offer, next, &source->offers) {
    wl_resource_set_user_data(offer, NULL);
    wl_list_remove(wl_resource_get_link(offer));
    wl_list_init(wl_resource_get_link(offer)); /* for unlink_resource */
  }
}

/* A new offer for the selection, or NULL when there is none. */
static void offer_to(struct data_source *source, struct wl_resource *device) {
  struct wl_resource *offer = NULL;
  if (source) {
    offer = wl_resource_create(wl_resource_get_client(device),
                               &wl_data_offer_interface,
                               wl_resource_get_version(device), 0);
    if (!offer) {
      wl_resource_post_no_memory(device);
      return;
    }
    wl_resource_set_implementation(offer, &offer_impl, source, unlink_resource);
    wl_list_insert(&source->offers, wl_resource_get_link(offer));
    wl_data_device_send_data_offer(device, offer);
    FOR_EACH_MIME(m, source) wl_data_offer_send_offer(offer, m);
  }
  wl_data_device_send_selection(device, offer);
}

void data_send_selection(struct server *server) {
  if (!server->keyboard.focus)
    return;
  const struct wl_client *client =
      wl_resource_get_client(server->keyboard.focus->resource);
  struct wl_resource *device;
  int heard = 0;
  wl_resource_for_each(device, &server->data_devices) {
    if (wl_resource_get_client(device) == client && heard++ < MAX_DEVICES)
      offer_to(server->selection, device);
  }
}

static void set_selection_to(struct server *server,
                             struct data_source *source) {
  struct data_source *old = server->selection;
  if (old == source)
    return;
  server->selection = source;
  if (source && !source->clip && server->clipboard_on)
    start_clip_read(server, source);
  else
    clip_reader_cancel(server);
  if (old) {
    if (old->clip) {
      owned_free(old);
    } else {
      forget_offers(old);
      wl_data_source_send_cancelled(old->resource);
    }
  }
  data_send_selection(server);
}

/* wl_data_source */

static void source_offer(struct wl_client *client, struct wl_resource *resource,
                         const char *mime) {
  (void)client;
  struct data_source *source = wl_resource_get_user_data(resource);
  const size_t length = strlen(mime) + 1;
  /* No error in the protocol fits, and ending a client for one type too many
   * would lose its windows. Those are not offered. */
  if (source->count >= MAX_MIMES || length > MAX_MIME)
    return;
  char *copy = wl_array_add(&source->mimes, length);
  if (!copy) {
    wl_resource_post_no_memory(resource);
    return;
  }
  memcpy(copy, mime, length);
  source->count++;
}

static void source_set_actions(struct wl_client *client,
                               struct wl_resource *resource, uint32_t actions) {
  (void)client;
  struct data_source *source = wl_resource_get_user_data(resource);
  if (source->actions_set || actions & ~ALL_ACTIONS)
    wl_resource_post_error(resource, WL_DATA_SOURCE_ERROR_INVALID_ACTION_MASK,
                           "actions set twice, or unknown ones");
  else if (source->used)
    wl_resource_post_error(resource, WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                           "actions on a source in use");
  else
    source->actions_set = true;
}

static const struct wl_data_source_interface source_impl = {
    .offer = source_offer,
    .destroy = destroy_resource,
    .set_actions = source_set_actions};

static void source_gone(struct wl_resource *resource) {
  struct data_source *source = wl_resource_get_user_data(resource);
  forget_offers(source);
  if (source->server->selection == source) {
    source->server->selection = NULL;
    data_send_selection(source->server);
  }
  wl_array_release(&source->mimes);
  free(source);
}

/* wl_data_device */

/* A source is for one selection or one drag, once. */
static bool take(struct wl_resource *device, struct data_source *source) {
  if (source->used) {
    wl_resource_post_error(device, WL_DATA_DEVICE_ERROR_USED_SOURCE,
                           "the source was used already");
    return false;
  }
  source->used = true;
  return true;
}

/* The origin, the icon and the serial do not matter for a drag that never
 * starts. A drag without a source would stay in its client, which would hear
 * enter and motion of it: it hears nothing here. */
static void device_start_drag(struct wl_client *client,
                              struct wl_resource *device,
                              struct wl_resource *source_resource,
                              struct wl_resource *origin,
                              struct wl_resource *icon, uint32_t serial) {
  (void)client;
  (void)origin;
  (void)icon;
  (void)serial;
  struct data_source *source =
      source_resource ? wl_resource_get_user_data(source_resource) : NULL;
  if (!source || !take(device, source))
    return;
  /* Older sources hear it only when replaced, says the protocol. */
  if (wl_resource_get_version(source_resource) >=
      WL_DATA_SOURCE_ACTION_SINCE_VERSION)
    wl_data_source_send_cancelled(source_resource);
}

/* shortcut: any serial is taken, so a client without the keyboard can set the
 * selection too. Check it if a guest abuses that. */
static void device_set_selection(struct wl_client *client,
                                 struct wl_resource *device,
                                 struct wl_resource *source_resource,
                                 uint32_t serial) {
  (void)client;
  (void)serial;
  struct data_source *source =
      source_resource ? wl_resource_get_user_data(source_resource) : NULL;
  if (source && source->actions_set) {
    wl_resource_post_error(source_resource, WL_DATA_SOURCE_ERROR_INVALID_SOURCE,
                           "a drag source as the selection");
    return;
  }
  if (source && !take(device, source))
    return;
  set_selection_to(wl_resource_get_user_data(device), source);
}

static const struct wl_data_device_interface device_impl = {
    .start_drag = device_start_drag,
    .set_selection = device_set_selection,
    .release = destroy_resource};

/* wl_data_device_manager */

static void create_data_source(struct wl_client *client,
                               struct wl_resource *manager, uint32_t id) {
  struct data_source *source = calloc(1, sizeof(*source));
  struct wl_resource *resource =
      source ? wl_resource_create(client, &wl_data_source_interface,
                                  wl_resource_get_version(manager), id)
             : NULL;
  if (!resource) {
    free(source);
    wl_client_post_no_memory(client);
    return;
  }
  source->server = wl_resource_get_user_data(manager);
  source->resource = resource;
  wl_array_init(&source->mimes);
  wl_list_init(&source->offers);
  wl_resource_set_implementation(resource, &source_impl, source, source_gone);
}

/* There is one seat, so which one does not matter. */
static void get_data_device(struct wl_client *client,
                            struct wl_resource *manager, uint32_t id,
                            struct wl_resource *seat) {
  (void)seat;
  struct server *server = wl_resource_get_user_data(manager);
  struct wl_resource *device = wl_resource_create(
      client, &wl_data_device_interface, wl_resource_get_version(manager), id);
  if (!device) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource_set_implementation(device, &device_impl, server, unlink_resource);
  wl_list_insert(&server->data_devices, wl_resource_get_link(device));
  /* It may have the keyboard already, and would not hear of the selection
   * until it lost it and got it back. */
  if (server->keyboard.focus &&
      wl_resource_get_client(server->keyboard.focus->resource) == client)
    offer_to(server->selection, device);
}

static const struct wl_data_device_manager_interface manager_impl = {
    .create_data_source = create_data_source,
    .get_data_device = get_data_device};

static void manager_bind(struct wl_client *client, void *data, uint32_t version,
                         uint32_t id) {
  struct wl_resource *resource = wl_resource_create(
      client, &wl_data_device_manager_interface, (int)version, id);
  if (resource)
    wl_resource_set_implementation(resource, &manager_impl, data, NULL);
  else
    wl_client_post_no_memory(client);
}

void data_init(struct server *server) {
  wl_list_init(&server->data_devices);
  wl_list_init(&server->clip_sends);
  wl_global_create(server->display, &wl_data_device_manager_interface, 3,
                   server, manager_bind);
}

void server_clipboard(struct server *server, bool on) {
  if (server->clipboard_on == on) {
    if (server->menu.open)
      menu_draw(server);
    return;
  }
  server->clipboard_on = on;
  server->clip_have = false;
  server->clip_gen++;
  if (!on) {
    clip_reader_cancel(server);
    if (server->selection && server->selection->clip)
      set_selection_to(server, NULL);
  } else if (server->selection && !server->selection->clip) {
    start_clip_read(server, server->selection);
  }
  if (server->menu.open)
    menu_draw(server);
}

bool server_clipboard_guest_text(const struct server *server) {
  return server->selection && !server->selection->clip &&
         clip_mime(server->selection) != NULL;
}

static void clip_history_add(struct server *server, const uint8_t *bytes,
                             size_t size) {
  if (!bytes || !size || size > ZG_CLIP_MAX)
    return;
  int found = -1;
  for (int i = 0; i < server->clip_hist_count; i++)
    if (server->clip_hist[i].size == size &&
        !memcmp(server->clip_hist[i].bytes, bytes, size)) {
      found = i;
      break;
    }
  if (found > 0) {
    const struct clip_entry moved = server->clip_hist[found];
    memmove(&server->clip_hist[1], &server->clip_hist[0],
            (size_t)found * sizeof(server->clip_hist[0]));
    server->clip_hist[0] = moved;
  } else if (found < 0) {
    if (server->clip_hist_count == ZG_CLIP_HISTORY) {
      free(server->clip_hist[ZG_CLIP_HISTORY - 1].bytes);
      server->clip_hist_count--;
    }
    uint8_t *copy = malloc(size);
    if (!copy)
      return;
    memcpy(copy, bytes, size);
    memmove(&server->clip_hist[1], &server->clip_hist[0],
            (size_t)server->clip_hist_count * sizeof(server->clip_hist[0]));
    server->clip_hist[0].bytes = copy;
    server->clip_hist[0].size = size;
    server->clip_hist_count++;
  }
  if (server->menu.open && server->menu.clipboard_open)
    menu_draw(server);
}

static void clip_give_guest(struct server *server, const uint8_t *bytes,
                            size_t size) {
  const uint64_t hash = clip_hash(bytes, size);
  const bool same = server->clip_have && server->clip_hash == hash;
  if (!same || !server->selection || !server->selection->clip) {
    struct clip_data *clip = clip_new(bytes, size);
    struct data_source *source = clip ? calloc(1, sizeof(*source)) : NULL;
    if (!source) {
      clip_unref(clip);
    } else {
      static const char *const types[] = {"text/plain;charset=utf-8",
                                          "text/plain", "UTF8_STRING"};
      bool built = true;
      source->server = server;
      source->clip = clip;
      wl_array_init(&source->mimes);
      wl_list_init(&source->offers);
      for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        const size_t length = strlen(types[i]) + 1;
        char *copy = wl_array_add(&source->mimes, length);
        if (!copy) {
          owned_free(source);
          built = false;
          break;
        }
        memcpy(copy, types[i], length);
        source->count++;
      }
      if (built) {
        server->clip_hash = hash;
        server->clip_have = true;
        server->clip_gen++;
        clip_reader_cancel(server);
        set_selection_to(server, source);
      }
    }
  }
  if (server->clipboard_on)
    clip_peer_send(server, bytes, size);
}

void server_clipboard_from_host(struct server *server, const void *bytes,
                                size_t size) {
  if (!server->clipboard_on || !bytes || !size || size > ZG_CLIP_MAX)
    return;
  clip_history_add(server, bytes, size);
  clip_give_guest(server, bytes, size);
}

void server_clipboard_from_guest(struct server *server, const void *bytes,
                                 size_t size) {
  if (!server->clipboard_on || !bytes || !size || size > ZG_CLIP_MAX)
    return;
  const uint64_t hash = clip_hash(bytes, size);
  if (server->clip_have && server->clip_hash == hash)
    return;
  server->clip_hash = hash;
  server->clip_have = true;
  server->clip_gen++;
  clip_reader_cancel(server);
  clip_history_add(server, bytes, size);
  if (server->events.clipboard)
    server->events.clipboard(server->events.data, bytes, size);
}

bool server_clipboard_use(struct server *server, int index) {
  if (index < 0 || index >= server->clip_hist_count)
    return false;
  const uint8_t *bytes = server->clip_hist[index].bytes;
  const size_t size = server->clip_hist[index].size;
  uint8_t *copy = malloc(size);
  if (!copy)
    return false;
  memcpy(copy, bytes, size);
  if (index > 0) {
    const struct clip_entry moved = server->clip_hist[index];
    memmove(&server->clip_hist[1], &server->clip_hist[0],
            (size_t)index * sizeof(server->clip_hist[0]));
    server->clip_hist[0] = moved;
  }
  clip_give_guest(server, copy, size);
  if (server->clipboard_on && server->events.clipboard)
    server->events.clipboard(server->events.data, copy, size);
  free(copy);
  if (server->menu.open && server->menu.clipboard_open)
    menu_draw(server);
  return true;
}

void server_clipboard_forget(struct server *server, int index) {
  if (index < 0 || index >= server->clip_hist_count)
    return;
  free(server->clip_hist[index].bytes);
  memmove(&server->clip_hist[index], &server->clip_hist[index + 1],
          (size_t)(server->clip_hist_count - index - 1) *
              sizeof(server->clip_hist[0]));
  server->clip_hist_count--;
  if (server->menu.open && server->menu.clipboard_open)
    menu_draw(server);
}

void server_clipboard_clear(struct server *server) {
  for (int i = 0; i < server->clip_hist_count; i++)
    free(server->clip_hist[i].bytes);
  server->clip_hist_count = 0;
  if (server->menu.open && server->menu.clipboard_open)
    menu_draw(server);
}

void data_finish(struct server *server) {
  clip_reader_cancel(server);
  clip_peer_close(server);
  for (int i = 0; i < server->clip_hist_count; i++)
    free(server->clip_hist[i].bytes);
  server->clip_hist_count = 0;
  struct clip_sending *sending, *next;
  wl_list_for_each_safe(sending, next, &server->clip_sends, link) {
    wl_event_source_remove(sending->source);
    wl_list_remove(&sending->link);
    close(sending->fd);
    clip_unref(sending->clip);
    free(sending);
  }
  if (server->selection && server->selection->clip) {
    struct data_source *owned = server->selection;
    server->selection = NULL;
    owned_free(owned);
  }
}
