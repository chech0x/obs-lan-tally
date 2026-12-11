# Corresponding source for OBS LAN Tally

For each installer version, use the matching release asset `obs-lan-tally-v<VERSION>-source.tar.gz` and its SHA-256 sidecar. The ordinary GitHub-generated “Source code” snapshot does not contain the vendored dependencies. The dedicated archive is published next to the four installers with no extra access requirement.

The archive contains the exact Git commit used for the binary builds, `Cargo.lock`, Cargo's complete vendored registry sources and offline config, the Rust 1.100.1 standard-library sources and notices, and the compilation, test, and installation scripts. `SOURCE-METADATA.json` identifies the commit, lock hash, and vendored crate set. Tally code is GPL-2.0-only; independently licensed third-party source files keep their terms and copyright notices.

With Rust 1.100.1 installed, extract the archive and run `cargo test --locked --offline` in its root. The CI source job does the same in an empty Cargo home.

The native plugin still requires the matching platform SDKs and externally installed shared libraries:

- Windows and both Mac architectures: [OBS Studio 33.1.0-beta1 and its corresponding upstream source](https://github.com/obsproject/obs-studio/releases/tag/33.1.0-beta1). Scripts verify the pinned SDK input hashes. The Apple build also uses the [published OBS build dependencies](https://github.com/obsproject/obs-deps/releases/tag/2026-10-23).
- Ubuntu 24.04 x64: distribution `libobs-dev`, `obs-studio` and `qt6-base-dev` packages. Source for [Ubuntu OBS](https://launchpad.net/ubuntu/+source/obs-studio) and [Ubuntu Qt Base](https://launchpad.net/ubuntu/+source/qt6-base) is available from Ubuntu. The native plugin links against the separately installed system libraries.
- Build tools and the operating system libraries are not redistributed in the installers. GitHub's Rust toolchain comes from [Rust 1.100.1](https://github.com/rust-lang/rust/tree/1.100.1). The source archive includes the associated Rust standard-library source; the executable compiler and external native SDKs are not part of the installer.
