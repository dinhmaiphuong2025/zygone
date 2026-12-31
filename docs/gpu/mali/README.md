# Mali, natively (advanced)

Plasma, Plasma Mobile and XFCE on the phone's Mali, seen on a Mali-G76 (Bifrost) and a Mali-G57 (Valhall). Not
for a stock phone.

## What it needs

- **Mesa** from [ravindu644/mesa-for-android-container, branch `zygone/wayland-dmabuf`](https://github.com/ravindu644/mesa-for-android-container/tree/zygone/wayland-dmabuf),
  built into `/opt/mali-mesa`: PanVK on the phone's kbase driver, Zink on top. In the CI's Debian tarball,
  change `library_path` in `usr/share/vulkan/icd.d/panfrost_icd.aarch64.json` to
  `/opt/mali-mesa/usr/lib/aarch64-linux-gnu/libvulkan_panfrost.so`, or Vulkan finds no GPU and KWin falls back
  to QPainter.
- **KWin 6.8 or newer needs [`7dda980`](https://github.com/ravindu644/mesa-for-android-container/commit/7dda9804f08795913192dfd437631c93a0de01b9) or later.** Older builds put Zink on the software EGL device and KWin
  turns its animations off: 11 effects with [`fdde9c0`](https://github.com/ravindu644/mesa-for-android-container/commit/fdde9c0320f0867b38262e0fba5ac50c971dae0c), 29 with [`7dda980`](https://github.com/ravindu644/mesa-for-android-container/commit/7dda9804f08795913192dfd437631c93a0de01b9)
  ([#144](https://github.com/lfdevs/mesa-for-android-container/issues/144)).
- **A build links the libraries of its day.** On Arch, install the newest build after a system upgrade:
  [`fdde9c0`](https://github.com/ravindu644/mesa-for-android-container/commit/fdde9c0320f0867b38262e0fba5ac50c971dae0c) needs `libdisplay-info.so.3`, Arch has only `.so.4`, which [`7dda980`](https://github.com/ravindu644/mesa-for-android-container/commit/7dda9804f08795913192dfd437631c93a0de01b9) links.
- **A kernel with kbase's dma-fence support,** and `vgem` for a render node. On the Mali-G57 the patched
  kbase and `vgem.ko` were swapped into the running kernel, and Android's UI restarted once. Patches and swap
  script:
  [mali-container-gpu](https://github.com/ravindu644/mali-container-gpu) (`raw/kernel/`,
  `raw/device/kbase-swap/`).
- **XFCE's OpenGL** runs on Panfrost straight on kbase, seen on the Mali-G76, from
  [ravindu644/tensor-g1-proot-gpu](https://github.com/ravindu644/tensor-g1-proot-gpu/tree/zygone/mediatek-atoms),
  built into `/opt/panfrost-kbase`.

## Turn it on

1. **Give the container the GPU:** turn on
   [GPU access](https://github.com/ravindu644/Droidspaces-OSS/blob/main/Documentation/Features.md#gpu-access) in its
   configuration in the Droidspaces app.
   [A desktop that is not root](../../DESKTOPS.md#a-desktop-that-is-not-root) needs one more group for its user.
2. **[Set](../../GPU.md#pick-what-draws)** `DESKTOP_GPU=mali`, and restart the container.

What [zygone-desktop](../../desktops/zygone-desktop) then does:

- **Plasma and other Wayland desktops** draw with Zink on PanVK, out of `/opt/mali-mesa`, with GBM on the kernel's vgem
  render node, `/dev/dri/renderD128`.
- **XFCE and other X11 desktops:** their programs draw with Panfrost, out of `/opt/panfrost-kbase`. Xwayland stays on the
  CPU: its own drawing on Zink over PanVK crashed on a Mali-G57.

---

Back to [GPU](../../GPU.md)
