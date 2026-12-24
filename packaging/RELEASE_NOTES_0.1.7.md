# paint.c 0.1.7

The Flatpak installs its own updates (issue #6).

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
| `paintc-0.1.7-linux-x86_64.flatpak` | Linux x86_64 with Flatpak, without the repository (no automatic updates); the runtime (org.freedesktop.Platform 26.08) comes from Flathub |
| `paintc-0.1.7-linux-x86_64.AppImage` | Linux x86_64 with glibc 2.31 or newer (Ubuntu 20.04, Debian 11, Fedora 32 and later), Wayland or X11 |
| `paintc-0.1.7-windows-x64-setup.exe` | Windows 10 22H2 or Windows 11, x64: installer with Start menu entry and file associations |
| `paintc-0.1.7-windows-x64-portable.zip` | the same program without installation |
| `paintc-0.1.7-source.tar.gz` | source code; macOS users build from it (docs/BUILDING.md, section macOS) |
| `SHA256SUMS.txt` | SHA-256 of every file above |

## Updating

Copies of 0.1.4 to 0.1.6 offer this update when they start. The AppImage
and the Windows installer install it themselves. A Flatpak on 0.1.4 to
0.1.6 still hands the update to the software center, which fails on Linux
Mint ("No apps installed that can open appstream://..."); update that copy
once with `flatpak update io.github.vancevoj.paintc` or from the Software
Manager. From 0.1.7 on the Flatpak updates itself.

## What changed

* **Flatpak updates without a software center** (#6). The Update button
  of the update question opened an `appstream://` link, which only GNOME
  Software and KDE Discover handle. paint.c now asks the Flatpak portal
  (`org.freedesktop.portal.Flatpak`, the API Flatpak gives sandboxed apps
  to update themselves) to install the update, shows its progress, and
  offers to restart into the new version. No extra sandbox permission is
  needed. Without the portal (Flatpak before 1.6) paint.c shows the
  `flatpak update` command instead.

## Platforms and how they were verified

Same platforms as 0.1.0. Every CTest entry passes on Debian 13. The update
flow ran against a test Flatpak portal on a private D-Bus session (progress,
success with the restart offer, and a failed update), and the real portal
answered from inside the installed paint.c sandbox without extra
permissions.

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
