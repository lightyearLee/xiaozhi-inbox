"""Stage immutable OTA parts and patches for this image in a dedicated Git tag."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

from make_ota_patch import make_patch, reconstruct

CHUNK = 256 * 1024


def gh(*args):
    return subprocess.check_output(["gh", *args], text=True)


def stage(image, repo):
    target = image.read_bytes()
    version = target[48:80].rstrip(b"\0").decode()
    revision = int(version.rsplit(".", 1)[1])
    digest = hashlib.sha256(target).hexdigest()
    tag = "coolkit-files-" + digest[:16]
    remote = "https://github.com/" + repo + ".git"
    if subprocess.check_output(["git", "ls-remote", remote, "refs/tags/" + tag]):
        return
    releases = json.loads(gh("release", "list", "--repo", repo, "--limit", "100", "--json", "tagName"))
    sources = {}
    for entry in releases:
        name = entry["tagName"]
        m = re.fullmatch(r"coolkit-ota-(1\.7\.4-desktop\.(\d+))-([a-f0-9]{16})", name)
        if m and int(m[2]) < revision:
            sources.setdefault(m[1], name)
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        tree = work / "files"
        tree.mkdir()
        for i, start in enumerate(range(0, len(target), CHUNK)):
            (tree / f"part-{i}.bin").write_bytes(target[start:start + CHUNK])
        for old in sorted(sources, key=lambda x: int(x.rsplit(".", 1)[1]), reverse=True)[:3]:
            # Include the exact base digest: different candidates may share a version.
            src = work / "base.bin"
            gh("release", "download", sources[old], "--repo", repo, "-p", "xiaozhi.bin", "-O", str(src), "--clobber")
            base = src.read_bytes()
            base_digest = hashlib.sha256(base).hexdigest()
            if base_digest[:16] != sources[old].rsplit("-", 1)[1]:
                raise ValueError("Base image digest mismatch")
            patch = make_patch(base, target)
            if len(patch) <= 1024 * 1024 and len(patch) < len(target) and reconstruct(base, patch) == target:
                # The ESP app descriptor's ELF SHA identifies the running build.
                (tree / ("from-" + base[176:208].hex() + ".xzp")).write_bytes(patch)
        def git(*args):
            subprocess.run(["git", "-C", str(tree), *args], check=True)
        git("init", "-q")
        git("add", ".")
        git("-c", "user.name=github-actions[bot]", "-c", "user.email=41898282+github-actions[bot]@users.noreply.github.com",
            "commit", "-qm", "OTA parts for " + version)
        git("push", remote, "HEAD:refs/tags/" + tag)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("repo")
    args = parser.parse_args()
    stage(args.image, args.repo)
