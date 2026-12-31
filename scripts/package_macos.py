"""Package a universal macOS bundle; combine already validated platform ZIPs.

Platform ZIPs are the transfer format between CI jobs: they carry file mode
and original timestamps across runners. Never transfer an unpacked bundle
via upload-artifact (it can lose those attributes).
"""
import argparse
import copy
import hashlib
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import shutil
import stat
import struct
import zipfile

from scripts import package

ROOT = package.ROOT
MAC_PREFIX = "mac/foo_reverser.component/"
MAC_EXE = MAC_PREFIX + "Contents/MacOS/foo_reverser"
MAC_INFO = MAC_PREFIX + "Contents/Info.plist"
MAC_SIGNATURE = MAC_PREFIX + "Contents/_CodeSignature/CodeResources"
COMMON = {"license.txt", "THIRD_PARTY_NOTICES.txt", "SOURCE.txt"}
WINDOWS = {"foo_reverser.dll", "x64/foo_reverser.dll", "arm64ec/foo_reverser.dll"}
ARCHS = {0x01000007, 0x0100000C}


def component_version():
    text = (ROOT / "src/component.cpp").read_text(encoding="utf-8")
    match = re.search(r'DECLARE_COMPONENT_VERSION\(\s*"Reverse Player",\s*"([^"]+)"', text)
    if not match:
        raise ValueError("Component version missing")
    return match.group(1)


def verify_universal(data):
    """Check fat Mach-O container, both 64-bit bundle slices and bounds."""
    if len(data) < 8:
        raise ValueError("Truncated universal Mach-O")
    magic, count = struct.unpack_from(">II", data)
    if magic not in (0xCAFEBABE, 0xCAFEBABF) or count != 2:
        raise ValueError("Expected exactly two universal Mach-O slices")
    fat64 = magic == 0xCAFEBABF
    fmt = ">IIQQII" if fat64 else ">IIIII"
    entry_size = struct.calcsize(fmt)
    end_table = 8 + count * entry_size
    if len(data) < end_table:
        raise ValueError("Truncated fat architecture table")
    found, ranges = set(), []
    for i in range(count):
        cpu, _, offset, size, *_ = struct.unpack_from(fmt, data, 8 + i * entry_size)
        if cpu not in ARCHS or cpu in found or offset < end_table or size < 32 or offset + size > len(data):
            raise ValueError("Unexpected/invalid Mach-O slice")
        if any(offset < end and start < offset + size for start, end in ranges):
            raise ValueError("Overlapping Mach-O slices")
        magic64, slice_cpu, _, kind = struct.unpack_from("<IIII", data, offset)
        if magic64 != 0xFEEDFACF or slice_cpu != cpu or kind != 8:  # MH_BUNDLE
            raise ValueError("Invalid 64-bit Mach-O bundle header")
        found.add(cpu)
        ranges.append((offset, offset + size))
    if found != ARCHS:
        raise ValueError("Missing Mac architecture")


def verify_info(data, version):
    info = plistlib.loads(data)
    if (info.get("CFBundleExecutable") != "foo_reverser" or
            info.get("CFBundleIdentifier") != "com.djgraco.foo-reverser" or
            info.get("CFBundlePackageType") != "BNDL" or
            info.get("CFBundleShortVersionString") != version):
        raise ValueError("Unexpected Mac bundle identity or version")


