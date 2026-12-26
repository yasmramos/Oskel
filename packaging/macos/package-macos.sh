#!/usr/bin/env bash
# Builds a .pkg installer and a .dmg disk image for the Oskel engine on macOS.
#
# Usage: package-macos.sh <version> <stage-dir> <out-dir>
#
#   stage-dir  the tree produced by `cmake --install --prefix <dir>`, i.e.
#              <dir>/bin/oskel and <dir>/share/oskel/std/*.oskl
#   out-dir    where the .pkg and .dmg are written
#
# Both payloads install the same layout as the Linux packages, under
# /usr/local (the conventional prefix for hand-installed Unix software):
#
#   /usr/local/bin/oskel
#   /usr/local/bin/liboskel-frontend.dylib   (the private LSP ABI library)
#   /usr/local/share/oskel/std/*.oskl
#   /usr/local/share/oskelp/src/oskelp/*.oskl   (the Oskel oskelp implementation)
#   /usr/local/lib/oskel/ui/*    (bundled SDL3 and Skia shim)
#   /usr/local/lib/oskel/tls/*   (bundled OpenSSL and the TLS bridge)
#   /usr/local/share/bash-completion/completions/{oskel,oskelp,oskel-fmt}
#   /usr/local/share/zsh/site-functions/_{oskel,oskelp,oskel-fmt}
#   /usr/local/share/fish/vendor_completions.d/{oskel,oskelp,oskel-fmt}.fish
#
# `standardLibraryDir` looks for `../share/oskel/std` relative to the
# executable, so `/usr/local/bin/oskel` resolves `/usr/local/share/oskel/std`
# with no environment variable.
#
# `pkgbuild`, `productbuild` and `hdiutil` ship with the Xcode command-line
# tools, which the macOS runner image already has. The .pkg is unsigned: it
# installs locally, but Gatekeeper will warn when it is downloaded, which is
# expected until the project has a Developer ID certificate.
set -euo pipefail

if [ "$#" -ne 3 ]; then
  echo "usage: $0 <version> <stage-dir> <out-dir>" >&2
  exit 2
fi

version="${1#v}"
stage="$(cd "$2" && pwd)"
out="$3"
mkdir -p "$out"
out="$(cd "$out" && pwd)"

if [ ! -x "$stage/bin/oskel" ]; then
  echo "package-macos: $stage/bin/oskel not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelc" ]; then
  echo "package-macos: $stage/bin/oskelc not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelld" ]; then
  echo "package-macos: $stage/bin/oskelld not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelv" ]; then
  echo "package-macos: $stage/bin/oskelv not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/bindgen" ]; then
  echo "package-macos: $stage/bin/bindgen not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelint" ]; then
  echo "package-macos: $stage/bin/oskelint not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskel-fmt" ]; then
  echo "package-macos: $stage/bin/oskel-fmt not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskel-lsp" ]; then
  echo "package-macos: $stage/bin/oskel-lsp not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskelp" ]; then
  echo "package-macos: $stage/bin/oskelp not found; did the install step run?" >&2
  exit 1
fi
if [ ! -x "$stage/bin/oskeldoc" ]; then
  echo "package-macos: $stage/bin/oskeldoc not found; did the install step run?" >&2
  exit 1
fi
if [ ! -f "$stage/share/oskel/std/math.oskl" ]; then
  echo "package-macos: $stage/share/oskel/std/math.oskl not found" >&2
  exit 1
fi
if [ ! -f "$stage/share/oskelp/src/oskelp/main.oskl" ]; then
  echo "package-macos: $stage/share/oskelp/src/oskelp/main.oskl not found" >&2
  exit 1
fi
if [ ! -f "$stage/share/oskeldoc/src/oskeldoc/main.oskl" ]; then
  echo "package-macos: $stage/share/oskeldoc/src/oskeldoc/main.oskl not found" >&2
  exit 1
fi
if [ ! -f "$stage/share/bindgen/src/bindgen/main.oskl" ]; then
  echo "package-macos: $stage/share/bindgen/src/bindgen/main.oskl not found" >&2
  exit 1
fi
if [ ! -d "$stage/lib/oskel/ui" ]; then
  echo "package-macos: $stage/lib/oskel/ui not found; build with the bundled UI dependencies" >&2
  exit 1
fi
if [ ! -d "$stage/lib/oskel/tls" ]; then
  echo "package-macos: $stage/lib/oskel/tls not found; build with the bundled TLS dependencies" >&2
  exit 1
fi

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# The icon lives beside the standard library so it travels with the install:
# a CLI has no app bundle to carry it, and the `.icns` is what a user drags onto
# a Dock alias or a Finder favourite. `assets/make-icons.py` renders it.
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

# `base` is the share directory the payload installs into: the `.pkg` uses
# `/usr/local/share`, and the drag-and-drop `.dmg` carries the same tree under
# its own `share/`.
completion_tools="oskel oskelp oskel-fmt"

install_completions() {
  local base="$1"
  local tool
  # BSD `install` has no `-D`; the directories are made once, then each file is
  # copied. The Linux script can spell `install -D` because GNU install has it,
  # and using it here failed the arm64 `.pkg` with `target directory ... does
  # not exist` before anything was packaged.
  install -d "$base/bash-completion/completions" "$base/zsh/site-functions" \
    "$base/fish/vendor_completions.d"
  for tool in $completion_tools; do
    install -m 0644 "$repo_root/packaging/completions/${tool}.bash" \
      "$base/bash-completion/completions/${tool}"
    install -m 0644 "$repo_root/packaging/completions/_${tool}" \
      "$base/zsh/site-functions/_${tool}"
    install -m 0644 "$repo_root/packaging/completions/${tool}.fish" \
      "$base/fish/vendor_completions.d/${tool}.fish"
  done
}

