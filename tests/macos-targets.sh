#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
source obs/macos-targets.sh
check_target() {
  local target="$1" arch="$2" triple="$3" asset="$4" sha="$5"
  load_macos_target "$target"
  [[ "$mac_arch" == "$arch" && "$mac_rust_target" == "$triple" ]]
  [[ "$mac_obs_suffix" == "$asset" && "$mac_obs_sha256" == "$sha" ]]
  [[ "$mac_minimum" == 14.0 ]]
  macos_arch_allowed Darwin "$arch" 0
  if macos_arch_allowed Darwin "$arch" 1; then exit 1; fi
  if macos_arch_allowed Linux "$arch" 0; then exit 1; fi
}
check_target macos-arm64 arm64 aarch64-apple-darwin Apple b68eb9b886cd220b766ef24ee1321601e41993d22e012ccd113cb6fc38e88c14
if macos_arch_allowed Darwin x86_64 0; then exit 1; fi
check_target macos-x86_64 x86_64 x86_64-apple-darwin Intel eb48e14884c510fdc642df8606266e7c00bc376fda1e3e0ae980d071932d9194
if macos_arch_allowed Darwin arm64 0; then exit 1; fi
if load_macos_target macos-riscv; then exit 1; fi
echo "Intel and Apple Silicon target metadata and native-host checks verified."
