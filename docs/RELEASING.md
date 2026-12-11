# Releasing Oskel

This document is the checklist for cutting a release. The release itself is
**tag-driven**: pushing a `v*` tag is what publishes it. There is no manual
upload step.

## 1. Version

`0.6.0` is the single source of truth for the version in `include/version.h`
(`OSKEL_VERSION`) and `CMakeLists.txt` (`project(oskel VERSION 0.6.0 ...)`).
`src/main.cpp` reads the header, so the binary's `--version`, the installers and
the package names can never drift. The CMake configure step **fails** when the
two disagree, and the `version_consistency` test checks the built binary prints
the value.

Before a release, confirm the version:

```sh
grep '^project(' CMakeLists.txt
./build/oskel --version        # must match
```

The CI derives the version from the tag when releasing (`v0.1.0` → `0.1.0`) and
from `CMakeLists.txt` on a branch push or pull request, so a branch build is
packaged as `0.6.0` too.

## 2. Pre-flight

From a clean checkout of `main`, build the bundled UI dependencies first so
the local build matches the artifacts:

```sh
python3 tools/prepare_ui_deps.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
(cd build && ctest --output-on-failure)   # all tests must pass
```

`prepare_ui_deps.py` prints the `CMAKE_PREFIX_PATH` it installed; export that
value before configuring if CMake does not see it. The release SDK must contain
`lib/oskel/ui` with SDL3 and `libskia_shim`; the `install_stdlib` test fails when
that directory is missing.

- The suite is green on Linux, Windows and macOS (arm64 and Intel); the CI runs
  all four jobs.
- The AOT execution tests (`oskel.build_binary`) run on Linux x86-64 only and
  skip themselves elsewhere.
- The hosted-mode tests build and run on Linux, Windows and Intel macOS x86-64.
  The arm64 macOS runner builds the x86-64 Mach-O image and checks its libSystem
  dependency but does not run it (that needs Rosetta).
- Update `CHANGELOG.md`: move the entries under `[Unreleased]` into a new
  `[x.y.z] - YYYY-MM-DD` section and leave `[Unreleased]` empty.

### Icons

Every icon in the tree is rendered, never hand-edited. `assets/make-icons.py`
(standard library only) draws one piece of geometry into the PNG set, the
Windows `.ico`, the macOS `.icns`, the vector mark and the editor's assets:

```sh
python3 assets/make-icons.py           # rewrite every asset
python3 assets/make-icons.py --check   # what CTest `icons` runs
```

The `icons` test fails when a committed asset no longer matches the generator
and when a packaging format stops referencing one, so a colour change without a
re-render, or a package that drops `oskel.ico`, is caught on every runner
instead of on the platform that builds the artifact. Each format ships the mark:

- **Windows.** `packaging/windows/oskel.rc.in` embeds the `.ico` in all six
  executables (resource id 1) and CMake installs it to `bin`, which is what the
  Inno Setup script uses for the wizard, the uninstall entry and the `.oskl`
  association. The `.ico` keeps DIB frames up to 128 px and a PNG frame at 256,
  the layout Inno Setup and `rc.exe` both read.
- **Linux.** The `.deb` and `.rpm` install `oskel.png` and `text-x-oskel.png`
  at seven sizes under `/usr/share/icons/hicolor`, plus
  `packaging/linux/oskel.xml`, which gives `.oskl` the `text/x-oskel` type. The
  `.deb` declares the `update-mime-database`/`gtk-update-icon-cache` triggers,
  so a hand-built package refreshes both caches on install.
- **macOS.** A CLI has no app bundle to carry an icon, so the `.icns` ships at
  `/usr/local/share/oskel/oskel.icns` in both the `.pkg` payload and the `.dmg`.
- **VS Code.** `editors/vscode/icons/oskel.png` is the marketplace icon (it
  refuses SVG), `oskel.svg` is the language icon and
  `editors/vscode/fileicons/oskel-icon-theme.json` maps the `.oskl` extension to
  `oskel-file.svg`, which is what puts the mark on a file in the explorer.

## 3. Cut the release

There is one long-lived branch, `main` (see `CONVENTIONS.md` §2): every task
lands there through a pull request, and shipping means the code that is tagged
is on `main`:

```sh
git checkout main
git pull --rebase origin main
# a release/x.y.z PR lands here first if the line needed stabilising

git tag -a v0.6.0 -m "Oskel 0.6.0"
git push origin v0.6.0
```

The tag push triggers `.github/workflows/artifacts.yml`, which:

