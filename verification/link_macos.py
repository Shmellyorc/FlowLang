"""Link the two backend variants using FlowLang's macOS publish arguments."""
import json
from pathlib import Path
import subprocess
import sys

target = sys.argv[1]
root = Path(__file__).resolve().parents[1]
build = Path(sys.argv[2]).resolve()
module = root / "examples/sdl-workshop/Engine2D.module"
config = json.loads(module.read_text())
binding = next(item for item in config["native"]["targets"] if item["target"] == target)
arch = {"macos-x64": "x86_64", "macos-arm64": "arm64"}[target]
sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
triple = f"{arch}-apple-macosx14.4"
for backend in ("OpenGL", "Metal"):
    args = ["xcrun", "--sdk", "macosx", "clang", "--target=" + triple,
            root / f"verification/objects/{target}-{backend}.o",
            build / "lib/libflow_runtime.a", build / "lib/libgc.a",
            "-o", build / f"workshop/Workshop{backend}"]
    args.extend(module.parent / archive for archive in binding["archives"])
    args.extend(binding["linkArguments"])
    args.extend(["-isysroot", sdk])
    print("Linking", target, backend, "with Engine2D.module arguments", flush=True)
    subprocess.run(args, check=True)
