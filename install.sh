#!/bin/bash
# install.sh [--uninstall]: puts the program into ~/.local/lib/vphone-launcher, the command `ios` into ~/.local/bin and the app into the launcher. No root. An update is the same again: phones and
# iOS versions are elsewhere, in ~/.local/share/vphone-launcher, and stay, also with --uninstall.
set -e; H=$(dirname "$(realpath "$0")"); S=${XDG_DATA_HOME:-$HOME/.local/share}; P=$HOME/.local/lib/vphone-launcher; B=$HOME/.local/bin; DATA=$S/vphone-launcher; A=$S/applications/vphone-launcher.desktop; I=$S/icons/hicolor/scalable/apps/vphone-launcher.svg
die() { echo "install.sh: $*" >&2; exit 1; }
for p in /proc/[0-9]*/exe; do case $(readlink "$p" 2>/dev/null) in "$P"/*) die "a phone or the app runs: close them first";; esac; done
mine() { [ ! -e "$B/ios" ] && [ ! -L "$B/ios" ] || [ "$(readlink "$B/ios")" = "$P/ios" ]; }
if [ "$1" = --uninstall ]; then if mine; then rm -f "$B/ios"; fi; rm -rf "${P:?}" "$A" "$I"; echo "Removed. The phones and iOS versions are still in $DATA."; exit; fi
[ -z "$1" ] || die "$1? (--uninstall, or nothing)"
[ "$H" != "$P" ] || die "this is the installed copy"
[ "$(uname -m)" = x86_64 ] || die "this needs a 64-bit PC (x86_64)"
for f in avx2 f16c; do grep -qw $f /proc/cpuinfo || die "this processor is too old (it has no $f)"; done
for f in ios build/iosrun build/view build/vphone build/aeafs build/apfsfuse build/lib/libreims_vgpu_c.so; do [ -e "$H/$f" ] || die "$f is missing: ./build.sh makes it"; done
mine || die "$B/ios is another program: move it away first"
bad=(); for t in python3 pasta fusermount3 systemd-run setsid nsenter; do command -v $t > /dev/null || bad+=("$t"); done
for f in iosrun view vphone aeafs apfsfuse lib/libreims_vgpu_c.so; do while read -r l; do bad+=("$l"); done < <(ldd "$H/build/$f" 2>&1 | grep -E 'not found' | sed -E 's/^\s+//' | sort -u); done
if [ -e "$H/build/qt" ]; then while read -r l; do bad+=("$l"); done < <(LD_LIBRARY_PATH=$H/build/qt/lib ldd "$H"/build/qt/plugins/platforms/*.so 2>&1 | grep -E 'not found' | sed -E 's/^\s+//' | sort -u); fi
if [ ${#bad[@]} != 0 ]; then echo "Missing on this computer:"; printf '  %s\n' "${bad[@]}" | sort -u; Q=; [ -e "$H/build/qt" ] || Q=1; if command -v pacman > /dev/null; then echo "Arch:    sudo pacman -S --needed python btrfs-progs passt fuse3 curl libxkbcommon-x11${Q:+ qt6-declarative}"
    elif command -v apt-get > /dev/null; then echo "Debian, Ubuntu:  sudo apt install python3 btrfs-progs passt fuse3 curl libopengl0 libgl1 libegl1 libxkbcommon-x11-0 libfontconfig1 libdbus-1-3 libglib2.0-0t64"
    elif command -v dnf > /dev/null; then echo "Fedora:  sudo dnf install python3 btrfs-progs passt fuse3 curl libglvnd-opengl libglvnd-glx libglvnd-egl libxkbcommon-x11 fontconfig dbus-libs glib2${Q:+ qt6-qtdeclarative}"; elif command -v zypper > /dev/null; then echo "openSUSE:  sudo zypper install python3 btrfsprogs passt fuse3 curl libOpenGL0 libEGL1 libxkbcommon-x11-0"; fi
    echo "A missing GLIBC version means this package is newer than the system: it needs 2.39 (Ubuntu 24.04, Debian 13, Fedora 40) or what the package was built on."; exit 1; fi
[ "$(cat /proc/sys/user/max_user_namespaces 2>/dev/null || echo 1)" != 0 ] && unshare -Ur true 2>/dev/null || die "programs may not make user namespaces here, which the phones need (Ubuntu: sysctl kernel.apparmor_restrict_unprivileged_userns=0)"
[ -e /dev/fuse ] || die "/dev/fuse is missing (the kernel's FUSE)"
mkdir -p "$DATA" "$B" "${A%/*}" "${I%/*}" "${P%/*}"
case $(stat -f -c %T "$DATA") in btrfs) command -v btrfs > /dev/null || die "this disk is btrfs, and the command btrfs is missing (btrfs-progs)";; xfs) ;; *) echo "Note: this disk is not btrfs or XFS, so each new phone takes some 3 GB. On those it takes almost nothing at first.";; esac
rm -rf "$P.new"; mkdir "$P.new"; (cd "$H"; tar c --exclude=__pycache__ ios aot.sh l.sh dscsym.py install.sh VERSION README.md LICENSE LICENSES.md docs licenses app/vphone.svg build/{iosrun,view,vphone,aeafs,apfsfuse,lib} $(cd "$H"; ls -d build/qt build/qt.conf 2>/dev/null) firmware $(if [ -e "$H/.git" ]; then echo tools/{newdata,resources,services,trust,xcode,car,draw,slim}.py tools/autolock/autolock; else echo tools; fi) examples) | tar x -C "$P.new"
rm -rf "$P.old"; [ ! -e "$P" ] || mv "$P" "$P.old"; mv "$P.new" "$P"; rm -rf "$P.old"; ln -sfn "$P/ios" "$B/ios"; cp "$P/app/vphone.svg" "$I"
cat > "$A" <<D
[Desktop Entry]
Type=Application
Name=vPhone Launcher
GenericName=iPhones for app development
Comment=Run iPhones on this computer, and your apps on them
Exec="$P/build/vphone"
Icon=vphone-launcher
Terminal=false
Categories=Development;
Keywords=iPhone;iOS;Swift;
StartupWMClass=vphone-launcher
D
command -v update-desktop-database > /dev/null && update-desktop-database -q "${A%/*}" || true
echo "Installed: \"vPhone Launcher\" in the app launcher, and the command ios."; case ":$PATH:" in *":$B:"*) ;; *) echo "$B is not in your PATH: add it to use the command.";; esac
[ -n "$(ls "$DATA/systems" 2>/dev/null)" ] || echo "Next: open the app, which sets up the rest, or run: ios setup"
