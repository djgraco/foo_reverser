"""Validate the built DLL architectures and create a multi-architecture package."""
import hashlib
from pathlib import Path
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


def main() -> None:
    dlls = [
        (ROOT / "build/Win32/Release/foo_reverser.dll", 0x014C, "foo_reverser.dll"),
        (ROOT / "build/x64/Release/foo_reverser.dll", 0x8664, "x64/foo_reverser.dll"),
    ]
    for path, machine, _ in dlls:
        verify_machine(path, machine)
    DIST.mkdir(exist_ok=True)
    package = DIST / "foo_reverser.fb2k-component"
    with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path, _, name in dlls:
            zf.write(path, name)
    with zipfile.ZipFile(package) as zf:
        if zf.testzip() is not None or zf.namelist() != [entry[2] for entry in dlls]:
            raise RuntimeError("Package integrity check failed")
    checksum = hashlib.sha256(package.read_bytes()).hexdigest()
    (DIST / "foo_reverser.fb2k-component.sha256").write_text(
        f"{checksum}  {package.name}\n", encoding="ascii"
    )
    print(f"{package.name}: SHA-256 {checksum}")


if __name__ == "__main__":
    main()
