import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


def verify(artifact, backend, log, mesa):
    with tempfile.TemporaryDirectory(prefix="sdl-workshop-") as folder:
        profile = Path(folder) / "profile"
        env = dict(os.environ, FLOWLANG_SAVE_ROOT=str(profile))
        if mesa:
            env["SDL_OPENGL_LIBRARY"] = str(mesa)
            env["GALLIUM_DRIVER"] = "llvmpipe"
        slot = profile / "flowlang-sdl-workshop/autosave.save"
        suffix = ".exe" if os.name == "nt" else ""
        binary = artifact / f"Workshop{backend}{suffix}"
        for mode in ("new", "resume"):
            env["FLOW_WORKSHOP_PROBE"] = mode
            with (log / f"{backend}-{mode}.log").open("w") as output:
                result = subprocess.run([str(binary)], cwd=folder, env=env, text=True, stdout=output,
                                        stderr=subprocess.STDOUT, timeout=75)
            text = (log / f"{backend}-{mode}.log").read_text(errors="replace").replace("\r", "")
            print(text, flush=True)
            assert result.returncode == 0, result.returncode
            assert f"Engine2D renderer: {backend.lower()}" in text, f"{backend} could not start"
            assert "Entered Vault." in text and "Saved Vault with 3 opened instances." in text
            if mode == "new":
                expected = {"room": "Vault", "opened": ["workshop-chest", "store-chest", "vault-chest"]}
                assert json.loads(slot.read_text()) == expected
                for room in ("Workshop", "Store", "Vault"):
                    assert f"Entered {room}." in text
                    assert f"Opened {room.lower()}-chest:" in text
                colors = {int(n): tuple(int(i) for i in (r, g, b)) for n, r, g, b in
                          re.findall(r"Workshop pixel (29|31): (\d+) (\d+) (\d+) \d+", text)}
                assert len(colors) == 2, "Missing pixel readback"
                assert colors[31][0] >= colors[29][0] + 15 and colors[31][1] >= colors[29][1] + 10, colors
            else:
                assert "Loaded Vault with 3 opened instances." in text
                assert "vault-chest is already open." in text
        print(f"{backend}: all three rooms, shader pixel readback, save and resume passed", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("artifacts", type=Path)
    parser.add_argument("backend", choices=["OpenGL", "Metal"])
    parser.add_argument("--logs", type=Path, default=Path("logs"))
    parser.add_argument("--mesa", type=Path)
    args = parser.parse_args()
    args.logs.mkdir(exist_ok=True, parents=True)
    verify(args.artifacts.resolve(), args.backend, args.logs.resolve(),
           args.mesa.resolve() if args.mesa else None)


if __name__ == "__main__":
    main()
