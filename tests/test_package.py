"""Portable tests of ZIP timestamp encoding and the packaging workflow."""
import hashlib
import io
import os
from pathlib import Path
import stat
import struct
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest import mock
import zipfile

from scripts import package


# Distinct known fixture times: Unix epoch + 2.1234567 s, 4.7654321 s,
# 6.9999999 s. Additional sub-100 ns digits exercise truncation.
MTIME = 2_123_456_789
ATIME = 4_765_432_199
BIRTH = 6_999_999_999
EXPECTED = (
    0x000A, 32, 0, 0x0001, 24,
    116_444_736_021_234_567,
    116_444_736_047_654_321,
    116_444_736_069_999_999,
)


def fake_stat(**kwargs):
    data = dict(st_mtime_ns=MTIME, st_atime_ns=ATIME,
                st_ctime_ns=987, st_birthtime_ns=BIRTH,
                st_mode=stat.S_IFREG | 0o644, st_size=3)
    data.update(kwargs)
    return SimpleNamespace(**data)


def local_extra(raw, info):
    header = raw[info.header_offset:info.header_offset + 30]
    assert header[:4] == b"PK\x03\x04"
    name_len, extra_len = struct.unpack_from("<HH", header, 26)
    start = info.header_offset + 30 + name_len
    return raw[start:start + extra_len]


def synthetic_pe(machine: int, *, arm64ec: bool = False) -> bytes:
    # Minimal file-backed PE fixture: one .rdata section contains
    # a load config with CHPEMetadataPointer and a metadata version.
    # This is deliberately not an executable image.
    pe = bytearray(0x600)
    pe[:2] = b"MZ"
    struct.pack_into("<I", pe, 0x3C, 0x80)
    pe[0x80:0x84] = b"PE\0\0"
    optional_size = 240 if machine == 0x8664 else 224
    struct.pack_into("<HH", pe, 0x84, machine, 1)
    struct.pack_into("<H", pe, 0x94, optional_size)
    optional = 0x98
    struct.pack_into("<H", pe, optional, 0x20B if machine == 0x8664 else 0x10B)
    if machine == 0x8664:
        image_base = 0x180000000
        struct.pack_into("<Q", pe, optional + 24, image_base)
        struct.pack_into("<I", pe, optional + 108, 16)
        struct.pack_into("<II", pe, optional + 112 + 8 * 10, 0x1000, 0xD0)
        section = optional + optional_size
        pe[section:section + 8] = b".rdata\0\0"
        struct.pack_into("<IIII", pe, section + 8, 0x400, 0x1000, 0x400, 0x200)
        struct.pack_into("<I", pe, 0x200, 0xD0)
        if arm64ec:
            struct.pack_into("<Q", pe, 0x200 + 200, image_base + 0x1100)
            struct.pack_into("<I", pe, 0x300, 1)
    return bytes(pe)


