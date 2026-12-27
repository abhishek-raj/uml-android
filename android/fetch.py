"""Download the single Linux ARM64 layer of ReDroid 12 64-only."""
import hashlib
import json
from pathlib import Path
import shutil
import urllib.request


# Docker Hub redroid/redroid:12.0.0_64only-latest, ARM64 manifest
# sha256:3c7f9450188226bf8042c0159b9b38abe2106f1ceb0dfa45fae1cbc6409cd9bb
DIGEST = "d84d394d90eb819cc146e8642a7b0d7fb3840fa4f7757c2d101a27fca1473780"
archive = Path("android.tar.gz")
source = archive
if not archive.exists():
    source = archive.with_suffix(".gz.part")
    auth = "https://auth.docker.io/token?service=registry.docker.io&scope=repository:redroid/redroid:pull"
    with urllib.request.urlopen(auth, timeout=30) as response:
        token = json.load(response)["token"]
    request = urllib.request.Request(
        f"https://registry-1.docker.io/v2/redroid/redroid/blobs/sha256:{DIGEST}"
    )
    request.add_unredirected_header("Authorization", f"Bearer {token}")
    with urllib.request.urlopen(request, timeout=120) as response, source.open("wb") as out:
        shutil.copyfileobj(response, out, 1024 * 1024)

with source.open("rb") as layer:
    if hashlib.file_digest(layer, "sha256").hexdigest() != DIGEST:
        raise SystemExit(f"Unexpected ReDroid digest: {source}")
if source != archive:
    source.rename(archive)
