#!/usr/bin/env bash
# Builds .deb and .rpm packages for the Oskel engine from a staged install tree.
#
# Usage: package-linux.sh <version> <stage-dir> <out-dir>
#
#   stage-dir  the tree produced by `cmake --install --prefix <dir>`, i.e.
#              <dir>/bin/oskel and <dir>/share/oskel/std/*.oskl
#   out-dir    where the .deb and .rpm are written
#
# The package layout mirrors the staged tree under the filesystem root:
#
#   /usr/bin/oskel
#   /usr/bin/liboskel-frontend.so   (the private LSP ABI library)
#   /usr/share/oskel/std/*.oskl
#   /usr/share/oskelp/src/oskelp/*.oskl   (the Oskel oskelp implementation)
#   /usr/lib/oskel/ui/*          (bundled SDL3 and Skia shim)
#   /usr/share/icons/hicolor/*/apps/oskel.png
#   /usr/share/icons/hicolor/*/mimetypes/text-x-oskel.png
#   /usr/share/mime/packages/oskel.xml
#
# `standardLibraryDir` looks for `../share/oskel/std` relative to the
# executable, so `/usr/bin/oskel` resolves `/usr/share/oskel/std` with no
# environment variable. The icons and the MIME entry are the Linux counterpart
# of the Windows `.oskl` association: the artwork is rendered by
# `assets/make-icons.py`, which the drift test `tests/check_icons.cmake` guards.
#
# `dpkg-deb` ships on every Debian/Ubuntu image. `rpmbuild` does not ship on
# the Ubuntu runner, so it is installed on demand; the RPM is skipped, not
# failed, if it cannot be installed, so a missing network never breaks the
# rest of the release.
set -euo pipefail

if [ "$#" -ne 3 ]; then
  echo "usage: $0 <version> <stage-dir> <out-dir>" >&2
  exit 2
fi

version="$1"
stage="$(cd "$2" && pwd)"
out="$3"
mkdir -p "$out"
out="$(cd "$out" && pwd)"

if [ ! -x "$stage/bin/oskel" ]; then
  echo "package-linux: $stage/bin/oskel not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelc" ]; then
  echo "package-linux: $stage/bin/oskelc not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelld" ]; then
  echo "package-linux: $stage/bin/oskelld not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelp" ]; then
  echo "package-linux: $stage/bin/oskelp not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskeldoc" ]; then
  echo "package-linux: $stage/bin/oskeldoc not found; did the install step run?" >&2
  exit 1
fi
if [ ! -f "$stage/share/oskel/std/math.oskl" ]; then
  echo "package-linux: $stage/share/oskel/std/math.oskl not found" >&2
  exit 1
fi
if [ ! -f "$stage/share/oskelp/src/oskelp/main.oskl" ]; then
  echo "package-linux: $stage/share/oskelp/src/oskelp/main.oskl not found" >&2
  exit 1
fi
if [ ! -f "$stage/share/oskeldoc/src/oskeldoc/main.oskl" ]; then
  echo "package-linux: $stage/share/oskeldoc/src/oskeldoc/main.oskl not found" >&2
  exit 1
fi
if [ ! -d "$stage/lib/oskel/ui" ]; then
  echo "package-linux: $stage/lib/oskel/ui not found; build with the bundled UI dependencies" >&2
  exit 1
fi

# Debian versions may contain `-`, but it separates the upstream version from
# the revision, so a pre-release tag (`0.1.0-rc1`) is rewritten with `~`, which
# sorts *before* the final `0.1.0` — the ordering a pre-release wants. This is
# the version recorded in the package control file, which is what `dpkg`
# compares.
deb_version="${version//-/\~}"

# GitHub rewrites `~` to `.` in release asset names, which would make the
# uploaded `.deb` not match its line in `SHA256SUMS`. Name the file with the
# safe form instead; only the control file keeps the `~`.
deb_file_version="${deb_version//\~/.}"

# RPM splits Version and Release at the first `-`, and Version may not contain
# one at all, so `0.1.0-rc1` becomes Version `0.1.0` + Release `0.rc1`, and a
# plain `0.1.0` stays Release `1`.
case "$version" in
  *-*) rpm_version="${version%%-*}"; rpm_release="0.${version#*-}" ;;
  *)   rpm_version="$version";       rpm_release="1" ;;
esac

rpm_lsp_lib_line=""
if [ -f "$stage/bin/liboskel-frontend.so" ]; then
  rpm_lsp_lib_line="/usr/bin/liboskel-frontend.so"
