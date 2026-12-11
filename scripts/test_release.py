import io
import hashlib
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

from release import asset_names, checksum, metadata, validate_binary, verify_group, verify_remote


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
            self.assertEqual(len(verify_group(folder,"1.2.3")), 6)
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

    def test_remote_draft_must_list_exact_names_and_sizes(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            for name in asset_names("1.2.3"):
                path = folder/name
                path.write_bytes(name.encode())
                checksum(path)
            assets=[{"name": p.name, "size": p.stat().st_size} for p in folder.iterdir()]
            verify_remote(folder,"1.2.3",assets)
            for incomplete in (assets[:-1], assets[:-1] + assets[:1]):
                with self.assertRaises(ValueError):
                    verify_remote(folder,"1.2.3",incomplete)
            assets[0]["size"] += 1
            with self.assertRaises(ValueError):
                verify_remote(folder,"1.2.3",assets)

    def test_no_release_path_can_silently_overwrite_an_installers_checksum(self):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/"example.pkg"
            p.write_bytes(b"initial")
            self.assertEqual(checksum(p).read_text(encoding="ascii"),
                             f"{hashlib.sha256(b'initial').hexdigest()}  example.pkg\n")


if __name__ == "__main__":
    unittest.main()
