"""Build, test and inspect complete, same-commit source for binary distribution."""
import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import tarfile
import tempfile
import tomllib

from release import ROOT, checksum, metadata, safe_member, sha256

RUST = "1.100.1"
VENDOR = "vendor/"
STDLIB = "toolchain/rust-stdlib/"
EXTRAS = {".cargo/config.toml", "SOURCE-METADATA.json"}


def basename(version):
    metadata("v"+version)
    return f"obs-lan-tally-v{version}-source"


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)


def current():
    return git("rev-parse", "HEAD").decode().strip()


def tracked():
    return {p.decode() for p in git("ls-tree", "-r", "-z", "--name-only", "HEAD").split(b"\0") if p}


def safe_source_path(path, public_dependency=False):
    if not safe_member(path):
        return False
    parts = PurePosixPath(path).parts
    if ".git" in parts:
        return False
    if public_dependency:
        return path.startswith((VENDOR, STDLIB))
    return all(p not in {".env", "target", ".lab", ".cargo-home"} and
               not p.startswith(".env.") and not p.lower().endswith((".pem", ".pfx", ".p12", ".key"))
               for p in parts)


def validate_config(cfg):
    sources = cfg["source"]
    if sources[sources["crates-io"]["replace-with"]].get("directory")!="vendor":
        raise ValueError("Vendored crates must resolve relative to the source archive")


def archive_tree(tree, prefix, output):
    with output.open("wb") as target, gzip.GzipFile(filename="", fileobj=target, mode="wb", mtime=0) as zipped:
        with tarfile.open(fileobj=zipped, mode="w", format=tarfile.PAX_FORMAT) as tf:
            for item in [tree,*sorted(tree.rglob("*"),key=lambda p:p.relative_to(tree).as_posix())]:
                rel=item.relative_to(tree).as_posix()
                if (item.is_symlink() or not (item.is_file() or item.is_dir()) or
                    (rel!="." and not safe_source_path(rel,rel.startswith((VENDOR,STDLIB))))):
                    raise ValueError(f"Unsafe corresponding-source member: {rel}")
                entry=tf.gettarinfo(str(item),arcname=prefix+("" if rel=="." else "/"+rel))
                entry.uid=entry.gid=entry.mtime=0
                entry.uname=entry.gname=""
                entry.mode=0o755 if item.is_dir() or item.stat().st_mode & 0o111 else 0o644
                if item.is_file():
                    with item.open("rb") as contents:
                        tf.addfile(entry,contents)
                else:
                    tf.addfile(entry)


def build(version, output):
    prefix=basename(version)
    output=output.absolute()
    output.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="tally-source-") as work:
        work=Path(work)
        tree=work/"source"
        tree.mkdir()
        plain=work/"repository.tar"
        with plain.open("wb") as stream:
            subprocess.run(["git","archive","--format=tar",current()],cwd=ROOT,stdout=stream,check=True)
        with tarfile.open(plain) as entries:
            if any(not safe_source_path(p.name) or not (p.isfile() or p.isdir()) for p in entries.getmembers()):
                raise ValueError("Tracked project contains an unexpected member, symlink or credential file")
            entries.extractall(tree,filter="data")
        cfg=tree/".cargo"/"config.toml"
        cfg.parent.mkdir(exist_ok=True)
        cargo_config=subprocess.check_output(["cargo","vendor","--locked","--versioned-dirs","vendor"],cwd=tree)
        validate_config(tomllib.loads(cargo_config.decode()))
        cfg.write_bytes(cargo_config)
        rust_version=subprocess.check_output(["rustc","--version"],cwd=tree).decode()
        if not rust_version.startswith(f"rustc {RUST} "):
            raise ValueError("Use the pinned Rust toolchain to build corresponding source")
        sysroot=Path(subprocess.check_output(["rustc","--print","sysroot"],cwd=tree).decode().strip())
        stdlib=sysroot/"lib/rustlib/src/rust/library"
        if not (stdlib/"std"/"src"/"lib.rs").is_file():
            raise ValueError(f"Missing rust-src for {RUST}")
        shutil.copytree(stdlib,tree/"toolchain"/"rust-stdlib",symlinks=True)
        vendor=sorted(d.name for d in (tree/"vendor").iterdir() if (d/".cargo-checksum.json").is_file())
        machine=dict(commit=current(),version=version,cargo_lock_sha256=sha256(tree/"Cargo.lock"),
                     rust_toolchain=RUST,vendored_crates=vendor)
        (tree/"SOURCE-METADATA.json").write_text(json.dumps(machine,indent=2,sort_keys=True)+"\n",
                                                   encoding="utf-8",newline="\n")
        isolated=dict(os.environ,CARGO_HOME=str(work/"isolated-cargo"),CARGO_TARGET_DIR=str(work/"test-build"))
        subprocess.run(["cargo","test","--offline","--locked"],cwd=tree,env=isolated,check=True)
        path=output/(prefix+".tar.gz")
        archive_tree(tree,prefix,path)
        checksum(path)
    verify_source_group(output,version)