class TimestampTests(unittest.TestCase):
    def test_filetime_epoch_and_precision(self):
        self.assertEqual(package.filetime(0), 116_444_736_000_000_000)
        self.assertEqual(package.filetime(-100), 116_444_735_999_999_999)
        self.assertEqual(package.filetime(MTIME), EXPECTED[5])
        with self.assertRaises(ValueError):
            package.filetime(-11_644_473_600_000_000_001)
        with self.assertRaises(ValueError):
            package.filetime(2**64 * 100)

    def test_ntfs_layout_and_creation_selection(self):
        data = package.ntfs_timestamp_extra(fake_stat(), windows=True)
        self.assertEqual(len(data), 36)
        self.assertEqual(struct.unpack("<HHIHHQQQ", data), EXPECTED)
        # Python 3.10-3.11 on Windows exposes creation via st_ctime_ns.
        old = fake_stat(st_birthtime_ns=None, st_ctime_ns=BIRTH)
        self.assertEqual(package.ntfs_timestamp_extra(old, windows=True), data)
        # An absent Unix birthtime must not be fabricated from inode ctime.
        self.assertEqual(package.ntfs_timestamp_extra(old, windows=False), b"")
        self.assertEqual(package.creation_time_ns(
            fake_stat(st_birthtime_ns=None, st_birthtime=1.5),
            windows=False), 1_500_000_000)

    def test_dos_date_bounds(self):
        self.assertEqual(package.zip_file_info("f.dll", fake_stat(), windows=True).date_time,
                         (1980, 1, 1, 0, 0, 0))
        far = fake_stat(st_mtime_ns=7_258_118_400_000_000_000)
        self.assertEqual(package.zip_file_info("f.dll", far, windows=True).date_time,
                         (2107, 12, 31, 23, 59, 59))
        seconds = 1_700_000_001
        self.assertEqual(package.zip_file_info(
            "f.dll", fake_stat(st_mtime_ns=seconds * 10**9), windows=True).date_time,
            time.localtime(seconds)[:6])
        with self.assertRaises(ValueError):
            package.zip_file_info("folder", fake_stat(st_mode=stat.S_IFDIR), windows=True)

    def test_zip_extra_in_both_headers_and_deflate(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "f.dll"
            path.write_bytes(b"abc")
            info = package.zip_file_info("x64/f.dll", fake_stat(), windows=True)
            bio = io.BytesIO()
            with zipfile.ZipFile(bio, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                package.write_file(zf, path, info)
            raw = bio.getvalue()
            with zipfile.ZipFile(io.BytesIO(raw)) as zf:
                member = zf.getinfo("x64/f.dll")
                self.assertEqual(member.compress_type, zipfile.ZIP_DEFLATED)
                self.assertEqual(zf.read(member), b"abc")
                self.assertIsNone(zf.testzip())
                self.assertEqual(struct.unpack("<HHIHHQQQ", member.extra), EXPECTED)
                self.assertEqual(struct.unpack("<HHIHHQQQ", local_extra(raw, member)), EXPECTED)


class PackageTests(unittest.TestCase):
    def test_package_layout_contents_checksum_and_original_times(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            files = {}
            for platform, machine, arm64ec, archive_name in [
                ("Win32", 0x014C, False, "foo_reverser.dll"),
                ("x64", 0x8664, False, "x64/foo_reverser.dll"),
                ("ARM64EC", 0x8664, True, "arm64ec/foo_reverser.dll"),
            ]:
                path = root / "build" / platform / "Release" / "foo_reverser.dll"
                path.parent.mkdir(parents=True)
                pe = synthetic_pe(machine, arm64ec=arm64ec)
                path.write_bytes(pe)
                files[archive_name] = (path, pe)
            notice = root / "THIRD_PARTY_NOTICES.txt"
            notice.write_bytes(b"notice\n")
            files[notice.name] = (notice, b"notice\n")
            (root / "LICENSE-EXCEPTION.txt").write_text("exception\n", encoding="utf-8")
            (root / "LICENSE").write_text("license\n", encoding="utf-8")
            for path, _ in files.values():
                os.utime(path, ns=(1_600_000_001_123_456_700, 1_700_000_001_987_654_300))
            snapshots = {}
            original_info = package.zip_file_info
            original_verify = package.verify_machine

            def record_snapshot(name, st, *, windows):
                snapshots[name] = st
                return original_info(name, st, windows=windows)

            def verify_and_change_atime(path, machine, *, arm64ec=False):
                # The packager must snapshot every existing archive entry
                # before its architecture checks read any DLL data.
                self.assertEqual(set(snapshots), set(files))
                original_verify(path, machine, arm64ec=arm64ec)
                before = snapshots[next(name for name, pair in files.items() if pair[0] == path)]
                os.utime(path, ns=(before.st_atime_ns + 2_000_000_000, before.st_mtime_ns))

            with mock.patch.object(package, "ROOT", root), \
                 mock.patch.object(package, "DIST", root / "dist"), \
                 mock.patch.object(sys, "argv", ["package.py", "--release-tag", "v1.1"]), \
                 mock.patch.object(package, "zip_file_info", side_effect=record_snapshot), \
                 mock.patch.object(package, "verify_machine", side_effect=verify_and_change_atime):
                package.main()
            archive = root / "dist" / "foo_reverser-1.1.fb2k-component"
            raw = archive.read_bytes()
            checksum = archive.with_name(archive.name + ".sha256").read_text()
            self.assertEqual(checksum, f"{hashlib.sha256(raw).hexdigest()}  {archive.name}\n")
            with zipfile.ZipFile(archive) as zf:
                self.assertEqual(zf.namelist(), ["foo_reverser.dll", "x64/foo_reverser.dll",
                                                "arm64ec/foo_reverser.dll",
                                                "license.txt", "THIRD_PARTY_NOTICES.txt", "SOURCE.txt"])
                self.assertIsNone(zf.testzip())
                for name, (_, payload) in files.items():
                    info = zf.getinfo(name)
                    self.assertEqual(zf.read(name), payload)
                    self.assertEqual(info.compress_type, zipfile.ZIP_DEFLATED)
                    before = snapshots[name]
                    expected_date = list(time.localtime(before.st_mtime_ns // 10**9)[:6])
                    expected_date[5] -= expected_date[5] % 2
                    self.assertEqual(info.date_time, tuple(expected_date))
                    extra = package.ntfs_timestamp_extra(before, windows=os.name == "nt")
                    self.assertEqual(info.extra, extra)
                    self.assertEqual(local_extra(raw, info), extra)
                    if os.name == "nt":
                        self.assertEqual(len(info.extra), 36)
                        self.assertEqual(struct.unpack("<HHIHHQQQ", info.extra)[6],
                                         package.filetime(before.st_atime_ns))
                self.assertIn(b"exception", zf.read("license.txt"))
                self.assertIn(b"/tree/v1.1", zf.read("SOURCE.txt"))
            self.assertEqual(package.package_filename(None), "foo_reverser.fb2k-component")

    def test_wrong_machine_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "f.dll"
            data = bytearray(80)
            data[:2] = b"MZ"
            struct.pack_into("<I", data, 0x3C, 64)
            data[64:68] = b"PE\0\0"
            struct.pack_into("<H", data, 68, 0x014C)
            path.write_bytes(data)
            with self.assertRaises(ValueError):
                package.verify_machine(path, 0x8664)


    def test_arm64ec_is_not_ordinary_x64_or_arm64(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "f.dll"
            for machine in (0x014C, 0xAA64, 0xA641):
                with self.subTest(machine=machine):
                    path.write_bytes(synthetic_pe(machine))
                    with self.assertRaises(ValueError):
                        package.verify_machine(path, 0x8664, arm64ec=True)
            path.write_bytes(synthetic_pe(0x8664))
            package.verify_machine(path, 0x8664)
            with self.assertRaises(ValueError):
                package.verify_machine(path, 0x8664, arm64ec=True)
            path.write_bytes(synthetic_pe(0x8664, arm64ec=True))
            package.verify_machine(path, 0x8664, arm64ec=True)
            with self.assertRaises(ValueError):
                package.verify_machine(path, 0x8664)

    def test_missing_or_malformed_arm64ec_metadata_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "f.dll"
            fixture = synthetic_pe(0x8664, arm64ec=True)
            # Missing load config, short config, null/bad pointer, zero
            # metadata version, truncated optional header and section data.
            for offset, fmt, value in [
                (0x98 + 112 + 80, "<I", 0),
                (0x98 + 112 + 84, "<I", 200),
                (0x200, "<I", 200),
                (0x200 + 200, "<Q", 0),
                (0x200 + 200, "<Q", 1),
                (0x200 + 200, "<Q", 0x180000000 + 0x5000),
                (0x300, "<I", 0),
            ]:
                with self.subTest(offset=offset, value=value):
                    data = bytearray(fixture)
                    struct.pack_into(fmt, data, offset, value)
                    path.write_bytes(data)
                    with self.assertRaises(ValueError):
                        package.verify_machine(path, 0x8664, arm64ec=True)
            for size in (0x90, 0xA0, 0x1A0, 0x200 + 200, 0x300):
                with self.subTest(truncated_at=size):
                    path.write_bytes(fixture[:size])
                    with self.assertRaises(ValueError):
                        package.verify_machine(path, 0x8664, arm64ec=True)


if __name__ == "__main__":
    unittest.main()
