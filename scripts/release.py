"""Validate one complete, versioned OBS Tally package set before publication."""
import argparse
import hashlib
import json
import re
import stat
import sys
import tarfile
import tomllib
import zipfile
from pathlib import Path, PurePosixPath

SEMVER = re.compile(
    r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:-([A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*))?"
    r"(?:\+[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*)?",
    re.ASCII,
)
EXTENSIONS = {"windows-x64": "zip", "macos-arm64": "pkg", "macos-x86_64": "pkg", "linux-x86_64": "tar.gz"}
MAC_CPUS = {"macos-arm64": 0x0100000C, "macos-x86_64": 0x01000007}
ROOT = Path(__file__).resolve().parents[1]
NOTICES = {"LICENSE", "THIRD-PARTY-NOTICES.md", "RUST-STDLIB-COPYRIGHT.html"}
GPL_V2_SHA256 = "edaef632cbb643e4e7a221717a6c441a4c1a7c918e6e4d56debc3d8739b233f6"
RUST_STDLIB_SHA256 = "626556344c12679d7cab2c1aa2ce80de01937b62c2c88c62f0650a469be18799"
MAC_CONTENTS = "Library/Application Support/obs-studio/plugins/obs-lan-tally.plugin/Contents"
MAC_BINARY = f"{MAC_CONTENTS}/MacOS/obs-lan-tally"
WINDOWS_PLUGIN = "obs-tally-lan/bin/64bit/obs-tally-lan.dll"
LINUX_PLUGIN = "obs-lan-tally/bin/64bit/obs-lan-tally.so"


def metadata(tag):
    match = SEMVER.fullmatch(tag)
    if not match or len(tag) > 128:
        raise ValueError("Expected a v-prefixed SemVer tag")
    prerelease = match.group(4)
    if prerelease and any(p.isdigit() and len(p)>1 and p[0]=="0" for p in prerelease.split(".")):
        raise ValueError("Numeric SemVer prerelease fields may not have leading zeroes")
    return tag[1:], bool(prerelease)


def asset_names(version):
    metadata("v"+version)
    return tuple(f"obs-lan-tally-v{version}-{target}.{ext}" for target, ext in EXTENSIONS.items())


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def checksum(path):
    sidecar = path.with_name(path.name+".sha256")
    with sidecar.open("w", encoding="ascii", newline="\n") as output:
        output.write(f"{sha256(path)}  {path.name}\n")
    return sidecar


def verify_group(folder, version):
    names = asset_names(version)
    expected = set(names) | {name+".sha256" for name in names}
    files = {p.name for p in folder.iterdir() if p.is_file() and not p.is_symlink()}
    if files != expected or len(list(folder.iterdir())) != len(expected):
        raise ValueError(f"Unexpected release file set; missing={sorted(expected-files)}, extra={sorted(files-expected)}")
    for name in names:
        path = folder/name
        sidecar = folder/(name+".sha256")
        if not path.stat().st_size or sidecar.read_text(encoding="ascii") != f"{sha256(path)}  {name}\n":
            raise ValueError(f"Missing or bad checksum: {name}")
    return [folder/name for name in sorted(expected)]


def validate_binary(platform, file):
    header = file.read(64)
    if platform == "windows-x64" and len(header)==64 and header[:2] == b"MZ":
        offset = int.from_bytes(header[60:64], "little")
        if 64 <= offset <= 65536:
            file.seek(offset)
            if file.read(6) == b"PE\0\0\x64\x86":
                return
    if platform == "linux-x86_64" and len(header)>=20:
        if header[:7]==b"\x7fELF\x02\x01\x01" and header[16:20]==b"\x03\0\x3e\0":
            return
    if platform in MAC_CPUS and len(header)>=16 and header[:4]==b"\xcf\xfa\xed\xfe":
        if int.from_bytes(header[4:8], "little")==MAC_CPUS[platform] and header[12:16]==b"\x08\0\0\0":
            return  # A thin, native 64-bit MH_BUNDLE.
    raise ValueError(f"Unexpected plugin binary architecture: {platform}")


def safe_member(name):
    p = PurePosixPath(name)
    return bool(p.parts) and not (p.is_absolute() or ".." in p.parts or "\\" in name or ":" in name)


def allowed_layout(names, required, optional):
    return len(names)==len(set(names)) and required <= set(names) <= required | optional


def check_project_license():
    if sha256(ROOT/"LICENSE") != GPL_V2_SHA256:
        raise ValueError("Expected byte-for-byte official GNU GPL v2 text")
    with (ROOT/"Cargo.toml").open("rb") as handle:
        if tomllib.load(handle)["package"].get("license") != "GPL-2.0-only":
            raise ValueError("Cargo metadata must declare GPL-2.0-only")
    if f"Cargo.lock SHA-256: {sha256(ROOT/'Cargo.lock')}" not in (ROOT/"THIRD-PARTY-NOTICES.md").read_text(encoding="utf-8"):
        raise ValueError("Locked crate notices are missing or stale")
    if sha256(ROOT/"RUST-STDLIB-COPYRIGHT.html") != RUST_STDLIB_SHA256:
        raise ValueError("Unexpected Rust 1.100.1 standard-library notices")


def verify_notice(name, content):
    if content != (ROOT/name).read_bytes():
        raise ValueError(f"Package notice does not match corresponding source: {name}")


