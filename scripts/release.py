"""Validate one complete, versioned OBS Tally package set before publication."""
import argparse
import hashlib
import json
import re
import sys
import tarfile
import zipfile
from pathlib import Path, PurePosixPath

SEMVER = re.compile(
    r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:-([A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*))?"
    r"(?:\+[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*)?",
    re.ASCII,
)
EXTENSIONS = {"windows-x64": "zip", "macos-arm64": "pkg", "linux-x86_64": "tar.gz"}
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
    raise ValueError(f"Unexpected plugin binary architecture: {platform}")


def safe_member(name):
    p = PurePosixPath(name)
    return bool(p.parts) and not (p.is_absolute() or ".." in p.parts or "\\" in name or ":" in name)


def verify_package(platform, path):
    if platform == "windows-x64":
        with zipfile.ZipFile(path) as archive:
            names = archive.namelist()
            if names.count(WINDOWS_PLUGIN)!=1 or not all(safe_member(n) for n in names):
                raise ValueError("Incorrect Windows OBS ZIP layout")
            with archive.open(WINDOWS_PLUGIN) as binary:
                validate_binary(platform, binary)
    elif platform == "linux-x86_64":
        with tarfile.open(path, "r:gz") as archive:
            members = archive.getmembers()
            if any(not safe_member(m.name) or not (m.isdir() or m.isfile()) for m in members):
                raise ValueError("Unsafe entry in Linux OBS archive")
            if sum(m.name == LINUX_PLUGIN and m.isfile() for m in members)!=1:
                raise ValueError("Incorrect Linux OBS plugin layout")
            with archive.extractfile(LINUX_PLUGIN) as binary:
                validate_binary(platform, binary)
    else:
        with path.open("rb") as file:
            if file.read(4) != b"xar!":
                raise ValueError("File is not a macOS flat package")
        # Native package script checks the extracted mach-o, paths, and signature.


def verify_remote(folder, version, assets):
    files = verify_group(folder, version)
    if not isinstance(assets, list) or len(assets) != len(files):
        raise ValueError("Incomplete draft release asset count on GitHub")
    expected = {file.name: file.stat().st_size for file in files}
    actual = {asset["name"]: asset["size"] for asset in assets}
    if expected != actual:
        raise ValueError("GitHub draft does not have the complete validated asset set")


def cli():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    meta = sub.add_parser("metadata")
    meta.add_argument("tag")
    meta.add_argument("--output", required=True, type=Path)
    package = sub.add_parser("verify-package")
    package.add_argument("platform", choices=EXTENSIONS)
    package.add_argument("file", type=Path)
    for cmd in ("verify-group","verify-remote"):
        gate = sub.add_parser(cmd)
        gate.add_argument("folder", type=Path)
        gate.add_argument("version")
    args = parser.parse_args()
    if args.command=="metadata":
        version, pre = metadata(args.tag)
        with args.output.open("a", encoding="utf-8", newline="\n") as out:
            out.write(f"version={version}\nprerelease={str(pre).lower()}\n")
    elif args.command=="verify-package":
        verify_package(args.platform, args.file)
        checksum(args.file)
    elif args.command=="verify-group":
        for file in verify_group(args.folder, args.version):
            print(file)
    else:
        verify_remote(args.folder, args.version, json.load(sys.stdin))


if __name__ == "__main__":
    cli()
