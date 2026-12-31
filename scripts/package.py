"""Validate the built DLL architectures and create a multi-architecture package."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"

# Windows FILETIME: 100 ns units since 1601-01-01 UTC.
FILETIME_UNIX_EPOCH = 116_444_736_000_000_000


def filetime(timestamp_ns: int) -> int:
    result = FILETIME_UNIX_EPOCH + timestamp_ns // 100
    if not 0 <= result <= 0xFFFFFFFFFFFFFFFF:
        raise ValueError("File timestamp is outside the FILETIME range")
    return result


def creation_time_ns(st: os.stat_result, *, windows: bool) -> int | None:
    birth = getattr(st, "st_birthtime_ns", None)
    if birth is not None:
        return birth
    # Python 3.10-3.11 on Windows exposes creation time as st_ctime_ns.
    # Never substitute POSIX inode-change time for actual file creation.
    if windows:
        return st.st_ctime_ns
    birth_seconds = getattr(st, "st_birthtime", None)
    return round(birth_seconds * 1_000_000_000) if birth_seconds is not None else None


def ntfs_timestamp_extra(st: os.stat_result, *, windows: bool) -> bytes:
    birth = creation_time_ns(st, windows=windows)
    if birth is None:
        # The NTFS attribute has a fixed three-timestamp layout. Do not invent
        # a creation timestamp on filesystems where it cannot be obtained.
        return b""
    return struct.pack(
        "<HHIHHQQQ",
        0x000A, 32, 0, 0x0001, 24,
        filetime(st.st_mtime_ns),
        filetime(st.st_atime_ns),
        filetime(birth),
    )


def zip_file_info(name: str, st: os.stat_result, *, windows: bool) -> zipfile.ZipInfo:
    if not stat.S_ISREG(st.st_mode):
        raise ValueError(f"{name}: expected a regular file")
    # Keep the standard DOS modification timestamp for compatibility. The
    # NTFS extra field preserves the original UTC FILETIMEs independently.
    # ZIP's ordinary timestamp cannot represent dates outside 1980-2107.
    seconds = st.st_mtime_ns // 1_000_000_000
    if seconds < 0:
        modified = (1980, 1, 1, 0, 0, 0)
    else:
        modified = time.localtime(seconds)[:6]
        if modified[0] < 1980:
            modified = (1980, 1, 1, 0, 0, 0)
        elif modified[0] > 2107:
            modified = (2107, 12, 31, 23, 59, 59)
    info = zipfile.ZipInfo(name, modified)
    info.external_attr = (st.st_mode & 0xFFFF) << 16
    info.file_size = st.st_size
    info.compress_type = zipfile.ZIP_DEFLATED
    info.extra = ntfs_timestamp_extra(st, windows=windows)
    return info


def write_file(zf: zipfile.ZipFile, path: Path, info: zipfile.ZipInfo) -> None:
    # Stream file contents just like ZipFile.write(), using the captured
    # metadata rather than taking a fresh stat after reading the source.
    with path.open("rb") as source, zf.open(info, "w") as dest:
        shutil.copyfileobj(source, dest)


def read_at(fp, offset: int, size: int) -> bytes:
    fp.seek(offset)
    data = fp.read(size)
    if len(data) != size:
        raise ValueError(f"{fp.name}: truncated PE structure")
    return data


def has_arm64ec_metadata(fp, pe_offset: int) -> bool:
    # ARM64EC linked images use the AMD64 machine value (0x8664), not
    # the ARM64EC object-file machine value (0xA641). Distinguish an
    # ordinary AMD64 image from a hybrid image via its CHPE metadata.
    coff = read_at(fp, pe_offset + 4, 20)
    section_count, = struct.unpack_from("<H", coff, 2)
    optional_size, = struct.unpack_from("<H", coff, 16)
    optional_offset = pe_offset + 24
    optional = read_at(fp, optional_offset, optional_size)
    if len(optional) < 112 or struct.unpack_from("<H", optional)[0] != 0x20B:
        raise ValueError(f"{fp.name}: expected PE32+ optional header")

    image_base, = struct.unpack_from("<Q", optional, 24)
    directories, = struct.unpack_from("<I", optional, 108)
    load_config_index = 10
    directory_offset = 112 + 8 * load_config_index
    if directories <= load_config_index:
        return False
    if len(optional) < directory_offset + 8:
        raise ValueError(f"{fp.name}: truncated PE data directories")
    config_rva, config_size = struct.unpack_from("<II", optional, directory_offset)
    # IMAGE_LOAD_CONFIG_DIRECTORY64::CHPEMetadataPointer is a 64-bit VA
    # at byte offset 200. Older load config structures may end before it.
    chpe_offset = 200
    if not config_rva or config_size < chpe_offset + 8:
        return False

    sections = read_at(fp, optional_offset + optional_size, 40 * section_count)

    def rva_to_file_offset(rva: int, size: int) -> int:
        for i in range(section_count):
            virtual_address, raw_size, raw_offset = struct.unpack_from(
                "<III", sections, 40 * i + 12)
            delta = rva - virtual_address
            if 0 <= delta and delta + size <= raw_size:
                return raw_offset + delta
        raise ValueError(f"{fp.name}: PE RVA 0x{rva:x} is not backed by file data")

    config_offset = rva_to_file_offset(config_rva, chpe_offset + 8)
    config = read_at(fp, config_offset, chpe_offset + 8)
    if struct.unpack_from("<I", config)[0] < chpe_offset + 8:
        return False
    metadata_va, = struct.unpack_from("<Q", config, chpe_offset)
    if not metadata_va:
        return False
    if metadata_va < image_base or metadata_va - image_base > 0xFFFFFFFF:
        raise ValueError(f"{fp.name}: invalid CHPE metadata address")
    metadata_offset = rva_to_file_offset(metadata_va - image_base, 4)
    version, = struct.unpack("<I", read_at(fp, metadata_offset, 4))
    if not version:
        raise ValueError(f"{fp.name}: invalid CHPE metadata version")
    return True


def verify_machine(path: Path, expected: int, *, arm64ec: bool = False) -> None:
    with path.open("rb") as fp:
        if read_at(fp, 0, 2) != b"MZ":
            raise ValueError(f"{path}: missing DOS signature")
        pe_offset, = struct.unpack("<I", read_at(fp, 0x3C, 4))
        if read_at(fp, pe_offset, 4) != b"PE\0\0":
            raise ValueError(f"{path}: missing PE signature")
        machine, = struct.unpack("<H", read_at(fp, pe_offset + 4, 2))
        if machine != expected:
            raise ValueError(f"{path}: unexpected machine 0x{machine:04x}")
        if expected == 0x8664:
            if has_arm64ec_metadata(fp, pe_offset) != arm64ec:
                raise ValueError(f"{path}: expected {'ARM64EC' if arm64ec else 'ordinary x64'} PE image")
        elif arm64ec:
            raise ValueError(f"{path}: ARM64EC requires an AMD64 PE image")


def package_filename(release_tag: str | None) -> str:
    if release_tag is None:
        return "foo_reverser.fb2k-component"
    match = re.fullmatch(r"v?([0-9]+(?:\.[0-9]+)+(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?)", release_tag)
    if not match:
        raise ValueError(f"Unsupported release tag: {release_tag!r}; use e.g. v1.0 or v1.0-beta.1")
    return f"foo_reverser-{match.group(1)}.fb2k-component"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release-tag", help="Name the package using a release tag, e.g. v1.0")
    args = parser.parse_args()
    filename = package_filename(args.release_tag)
    dlls = [
        (ROOT / "build/Win32/Release/foo_reverser.dll", 0x014C, False, "foo_reverser.dll"),
        (ROOT / "build/x64/Release/foo_reverser.dll", 0x8664, False, "x64/foo_reverser.dll"),
        (ROOT / "build/ARM64EC/Release/foo_reverser.dll", 0x8664, True, "arm64ec/foo_reverser.dll"),
    ]
    notices = [ROOT / "THIRD_PARTY_NOTICES.txt"]
    # Snapshot all existing entries before any file contents are read:
    # verifying or copying a DLL may itself update its last-access time.
    file_infos = {
        name: zip_file_info(name, path.stat(), windows=os.name == "nt")
        for path, name in [(p, n) for p, _, _, n in dlls] +
        [(p, p.name) for p in notices]
    }
    for path, machine, arm64ec, _ in dlls:
        verify_machine(path, machine, arm64ec=arm64ec)
    # foobar2000 displays license.txt on component installation. Put the
    # linking exception first so the permission is visible before the GPL text.
    license_text = (
        (ROOT / "LICENSE-EXCEPTION.txt").read_text(encoding="utf-8") + "\n\n" +
        (ROOT / "LICENSE").read_text(encoding="utf-8")
    )
    repository = "https://github.com/djgraco/foo_reverser"
    revision = args.release_tag or os.environ.get("GITHUB_SHA", "")
    if args.release_tag is None and not re.fullmatch(r"[0-9a-fA-F]{40}", revision):
        revision = ""
    source_url = f"{repository}/tree/{revision}" if revision else repository
    source_notice = (
        "Reverse Player (foo_reverser)\n"
        "Corresponding source code and build instructions:\n"
        f"{source_url}\n"
        "See license.txt for the license terms and linking exception.\n"
    )
    DIST.mkdir(exist_ok=True)
    package = DIST / filename
    with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path, _, _, name in dlls:
            write_file(zf, path, file_infos[name])
        zf.writestr("license.txt", license_text)
        for path in notices:
            write_file(zf, path, file_infos[path.name])
        zf.writestr("SOURCE.txt", source_notice)
    expected_names = [entry[3] for entry in dlls] + ["license.txt"] + [path.name for path in notices] + ["SOURCE.txt"]
    with zipfile.ZipFile(package) as zf:
        if zf.testzip() is not None or zf.namelist() != expected_names:
            raise RuntimeError("Package integrity check failed")
    checksum = hashlib.sha256(package.read_bytes()).hexdigest()
    (DIST / f"{package.name}.sha256").write_text(
        f"{checksum}  {package.name}\n", encoding="ascii"
    )
    print(f"{package.name}: SHA-256 {checksum}")


if __name__ == "__main__":
    main()
