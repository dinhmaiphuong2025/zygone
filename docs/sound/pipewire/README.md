# PipeWire

PipeWire plays into Zygone's speaker pipe with [zygone.conf](zygone.conf). With that file there,
[zygone-desktop](../../desktops/zygone-desktop) starts PipeWire in place of PulseAudio: only one sound server may write
into the pipe.

## Install

In the container, as root:

1. **Install the packages.** This is for Debian 13. On another distribution, install the same programs with its
   own package manager.

   ```
   apt install pipewire pipewire-bin wireplumber pipewire-pulse curl
   ```

2. **Add the pipe.**

   ```
   curl -fL --create-dirs -o /etc/pipewire/pipewire.conf.d/zygone.conf https://raw.githubusercontent.com/ravindu644/zygone/main/docs/sound/pipewire/zygone.conf
   ```

3. **Restart the container.**

## Test

`pw-play` on any sound file plays from the phone. `pactl info` says `PulseAudio (on PipeWire ...)` and
`Default Sink: phone`.

---

Back to [Sound](../../SOUND.md)
