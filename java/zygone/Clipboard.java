// Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later
package zygone;

import android.content.ClipData;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.RemoteException;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Text clipboard between the guest and Android, through the clipboard service directly so that the main
 * thread, which is busy serving Wayland, never has to run a Looper. All binder work runs on one worker
 * thread; the native side gets the newest text through a pipe. The service's own background clipboard
 * restrictions still apply, and are logged rather than killing the visit.
 */
final class Clipboard {
    private static final int MAX = 256 * 1024;
    private static final String PACKAGE = "android";
    private static volatile boolean wanted;
    private static volatile boolean registered;
    private static volatile Object listener;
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

    private static native void fromAndroid(byte[] data);

    static void enable(final boolean on, final boolean readNow) {
        wanted = on;
        WORKER.execute(() -> {
            if (on) {
                try {
                    Object service = service();
                    if (!registered && service != null) {
                        invoke(service, "addPrimaryClipChangedListener", listener());
                        registered = true;
                    }
                    last = null;
                    if (readNow && wanted)
                        readClipboard(service);
                } catch (Throwable e) {
                    say(e);
                }
            } else {
                try {
                    if (registered) {
                        Object service = service();
                        if (service != null)
                            invoke(service, "removePrimaryClipChangedListener", listener());
                    }
                } catch (Throwable ignored) {
                    // the screen process is ending, or system_server is gone
                }
                registered = false;
                last = null;
            }
        });
    }

    static void set(final byte[] data) {
        if (data == null || data.length == 0 || data.length > MAX)
            return;
        final String text = new String(data, StandardCharsets.UTF_8);
        WORKER.execute(() -> {
            if (!wanted)
                return;
            try {
                Object service = service();
                if (service == null)
                    return;
                ClipData clip = ClipData.newPlainText("zygone", text);
                invoke(service, "setPrimaryClip", clip);
                last = text;
            } catch (Throwable e) {
                say(e);
            }
        });
    }

    private static void scheduleRead() {
        if (!wanted)
            return;
        WORKER.execute(() -> {
            if (!wanted)
                return;
            try {
                readClipboard(service());
            } catch (Throwable e) {
                say(e);
            }
        });
    }

    private static void readClipboard(Object service) throws Exception {
        if (service == null || !wanted)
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
        fromAndroid(bytes);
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

    // The screen process serves the device's owner. myUserId() is hidden from
    // the public SDK, so try it by name and fall back to user 0.
    private static int userId() {
        for (String name : new String[] {"android.os.Process", "android.os.UserHandle"}) {
            try {
                return (Integer) Class.forName(name).getMethod("myUserId").invoke(null);
            } catch (Throwable ignored) {
            }
        }
        return 0;
    }

    private static void say(Throwable e) {
        String text = "clipboard: " + e;
        if (!text.equals(said)) {
            said = text;
            System.err.println(text);
        }
    }
}
