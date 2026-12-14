#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
target="${1:?macos-arm64, macos-x86_64 or linux-x86_64}"
version="${2:?SemVer required}"
[[ "$version" =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z]+([.-][0-9A-Za-z]+)*)?(\+[0-9A-Za-z]+([.-][0-9A-Za-z]+)*)?$ ]] || { echo 'Invalid SemVer' >&2; exit 2; }
root="$PWD"
work="$(mktemp -d "${RUNNER_TEMP:-/tmp}/obs-tally-unix.XXXXXXXX")"
mounted=0
mount="$work/mounted"
cleanup() {
    if (( mounted )); then hdiutil detach "$mount" >/dev/null || true; fi
    rm -rf -- "$work"
}
trap cleanup EXIT
cargo_dir="${CARGO_TARGET_DIR:-$root/target}"
case "$cargo_dir" in /*) ;; *) cargo_dir="$root/$cargo_dir";; esac
export CARGO_TARGET_DIR="$cargo_dir"
export RUSTFLAGS="${RUSTFLAGS:-} -C relocation-model=pic"
mkdir -p dist
linux_build() {
    [[ "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]] || { echo 'Requires Linux x86_64' >&2; return 2;}
    pkg-config --exists libobs Qt6Widgets || { echo 'Install libobs-dev and qt6-base-dev' >&2; return 2;}
    cargo build --locked --release --lib
    local plugin="$work/stage/obs-lan-tally"
    mkdir -p "$plugin/bin/64bit" "$plugin/data" "$work/config"
    local binary="$plugin/bin/64bit/obs-lan-tally.so"
    local -a obsi qti obsl qtl
    read -r -a obsi <<< "$(pkg-config --cflags libobs)"
    read -r -a obsl <<< "$(pkg-config --libs libobs)"
    read -r -a qti <<< "$(pkg-config --cflags Qt6Widgets)"
    read -r -a qtl <<< "$(pkg-config --libs Qt6Widgets)"
    "${CC:-cc}" -std=gnu11 -O2 -fPIC -fvisibility=hidden "${obsi[@]}" -Iobs -c obs/unix-plugin.c -o "$work/plugin.o"
    "${CXX:-c++}" -std=c++17 -O2 -fPIC -fvisibility=hidden "${obsi[@]}" "${qti[@]}" -Iobs -c obs/panel-linux.cpp -o "$work/panel.o"
    "${CXX:-c++}" -shared -Wl,--no-undefined -o "$binary" "$work/plugin.o" "$work/panel.o" "$cargo_dir/release/libobs_tally_lan.a" \
        "${obsl[@]}" -lobs-frontend-api "${qtl[@]}" -pthread -ldl -lm -lrt -lutil
    readelf -h "$binary" | grep -F 'Advanced Micro Devices X86-64'
    if ldd "$binary" | tee "$work/deps.txt" | grep 'not found'; then return 3; fi
    "${CC:-cc}" -std=gnu11 -O2 "${obsi[@]}" -Iobs tests/unix_module_smoke.c "${obsl[@]}" -o "$work/smoke"
    if [[ -z ${DISPLAY:-} ]]; then
        command -v xvfb-run >/dev/null || { echo 'Headless Linux loader smoke requires xvfb and xauth.' >&2; return 3; }
        XDG_CONFIG_HOME="$work/config" xvfb-run -a "$work/smoke" "$binary" "$plugin/data"
    else
        XDG_CONFIG_HOME="$work/config" "$work/smoke" "$binary" "$plugin/data"
    fi
    cp "$root"/{LICENSE,THIRD-PARTY-NOTICES.md,RUST-STDLIB-COPYRIGHT.html} "$plugin/"
    tar -czf "$root/dist/obs-lan-tally-v$version-linux-x86_64.tar.gz" -C "$work/stage" obs-lan-tally
}
fetch() {
    local name="$1" url="$2" sha="$3" cache
    cache="${OBS_TALLY_DOWNLOAD_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/obs-lan-tally}"
    mkdir -p "$cache"
    local file="$cache/$name"
    if ! printf '%s  %s\n' "$sha" "$file" | shasum -a 256 -c --status >/dev/null 2>&1; then
        curl --fail --location --silent --show-error --retry 3 --max-time 240 "$url" -o "$work/$name"
        printf '%s  %s\n' "$sha" "$work/$name" | shasum -a 256 -c --status
        mv -f "$work/$name" "$file"
    fi
    printf '%s\n' "$file"
}
mac_build() {
    source obs/macos-targets.sh
    load_macos_target "$target"
    local translated
    translated="$(sysctl -n sysctl.proc_translated 2>/dev/null || printf 0)"
    macos_arch_allowed "$(uname -s)" "$(uname -m)" "$translated" || {
        echo "$target requires genuine macOS $mac_arch; Rosetta and cross-builds are not supported." >&2; return 2;
    }
    local obs_version="$mac_obs_version" base src_name dmg_name src dmg deps simde dep_name
    base="https://github.com/obsproject/obs-studio/releases/download/$obs_version/"
    src_name="OBS-Studio-$obs_version-Sources.tar.gz"; dmg_name="OBS-Studio-$obs_version-macOS-$mac_obs_suffix.dmg"
    src="$(fetch "$src_name" "$base$src_name" "$mac_obs_source_sha256")"
    dmg="$(fetch "$dmg_name" "$base$dmg_name" "$mac_obs_sha256")"
    dep_name="macos-deps-$mac_obs_deps_version-universal.tar.xz"
    deps="$(fetch "$dep_name" "https://github.com/obsproject/obs-deps/releases/download/$mac_obs_deps_version/$dep_name" "$mac_obs_deps_sha256")"
    mkdir -p "$mount" "$work/source" "$work/deps" "$work/config" "$work/components"
    local top="obs-studio-$obs_version-sources"
    tar -xzf "$src" -C "$work/source" "$top/libobs" "$top/frontend/api"
    tar -xJf "$deps" -C "$work/deps"
    simde="$(find "$work/deps" -type f -path '*/simde/x86/sse2.h' -print -quit)"
    [[ -n "$simde" ]]
    simde="$(dirname "$(dirname "$(dirname "$simde")")")"
    hdiutil attach "$dmg" -mountpoint "$mount" -readonly -nobrowse >/dev/null
    mounted=1
    local apps=("$mount"/*.app)
    [[ ${#apps[@]} == 1 && -d "${apps[0]}" ]]
    local frameworks="${apps[0]}/Contents/Frameworks"
    local libobs= front= cand
    for cand in "$frameworks"/obs.framework/obs "$frameworks"/libobs.framework/libobs; do
        [[ ! -f "$cand" ]] || libobs="$cand"
    done
    for cand in "$frameworks"/*frontend*; do
        case "$cand" in
            *.framework) [[ ! -f "$cand/$(basename "$cand" .framework)" ]] || front="$cand/$(basename "$cand" .framework)";;
            *.dylib) front="$cand";;
        esac
    done
    [[ -f "$libobs" && -f "$front" ]] || { echo "OBS libraries not found in official $mac_obs_suffix app" >&2; ls "$frameworks"; return 3; }
    lipo "$libobs" -verify_arch "$mac_arch"
    lipo "$front" -verify_arch "$mac_arch"
    local includes=(-I"$work/source/$top/libobs" -I"$work/source/$top/frontend/api" -I"$simde" -Iobs)
    export MACOSX_DEPLOYMENT_TARGET="$mac_minimum"
    cargo build --locked --release --lib --target "$mac_rust_target"
    local bundle="$work/root/Library/Application Support/obs-studio/plugins/obs-lan-tally.plugin" binary short_version
    binary="$bundle/Contents/MacOS/obs-lan-tally"; short_version="${version%%-*}"; short_version="${short_version%%+*}"
    mkdir -p "$(dirname "$binary")" "$bundle/Contents/Resources"
    cat >"$bundle/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>io.github.chech0x.obs-lan-tally</string>
<key>CFBundleName</key><string>OBS LAN Tally</string>
<key>CFBundleExecutable</key><string>obs-lan-tally</string>
<key>CFBundlePackageType</key><string>BNDL</string>
<key>CFBundleShortVersionString</key><string>$short_version</string>
<key>CFBundleVersion</key><string>$short_version</string>
<key>LSMinimumSystemVersion</key><string>$mac_minimum</string>
</dict></plist>
EOF
    plutil -lint "$bundle/Contents/Info.plist"
    clang -std=c11 -arch "$mac_arch" -O2 -fvisibility=hidden "${includes[@]}" -c obs/unix-plugin.c -o "$work/plugin.o"
    clang -arch "$mac_arch" -O2 -fobjc-arc -fvisibility=hidden "${includes[@]}" -c obs/panel-macos.m -o "$work/panel.o"
    clang -std=c11 -arch "$mac_arch" -O2 -fvisibility=hidden -c obs/tally-ipc-macos.c -o "$work/ipc.o"
    clang -std=c11 -arch "$mac_arch" -O2 -Wall -Wextra -Werror -Iobs tests/macos_ipc_fixture.c obs/tally-ipc-macos.c -o "$work/check-ipc"
    "$work/check-ipc"
    clang -arch "$mac_arch" -bundle "$work/plugin.o" "$work/panel.o" "$work/ipc.o" "$cargo_dir/$mac_rust_target/release/libobs_tally_lan.a" \
        "$libobs" "$front" -framework AppKit -framework Security -framework SystemConfiguration -liconv -o "$binary"
    [[ "$(lipo -archs "$binary")" == "$mac_arch" ]]
    if otool -L "$binary" | tail -n +2 | awk '{print $1}' | grep -vE '^(@rpath/|/usr/lib/|/System/Library/)'; then
        echo 'Plugin contains a nonportable dynamic dependency' >&2; return 4
    fi
    cp "$root"/{LICENSE,THIRD-PARTY-NOTICES.md,RUST-STDLIB-COPYRIGHT.html} "$bundle/Contents/Resources/"
    codesign --force --sign - "$bundle"
    codesign --verify --strict "$bundle"
    clang -std=c11 -arch "$mac_arch" -O2 "${includes[@]}" tests/unix_module_smoke.c "$libobs" \
        "-Wl,-rpath,$frameworks" -o "$work/smoke"
    XDG_CONFIG_HOME="$work/config" "$work/smoke" "$binary" "$bundle/Contents/Resources"
    pkgbuild --root "$work/root" --install-location / --identifier io.github.chech0x.obs-lan-tally --version "$short_version" \
        "$work/components/obs-lan-tally.pkg"
    cat >"$work/Distribution.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<installer-gui-script minSpecVersion="1.0">
  <title>OBS LAN Tally</title>
  <options hostArchitectures="$mac_arch" customize="never" allow-external-scripts="no"/>
  <domains enable_currentUserHome="true" enable_localSystem="false" enable_anywhere="false"/>
  <choices-outline><line choice="plugin"/></choices-outline>
  <choice id="plugin" title="OBS LAN Tally"><pkg-ref id="io.github.chech0x.obs-lan-tally"/></choice>
  <pkg-ref id="io.github.chech0x.obs-lan-tally" version="$short_version">obs-lan-tally.pkg</pkg-ref>
</installer-gui-script>
EOF
    local path="$root/dist/obs-lan-tally-v$version-$target.pkg" installed
    productbuild --distribution "$work/Distribution.xml" --package-path "$work/components" "$path"
    pkgutil --expand-full "$path" "$work/expanded"
    installed="$(find "$work/expanded" -type f -path '*/obs-lan-tally.plugin/Contents/MacOS/obs-lan-tally' -print)"
    [[ -n "$installed" && "$(lipo -archs "$installed")" == "$mac_arch" ]]
    cmp "$binary" "$installed"
}
case "$target" in
    linux-x86_64) linux_build;;
    macos-arm64|macos-x86_64) mac_build;;
    *) echo "Unsupported target: $target" >&2; exit 2;;
esac
