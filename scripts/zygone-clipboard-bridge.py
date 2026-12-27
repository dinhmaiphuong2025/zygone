#!/usr/bin/env python3
# Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bridge a nested Wayland desktop's clipboard to Zygone.

KWin (or another nested compositor) does not forward the host Wayland selection
to the applications inside it. Zygone exposes a small length-prefixed socket at
/run/zygone/clipboard (HOST_CLIPBOARD in the daemon) for a guest-side bridge.
This script watches and sets the desktop's clipboard with wl-paste/wl-copy and
relays frames both ways when clipboard sync is on.
"""
import errno
import os
import selectors
import shutil
import signal
import socket
import struct
import subprocess
import sys
import time

MAX = 256 * 1024
DEFAULT_HOST_SOCKET = "/run/zygone/clipboard"


def frame_send(sock, data):
    sock.sendall(struct.pack(">I", len(data)) + data)


def frame_read_send_mode():
    data = sys.stdin.buffer.read(MAX + 1)
    if not data or len(data) > MAX:
        return 0
    path = os.environ.get("ZYGONE_CLIPBOARD_BRIDGE_SOCKET")
    if not path:
        return 0
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(2.0)
        try:
            sock.connect(path)
            frame_send(sock, data)
        except OSError:
            pass
    return 0


def recv_frame_from_conn(conn):
    conn.settimeout(2.0)
    chunks = []
    have = 0
    header = b""
    while len(header) < 4:
        part = conn.recv(4 - len(header))
        if not part:
            return None
        header += part
    length = struct.unpack(">I", header)[0]
    if length == 0 or length > MAX:
        return None
    while have < length:
        part = conn.recv(min(65536, length - have))
        if not part:
            return None
        chunks.append(part)
        have += len(part)
    return b"".join(chunks)


def local_socket_path():
    runtime = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
    path = os.path.join(runtime, "zygone-clipboard-bridge-%d.sock" % os.getpid())
    try:
        os.unlink(path)
    except FileNotFoundError:
        pass
    return path


def stop_process(proc):
    if proc is None or proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        try:
            proc.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            pass


def main():
    if os.environ.get("ZYGONE_CLIPBOARD_BRIDGE_SEND") == "1":
        return frame_read_send_mode()
    if not shutil.which("wl-paste") or not shutil.which("wl-copy"):
        print("zygone-clipboard-bridge: wl-clipboard is not installed",
              file=sys.stderr)
        return 1

    host_path = os.environ.get("ZYGONE_CLIPBOARD_SOCKET", DEFAULT_HOST_SOCKET)
    local_path = local_socket_path()
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    listener.bind(local_path)
    os.chmod(local_path, 0o600)
    listener.listen(16)
    listener.setblocking(False)

    env = os.environ.copy()
    env["ZYGONE_CLIPBOARD_BRIDGE_SEND"] = "1"
    env["ZYGONE_CLIPBOARD_BRIDGE_SOCKET"] = local_path
    script = os.path.realpath(__file__)

    running = True

    def stop(_signum, _frame):
        nonlocal running
        running = False

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)

    last_host = None
    try:
        while running:
            host = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                host.connect(host_path)
            except OSError:
                host.close()
                time.sleep(1.0)
                continue

            paste = None
            try:
                paste = subprocess.Popen(
                    ["wl-paste", "--no-newline", "--watch", script],
                    env=env, stdin=subprocess.DEVNULL,
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            except OSError:
                host.close()
                time.sleep(1.0)
                continue

            incoming = bytearray()
            selector = selectors.DefaultSelector()
            selector.register(host, selectors.EVENT_READ)
            selector.register(listener, selectors.EVENT_READ)
            host_open = True
            while running and host_open:
                if paste.poll() is not None:
                    stop_process(paste)
                    try:
                        paste = subprocess.Popen(
                            ["wl-paste", "--no-newline", "--watch", script],
                            env=env, stdin=subprocess.DEVNULL,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    except OSError:
                        host_open = False
                        break
                events = selector.select(timeout=0.5)
                for key, _mask in events:
                    if key.fileobj is host:
                        try:
                            part = host.recv(65536)
                        except OSError as error:
                            if error.errno in (errno.EAGAIN, errno.EINTR):
                                continue
                            part = b""
                        if not part:
                            host_open = False
                            break
                        incoming += part
                        while len(incoming) >= 4:
                            length = struct.unpack(">I", incoming[:4])[0]
                            if length == 0 or length > MAX:
                                host_open = False
                                break
                            if len(incoming) < 4 + length:
                                break
                            text = bytes(incoming[4:4 + length])
                            del incoming[:4 + length]
                            last_host = text
                            try:
                                subprocess.run(
                                    ["wl-copy"], input=text,
                                    stdout=subprocess.DEVNULL,
                                    stderr=subprocess.DEVNULL, timeout=5.0)
                            except (OSError, subprocess.TimeoutExpired):
                                pass
                    else:
                        while True:
                            try:
                                conn, _ = listener.accept()
                            except BlockingIOError:
                                break
                            except OSError:
                                break
                            try:
                                text = recv_frame_from_conn(conn)
                                if text and text != last_host:
                                    try:
                                        frame_send(host, text)
                                    except OSError:
                                        host_open = False
                            finally:
                                conn.close()
            selector.close()
            stop_process(paste)
            host.close()
            if running:
                time.sleep(1.0)
    finally:
        try:
            listener.close()
        finally:
            try:
                os.unlink(local_path)
            except FileNotFoundError:
                pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
