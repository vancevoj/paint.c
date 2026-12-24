# paint.c 0.1.6

Browsing in the built-in Open and Save As dialog (issue #5).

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
| `paintc-0.1.6-linux-x86_64.flatpak` | Linux x86_64 with Flatpak, without the repository (no automatic updates); the runtime (org.freedesktop.Platform 26.08) comes from Flathub |
| `paintc-0.1.6-linux-x86_64.AppImage` | Linux x86_64 with glibc 2.31 or newer (Ubuntu 20.04, Debian 11, Fedora 32 and later), Wayland or X11 |
| `paintc-0.1.6-windows-x64-setup.exe` | Windows 10 22H2 or Windows 11, x64: installer with Start menu entry and file associations |
| `paintc-0.1.6-windows-x64-portable.zip` | the same program without installation |
| `paintc-0.1.6-source.tar.gz` | source code; macOS users build from it (docs/BUILDING.md, section macOS) |
| `SHA256SUMS.txt` | SHA-256 of every file above |

## Updating

Copies of 0.1.4 and 0.1.5 offer this update on their own the next time they
start (AppImage and Windows installer install it, the Flatpak updates from
its repository).

## What changed

* **Places in the built-in file dialog** (#5). The dialog paint.c uses
  when the desktop has no file chooser portal (labwc and other bare
  compositors) could only reach Home, Pictures and Documents, which do not
  exist on every system. It now has a Places list with the home folder,
  the user folders that exist (from `user-dirs.dirs`), file manager
  bookmarks (`~/.config/gtk-3.0/bookmarks`), File System (`/`) and every
  mounted drive (removable media, `/mnt` and other disk partitions); on
  Windows the drive letters.
* A `..` row at the top of every folder, Back and Up buttons, Alt+Up and
  Backspace (outside text fields) for the parent folder, Alt+Left for
  Back, and a Show hidden files option.

## Platforms and how they were verified

Same platforms as 0.1.0. Every CTest entry passes on Debian 13. The dialog
was checked under Xvfb with a home folder without Pictures or Documents, a
bookmark and a test mount table with two drives (one with a space in its
name).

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
