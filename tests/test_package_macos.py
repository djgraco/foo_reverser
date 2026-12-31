"""Portable fixtures for universal Mach-O and cross-platform ZIP packaging."""
import os
from pathlib import Path
import plistlib
import stat
import struct
import tempfile
import unittest
from unittest import mock
import zipfile

from scripts import package, package_macos as mac
from test_package import fake_stat, synthetic_pe, local_extra


def mach_o():
    # Minimal non-executable fixture with two Mach-O bundle headers.
    result = bytearray(128)
    struct.pack_into(">II", result, 0, 0xCAFEBABE, 2)
    for i, cpu in enumerate(sorted(mac.ARCHS)):
        offset = 64 + i * 32
        struct.pack_into(">IIIII", result, 8 + i * 20, cpu, 0, offset, 32, 0)
        struct.pack_into("<IIII", result, offset, 0xFEEDFACF, cpu, 0, 8)
    return bytes(result)


def plist():
    return plistlib.dumps({
        "CFBundleExecutable": "foo_reverser", "CFBundleIdentifier": "com.djgraco.foo-reverser",
        "CFBundleShortVersionString": mac.component_version(), "CFBundlePackageType": "BNDL",
    })


class MacPackageTests(unittest.TestCase):
    def test_universal_header(self):
        image = mach_o()
        mac.verify_universal(image)
        bad = [image[:10], image[:-1], image[64:], b"\0" * len(image)]
        for offset, value in ((28, 0x01000007), (36, 64), (40, 1000), (8, 4)):
            copy = bytearray(image)
            struct.pack_into(">I", copy, offset, value)
            bad.append(bytes(copy))
        for sample in bad:
            with self.assertRaises(ValueError):
                mac.verify_universal(sample)

    def test_plist_identity(self):
        mac.verify_info(plist(), mac.component_version())
        with self.assertRaises(ValueError):
            mac.verify_info(plist(), "0.0")

    def test_pack_and_combine_metadata(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            bundle = root / "foo_reverser.component"
            for name, value in [(mac.MAC_EXE, mach_o()), (mac.MAC_INFO, plist()),
                                (mac.MAC_SIGNATURE, b"simulated signature resource")]:
                path = bundle / name.removeprefix(mac.MAC_PREFIX)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(value)
                if name == mac.MAC_EXE:
                    path.chmod(0o755)
            win = root / "windows.fb2k-component"
            maczip = root / "mac.fb2k-component"
            result = root / "combined.fb2k-component"
            with mock.patch.dict(os.environ, {"GITHUB_SHA": "a" * 40}):
                with zipfile.ZipFile(win, "w") as zf:
                    for name, data in [
                        ("foo_reverser.dll", synthetic_pe(0x14C)),
                        ("x64/foo_reverser.dll", synthetic_pe(0x8664)),
                        ("arm64ec/foo_reverser.dll", synthetic_pe(0x8664, arm64ec=True)),
                        ("THIRD_PARTY_NOTICES.txt", (mac.ROOT / "THIRD_PARTY_NOTICES.txt").read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")),
                        *((name, value.encode("utf-8")) for name, value in mac.common_contents().items()),
                    ]:
                        info = package.zip_file_info(name, fake_stat(st_size=len(data)), windows=True)
                        zf.writestr(info, data)
                mac.write_checksum(win)
                mac.pack(bundle, maczip)
                mac.merge(win, maczip, result, "v" + mac.component_version())
                with zipfile.ZipFile(win) as winzf, zipfile.ZipFile(maczip) as maczf, zipfile.ZipFile(result) as zf:
                    mac.verify_mac_zip(zf, mac.component_version(), combined=True)
                    self.assertEqual(set(zf.namelist()), mac.WINDOWS | mac.COMMON |
                                     {mac.MAC_EXE, mac.MAC_INFO, mac.MAC_SIGNATURE})
                    self.assertTrue(zf.getinfo(mac.MAC_EXE).external_attr >> 16 & 0o111)
                    for name in zf.namelist():
                        src = maczf if name.startswith(mac.MAC_PREFIX) else winzf
                        original, merged = src.getinfo(name), zf.getinfo(name)
                        self.assertEqual(src.read(name), zf.read(name))
                        self.assertEqual(original.date_time, merged.date_time)
                        self.assertEqual(original.extra, merged.extra)
                        self.assertEqual(original.external_attr, merged.external_attr)
                        self.assertEqual(local_extra(result.read_bytes(), merged), original.extra)
                mac.check_checksum(result)
                with self.assertRaises(ValueError):
                    mac.merge(win, maczip, result, "v9.9")
                with mock.patch.dict(os.environ, {"GITHUB_SHA": "b" * 40}):
                    with self.assertRaises(ValueError):
                        mac.merge(win, maczip, result)
                maczip.with_name(maczip.name + ".sha256").write_text("bad", encoding="ascii")
                with self.assertRaises(ValueError):
                    mac.merge(win, maczip, result)

    def test_bad_zip_names(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "bad.zip"
            for name, mode in [("../a", stat.S_IFREG), ("a\\b", stat.S_IFREG),
                               ("a/../b", stat.S_IFREG), ("link", stat.S_IFLNK)]:
                with zipfile.ZipFile(path, "w") as zf:
                    info = zipfile.ZipInfo(name)
                    info.external_attr = (mode | 0o755) << 16
                    zf.writestr(info, b"bad")
                with zipfile.ZipFile(path) as zf, self.assertRaises(ValueError):
                    mac.safe_names(zf)


if __name__ == "__main__":
    unittest.main()
