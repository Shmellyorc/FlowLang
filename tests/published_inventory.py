"""Publish JSON Inventory, check its executable format, and run it in isolation."""
import argparse
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

TARGETS = {
    "linux-x64": ("ELF", 62),
    "linux-arm64": ("ELF", 183),
    "windows-x64": ("PE", 0x8664),
    "windows-arm64": ("PE", 0xaa64),
    "macos-x64": ("Mach-O", 0x01000007),
    "macos-arm64": ("Mach-O", 0x0100000c),
}
REPORT = (
    b"Inventory restock report\nPencils: 3\nPaper clips: 0\n"
    b"On watch: 1\nWell stocked: 1\nSkipped rows: 3\n"
)


def executable_target(path):
    data = path.read_bytes()
    if data[:4] == b"\x7fELF" and data[4:6] == b"\x02\x01":
        return "ELF", struct.unpack_from("<H", data, 18)[0]
    if data[:2] == b"MZ":
        offset = struct.unpack_from("<I", data, 0x3c)[0]
        if data[offset:offset + 4] == b"PE\0\0":
            return "PE", struct.unpack_from("<H", data, offset + 4)[0]
    if data[:4] == b"\xcf\xfa\xed\xfe" and struct.unpack_from("<I", data, 12)[0] == 2:
        return "Mach-O", struct.unpack_from("<I", data, 4)[0]
    raise ValueError(f"{path} is not a supported 64-bit executable")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--flowlang", type=Path, required=True)
    parser.add_argument("--target", choices=TARGETS, required=True)
    parser.add_argument("--kits", type=Path)
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--prefix", action="append", default=[], help="One emulator argument. Repeat as needed.")
    parser.add_argument("--format-only", action="store_true")
    options = parser.parse_args()
    source = Path(__file__).resolve().parents[1] / "examples" / "json-inventory"
    with tempfile.TemporaryDirectory(prefix="flowlang-publish-") as directory:
        work = Path(directory)
        filename = "JSON Inventory.exe" if options.target.startswith("windows") else "JSON Inventory"
        binary = work / filename
        command = [str(options.flowlang.resolve()), "publish", str(source / "JSON Inventory.project"),
                   "--target", options.target, "--output", str(binary)]
        if options.kits:
            command.extend(["--kits", str(options.kits.resolve())])
        subprocess.run(command, check=True, timeout=60)
        target = executable_target(binary)
        if target != TARGETS[options.target]:
            raise ValueError(f"{options.target} produced {target}")
        shutil.copyfile(source / "inventory.json", work / "inventory.json")
        if not options.format_only:
            run = subprocess.run([*options.prefix, str(binary)], cwd=work, capture_output=True,
                                 check=True, timeout=30)
            if run.stdout.replace(b"\r\n", b"\n") != b"Wrote restock.txt\n":
                raise ValueError(f"Unexpected inventory output {run.stdout!r}")
            if (work / "restock.txt").read_bytes() != REPORT:
                raise ValueError("The published program's inventory report did not match")
        if options.artifacts:
            options.artifacts.mkdir(parents=True, exist_ok=True)
            for item in (binary, work / "inventory.json", work / "restock.txt"):
                if item.is_file():
                    shutil.copy2(item, options.artifacts / item.name)
    detail = "binary format checked" if options.format_only else "binary format and inventory report checked"
    print(f"{options.target}: {detail}")


if __name__ == "__main__":
    main()