def checksum(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def write_checksum(path):
    digest = checksum(path)
    path.with_name(path.name + ".sha256").write_text(f"{digest}  {path.name}\n", encoding="ascii")
    print(f"{path.name}: SHA-256 {digest}")


def check_checksum(path):
    expected = f"{checksum(path)}  {path.name}"
    actual = path.with_name(path.name + ".sha256").read_text(encoding="ascii").strip()
    if actual != expected:
        raise ValueError(f"{path}: SHA-256 mismatch")


def safe_names(zf):
    names = zf.namelist()
    if len(set(names)) != len(names):
        raise ValueError("Duplicate ZIP entries")
    for name in names:
        if (not name or name.startswith("/") or "\\" in name or
                any(part in ("", ".", "..") for part in name.split("/")) or
                PurePosixPath(name).is_absolute()):
            raise ValueError(f"Unsafe ZIP entry: {name!r}")
        entry = zf.getinfo(name)
        if stat.S_ISLNK(entry.external_attr >> 16) or entry.is_dir():
            raise ValueError(f"Unexpected symlink or directory entry: {name}")
    if zf.testzip() is not None:
        raise ValueError("ZIP CRC check failed")
    return set(names)


def verify_mac_zip(zf, version, *, combined=False):
    names = safe_names(zf)
    expected_common = COMMON | (WINDOWS if combined else set())
    if not expected_common <= names or any(not name.startswith(MAC_PREFIX) for name in names - expected_common):
        raise ValueError("Unexpected Mac package structure")
    if not {MAC_EXE, MAC_INFO, MAC_SIGNATURE} <= names:
        raise ValueError("Incomplete signed Mac bundle")
    if not zf.getinfo(MAC_EXE).external_attr >> 16 & 0o111:
        raise ValueError("Mac executable mode missing")
    verify_universal(zf.read(MAC_EXE))
    verify_info(zf.read(MAC_INFO), version)


def common_contents():
    revision = os.environ.get("GITHUB_SHA", "")
    repository = "https://github.com/djgraco/foo_reverser"
    source_url = f"{repository}/tree/{revision}" if re.fullmatch(r"[0-9a-fA-F]{40}", revision) else repository
    return {
        "license.txt": (ROOT / "LICENSE-EXCEPTION.txt").read_text(encoding="utf-8") + "\n\n" +
                       (ROOT / "LICENSE").read_text(encoding="utf-8"),
        "SOURCE.txt": "Reverse Player (foo_reverser)\nCorresponding source code and build instructions:\n" +
                      source_url + "\nSee license.txt for the license terms and linking exception.\n",
    }


def pack(bundle, output):
    if bundle.name != "foo_reverser.component" or not bundle.is_dir() or bundle.is_symlink():
        raise ValueError("Expected foo_reverser.component bundle directory")
    entries = []
    for path in sorted(bundle.rglob("*")):
        st = path.lstat()
        if stat.S_ISDIR(st.st_mode):
            continue
        name = MAC_PREFIX + path.relative_to(bundle).as_posix()
        # The SDK bundle is flat; never follow symlinks or special files.
        entries.append((path, package.zip_file_info(name, st, windows=False)))
    notices = ROOT / "THIRD_PARTY_NOTICES.txt"
    entries.append((notices, package.zip_file_info(notices.name, notices.stat(), windows=False)))
    # All source stat snapshots precede the first content read.
    output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path, info in entries:
            package.write_file(zf, path, info)
        for name, value in common_contents().items():
            zf.writestr(name, value)
    with zipfile.ZipFile(output) as zf:
        verify_mac_zip(zf, component_version())
    write_checksum(output)


def copy_entry(source, target, info):
    # Reuse the already recorded platform metadata, not the current runner's
    # filesystem or the time at which it downloads the artifact.
    with source.open(info) as inp, target.open(copy.copy(info), "w") as out:
        shutil.copyfileobj(inp, out)


def merge(windows_path, mac_path, output, release_tag=None):
    if output.resolve() in (windows_path.resolve(), mac_path.resolve()):
        raise ValueError("Output must be separate from platform packages")
    version = component_version()
    if release_tag and release_tag.removeprefix("v") != version:
        raise ValueError(f"Release tag must match component version {version}")
    for path in (windows_path, mac_path):
        check_checksum(path)
    output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(windows_path) as win, zipfile.ZipFile(mac_path) as mac:
        if safe_names(win) != WINDOWS | COMMON:
            raise ValueError("Unexpected Windows package structure")
        verify_mac_zip(mac, version)
        for name in COMMON:
            a, b = win.read(name), mac.read(name)
            # Windows checkout may use CRLF for a tracked text notice.
            # Compare the logical text while retaining the original Windows
            # entry verbatim, including its recorded file metadata.
            if name == "THIRD_PARTY_NOTICES.txt":
                a, b = a.replace(b"\r\n", b"\n"), b.replace(b"\r\n", b"\n")
            if a != b:
                raise ValueError(f"Platform packages have different {name}")
        # In a release artifact keep SOURCE.txt tied to the exact built commit,
        # not to a potentially nonexistent or moved tag.
        revision = os.environ.get("GITHUB_SHA", "")
        if re.fullmatch(r"[0-9a-fA-F]{40}", revision) and f"/tree/{revision}\n".encode() not in win.read("SOURCE.txt"):
            raise ValueError("Platform packages do not match the workflow commit")
        entries = [(win, info) for info in win.infolist()] + [
            (mac, info) for info in mac.infolist() if info.filename.startswith(MAC_PREFIX)]
        with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED) as joined:
            for source, info in entries:
                copy_entry(source, joined, info)
        with zipfile.ZipFile(output) as joined:
            verify_mac_zip(joined, version, combined=True)
            if set(joined.namelist()) != {info.filename for _, info in entries}:
                raise ValueError("Combined ZIP entry mismatch")
            for source, info in entries:
                actual = joined.getinfo(info.filename)
                if (actual.CRC, actual.file_size, actual.date_time, actual.extra, actual.external_attr, actual.create_system) != (
                        info.CRC, info.file_size, info.date_time, info.extra, info.external_attr, info.create_system):
                    raise ValueError(f"ZIP metadata changed: {info.filename}")
                # Verify both bytes and metadata, not just CRC.
                with source.open(info) as a, joined.open(actual) as b:
                    while True:
                        x, y = a.read(65536), b.read(65536)
                        if x != y:
                            raise ValueError(f"ZIP contents changed: {info.filename}")
                        if not x:
                            break
    write_checksum(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    build = sub.add_parser("pack")
    build.add_argument("--bundle", type=Path, required=True)
    build.add_argument("--output", type=Path, default=ROOT / "dist/foo_reverser-mac.fb2k-component")
    combine = sub.add_parser("merge")
    combine.add_argument("--windows", type=Path, required=True)
    combine.add_argument("--mac", type=Path, required=True)
    combine.add_argument("--release-tag")
    combine.add_argument("--output-dir", type=Path, default=ROOT / "dist/combined")
    args = parser.parse_args()
    if args.command == "pack":
        pack(args.bundle, args.output)
    else:
        filename = package.package_filename(args.release_tag)
        merge(args.windows, args.mac, args.output_dir / filename, args.release_tag)


if __name__ == "__main__":
    main()
