#!/usr/bin/env bash
# Pin the two native OBS bundles independently; don't infer package labels from the runner.
load_macos_target() {
    mac_minimum=14.0
    case "$1" in
        macos-arm64)
            mac_arch=arm64
            mac_rust_target=aarch64-apple-darwin
            mac_obs_suffix=Apple
            mac_obs_sha256=b68eb9b886cd220b766ef24ee1321601e41993d22e012ccd113cb6fc38e88c14
            ;;
        macos-x86_64)
            mac_arch=x86_64
            mac_rust_target=x86_64-apple-darwin
            mac_obs_suffix=Intel
            mac_obs_sha256=eb48e14884c510fdc642df8606266e7c00bc376fda1e3e0ae980d071932d9194
            ;;
        *) return 2;;
    esac
}
macos_arch_allowed() {
    [[ "$1" == Darwin && "$2" == "$mac_arch" && "$3" == 0 ]]
}