# A fresh payload root: `pkgbuild` refuses to build from a directory that
# already holds package metadata from a previous run.
payload="$work/payload"
mkdir -p "$payload/usr/local/bin" "$payload/usr/local/share/oskel" \
  "$payload/usr/local/share/oskelp" "$payload/usr/local/share/oskeldoc" \
  "$payload/usr/local/share/bindgen" "$payload/usr/local/lib/oskel"
install -m 0755 "$stage/bin/oskel" "$payload/usr/local/bin/oskel"
install -m 0755 "$stage/bin/oskelc" "$payload/usr/local/bin/oskelc"
install -m 0755 "$stage/bin/oskelld" "$payload/usr/local/bin/oskelld"
install -m 0755 "$stage/bin/oskelv" "$payload/usr/local/bin/oskelv"
install -m 0755 "$stage/bin/oskelp" "$payload/usr/local/bin/oskelp"
install -m 0755 "$stage/bin/oskeldoc" "$payload/usr/local/bin/oskeldoc"
install -m 0755 "$stage/bin/bindgen" "$payload/usr/local/bin/bindgen"
install -m 0755 "$stage/bin/oskelint" "$payload/usr/local/bin/oskelint"
install -m 0755 "$stage/bin/oskel-fmt" "$payload/usr/local/bin/oskel-fmt"
install -m 0755 "$stage/bin/oskel-lsp" "$payload/usr/local/bin/oskel-lsp"
if [ -f "$stage/bin/liboskel-frontend.dylib" ]; then
  install -m 0755 "$stage/bin/liboskel-frontend.dylib"     "$payload/usr/local/bin/liboskel-frontend.dylib"
fi
cp -a "$stage/share/oskel/std" "$payload/usr/local/share/oskel/std"
cp -a "$stage/share/oskelp/src" "$payload/usr/local/share/oskelp/src"
cp -a "$stage/share/oskeldoc/src" "$payload/usr/local/share/oskeldoc/src"
cp -a "$stage/share/bindgen/src" "$payload/usr/local/share/bindgen/src"
cp -a "$stage/lib/oskel/ui" "$payload/usr/local/lib/oskel/ui"
cp -a "$stage/lib/oskel/tls" "$payload/usr/local/lib/oskel/tls"
install -m 0644 "$repo_root/assets/oskel.icns" \
  "$payload/usr/local/share/oskel/oskel.icns"
install_completions "$payload/usr/local/share"

# ---------------------------------------------------------------------- .pkg
pkg_root="$work/pkg"
mkdir -p "$pkg_root"
pkgbuild \
  --root "$payload" \
  --identifier "org.oskel-lang.oskel" \
  --version "$version" \
  --install-location "/" \
  "$pkg_root/oskel-component.pkg"

cat > "$work/distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="1">
  <title>Oskel $version</title>
  <organization>org.oskel-lang</organization>
  <domains enable_localSystem="true"/>
  <options customize="never" require-scripts="false" hostArchitectures="arm64,x86_64"/>
  <choices-outline>
    <line choice="default">
      <line choice="org.oskel-lang.oskel"/>
    </line>
  </choices-outline>
  <choice id="default"/>
  <choice id="org.oskel-lang.oskel" visible="false">
    <pkg-ref id="org.oskel-lang.oskel"/>
  </choice>
  <pkg-ref id="org.oskel-lang.oskel" version="$version" onConclusion="none">oskel-component.pkg</pkg-ref>
</installer-gui-script>
EOF

productbuild \
  --distribution "$work/distribution.xml" \
  --package-path "$pkg_root" \
  "$out/oskel-${version}.pkg"
echo "wrote $out/oskel-${version}.pkg"

# ---------------------------------------------------------------------- .dmg
# A drag-and-drop image: the engine tree plus a symlink to /usr/local, so the
# user can drag `oskel`, `share` and `lib` into place. The .pkg above is the scripted
# alternative for a one-click install.
dmg_src="$work/dmg"
mkdir -p "$dmg_src"
install -m 0755 "$stage/bin/oskel" "$dmg_src/oskel"
install -m 0755 "$stage/bin/oskelld" "$dmg_src/oskelld"
install -m 0755 "$stage/bin/oskelv" "$dmg_src/oskelv"
install -m 0755 "$stage/bin/oskelp" "$dmg_src/oskelp"
install -m 0755 "$stage/bin/oskeldoc" "$dmg_src/oskeldoc"
install -m 0755 "$stage/bin/bindgen" "$dmg_src/bindgen"
install -m 0755 "$stage/bin/oskelint" "$dmg_src/oskelint"
install -m 0755 "$stage/bin/oskel-fmt" "$dmg_src/oskel-fmt"
install -m 0755 "$stage/bin/oskel-lsp" "$dmg_src/oskel-lsp"
if [ -f "$stage/bin/liboskel-frontend.dylib" ]; then
  install -m 0755 "$stage/bin/liboskel-frontend.dylib"     "$dmg_src/liboskel-frontend.dylib"
fi
cp -a "$stage/share" "$dmg_src/share"
cp -a "$stage/lib" "$dmg_src/lib"
install -m 0644 "$repo_root/assets/oskel.icns" "$dmg_src/share/oskel/oskel.icns"
install_completions "$dmg_src/share"
ln -s /usr/local "$dmg_src/usr-local"

hdiutil create \
  -volname "Oskel $version" \
  -srcfolder "$dmg_src" \
  -ov -format UDZO \
  "$out/oskel-${version}.dmg"
echo "wrote $out/oskel-${version}.dmg"
