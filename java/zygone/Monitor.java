// Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
// SPDX-License-Identifier: GPL-3.0-or-later
package zygone;

import android.content.Context;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.view.SurfaceControl;

/**
 * A display shows one layer stack, or a part of it, and Android's display manager says which and where. On a
 * monitor that is the phone's own up to Android 13, upright and small in the middle, and a mirror of it later.
 * So a monitor gets a stack for Zygone's layer alone, dot for dot in the mode it runs at, with the two calls
 * the display manager itself uses, the same from Android 10 to 17. The phone's own screen hears nothing of it.
 */
public final class Monitor {
    static final int STACK = 0x5a47; // Android's are the numbers of its displays, from 0
    private static long id; // SurfaceFlinger's, 0 while the guest is not on a monitor
    private static int width, height;
    private static Handler handler;
    private static Runnable look;

    /**
     * Gives it back, run by zygone, which outlives the screen process: a stack stays when whoever set it is
     * gone. usage: Monitor ID STACK TURN LEFT TOP RIGHT BOTTOM LEFT TOP RIGHT BOTTOM: the part of the stack, and
     * where on the monitor
     */
    public static void main(String[] args) throws ReflectiveOperationException {
        int[] n = new int[args.length];
        for (int i = 1; i < args.length; i++)
            n[i] = Integer.parseInt(args[i]);
        SurfaceControl.Transaction t = new SurfaceControl.Transaction();
        if (set(t, Long.parseLong(args[0]), n[1], n[2], new Rect(n[3], n[4], n[5], n[6]),
                new Rect(n[7], n[8], n[9], n[10])))
            t.apply();
        System.exit(0);
    }

    /** False when it is not plugged in. */
    private static boolean set(SurfaceControl.Transaction t, long id, int stack, int turn, Rect part, Rect place)
            throws ReflectiveOperationException {
        IBinder display = Backlight.display(id);
        if (display == null)
            return false;
        Class<?> c = SurfaceControl.Transaction.class;
        c.getMethod("setDisplayLayerStack", IBinder.class, int.class).invoke(t, display, stack);
        c.getMethod("setDisplayProjection", IBinder.class, int.class, Rect.class, Rect.class)
                .invoke(t, display, turn, part, place);
        return true;
    }

    /** With t, which puts the layer on STACK. False when it is not plugged in any more. */
    static synchronized boolean take(SurfaceControl.Transaction t, long id, int width, int height)
            throws ReflectiveOperationException {
        Rect all = new Rect(0, 0, width, height);
        if (!set(t, id, STACK, 0, all, all))
            return false;
        Monitor.id = id;
        Monitor.width = width;
        Monitor.height = height;
        return true;
    }

    static synchronized void leave() {
        id = 0;
    }

    /**
     * Runs gone once when the monitor is unplugged. The display manager writes its own stack or place again when
     * the phone turns or its screen goes on, and tells of the change before it does: so ours are written at once,
     * and every two seconds, which also finds what a phone maker's own display code does without telling.
     */
    static void watch(Context context, Runnable gone) {
        if (handler == null) {
            HandlerThread thread = new HandlerThread("monitor");
            thread.start();
            handler = new Handler(thread.getLooper());
            look = () -> {
                handler.removeCallbacks(look);
                if (look(gone))
                    handler.postDelayed(look, 2000);
            };
            try {
                context.getSystemService(DisplayManager.class)
                        .registerDisplayListener(new DisplayManager.DisplayListener() {
                            @Override
                            public void onDisplayAdded(int display) {
                                look.run();
                            }

                            @Override
                            public void onDisplayRemoved(int display) {
                                look.run();
                            }

                            @Override
                            public void onDisplayChanged(int display) {
                                look.run();
                            }
                        }, handler);
            } catch (RuntimeException e) { // system_server is not up
                System.err.println("Android does not tell of its displays: " + e);
            }
        }
        handler.post(look);
    }

    /** Whether the guest is on the monitor still. */
    private static synchronized boolean look(Runnable gone) {
        if (id == 0)
            return false;
        try {
            SurfaceControl.Transaction t = new SurfaceControl.Transaction();
            Rect all = new Rect(0, 0, width, height);
            if (set(t, id, STACK, 0, all, all)) {
                t.apply();
                return true;
            }
            System.err.println("the monitor is unplugged");
            id = 0;
            gone.run();
        } catch (ReflectiveOperationException e) {
            System.err.println("the monitor is not held: " + e);
        }
        return false;
    }
}
