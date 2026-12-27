/* Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* A PNG of the guest's picture, composed here, not by SurfaceFlinger.
 *
 * SurfaceFlinger screenshots have frozen or killed it on some phones, and in
 * a takeover there is no system_server for MediaStore.  render() already knows
 * how to draw every surface a guest has, including the cursor, so this uses
 * the same path and only adds the PNG wrapper.  Zygone's menu and button are
 * layers above that and are left out; its on-screen keyboard is composed over
 * the picture when it is shown.
 *
 * shortcut: PNG encoding runs on the server's thread; a phone screenshot is a
 * few hundred milliseconds. Move it to a worker if that pause matters. */
#include "internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#define MAX_SHOT_PIXELS (16u * 1024u * 1024u)
#define IDAT_CHUNK (1024u * 1024u)

static bool all(int fd, const void *data, size_t size) {
  const uint8_t *bytes = data;
  while (size > 0) {
    const ssize_t n = write(fd, bytes, size);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    bytes += n;
    size -= (size_t)n;
  }
  return true;
}

static void be32(uint8_t *to, uint32_t value) {
  to[0] = (uint8_t)(value >> 24);
  to[1] = (uint8_t)(value >> 16);
  to[2] = (uint8_t)(value >> 8);
  to[3] = (uint8_t)value;
}

static bool chunk(int fd, const char type[4], const uint8_t *data,
                  size_t size) {
  uint8_t head[8], crc_bytes[4];
  be32(head, (uint32_t)size);
  memcpy(head + 4, type, 4);
  uLong crc = crc32(0L, Z_NULL, 0);
  crc = crc32(crc, (const Bytef *)type, 4);
  if (size)
    crc = crc32(crc, data, (uInt)size);
  be32(crc_bytes, (uint32_t)crc);
  return all(fd, head, sizeof(head)) && (!size || all(fd, data, size)) &&
         all(fd, crc_bytes, sizeof(crc_bytes));
}

/* deflate into out. Returns false if out is too small or zlib fails. */
static bool deflate_rows(z_stream *z, const uint32_t *pixels, int width,
                         int height, uint8_t *out, size_t out_size,
                         size_t *used) {
  const size_t row = (size_t)width * 4;
  z->next_out = out;
  z->avail_out = (uInt)out_size;
  const uint8_t zero = 0;
  for (int y = 0; y < height; y++) {
    z->next_in = (Bytef *)&zero;
    z->avail_in = 1;
    if (deflate(z, Z_NO_FLUSH) != Z_OK || z->avail_in)
      return false;
    z->next_in = (Bytef *)(pixels + (size_t)y * (size_t)width);
    z->avail_in = (uInt)row;
    while (z->avail_in) {
      const int status = deflate(z, Z_NO_FLUSH);
      if (status != Z_OK && status != Z_BUF_ERROR)
        return false;
      if (z->avail_out == 0)
        return false;
    }
  }
  for (;;) {
    const int status = deflate(z, Z_FINISH);
    if (status == Z_STREAM_END)
      break;
    if (status != Z_OK && status != Z_BUF_ERROR)
      return false;
    if (z->avail_out == 0)
      return false;
  }
  *used = out_size - (size_t)z->avail_out;
  return true;
}

bool server_screenshot(struct server *server, int fd) {
  if (fd < 0)
    return false;
  bool ok = false;
  uint32_t *pixels = NULL;
  uint8_t *compressed = NULL;
  const struct panel *panel = server->panel;
  if (!panel || panel->width <= 0 || panel->height <= 0)
    goto done;
  const int density = panel->density > 0 ? panel->density : 100;
  const int width = panel_pixels(panel->width, density),
            height = panel_pixels(panel->height, density);
  if (width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
      (uint64_t)width * (uint64_t)height > MAX_SHOT_PIXELS)
    goto done;
  const size_t count = (size_t)width * (size_t)height;
  pixels = malloc(count * 4);
  if (!pixels)
    goto done;
  /* render() takes damage in the panel's coordinates, not the picture's. */
  memset(pixels, 0, count * 4);
  render(server, pixels, width,
         (struct rect){0, 0, panel->width, panel->height});
  osk_capture(server, pixels, width, height);

  const size_t raw = count * 4 + (size_t)height; /* filter bytes */
  const uLong bound = compressBound((uLong)raw);
  if ((uint64_t)bound > SIZE_MAX - 1024)
    goto done;
  compressed = malloc((size_t)bound + 1024);
  if (!compressed)
    goto done;

  static const uint8_t signature[8] = {0x89, 'P',  'N',  'G',
                                       '\r', '\n', 0x1a, '\n'};
  if (!all(fd, signature, sizeof(signature)))
    goto done;
  uint8_t ihdr[13];
  be32(ihdr, (uint32_t)width);
  be32(ihdr + 4, (uint32_t)height);
  ihdr[8] = 8;  /* bits per channel */
  ihdr[9] = 6;  /* RGBA */
  ihdr[10] = 0; /* deflate */
  ihdr[11] = 0; /* adaptive filters */
  ihdr[12] = 0; /* no interlace */
  if (!chunk(fd, "IHDR", ihdr, sizeof(ihdr)))
    goto done;

  z_stream z = {0};
  if (deflateInit(&z, Z_BEST_SPEED) != Z_OK)
    goto done;
  size_t used = 0;
  const bool deflated = deflate_rows(&z, pixels, width, height, compressed,
                                     (size_t)bound + 1024, &used);
  deflateEnd(&z);
  if (!deflated)
    goto done;
  for (size_t at = 0; at < used; at += IDAT_CHUNK) {
    const size_t piece = used - at > IDAT_CHUNK ? IDAT_CHUNK : used - at;
    if (!chunk(fd, "IDAT", compressed + at, piece))
      goto done;
  }
  if (!chunk(fd, "IEND", NULL, 0))
    goto done;
  ok = true;

done:
  free(compressed);
  free(pixels);
  close(fd);
  if (!ok)
    server_log("a screenshot could not be written");
  return ok;
}
