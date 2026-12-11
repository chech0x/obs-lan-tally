"""Audit the locked normal dependency closure and reproduce its license notices."""
import argparse
import hashlib
import json
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TARGETS = (
    ("windows-x64", "x86_64-pc-windows-msvc"),
    ("macos-arm64", "aarch64-apple-darwin"),
    ("macos-x86_64", "x86_64-apple-darwin"),
    ("linux-x86_64", "x86_64-unknown-linux-gnu"),
)
REVIEWED = {
    "MIT": "MIT",
    "MIT OR Apache-2.0": "MIT",
    "Apache-2.0 OR MIT": "MIT",
    "MIT/Apache-2.0": "MIT",
    "Apache-2.0/MIT": "MIT",
    "MIT OR BSD-3-Clause": "MIT",
    "BSD-2-Clause OR Apache-2.0 OR MIT": "MIT",
    "Unlicense OR MIT": "MIT",
    "(MIT OR Apache-2.0) AND IJG": "MIT AND IJG",
    "(MIT OR Apache-2.0) AND Unicode-3.0": "MIT AND Unicode-3.0",
}
NO_LINK = {"axum", "axum-core", "tower", "sync_wrapper"}
TEXT_NAME = re.compile(r"^(licen[cs]e|copying|copyright|notice|unlicense)(?:[._-]|$)", re.I)
TREE_LINE = re.compile(r"^(\S+) v([^\s]+)(?:\s|$)", re.M)
VERSION = "1.100.1"


def cargo(*args):
    return subprocess.check_output(["cargo", *args], cwd=ROOT).decode("utf-8")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def text(path):
    return path.read_bytes().decode("utf-8-sig").replace("\r\n", "\n")


def releases():
    meta = json.loads(cargo("metadata", "--locked", "--format-version", "1"))
    registry = {(p["name"], p["version"]): p for p in meta["packages"] if p["source"]}
    grouped = {}
    counts = {}
    for platform, triple in TARGETS:
        targets = set(TREE_LINE.findall(cargo("tree", "--locked", "-e", "normal", "--target", triple,
                                               "--prefix", "none", "-f", "{p}"))) & registry.keys()
        if not targets:
            raise ValueError(f"Empty linked dependency tree: {platform}")
        counts[platform] = len(targets)
        for name, version in targets:
            entry = registry[name, version]
            expression = entry.get("license")
            if name in NO_LINK or expression not in REVIEWED:
                raise ValueError(f"Unreviewed GPL-2.0-only linked dependency {name} {version}: {expression}")
            if not entry["source"].startswith("registry+https://github.com/rust-lang/crates.io-index"):
                raise ValueError(f"Unexpected origin for {name} {version}")
            grouped.setdefault((name, version), []).append(platform)
    return registry, grouped, counts


def documents(pkg):
    root = Path(pkg["manifest_path"]).parent
    paths = [p for p in root.iterdir() if p.is_file() and TEXT_NAME.match(p.name)]
    for folder in root.iterdir():
        if folder.is_dir() and folder.name.lower() in {"licenses", "license", "notices"}:
            paths.extend(p for p in folder.rglob("*") if p.is_file())
    if pkg.get("license_file"):
        paths.append(root/pkg["license_file"])
    # The selected MIT option does not require the separately named Apache license.
    paths = sorted({p for p in paths if "apache" not in p.name.lower()},
                   key=lambda p:(p.relative_to(root).as_posix().casefold(),p.relative_to(root).as_posix()))
    result = [(p.relative_to(root).as_posix(), text(p)) for p in paths]
    if not result:
        raise ValueError(f"Missing license text in published crate {pkg['name']} {pkg['version']}")
    if pkg["name"] == "jpeg-encoder":
        for name in ("src/fdct.rs", "src/avx2/fdct.rs"):
            preface, marker, _ = text(root/name).partition("*/")
            if not marker or not preface.startswith("/*") or "IJG" not in preface:
                raise ValueError(f"Missing published IJG copyright header: {name}")
            result.append((name+" (copyright header)", preface+marker+"\n"))
    if pkg["name"] == "unicode-ident" and not any("UNICODE" in name.upper() for name, _ in result):
        raise ValueError("Missing Unicode license in published crate")
    return result


def render():
    registry, linked, counts = releases()
    body = [
        "# Third-party notices for OBS LAN Tally",
        "",
        "Project code is GPL-2.0-only. This document records the published license texts",
        "and selected grant for the normal linked Cargo dependency closure on each",
        "supported target. Host procedural macros can appear in this closure without a",
        "separate runtime copy. Test-only or unsupported-target packages may be present",
        "as independently licensed sources in the vendor archive, not in the installers.",
        "",
        "This software is based in part on the work of the Independent JPEG Group.",
        "",
        f"Rust {VERSION} standard library notices are in RUST-STDLIB-COPYRIGHT.html,",
        "the unmodified copyright report shipped by the Rust project. The Rust",
        "standard library is distributed by its upstream project under MIT OR Apache-2.0;",
        "the MIT option is selected where applicable, retaining third-party notices.",
        "",
        "OBS, Qt, operating-system libraries, and the build-only FFmpeg/Python tools",
        "are not bundled. See docs/corresponding-source.md for build inputs and sources.",
        "",
        f"Cargo.lock SHA-256: {sha(ROOT/'Cargo.lock')}",
        "Normal registry packages per platform: "+", ".join(f"{p} {n}" for p,n in counts.items())+".",
        "",
        "| Published crate | Platforms | Declared license | Selected grant | Texts |",
        "|---|---|---|---|---|",
    ]
    blocks = {}
    for name, version in sorted(linked):
        pkg = registry[name, version]
        labels = []
        for filename, content in documents(pkg):
            if content not in blocks:
                blocks[content] = (len(blocks)+1, set())
            idx, cited = blocks[content]
            cited.add(filename)
            labels.append(f"[{filename}](#notice-{idx})")
        body.append(
            f"| [{name} {version}](https://crates.io/crates/{name}/{version}) | "
            f"{', '.join(sorted(linked[name,version]))} | {pkg['license']} | "
            f"{REVIEWED[pkg['license']]} | {', '.join(labels)} |"
        )
    body.extend(("", "## Published copyright and license texts", ""))
    for content, (idx, names) in blocks.items():
        fence = chr(96)*max(3, 1+max((len(m.group()) for m in re.finditer(r"\x60+", content)), default=0))
        body.extend((f"### Notice {idx}", "", ", ".join(sorted(names)), "", fence+"text",
                     content.rstrip("\n"), fence, ""))
    return ("\n".join(body)+"\n").encode("utf-8")


def main():
    cli = argparse.ArgumentParser()
    cli.add_argument("--write", action="store_true", help="regenerate the reviewed notices")
    args = cli.parse_args()
    path = ROOT/"THIRD-PARTY-NOTICES.md"
    result = render()
    if args.write:
        path.write_bytes(result)
    elif path.read_bytes() != result:
        raise SystemExit("Locked dependency notices have changed. Review and regenerate before packaging.")
    print("GPL-2.0-only linked dependency licenses and exact upstream notice snapshot verified.")


if __name__ == "__main__":
    main()
