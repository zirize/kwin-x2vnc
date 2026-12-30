#!/bin/bash
# Build kwin-x2vnc_VERSION_ARCH.deb into dist/, for this machine's architecture. Needs what the Makefile names, and
# dpkg-dev. The package runs on this distribution release and later ones: build it on the oldest to be served.
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
version=$(sed -n 's/^#define VERSION "\(.*\)"$/\1/p' src/x2vnc.h)
arch=$(dpkg --print-architecture)
mkdir -p "${1:-dist}"
out=$(realpath "${1:-dist}")
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git log -1 --format=%ct 2>/dev/null || date +%s)}
export SOURCE_DATE_EPOCH
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
root=$tmp/debian/kwin-x2vnc doc=$tmp/debian/kwin-x2vnc/usr/share/doc/kwin-x2vnc
make -s BUILD="$tmp/build" CFLAGS="-O2 -g -ffile-prefix-map=$tmp=." PREFIX=/usr DESTDIR="$root" install
strip --strip-unneeded "$root/usr/bin/kwin-x2vnc"
gzip -9n "$root/usr/share/man/man1/kwin-x2vnc.1"
install -d "$root/DEBIAN" "$doc"
install -m 644 docs/x2vnc-compat.md "$doc/"
cat >"$doc/copyright" <<END
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: kwin-x2vnc
Source: https://github.com/zirize/kwin-x2vnc

Files: *
Copyright: 2026 zirize
License: GPL-2.0-or-later
 On Debian systems, the full text of the GNU General Public License version 2
 is in /usr/share/common-licenses/GPL-2.
END
printf 'Source: kwin-x2vnc\n\nPackage: kwin-x2vnc\nArchitecture: any\n' >"$tmp/debian/control"
libs=$(cd "$tmp" && dpkg-shlibdeps -O debian/kwin-x2vnc/usr/bin/kwin-x2vnc | sed -n 's/^shlibs:Depends=//p')
cat >"$root/DEBIAN/control" <<END
Package: kwin-x2vnc
Version: $version
Architecture: $arch
Maintainer: zirize <zirize@users.noreply.github.com>
Installed-Size: $(du -sk --exclude=DEBIAN "$root" | cut -f1)
Depends: $libs, kwin-wayland (>= 4:6.1), xdg-desktop-portal-kde (>= 6.1)
Recommends: tigervnc-tools
Section: net
Priority: optional
Homepage: https://github.com/zirize/kwin-x2vnc
Description: use this mouse and keyboard on a VNC desktop over the screen edge
 Push the pointer over an edge or into a corner of the KDE Plasma Wayland
 desktop, and the mouse and keyboard drive the desktop of a VNC server, as if
 its screen stood next to this one. No picture is transferred.
 .
 It follows x2vnc, which works on X11 only, in its options and behaviour.
END
dpkg-deb --root-owner-group -Zxz --build "$root" "$out/kwin-x2vnc_${version}_$arch.deb"
