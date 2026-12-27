// Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later
package zygone;

import android.content.ClipData;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Text clipboard helper, run by zygone as the shell user. Android's clipboard service only allows a
 * background reader to have the clipboard when its calling package holds READ_CLIPBOARD_IN_BACKGROUND;
 * the shell package does, while the screen process's package does not. The screen process talks to
 * this helper over a socket: four length bytes and UTF-8 text in each direction. All binder work runs
 * on one worker thread.
 */
public final class Clipboard {
    private static final int MAX = 256 * 1024;
    private static final String PACKAGE = "com.android.shell";
    private static volatile DataOutputStream out;
    private static Object listener;
    private static String last; // worker thread only
    private static String said; // worker thread only
    private static final ExecutorService WORKER = Executors.newSingleThreadExecutor(r -> {
        Thread thread = new Thread(r, "zygone-clipboard");
        thread.setDaemon(true);
        return thread;
    });
    private static final Binder CALLBACK = new Binder() {
        @Override
        protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
            if (code == IBinder.FIRST_CALL_TRANSACTION) {
                try {
                    data.enforceInterface("android.content.IOnPrimaryClipChangedListener");
                } catch (RuntimeException ignored) {
                    // oneway callbacks need no reply; the token is the only thing to skip
                }
                scheduleRead();
                return true;
            }
            return super.onTransact(code, data, reply, flags);
        }
    };

    private Clipboard() {}

    public static void main(String[] args) throws Exception {
        if (args.length < 1)
            throw new IllegalArgumentException("usage: Clipboard FD");
        ParcelFileDescriptor pfd = ParcelFileDescriptor.fromFd(Integer.parseInt(args[0]));
        DataInputStream in = new DataInputStream(new FileInputStream(pfd.getFileDescriptor()));
        out = new DataOutputStream(new FileOutputStream(pfd.getFileDescriptor()));
        System.err.println("clipboard: helper started as " + PACKAGE);
        WORKER.execute(() -> {
            try {
                Object service = service();
                if (service == null) {
                    say(new IllegalStateException("no clipboard service"));
                    return;
                }
                invoke(service, "addPrimaryClipChangedListener", listener());
                readClipboard(service);
            } catch (Throwable e) {
                say(e);
            }
        });
        try {
            while (true) {
                int length = in.readInt();
                if (length <= 0 || length > MAX)
                    throw new IllegalArgumentException("bad clipboard frame");
                byte[] bytes = new byte[length];
                in.readFully(bytes);
                final String text = new String(bytes, StandardCharsets.UTF_8);
                WORKER.execute(() -> setClipboard(text));
            }
        } catch (EOFException e) {
            // the screen process ended or replaced the connection
        } catch (Throwable e) {
            say(e);
        } finally {
            WORKER.shutdownNow();
            pfd.close();
        }
        System.exit(0);
    }

    private static void setClipboard(String text) {
        try {
            byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
            if (bytes.length == 0 || bytes.length > MAX)
                return;
            Object service = service();
            if (service == null)
                return;
            last = text;
            ClipData clip = ClipData.newPlainText("zygone", text);
            invoke(service, "setPrimaryClip", clip);
        } catch (Throwable e) {
            say(e);
        }
    }

    private static void scheduleRead() {
        WORKER.execute(() -> {
            try {
                readClipboard(service());
            } catch (Throwable e) {
                say(e);
            }
        });
    }

    private static void readClipboard(Object service) throws Exception {
        if (service == null)
            return;
        Object got = invoke(service, "getPrimaryClip", null);
        if (!(got instanceof ClipData))
            return;
        ClipData clip = (ClipData) got;
        if (clip.getItemCount() == 0)
            return;
        CharSequence text = clip.getItemAt(0).getText();
        if (text == null)
            return;
        String value = text.toString();
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > MAX)
            return;
        if (value.equals(last))
            return;
        last = value;
        sendFrame(bytes);
    }

    private static void sendFrame(byte[] bytes) {
        final DataOutputStream stream = out;
        if (stream == null)
            return;
        synchronized (Clipboard.class) {
            try {
                stream.writeInt(bytes.length);
                stream.write(bytes);
                stream.flush();
            } catch (Throwable e) {
                say(e);
            }
        }
    }

    private static Object service() throws Exception {
        IBinder binder = (IBinder) Class.forName("android.os.ServiceManager")
                .getMethod("checkService", String.class).invoke(null, "clipboard");
        if (binder == null)
            return null;
        return Class.forName("android.content.IClipboard$Stub")
                .getMethod("asInterface", IBinder.class).invoke(null, binder);
    }

    private static Object listener() throws Exception {
        Object known = listener;
        if (known != null)
            return known;
        synchronized (Clipboard.class) {
            if (listener == null)
                listener = Class.forName("android.content.IOnPrimaryClipChangedListener$Stub")
                        .getMethod("asInterface", IBinder.class).invoke(null, CALLBACK);
            return listener;
        }
    }

    private static Object invoke(Object service, String name, Object special) throws Exception {
        for (Method method : service.getClass().getMethods()) {
            if (!method.getName().equals(name))
                continue;
            Object[] args = arguments(method.getParameterTypes(), special);
            if (args == null)
                continue;
            try {
                return method.invoke(service, args);
            } catch (InvocationTargetException e) {
                Throwable cause = e.getCause() != null ? e.getCause() : e;
                if (cause instanceof Exception)
                    throw (Exception) cause;
                throw new RuntimeException(cause);
            }
        }
        throw new NoSuchMethodException(name);
    }

    // AIDL's argument lists grew across Android releases: package, optional
    // attribution tag, user id, optional display id. Types say which is which.
    private static Object[] arguments(Class<?>[] types, Object special) {
        Object[] args = new Object[types.length];
        int strings = 0, ints = 0;
        boolean used = false;
        for (int i = 0; i < types.length; i++) {
            Class<?> type = types[i];
            if (type == String.class) {
                args[i] = strings++ == 0 ? PACKAGE : null;
            } else if (type == int.class) {
                args[i] = ints++ == 0 ? userId() : 0;
            } else if (special != null && !used && type.isInstance(special)) {
                args[i] = special;
                used = true;
            } else if (special == null) {
                continue;
            } else {
                return null;
            }
        }
        return args;
    }

    // The helper serves the device's owner. myUserId() is hidden from the public
    // SDK, so try it by name and fall back to user 0.
    private static int userId() {
        for (String name : new String[] {"android.os.Process", "android.os.UserHandle"}) {
            try {
                return (Integer) Class.forName(name).getMethod("myUserId").invoke(null);
            } catch (Throwable ignored) {
            }
        }
        return 0;
    }

    private static synchronized void say(Throwable e) {
        String text = "clipboard: " + e;
        if (!text.equals(said)) {
            said = text;
            System.err.println(text);
        }
    }
}
