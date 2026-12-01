"""Link FlowLang's macOS publish objects and run the two packed Workshop bundles."""
import json
import os
from pathlib import Path
import subprocess
import sys


def verify(root, build, backend, moltenvk):
    variant = root / backend.lower()
    bundle = variant / "distribution/Workshop.app"
    binary = bundle / "Contents/MacOS/Workshop"
    pack = bundle / "Contents/Resources/Workshop.flowpack"
    link_source = variant / "native-link"
    args = json.loads((link_source / "link.json").read_text())
    paths = {
        "program.o": link_source / "program.o",
        "Workshop": binary,
        "libflow_game.a": build / "lib/libflow_game.a",
        "libflow_runtime.a": build / "lib/libflow_runtime.a",
        "libgc.a": build / "lib/libgc.a",
        "libflow_sdl3.a": build / "share/flowlang/kits/macos-arm64/libflow_sdl3.a",
    }
    binary.parent.mkdir(exist_ok=True)
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    subprocess.run(["xcrun", "--sdk", "macosx", "clang", *(paths.get(arg, arg) for arg in args), "-isysroot", sdk], check=True)
    subprocess.run(["codesign", "--force", "--sign", "-", bundle], check=True)
    subprocess.run(["file", binary], check=True)
    assert pack.is_file() and pack.stat().st_size > 0
    assert not list(bundle.rglob("*.png")), "The bundle contains loose textures"

    env = dict(os.environ, SDL_VULKAN_LIBRARY=moltenvk)
    result = subprocess.run([binary], cwd=bundle.parent, env=env, capture_output=True, text=True, timeout=30)
    output = result.stdout + result.stderr
    print(output, flush=True)
    assert result.returncode == 0, result.returncode
    for marker in (f"SDL3/{backend} ready.", "Entered Workshop", "Presented workshop.",
                   "Entered StorageRoom at storage-entry.", "Presented storage.", "Left StorageRoom."):
        assert marker in output, f"Missing {marker!r}"
    print(f"{backend}: published bundle presented both rooms using only Workshop.flowpack", flush=True)


root = Path("verification/packed-workshop").resolve()
build = Path(sys.argv[1]).resolve()
for backend in ("OpenGL", "Vulkan"):
    verify(root, build, backend, sys.argv[2])
