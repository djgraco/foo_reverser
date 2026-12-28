"""Validate the built DLL architectures and create a multi-architecture package."""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import zipfile

ROOT = Path(__file__).resolve().parents[1]
DIST = ROOT / "dist"


def verify_machine(path: Path, expected: int) -> None:
    with path.open("rb") as fp:
        if fp.read(2) != b"MZ":
            raise ValueError(f"{path}: missing DOS signature")
        fp.seek(0x3C)
        pe_offset, = struct.unpack("<I", fp.read(4))
        fp.seek(pe_offset)
        if fp.read(4) != b"PE\0\0":
            raise ValueError(f"{path}: missing PE signature")
        machine, = struct.unpack("<H", fp.read(2))
        if machine != expected:
            raise ValueError(f"{path}: unexpected machine 0x{machine:04x}")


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
        (ROOT / "build/Win32/Release/foo_reverser.dll", 0x014C, "foo_reverser.dll"),
        (ROOT / "build/x64/Release/foo_reverser.dll", 0x8664, "x64/foo_reverser.dll"),
    ]
    for path, machine, _ in dlls:
        verify_machine(path, machine)
    DIST.mkdir(exist_ok=True)
    package = DIST / filename
    with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path, _, name in dlls:
            zf.write(path, name)
    with zipfile.ZipFile(package) as zf:
        if zf.testzip() is not None or zf.namelist() != [entry[2] for entry in dlls]:
            raise RuntimeError("Package integrity check failed")
    checksum = hashlib.sha256(package.read_bytes()).hexdigest()
    (DIST / f"{package.name}.sha256").write_text(
        f"{checksum}  {package.name}\n", encoding="ascii"
    )
    print(f"{package.name}: SHA-256 {checksum}")


if __name__ == "__main__":
    main()
