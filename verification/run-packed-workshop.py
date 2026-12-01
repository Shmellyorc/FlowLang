"""Link FlowLang's macOS publish objects and run the two packed Workshop bundles."""
import hashlib
import json
import shutil
import os
from pathlib import Path
import subprocess
import sys


def verify(root, build, backend, target):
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
        "libflow_sdl3.a": build / f"share/flowlang/kits/{target}/libflow_sdl3.a",
    }
    binary.parent.mkdir(exist_ok=True)
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    subprocess.run(["xcrun", "--sdk", "macosx", "clang", *(paths.get(arg, arg) for arg in args), "-isysroot", sdk], check=True)
    if backend == "Vulkan":
        expected = json.loads((variant / "packaged-moltenvk.json").read_text())
        for source, path in {
            "libMoltenVK.dylib": bundle / "Contents/Frameworks/libMoltenVK.dylib",
            "MoltenVK.LICENSE": bundle / "Contents/Resources/MoltenVK.LICENSE",
        }.items():
            installed = build / f"share/flowlang/kits/{target}" / source
            assert hashlib.sha256(installed.read_bytes()).hexdigest() == expected[source], source
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(installed, path)
    subprocess.run(["codesign", "--force", "--deep", "--sign", "-", bundle], check=True)
    subprocess.run(["file", binary], check=True)
    assert pack.is_file() and pack.stat().st_size > 0
    assert not list(bundle.rglob("*.png")), "The bundle contains loose textures"

    env = os.environ.copy()
    for name in ("SDL_VULKAN_LIBRARY", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH", "VULKAN_SDK"):
        env.pop(name, None)
    if target == "macos-x64":
        env["MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS"] = "0"
    result = subprocess.run([binary], cwd=bundle.parent, env=env, capture_output=True, text=True, timeout=30)
    output = result.stdout + result.stderr
    print(output, flush=True)
    assert result.returncode == 0, result.returncode
    for marker in (f"SDL3/{backend} ready.", "Entered Workshop", "Presented workshop.",
                   "Entered StorageRoom at storage-entry.", "Presented storage.", "Left StorageRoom."):
        assert marker in output, f"Missing {marker!r}"
    print(f"{target}/{backend}: both rooms presented from Workshop.flowpack", flush=True)
    if backend == "Vulkan":
        print(f"{target}: the app launched with MoltenVK in Contents/Frameworks", flush=True)


root = Path("verification/packed-workshop", sys.argv[2]).resolve()
build = Path(sys.argv[1]).resolve()
for backend in ("OpenGL", "Vulkan"):
    verify(root, build, backend, sys.argv[2])
