"""Download a GitHub release asset and verify its pinned SHA-256 digest."""
import hashlib
import shutil
import sys
import urllib.parse
import urllib.request
from pathlib import Path

repo, tag, filename, output, digest = sys.argv[1:]
url = f"https://github.com/{repo}/releases/download/{tag}/{urllib.parse.quote(filename)}"
destination = Path(output)
with urllib.request.urlopen(url, timeout=90) as stream, destination.open("wb") as file:
    shutil.copyfileobj(stream, file, length=1024 * 1024)
with destination.open("rb") as file:
    if hashlib.file_digest(file, "sha256").hexdigest() != digest:
        raise ValueError("Release archive digest did not match")
