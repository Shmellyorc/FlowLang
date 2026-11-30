"""Download and check a GitHub release asset against its published SHA-256 digest."""
import hashlib
import json
import shutil
import sys
import urllib.request
from pathlib import Path

repo, tag, filename, output = sys.argv[1:]
request = urllib.request.Request(
    f"https://api.github.com/repos/{repo}/releases/tags/{tag}",
    headers={"Accept": "application/vnd.github+json", "User-Agent": "FlowLang native publishing"},
)
with urllib.request.urlopen(request, timeout=45) as response:
    release = json.load(response)
if release["draft"] or release["prerelease"]:
    raise ValueError("Expected a final release")
asset = next(asset for asset in release["assets"] if asset["name"] == filename)
algorithm, digest = asset["digest"].split(":", 1)
if algorithm != "sha256":
    raise ValueError("Expected a SHA-256 release asset digest")
destination = Path(output)
with urllib.request.urlopen(asset["browser_download_url"], timeout=90) as stream, destination.open("wb") as file:
    shutil.copyfileobj(stream, file, length=1024 * 1024)
with destination.open("rb") as file:
    if hashlib.file_digest(file, "sha256").hexdigest() != digest:
        raise ValueError("Release archive digest did not match")
