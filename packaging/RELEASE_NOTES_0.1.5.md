# paint.c 0.1.5

Fixes for issue #4: drag and drop on Wayland, Paste into Layer for dropped images, and the Save As file type with the system file dialog.

paint.c is an independent clean-room project. It is **not affiliated with
or endorsed by dotPDN LLC**; Paint.NET is their trademark.

## Install

Linux with Flatpak: [install paint.c](https://vancevoj.github.io/paintc-flatpak/io.github.vancevoj.paintc.flatpakref)
(open it with GNOME Software or KDE Discover; updates then arrive with your
other apps), or
`flatpak install --user https://vancevoj.github.io/paintc-flatpak/io.github.vancevoj.paintc.flatpakref`.

## Downloads

| File | For |
|---|---|
| `paintc-0.1.5-linux-x86_64.flatpak` | Linux x86_64 with Flatpak, without the repository (no automatic updates); the runtime (org.freedesktop.Platform 26.08) comes from Flathub |
| `paintc-0.1.5-linux-x86_64.AppImage` | Linux x86_64 with glibc 2.31 or newer (Ubuntu 20.04, Debian 11, Fedora 32 and later), Wayland or X11 |
| `paintc-0.1.5-windows-x64-setup.exe` | Windows 10 22H2 or Windows 11, x64: installer with Start menu entry and file associations |
| `paintc-0.1.5-windows-x64-portable.zip` | the same program without installation |
| `paintc-0.1.5-source.tar.gz` | source code; macOS users build from it (docs/BUILDING.md, section macOS) |
| `SHA256SUMS.txt` | SHA-256 of every file above |

## Updating

Copies of 0.1.4 offer this update on their own the next time they start
(AppImage and Windows installer install it, the Flatpak updates from its
repository).

## What changed

* **Drag and drop on Wayland** (#4). Files dragged from most file managers
  were dropped silently: SDL 3.4.18 picked the plain text version of the
  drag and read it as file links. paint.c now builds SDL with the upstream
  fix. Files handed over as text (`file://` links or paths) also count.
* **Paste into Layer** (#4). One image dropped on an open image now asks
  Open, Add Layers, Paste into Layer or Cancel. Paste into Layer pastes it
  into the active layer like Edit > Paste, ready to move.
* **Save As type with the system file dialog** (#4). The portal file
  dialog never told paint.c which type was picked, so `pic.pdn` stayed a
  .pdn. paint.c's SDL now reads the chosen type from the portal. zenity
  cannot report it at all, so on Linux paint.c uses the portal or its own
  dialog; `PAINTC_FILE_DIALOG=system` brings zenity back.
* The Flatpak builds the same patched SDL 3.4.18 instead of the runtime's
  SDL.

## Platforms and how they were verified

Same platforms as 0.1.0. Every CTest entry passes on Debian 13, including
new tests for Paste into Layer and text drops. The portal change was run
against a test FileChooser portal on a private D-Bus session (a .pdn name
with PNG picked saves as PNG). The Flatpak bundle builds with Wayland,
libdecor and D-Bus support in its SDL.

## Checksums (SHA-256)

```
@CHECKSUMS@
```

`SHA256SUMS.txt` in the release has the same lines; check with
`sha256sum -c SHA256SUMS.txt` (Linux) or `shasum -a 256 -c SHA256SUMS.txt`
(macOS).

## License and attribution

paint.c is MIT licensed (`LICENSE`). `NOTICE` carries the MIT attribution
of the algorithms re-implemented from Paint.NET 3.36. Every package has a
`licenses` folder with paint.c's license, the NOTICE and the license texts
of every bundled component, as in 0.1.0.
