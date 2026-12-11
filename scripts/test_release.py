import io
import hashlib
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

from source_package import safe_source_path, verify_source_group

from release import MAC_BINARY, MAC_CONTENTS, NOTICES, ROOT, check_project_license, asset_names, checksum, metadata, validate_binary, verify_group, verify_mac_payload, verify_package, verify_remote


class ReleaseTests(unittest.TestCase):
    def test_semver_and_prereleases(self):
        self.assertEqual(metadata("v1.2.3"), ("1.2.3", False))
        self.assertEqual(metadata("v1.2.3-rc.1+build.7"), ("1.2.3-rc.1+build.7", True))
        for invalid in ("1.2.3", "v1.02.3", "v1.2.3-rc.01", "v1.2.3+bad.!", "v1.2.3-",
                        "v1.2.3; exit 1", "v1.2.3\nextra"):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                metadata(invalid)

    def test_real_pe_and_elf_headers_reject_wrong_arch(self):
        pe = bytearray(160)
        pe[:2], pe[60:64], pe[128:134] = b"MZ", (128).to_bytes(4, "little"), b"PE\0\0\x64\x86"
        elf = b"\x7fELF\x02\x01\x01" + b"\0"*9 + b"\x03\0\x3e\0"
        validate_binary("windows-x64", io.BytesIO(pe))
        validate_binary("linux-x86_64", io.BytesIO(elf))
        for platform, header in (("windows-x64", pe[:132]+b"\x4c\x01"), ("linux-x86_64", elf[:-2]+b"\xb7\0")):
            with self.subTest(platform=platform), self.assertRaises(ValueError):
                validate_binary(platform, io.BytesIO(header))

    def test_gate_all_installers_and_checksum_reject_tampered_or_extra_artifacts(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name in asset_names("1.2.3"):
                path = folder/name
                path.write_bytes(name.encode())
                checksum(path)
            self.assertEqual(len(verify_group(folder,"1.2.3")), 8)
            intel = folder/"obs-lan-tally-v1.2.3-macos-x86_64.pkg"
            self.assertTrue(intel.is_file())
            intel_sha = intel.with_name(intel.name+".sha256")
            intel_content = intel.read_bytes()
            intel.unlink()
            intel_sha.unlink()
            with self.assertRaises(ValueError):
                verify_group(folder,"1.2.3")
            intel.write_bytes(intel_content)
            checksum(intel)
            (folder/"other.zip").touch()
            with self.assertRaises(ValueError):
                verify_group(folder,"1.2.3")
            (folder/"other.zip").unlink()
            target=folder / asset_names("1.2.3")[0]
            target.write_bytes(b"tampered")
            with self.assertRaises(ValueError):
                verify_group(folder,"1.2.3")
            target.unlink()
            with self.assertRaises(ValueError):
                verify_group(folder,"1.2.3")

    def test_remote_draft_must_list_each_uploaded_asset_with_its_sha256(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name in asset_names("1.2.3"):
                path = folder/name
                path.write_bytes(name.encode())
                checksum(path)
            source = folder/"corresponding"
            source.mkdir()
            archive=source/"obs-lan-tally-v1.2.3-source.tar.gz"
            archive.write_bytes(b"source archive fixture")
            archive_sha = checksum(archive)
            all_files = [p for p in folder.iterdir() if p.is_file()] + [archive,archive_sha]
            assets=[{"name": p.name, "size": p.stat().st_size, "state": "uploaded",
                     "digest": "sha256:"+hashlib.sha256(p.read_bytes()).hexdigest()} for p in all_files]
            # Archive structure/provenance is tested by source_package and the hosted offline test.
            with patch("source_package.verify_source_group", return_value=[archive,archive_sha]):
                combined = folder/"installers"
                combined.mkdir()
                for file in all_files[:-2]:
                    file.rename(combined/file.name)
                verify_remote(combined,"1.2.3",assets,source)
                for incomplete in (assets[:-1], assets[:-1] + assets[:1], assets[:-2]):
                    with self.assertRaises(ValueError):
                        verify_remote(combined,"1.2.3",incomplete,source)
                for key, value in (("digest", "sha256:"+"0"*64), ("digest", None), ("state", "starter"), ("size", 0)):
                    wrong = [dict(item) for item in assets]
                    wrong[0][key] = value
                    with self.subTest(key=key,value=value), self.assertRaises(ValueError):
                        verify_remote(combined,"1.2.3",wrong,source)

    def test_approved_project_license_and_source_privacy_guards(self):
        check_project_license()
        self.assertTrue(safe_source_path("src/http_transport.rs"))
        for name in (".env","config/private.key","../other","C:/Users/keys","target/BUILD",".lab/local-fixture.wav"):
            self.assertFalse(safe_source_path(name),name)
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                verify_source_group(Path(tmp),"1.2.3")

    def test_windows_release_rejects_bundled_obs_runtime_and_media(self):
        with tempfile.TemporaryDirectory() as tmp:
            package=Path(tmp)/"windows.zip"
            pe=bytearray(160)
            pe[:2], pe[60:64], pe[128:134]=b"MZ", (128).to_bytes(4,"little"), b"PE\0\0\x64\x86"
            with zipfile.ZipFile(package,"w") as zip_file:
                zip_file.writestr("obs-tally-lan/bin/64bit/obs-tally-lan.dll", pe)
                zip_file.writestr("INSTALAR.txt", "OBS Tally")
            with self.assertRaises(ValueError):
                verify_package("windows-x64", package)
            with zipfile.ZipFile(package,"a") as zip_file:
                for doc in NOTICES:
                    zip_file.writestr(doc,(ROOT/doc).read_bytes())
            verify_package("windows-x64", package)
            with zipfile.ZipFile(package,"a") as zip_file:
                zip_file.writestr("obs-tally-lan/bin/64bit/obs.dll", pe)
            with self.assertRaises(ValueError):
                verify_package("windows-x64", package)

    def test_linux_release_rejects_bundled_python_or_media(self):
        with tempfile.TemporaryDirectory() as tmp:
            package=Path(tmp)/"linux.tar.gz"
            elf=b"\x7fELF\x02\x01\x01"+b"\0"*9+b"\x03\0\x3e\0"
            for include_runtime in (False, True):
                with tarfile.open(package,"w:gz") as archive:
                    files={"obs-lan-tally/bin/64bit/obs-lan-tally.so":elf}
                    for doc in NOTICES:
                        files[f"obs-lan-tally/{doc}"]=(ROOT/doc).read_bytes()
                    if include_runtime:
                        files["obs-lan-tally/data/personal.wav"]=b"not a release asset"
                    for name, data in files.items():
                        member=tarfile.TarInfo(name)
                        member.size=len(data)
                        archive.addfile(member,io.BytesIO(data))
                if include_runtime:
                    with self.assertRaises(ValueError):
                        verify_package("linux-x86_64", package)
                else:
                    verify_package("linux-x86_64", package)

    def test_mac_payload_rejects_wrong_architecture_scripts_and_extra_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            component=root/"obs-lan-tally.pkg"
            payload=component/"Payload"
            for path, data in {
                root/"Distribution": b"pkg metadata",
                component/"Bom":b"bom",
                component/"PackageInfo":b"metadata",
                payload/MAC_BINARY:b"\xcf\xfa\xed\xfe"+(0x01000007).to_bytes(4,"little")+b"\0"*4+b"\x08\0\0\0",
                payload/MAC_CONTENTS/"Info.plist":b"app metadata",
                payload/MAC_CONTENTS/"_CodeSignature/CodeResources":b"signature resources",
            }.items():
                path.parent.mkdir(parents=True,exist_ok=True)
                path.write_bytes(data)
            with self.assertRaises(ValueError):
                verify_mac_payload("macos-x86_64",root)
            for doc in NOTICES:
                legal=payload/MAC_CONTENTS/"Resources"/doc
                legal.parent.mkdir(parents=True,exist_ok=True)
                legal.write_bytes((ROOT/doc).read_bytes())
            verify_mac_payload("macos-x86_64",root)
            with self.assertRaises(ValueError):
                verify_mac_payload("macos-arm64",root)
            (component/"Scripts").mkdir()
            with self.assertRaises(ValueError):
                verify_mac_payload("macos-x86_64",root)
            (component/"Scripts").rmdir()
            unexpected=payload/MAC_CONTENTS/"Resources/private.mov"
            unexpected.parent.mkdir(parents=True,exist_ok=True)
            unexpected.touch()
            with self.assertRaises(ValueError):
                verify_mac_payload("macos-x86_64",root)

    def test_no_release_path_can_silently_overwrite_an_installers_checksum(self):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"example.pkg"
            p.write_bytes(b"initial")
            self.assertEqual(checksum(p).read_text(encoding="ascii"),
                             f"{hashlib.sha256(b'initial').hexdigest()}  example.pkg\n")


if __name__ == "__main__":
    unittest.main()