1. builds and tests on Linux, Windows and macOS (arm64 and Intel);
2. packages the engine (`oskel` + `share/oskel/std`), the Windows installer,
   the Linux `.deb`/`.rpm`, the arm64 macOS `.pkg`/`.dmg`, the VS Code
   extension (`.vsix`) and the NetBeans module (`.nbm`);
3. creates the GitHub Release with `--generate-notes` and a `SHA256SUMS` file.

Only a tag publishes. The workflow does not run on a pull request or a branch
push: it also runs nightly at 02:00 UTC and on a manual `workflow_dispatch`,
and those two stop at the artifacts.

Do **not** create the release in the GitHub UI first. The workflow creates it
from the tag, and it now reuses an existing release instead of failing, but a
UI-created release (a pre-release, or one with hand-written notes) is a second
source of truth for the same tag. Let the tag create it.

When the release already exists, the workflow edits it before uploading: the
title is set to the tag, and the pre-release/latest flags are derived from the
tag itself, so a `-` in the name (`v0.2.0-rc1`) keeps it a pre-release and every
other tag becomes a final release marked "Latest". This exists because a
hand-made `v0.2.0` release was published as a pre-release, which hides it from
the "Latest" slot and from `gh release download` defaults even though its assets
are correct.

## 4. Verify

- Watch the run: `gh run watch` (or the Actions tab).
- Check that the release is final and is the "Latest" one. A pre-release flag
  survives an upload and silently hides a final release from the "Latest" slot:

  ```sh
  gh release view v0.6.0 --json isPrerelease,isDraft,assets \
    -q '.isPrerelease, .isDraft, (.assets | length)'
  gh api repos/yasmramos/Oskel/releases/latest -q '.tag_name'
  ```

  A final release prints `false`, `false`, `11` and then its own tag.
- Check the release assets:

  ```sh
  gh release view v0.6.0
  ```

- Install the NetBeans module from the `.nbm` in the IDE: *Tools -> Plugins ->
  Downloaded -> Add Plugins*, select `org-netbeans-modules-oskel.nbm` and
  install it. The file is unsigned, so the plugin manager asks for confirmation;
  that is the expected prompt, not a broken package.

- Download and verify the checksums:

  ```sh
  gh release download v0.6.0
  sha256sum -c SHA256SUMS
  ```

- Smoke-test one engine archive:

  ```sh
  tar -xzf oskel-linux-x64.tar.gz -C /tmp/oskel-check
  /tmp/oskel-check/bin/oskel --version
  # `-e` takes a statement, so the trailing `;` is required.
  /tmp/oskel-check/bin/oskel -e 'print("ok");'
  # the compiler ships beside the engine and must emit a working binary
  /tmp/oskel-check/bin/oskelc --version
  printf 'print("ok");\n' > /tmp/hello.oskl
  /tmp/oskel-check/bin/oskelc /tmp/hello.oskl -o /tmp/hello
  /tmp/hello
  # the UI runtime is bundled, not installed by the user
  test -f /tmp/oskel-check/lib/oskel/ui/libskia_shim.so
  test -f /tmp/oskel-check/lib/oskel/ui/libSDL3.so
  /tmp/oskel-check/bin/oskel tests/cxxbind/skia_ui_test.oskl
  ```

## 5. Pre-release tags

A pre-release tag (`v0.1.0-rc1`) works the same way. The packaging scripts
handle the per-format quirks:

- **RPM** splits `Version` and `Release` at the first `-`, and `Version` may
  not contain one, so `0.1.0-rc1` becomes `Version: 0.1.0` +
  `Release: 0.rc1`.
- **deb** rewrites `-` as `~` in its control file so the pre-release sorts
  before the final `0.1.0`. GitHub rewrites `~` to `.` in asset names, so the
  uploaded file name uses `.` while the control file keeps `~`.

## 6. Dry-run the pipeline

To exercise the whole release path without shipping anything, push a throwaway
tag, confirm the assets and `sha256sum -c SHA256SUMS`, then delete the release
**and** the tag:

```sh
git tag v0.1.0-smoketest && git push origin v0.1.0-smoketest
# ... verify ...
gh release delete v0.1.0-smoketest --yes
git push origin :refs/tags/v0.1.0-smoketest
git tag -d v0.1.0-smoketest
```

A failed run can leave a draft release behind; delete that too. Do not leave
test tags or drafts.

## 7. After the release

- Bump the version in `CMakeLists.txt` and `editors/vscode/package.json` for
  the next development cycle if the release closes a line.
- If a `release/x.y.z` branch was used, make sure its changelog entry and
  version bump reached `main` before the tag, so nothing is lost.
