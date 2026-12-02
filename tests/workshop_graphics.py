"""Publish and run the Workshop from a distribution containing only its pack."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def instrument(source, backend):
    project = source / "OpenGL Workshop.project"
    manifest = project.read_text().replace("Renderer=opengl", f"Renderer={backend}")
    project.write_text(manifest)

    main = source / "main.flow"
    sheet = json.loads(main.read_text())
    sheet["blocks"].insert(0, dict(id="verify-frames", kind="global", name="verifyFrames", type="i64", initializer="0"))
    main.write_text(json.dumps(sheet))

    for room in ("workshop", "storage"):
        scene = source / (room + ".scene")
        data = json.loads(scene.read_text())
        draw = next(node for node in data["blocks"][0]["actions"] if node["kind"] == "sceneDraw")
        begin = next(action for action in draw["actions"] if action["test"].startswith("Draw2D.Begin("))
        actions = begin["actions"]
        assert actions[-1].get("target") == "Draw2D.Present"
        reached = 3 if room == "workshop" else 6
        advance = (
            dict(id="verify-visit-storage", kind="goToScene", target="StorageRoom", arguments=['"storage-entry"'])
            if room == "workshop" else dict(id="verify-exit", kind="stopScenes")
        )
        actions.append(dict(id="verify-count-" + room, kind="setVariable", target="verifyFrames",
                            operation="set", value="verifyFrames + 1"))
        update = next(node for node in data["blocks"][0]["actions"] if node["kind"] == "sceneUpdate")
        update["actions"].append(
            dict(id="verify-present-" + room, kind="if", test=f'verifyFrames == {reached} && GameWindow.Error() == ""',
                 actions=[
                     dict(id="verify-log-" + room, kind="consolePrint", argument=json.dumps(f"Presented {room}.")),
                     advance,
                 ])
        )
        if backend == "direct3d12" and room == "workshop":
            update["actions"][-1]["actions"].insert(0, dict(
                id="verify-adapter", kind="consolePrint",
                argument='$"Graphics adapter: {GameWindow.GraphicsAdapter()}"'))
        scene.write_text(json.dumps(data))
    return project


def check(args, backend):
    root = args.output / backend
    root.mkdir(parents=True)
    source = root / "source"
    shutil.copytree(args.workshop, source)
    product = root / "distribution"
    product.mkdir()
    project = instrument(source, backend)
    binary = product / ("Workshop.exe" if args.target.startswith("windows-") else "Workshop")
    pack = binary.with_name(binary.name + ".flowpack")
    if args.studio:
        subprocess.run([args.studio, project, binary, args.target, backend], check=True, timeout=120)
    else:
        subprocess.run([args.publisher, "publish", project, "--target", args.target, "--output", binary],
                       check=True, timeout=90)
    assert binary.is_file() and pack.is_file() and pack.stat().st_size > 0, (binary, pack)
    assert not list(product.rglob("*.png")), f"Loose textures in {product}"
    shutil.rmtree(source)
    try:
        result = subprocess.run([binary], cwd=root, capture_output=True, text=True, timeout=40)
    except subprocess.TimeoutExpired as exc:
        print(exc.stdout, exc.stderr, flush=True)
        raise
    transcript = result.stdout + result.stderr
    (root / "workshop.log").write_text(transcript)
    print(transcript, flush=True)
    assert result.returncode == 0, result.returncode
    for text in (f"SDL3/{backend_names[backend]} ready.", "Entered Workshop", "Presented workshop.",
                 "Entered StorageRoom at storage-entry.", "Presented storage.", "Left StorageRoom."):
        assert text in transcript, f"Missing {text!r}"
    if backend == "direct3d12":
        adapter = next((line for line in transcript.splitlines() if line.startswith("Graphics adapter:")), "")
        assert adapter.removeprefix("Graphics adapter:").strip(), "Missing Direct3D adapter name"
        if os.environ.get("FLOWLANG_D3D12_WARP") == "1":
            assert adapter == "Graphics adapter: Microsoft WARP (software)", adapter
    print(f"{args.target}/{backend}: both rooms presented using the distributed asset pack", flush=True)


backend_names = {"opengl": "OpenGL", "vulkan": "Vulkan", "direct3d12": "Direct3D 12"}


if __name__ == "__main__":
    if sys.platform == "win32":
        import ctypes
        # Surface process startup failures in the log instead of opening a modal OS dialog.
        ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("workshop", type=lambda value: Path(value).resolve())
    parser.add_argument("output", type=lambda value: Path(value).resolve())
    parser.add_argument("--target", required=True)
    command = parser.add_mutually_exclusive_group(required=True)
    command.add_argument("--studio", type=lambda value: Path(value).resolve())
    command.add_argument("--publisher", type=lambda value: Path(value).resolve())
    parser.add_argument("--backend", choices=backend_names)
    args = parser.parse_args()
    for backend in [args.backend] if args.backend else ("opengl", "vulkan"):
        check(args, backend)