fi

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# The icon sizes both packages install, and the two names a desktop needs: the
# application icon and the MIME icon the `.oskl` type refers to.
icon_sizes="16 24 32 48 64 128 256"
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

# Copies the hicolor tree into `$1`: `apps/oskel.png` and
# `mimetypes/text-x-oskel.png` at every size, both rendered by
# `assets/make-icons.py`.
install_icons() {
  local root="$1"
  local size
  for size in $icon_sizes; do
    install -D -m 0644 "$repo_root/assets/oskel-${size}.png" \
      "$root/usr/share/icons/hicolor/${size}x${size}/apps/oskel.png"
    install -D -m 0644 "$repo_root/assets/oskel-file-${size}.png" \
      "$root/usr/share/icons/hicolor/${size}x${size}/mimetypes/text-x-oskel.png"
  done
  install -D -m 0644 "$repo_root/packaging/linux/oskel.xml" \
    "$root/usr/share/mime/packages/oskel.xml"
}

# ---------------------------------------------------------------------- .deb
root="$work/deb"
mkdir -p "$root/DEBIAN" "$root/usr/bin" "$root/usr/share/oskel" \
  "$root/usr/share/oskelp" "$root/usr/share/oskeldoc" "$root/usr/lib/oskel"
install -m 0755 "$stage/bin/oskel" "$root/usr/bin/oskel"
install -m 0755 "$stage/bin/oskelc" "$root/usr/bin/oskelc"
install -m 0755 "$stage/bin/oskelld" "$root/usr/bin/oskelld"
install -m 0755 "$stage/bin/oskelp" "$root/usr/bin/oskelp"
install -m 0755 "$stage/bin/oskeldoc" "$root/usr/bin/oskeldoc"
install -m 0755 "$stage/bin/bindgen" "$root/usr/bin/bindgen"
install -m 0755 "$stage/bin/oskelint" "$root/usr/bin/oskelint"
install -m 0755 "$stage/bin/oskel-fmt" "$root/usr/bin/oskel-fmt"
install -m 0755 "$stage/bin/oskel-lsp" "$root/usr/bin/oskel-lsp"
if [ -f "$stage/bin/liboskel-frontend.so" ]; then
  install -m 0755 "$stage/bin/liboskel-frontend.so" "$root/usr/bin/liboskel-frontend.so"
fi
cp -a "$stage/share/oskel/std" "$root/usr/share/oskel/std"
cp -a "$stage/share/oskelp/src" "$root/usr/share/oskelp/src"
cp -a "$stage/share/oskeldoc/src" "$root/usr/share/oskeldoc/src"
cp -a "$stage/lib/oskel/ui" "$root/usr/lib/oskel/ui"
install_icons "$root"

# The icon and MIME databases are rebuilt by the system, not by this script:
# `dpkg-deb` only unpacks files, so the triggers below are what make a freshly
# installed `.oskl` type appear without a reboot.
cat > "$root/DEBIAN/triggers" <<'EOF'
activate-noawait update-mime-database
activate-noawait gtk-update-icon-cache /usr/share/icons/hicolor
EOF

installed_size="$(du -sk "$root" | cut -f1)"
cat > "$root/DEBIAN/control" <<EOF
Package: oskel
Version: $deb_version
Section: devel
Priority: optional
Architecture: amd64
Maintainer: Oskel contributors <noreply@example.com>
Installed-Size: $installed_size
Homepage: https://github.com/yasmramos/Oskel
Description: Oskel programming language engine
 The Oskel development engine and its standard library. Oskel is a dynamic,
 general-purpose language with a Lua-style bytecode architecture.
EOF

dpkg-deb --build --root-owner-group "$root" "$out/oskel_${deb_file_version}_amd64.deb"
echo "wrote $out/oskel_${deb_file_version}_amd64.deb"

# ---------------------------------------------------------------------- .rpm
if ! command -v rpmbuild >/dev/null 2>&1; then
  if command -v apt-get >/dev/null 2>&1; then
    echo "package-linux: installing rpmbuild"
    sudo apt-get update -qq
    sudo apt-get install -y -qq rpm
  fi
fi

if ! command -v rpmbuild >/dev/null 2>&1; then
  echo "package-linux: rpmbuild unavailable, skipping the .rpm" >&2
  exit 0
fi

rpm_top="$work/rpm"
mkdir -p "$rpm_top"/{BUILD,RPMS,SOURCES,SPECS,SRPMS}

