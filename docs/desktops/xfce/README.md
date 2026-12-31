# XFCE

XFCE on Zygone's screen. [Install a desktop](../../DESKTOPS.md#install-a-desktop) has the steps, its command is
`-x startxfce4`. XFCE draws with X11, so [zygone-desktop](../zygone-desktop) runs an Xwayland for it, at the panel's
size.

## Inside XFCE

- **XFCE can keep a wrong size,** 1280x960, which Xwayland has for a moment at its start. Delete
  `~/.config/xfce4/xfconf/xfce-perchannel-xml/displays.xml`.
- **A held finger opens no menu.** Plain touch has no mouse buttons. In touchpad mode a two-finger tap is the
  right button. See [Touch, mouse and keyboard](../../INPUT.md#the-touchscreen-as-a-touchpad).
- **A pinch zooms in Firefox, but not in Thunar.** Firefox on X11 needs `MOZ_USE_XINPUT2=1`, which
  zygone-desktop sets for every X11 desktop. Thunar has no pinch of its own: it zooms with Ctrl and the scroll.

---

Back to [Desktops](../../DESKTOPS.md)