def verify_archive(path,version):
    prefix=basename(version)
    expected=tracked()
    found,seen,vendor=set(),set(),set()
    cfg=machine=None
    stdlib=False
    with tarfile.open(path,"r|gz") as archive:
        for item in archive:
            if item.name in seen:
                raise ValueError(f"Duplicate source archive entry: {item.name}")
            seen.add(item.name)
            if item.name==prefix and item.isdir():
                continue
            if not item.name.startswith(prefix+"/") or not (item.isdir() or item.isfile()):
                raise ValueError(f"Unexpected source archive path/type: {item.name}")
            rel=item.name[len(prefix)+1:]
            if not safe_source_path(rel,rel.startswith((VENDOR,STDLIB))):
                raise ValueError(f"Unsafe corresponding-source path: {rel}")
            if item.isdir():
                continue
            if rel in expected:
                with archive.extractfile(item) as source:
                    if hashlib.file_digest(source,"sha256").hexdigest()!=sha256(ROOT/rel):
                        raise ValueError(f"Archived file differs from release commit: {rel}")
                found.add(rel)
            elif rel in EXTRAS:
                with archive.extractfile(item) as source:
                    contents=source.read()
                if rel=="SOURCE-METADATA.json":
                    machine=json.loads(contents)
                else:
                    cfg=tomllib.loads(contents.decode())
            elif rel.startswith(VENDOR):
                parts=PurePosixPath(rel).parts
                if len(parts)==3 and parts[2]==".cargo-checksum.json":
                    vendor.add(parts[1])
            elif rel.startswith(STDLIB):
                stdlib |= rel==STDLIB+"std/src/lib.rs"
            else:
                raise ValueError(f"Extra file not from commit/vendor/toolchain: {rel}")
    if expected!=found or not stdlib or not vendor or not cfg or not machine:
        raise ValueError(f"Incomplete corresponding source: missing project files {sorted(expected-found)}")
    if machine!=dict(commit=current(),version=version,cargo_lock_sha256=sha256(ROOT/"Cargo.lock"),
                     rust_toolchain=RUST,vendored_crates=sorted(vendor)):
        raise ValueError("Corresponding-source provenance, Cargo lock or offline crate manifest changed")
    validate_config(cfg)


def verify_source_group(folder,version):
    filename=basename(version)+".tar.gz"
    expected={filename,filename+".sha256"}
    files=list(folder.iterdir())
    if {p.name for p in files if p.is_file() and not p.is_symlink()}!=expected or len(files)!=len(expected):
        raise ValueError("Expected exactly the corresponding-source archive and its SHA-256")
    path=folder/filename
    sidecar=folder/(filename+".sha256")
    if sidecar.read_text(encoding="ascii")!=f"{sha256(path)}  {path.name}\n":
        raise ValueError("Corresponding-source checksum mismatch")
    verify_archive(path,version)
    print(f"Verified corresponding source {path.name} and SHA-256 for {current()}.")
    return [path,sidecar]


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("action",choices=("build","verify"))
    parser.add_argument("version")
    parser.add_argument("folder",type=Path)
    options=parser.parse_args()
    if options.action=="build":
        build(options.version,options.folder)
    else:
        verify_source_group(options.folder,options.version)
