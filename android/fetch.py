"""Download the single Linux ARM64 layer of a pinned 64-only ReDroid image."""
import hashlib
import json
from pathlib import Path
import shutil
import sys
import urllib.request


# Docker Hub redroid/redroid:12.0.0_64only-latest, ARM64 manifest
# sha256:3c7f9450188226bf8042c0159b9b38abe2106f1ceb0dfa45fae1cbc6409cd9bb
layers = {
    "12": "d84d394d90eb819cc146e8642a7b0d7fb3840fa4f7757c2d101a27fca1473780",
    # 16.0.0_64only-250627, ARM64 manifest
    # sha256:e194edc99aa364358d1f8c214acb18b6d006c74fa0561f39259a20173ec30b66
    "16": "efbc1c6b9440932189927a386ba3fc991f8a6b88bb8f56f1fd9b26ee8d7475b6",
}
DIGEST = layers[sys.argv[1] if len(sys.argv) > 1 else "12"]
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