def verify_package(platform, path):
    if platform == "windows-x64":
        with zipfile.ZipFile(path) as archive:
            members = archive.infolist()
            names = [entry.filename for entry in members]
            if (not allowed_layout(names, {WINDOWS_PLUGIN, "INSTALAR.txt"} | NOTICES, set()) or
                any(not safe_member(entry.filename) or entry.is_dir() or
                    stat.S_IFMT(entry.external_attr >> 16) not in (0, stat.S_IFREG) for entry in members)):
                raise ValueError("Unexpected entry in Windows OBS ZIP layout")
            for name in NOTICES:
                verify_notice(name, archive.read(name))
            with archive.open(WINDOWS_PLUGIN) as binary:
                validate_binary(platform, binary)
    elif platform == "linux-x86_64":
        with tarfile.open(path, "r:gz") as archive:
            members = archive.getmembers()
            dirs = {"obs-lan-tally", "obs-lan-tally/bin", "obs-lan-tally/bin/64bit", "obs-lan-tally/data"}
            if any(not safe_member(m.name) or (m.isdir() and m.name not in dirs) or
                   not (m.isdir() or m.isfile()) for m in members):
                raise ValueError("Unsafe entry in Linux OBS archive")
            names = [m.name for m in members if m.isfile()]
            if not allowed_layout(names, {LINUX_PLUGIN} | {f"obs-lan-tally/{name}" for name in NOTICES}, set()):
                raise ValueError("Unexpected entry in Linux OBS plugin layout")
            for name in NOTICES:
                with archive.extractfile(f"obs-lan-tally/{name}") as notice:
                    verify_notice(name, notice.read())
            with archive.extractfile(LINUX_PLUGIN) as binary:
                validate_binary(platform, binary)
    else:
        with path.open("rb") as file:
            if file.read(4) != b"xar!":
                raise ValueError("File is not a macOS flat package")


def verify_mac_payload(platform, expanded):
    component = expanded/"obs-lan-tally.pkg"
    payload = component/"Payload"
    if (not payload.is_dir() or {p.name for p in expanded.iterdir()} != {"Distribution", component.name}
        or {p.name for p in component.iterdir()} != {"Bom", "PackageInfo", "Payload"}
        or any(p.is_symlink() for p in expanded.rglob("*"))):
        raise ValueError("Unexpected macOS installer component, script or symlink")
    required = {MAC_BINARY, f"{MAC_CONTENTS}/Info.plist", f"{MAC_CONTENTS}/_CodeSignature/CodeResources"}
    required |= {f"{MAC_CONTENTS}/Resources/{name}" for name in NOTICES}
    entries = list(payload.rglob("*"))
    paths = [p.relative_to(payload).as_posix() for p in entries if p.is_file()]
    dirs = {parent.as_posix() for name in required for parent in PurePosixPath(name).parents}
    if (not allowed_layout(paths, required, set()) or
        any((p.is_dir() and p.relative_to(payload).as_posix() not in dirs) or
            not (p.is_dir() or p.is_file()) for p in entries)):
        raise ValueError("Unexpected file in macOS plugin payload")
    for name in NOTICES:
        verify_notice(name, (payload/MAC_CONTENTS/"Resources"/name).read_bytes())
    with (payload/MAC_BINARY).open("rb") as binary:
        validate_binary(platform, binary)


def verify_remote(folder, version, assets, source_folder):
    from source_package import verify_source_group
    files = verify_group(folder, version) + verify_source_group(source_folder, version)
    if not isinstance(assets, list) or len(assets) != len(files):
        raise ValueError("Incomplete draft release asset count on GitHub")
    expected = {file.name: (file.stat().st_size, "sha256:"+sha256(file), "uploaded") for file in files}
    try:
        actual = {asset["name"]: (asset["size"], asset["digest"], asset["state"]) for asset in assets}
    except (KeyError, TypeError) as error:
        raise ValueError("GitHub draft is missing asset integrity metadata") from error
    if expected != actual:
        raise ValueError("GitHub draft assets do not match the validated names, sizes and SHA-256 digests")


def cli():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("check-project-license")
    meta = sub.add_parser("metadata")
    meta.add_argument("tag")
    meta.add_argument("--output", required=True, type=Path)
    package = sub.add_parser("verify-package")
    package.add_argument("platform", choices=EXTENSIONS)
    package.add_argument("file", type=Path)
    mac = sub.add_parser("verify-mac-payload")
    mac.add_argument("platform", choices=MAC_CPUS)
    mac.add_argument("expanded", type=Path)
    for cmd in ("verify-group","verify-remote"):
        gate = sub.add_parser(cmd)
        gate.add_argument("folder", type=Path)
        gate.add_argument("version")
        if cmd=="verify-remote":
            gate.add_argument("--source-dir", required=True, type=Path)
    args = parser.parse_args()
    if args.command=="check-project-license":
        check_project_license()
    elif args.command=="metadata":
        version, pre = metadata(args.tag)
        with args.output.open("a", encoding="utf-8", newline="\n") as out:
            out.write(f"version={version}\nprerelease={str(pre).lower()}\n")
    elif args.command=="verify-package":
        verify_package(args.platform, args.file)
        checksum(args.file)
    elif args.command=="verify-mac-payload":
        verify_mac_payload(args.platform, args.expanded)
    elif args.command=="verify-group":
        for file in verify_group(args.folder, args.version):
            print(file)
    else:
        verify_remote(args.folder, args.version, json.load(sys.stdin), args.source_dir)


if __name__ == "__main__":
    cli()
