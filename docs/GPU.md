# GPU

Zygone shows whatever pictures it is given, and the guest decides who draws them: the CPU or the GPU. A desktop
that runs but feels slow is often drawn by the CPU. One line in the Droidspaces app picks what draws it.

## Pick what draws

1. **Find the value for your phone** in the table. The phone's GPU is what `ls /dev | grep -E 'kgsl|mali|pvr'` finds in a
   root shell on it: `kgsl-3d0` is an Adreno, `mali0` a Mali, `pvrsrvkm` a PowerVR.

   | `DESKTOP_GPU=` | For | What it needs |
   |---|---|---|
   | `virgl` | Any GPU, for XFCE and other X11 desktops | Nothing. The phone's own driver draws, through [VirGL](gpu/virgl/README.md). Seen on Mali and Adreno |
   | `turnip` | Adreno, any desktop | GPU access, and [lfdevs' Mesa](gpu/turnip/README.md) |
   | `mali` | Mali, any desktop | GPU access, [a Mesa fork, and for Plasma a patched kernel](gpu/mali/README.md). Advanced |
   | `cpu` | Any phone | Nothing |

2. **Set it.** In the Droidspaces app, **Edit configuration** in the container's menu, then **Environment variables**, under
   Advanced options. Add a line such as `DESKTOP_GPU=virgl`, and **Save changes**.
3. **Restart the container.** The desktop and every program that is started from it now draw that way.

Without the line Mesa decides, which is the CPU as long as it finds no driver for the GPU. That is fine for XFCE and 2D
programs.

**When it cannot be used,** because of a typo, a missing driver, or a GPU that the desktop's user may not open, the CPU
draws, and the log says why: `journalctl -t zygone-desktop`, or `/var/log/zygone-desktop.log` with OpenRC. Plasma is
always on the CPU with `virgl`: it turns black on it.

[zygone-desktop](desktops/zygone-desktop) is what reads the line. A container set up before January 2027 may not have it
yet: see [From the units of before](DESKTOPS.md#from-the-units-of-before).

## Who draws now

In a terminal in the desktop:

```
eglinfo -B -p wayland | grep renderer     # Wayland programs
glxinfo -B | grep renderer                # X11 programs
```

On VirGL `glxinfo` ends with an X error: `glxgears -info` names the renderer there.

| The renderer reads | Who draws |
|---|---|
| `llvmpipe (LLVM ...)` | The CPU. Fine for a desktop and 2D programs, slow for 3D |
| `virgl (Mali-G57 MC2)` | The phone's GPU through [VirGL](gpu/virgl/README.md), named in the brackets |
| `FD610` | The Adreno itself, here an Adreno 610, through [lfdevs' Mesa](gpu/turnip/README.md) |
| `zink Vulkan ...(...)` | OpenGL on top of the Vulkan driver in the brackets, such as PanVK on a Mali |

`libEGL warning: egl: failed to create dri2 screen` followed by `llvmpipe` means no GPU driver could start.
Nothing is broken: the guest has no way to the GPU yet.

## A setting of your own

Mesa has many more variables. One that the whole desktop should have goes into its service, as root in the container:

```
mkdir -p /etc/systemd/system/zygone-desktop.service.d
printf '[Service]\nEnvironment=NAME=VALUE\n' > /etc/systemd/system/zygone-desktop.service.d/own.conf
systemctl daemon-reload && systemctl restart zygone-desktop
```

With OpenRC it is a line `export NAME=VALUE` in `/etc/conf.d/zygone-desktop`. The app's other variables do not reach the
desktop, only login shells: one that is meant for a single program could end the desktop.

---

Previous: [Desktops](DESKTOPS.md) | Next: [Touch, mouse and keyboard](INPUT.md)
