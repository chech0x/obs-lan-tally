#!/usr/bin/env bash
# Pin the two native OBS bundles independently; don't infer package labels from the runner.
load_macos_target() {
    mac_minimum=14.0
    case "$1" in
        macos-arm64)
            mac_arch=arm64
            mac_rust_target=aarch64-apple-darwin
            mac_obs_suffix=Apple
            mac_obs_version=32.0.4
            mac_obs_sha256=7c056644636a794cb18281af98d54b5795ad8b0985e950d93b8c510b645b6298
            mac_obs_source_sha256=d9e62ea24305fbfe14c69a6422de1525fe84da232df2cc0d7e4601a840bdbba8
            mac_obs_deps_version=2025-08-23
            mac_obs_deps_sha256=9403bb43fb0a9bb215739a5659ca274fe884dbbbcd22bd9ca781c961fb041c42
            ;;
        macos-x86_64)
            mac_arch=x86_64
            mac_rust_target=x86_64-apple-darwin
            mac_obs_suffix=Intel
            mac_obs_version=33.1.0-beta1
            mac_obs_sha256=eb48e14884c510fdc642df8606266e7c00bc376fda1e3e0ae980d071932d9194
            mac_obs_source_sha256=61919cfcc5866bda225aa756ab3f75585a719538f19a1bbd0ccb9b287073d588
            mac_obs_deps_version=2026-10-23
            mac_obs_deps_sha256=6ded92c5d97f1d1b5effa07be13cc9f539826aa9c65013a15872328e39acffbf
            ;;
        *) return 2;;
    esac
}
macos_arch_allowed() {
    [[ "$1" == Darwin && "$2" == "$mac_arch" && "$3" == 0 ]]
}
