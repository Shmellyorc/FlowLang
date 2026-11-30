"""Launch an installed Studio and publish from its relocated SDK and examples."""
import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

from published_inventory import TARGETS


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--target", choices=TARGETS, required=True)
    parser.add_argument("--llvm-version", required=True)
    parser.add_argument("--exclude-sdk", action="append", type=Path, default=[])
    options = parser.parse_args()
    root = options.package.resolve()
    if options.target.startswith("macos-"):
        contents = root / "FlowLangStudio.app" / "Contents"
        binaries, resources = contents / "MacOS", contents / "Resources"
    else:
        binaries, resources = root / "bin", root
    suffix = ".exe" if options.target.startswith("windows-") else ""
    examples = resources / "share" / "flowlang" / "examples"

    env = os.environ.copy()
    excluded = [path.resolve() for path in options.exclude_sdk]
    env["PATH"] = os.pathsep.join(
        entry for entry in env["PATH"].split(os.pathsep)
        if entry and not any(Path(entry).resolve().is_relative_to(sdk) for sdk in excluded)
    )
    for name in ("FLOWLANG_CLANG", "FLOWLANG_PUBLISH_KITS", "QT_PLUGIN_PATH",
                 "QT_QPA_PLATFORM_PLUGIN_PATH", "LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH",
                 "DYLD_FALLBACK_LIBRARY_PATH"):
        env.pop(name, None)
    env["QT_QPA_PLATFORM"] = "offscreen"

    def run(name, *args, **kwargs):
        return subprocess.run([str(binaries / (name + suffix)), *args], cwd=root, env=env,
                              check=True, timeout=45, **kwargs)

    run("FlowLangStudio", "--check-startup")
    llvm = run("clang", "--version", capture_output=True)
    if f"clang version {options.llvm_version}".encode() not in llvm.stdout:
        raise ValueError(f"Unexpected bundled LLVM version {llvm.stdout!r}")
    hello_path = examples / "hello-world" / "main.flow"
    payload = json.dumps([json.loads(hello_path.read_bytes())]).encode()
    hello = run("flowlang-runner", input=payload, capture_output=True)
    if hello.stdout.replace(b"\r\n", b"\n") != b"Hello, FlowLang!\n":
        raise ValueError(f"Unexpected packaged runner output {hello.stdout!r}")

    verifier = Path(__file__).with_name("published_inventory.py").resolve()
    subprocess.run([sys.executable, str(verifier), "--flowlang", str(binaries / ("flowlang" + suffix)),
                    "--target", options.target, "--examples", str(examples), "--example", "inventory-audit"],
                   cwd=root, env=env, check=True, timeout=120)


if __name__ == "__main__":
    main()
