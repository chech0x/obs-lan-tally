#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
source obs/macos-targets.sh
check_target() {
  local target="$1" arch="$2" triple="$3" asset="$4" sha="$5" sdk="$6" deps="$7"
  load_macos_target "$target"
  [[ "$mac_arch" == "$arch" && "$mac_rust_target" == "$triple" ]]
  [[ "$mac_obs_suffix" == "$asset" && "$mac_obs_sha256" == "$sha" ]]
  [[ "$mac_obs_version" == "$sdk" && "$mac_obs_deps_version" == "$deps" ]]
  [[ "$mac_obs_source_sha256" =~ ^[a-f0-9]{64}$ && "$mac_obs_deps_sha256" =~ ^[a-f0-9]{64}$ ]]
  [[ "$mac_minimum" == 14.0 ]]
  macos_arch_allowed Darwin "$arch" 0
  if macos_arch_allowed Darwin "$arch" 1; then exit 1; fi
  if macos_arch_allowed Linux "$arch" 0; then exit 1; fi
}
check_target macos-arm64 arm64 aarch64-apple-darwin Apple 7c056644636a794cb18281af98d54b5795ad8b0985e950d93b8c510b645b6298 32.0.4 2025-08-23
if macos_arch_allowed Darwin x86_64 0; then exit 1; fi
check_target macos-x86_64 x86_64 x86_64-apple-darwin Intel eb48e14884c510fdc642df8606266e7c00bc376fda1e3e0ae980d071932d9194 33.1.0-beta1 2026-10-23
if macos_arch_allowed Darwin arm64 0; then exit 1; fi
if load_macos_target macos-riscv; then exit 1; fi
echo "Intel and Apple Silicon target metadata and native-host checks verified."
