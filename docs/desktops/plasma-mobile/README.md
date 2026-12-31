# Plasma Mobile

KDE's phone shell on Zygone's screen. [Install a desktop](../../DESKTOPS.md#install-a-desktop) has the steps, its
command is `startplasmamobile`.

## Inside Plasma Mobile

- **Plasma's notes hold here too:** the scale, no rotation in the desktop, the mouse speed and the volume
  applet. See [Inside Plasma](../plasma/README.md#inside-plasma).
- **The on-screen keyboard opens for a finger, not the pointer.** With `maliit-keyboard` as KWin's keyboard
  (`InputMethod=/usr/share/applications/com.github.maliit.keyboard.desktop` and `VirtualKeyboardEnabled=true`
  under `[Wayland]` in `kwinrc`), a tap opens it, a click in touchpad mode does not. Tap with four fingers
  first.

---

Back to [Desktops](../../DESKTOPS.md)
