# paint.c 0.1.4

paint.c now updates itself, plus fixes for the three issues reported on 0.1.3.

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
| `paintc-0.1.4-linux-x86_64.flatpak` | Linux x86_64 with Flatpak, without the repository (no automatic updates); the runtime (org.freedesktop.Platform 26.08) comes from Flathub |
| `paintc-0.1.4-linux-x86_64.AppImage` | Linux x86_64 with glibc 2.31 or newer (Ubuntu 20.04, Debian 11, Fedora 32 and later), Wayland or X11 |
| `paintc-0.1.4-windows-x64-setup.exe` | Windows 10 22H2 or Windows 11, x64: installer with Start menu entry and file associations |
| `paintc-0.1.4-windows-x64-portable.zip` | the same program without installation |
| `paintc-0.1.4-source.tar.gz` | source code; macOS users build from it (docs/BUILDING.md, section macOS) |
| `SHA256SUMS.txt` | SHA-256 of every file above |

## What changed

* **Updates at startup.** When paint.c starts it asks GitHub for the
  latest release. If there is a newer one, a question offers to update:
  * AppImage: downloads the new AppImage, checks its SHA-256 against the
    release, replaces the old file and offers a restart.
  * Windows installer: downloads the new setup and runs it when paint.c
    closes (right away with Install now).
  * Flatpak: opens your software center on paint.c (the Flatpak now has
    network access for this check).
  * Portable zip and source builds: opens the release page.

  "Not now" skips it until the next start. `PAINTC_NO_UPDATE_CHECK=1`
  turns the check off. Copies of 0.1.3 and older have no updater, so
  this one update is by hand.
* **Built-in Open / Save As dialog** (#1). Desktops without
  xdg-desktop-portal or zenity (labwc and other bare compositors) showed no
  dialog at all; paint.c now falls back to its own. `PAINTC_FILE_DIALOG=builtin`
  always uses it.
* **Save As type changes the extension** (#2). Picking another type while
  the name still has the proposed extension saves `pic.pdn` as `pic.png`.
  A different extension you typed yourself still wins. The type list could
  also pick the wrong format when the default type was moved to its top.
* **Right click menu in text fields** (#3): Cut, Copy, Paste and Select
  All, the hex color field included. Without a selection it acts on the
  whole value.

## Platforms and how they were verified

Same platforms as 0.1.0. Every CTest entry passes on Debian 13. The update
flow was run end to end on Linux: an AppImage reporting an older version
downloaded 0.1.3 from GitHub, matched its SHA-256, replaced itself and
restarted into it. The built-in file dialog and the text field menu were
checked under Xvfb.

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