# `rpmbuild` runs `%install` in its own shell, so the helper function above is
# not available there: the icon lines are generated with the repository's
# absolute path already expanded and pasted into the spec.
rpm_icon_lines="$work/rpm-icons.spec"
: > "$rpm_icon_lines"
for size in $icon_sizes; do
  printf 'install -D -m 0644 "%s/assets/oskel-%s.png" %%{buildroot}/usr/share/icons/hicolor/%sx%s/apps/oskel.png\n' \
    "$repo_root" "$size" "$size" "$size" >> "$rpm_icon_lines"
  printf 'install -D -m 0644 "%s/assets/oskel-file-%s.png" %%{buildroot}/usr/share/icons/hicolor/%sx%s/mimetypes/text-x-oskel.png\n' \
    "$repo_root" "$size" "$size" "$size" >> "$rpm_icon_lines"
done
printf 'install -D -m 0644 "%s/packaging/linux/oskel.xml" %%{buildroot}/usr/share/mime/packages/oskel.xml\n' \
  "$repo_root" >> "$rpm_icon_lines"

cat > "$rpm_top/SPECS/oskel.spec" <<EOF
Name:           oskel
Version:        $rpm_version
Release:        $rpm_release
Summary:        Oskel programming language engine
License:        MIT
URL:            https://github.com/yasmramos/Oskel
BuildArch:      x86_64

%description
The Oskel development engine and its standard library. Oskel is a dynamic,
general-purpose language with a Lua-style bytecode architecture.

%install
mkdir -p %{buildroot}/usr/bin %{buildroot}/usr/share/oskel \
  %{buildroot}/usr/share/oskelp %{buildroot}/usr/share/oskeldoc %{buildroot}/usr/lib/oskel
install -m 0755 "$stage/bin/oskel" %{buildroot}/usr/bin/oskel
install -m 0755 "$stage/bin/oskelc" %{buildroot}/usr/bin/oskelc
install -m 0755 "$stage/bin/oskelld" %{buildroot}/usr/bin/oskelld
install -m 0755 "$stage/bin/oskelp" %{buildroot}/usr/bin/oskelp
install -m 0755 "$stage/bin/oskeldoc" %{buildroot}/usr/bin/oskeldoc
install -m 0755 "$stage/bin/bindgen" %{buildroot}/usr/bin/bindgen
install -m 0755 "$stage/bin/oskelint" %{buildroot}/usr/bin/oskelint
install -m 0755 "$stage/bin/oskel-fmt" %{buildroot}/usr/bin/oskel-fmt
install -m 0755 "$stage/bin/oskel-lsp" %{buildroot}/usr/bin/oskel-lsp
if [ -f "$stage/bin/liboskel-frontend.so" ]; then
  install -m 0755 "$stage/bin/liboskel-frontend.so" %{buildroot}/usr/bin/liboskel-frontend.so
fi
cp -a "$stage/share/oskel/std" %{buildroot}/usr/share/oskel/std
cp -a "$stage/share/oskelp/src" %{buildroot}/usr/share/oskelp/src
cp -a "$stage/share/oskeldoc/src" %{buildroot}/usr/share/oskeldoc/src
cp -a "$stage/lib/oskel/ui" %{buildroot}/usr/lib/oskel/ui
$(cat "$rpm_icon_lines")

%files
/usr/bin/oskel
/usr/bin/oskelc
/usr/bin/oskelld
/usr/bin/oskelp
/usr/bin/oskeldoc
/usr/bin/bindgen
/usr/bin/oskelint
/usr/bin/oskel-fmt
/usr/bin/oskel-lsp
$rpm_lsp_lib_line
/usr/share/oskel/std
/usr/share/oskelp/src
/usr/share/oskeldoc/src
/usr/lib/oskel/ui
/usr/share/icons/hicolor/*/apps/oskel.png
/usr/share/icons/hicolor/*/mimetypes/text-x-oskel.png
/usr/share/mime/packages/oskel.xml

%changelog
* Thu Jan 01 2026 Oskel contributors <noreply@example.com> - $rpm_version-$rpm_release
- Automated release build.
EOF

rpmbuild --define "_topdir $rpm_top" -bb "$rpm_top/SPECS/oskel.spec"
rpm_file="$(find "$rpm_top/RPMS" -name '*.rpm' | head -n1)"
cp "$rpm_file" "$out/oskel-${rpm_version}-${rpm_release}.x86_64.rpm"
echo "wrote $out/oskel-${rpm_version}-${rpm_release}.x86_64.rpm"
