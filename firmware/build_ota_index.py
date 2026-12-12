"""Create independently verifiable firmware files and legacy-compatible deltas."""
import argparse
import hashlib
import json
from pathlib import Path
from zipfile import ZipFile

from make_ota_patch import make_patch, reconstruct

PART = 256 * 1024
CHUNK = 64 * 1024
PATCH_LIMIT = 1024 * 1024


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_image(path):
    if path.suffix != ".zip":
        return path.read_bytes()
    with ZipFile(path) as archive:
        return archive.read("xiaozhi.bin")


def chunks(data, size):
    return (data[i:i + size] for i in range(0, len(data), size))


def app_version(app):
    if (len(app) > 0x600000 or app[0] != 0xe9 or app[12:14] != b"\x09\0" or
            app[32:36] != b"\x32\x54\xcd\xab" or app[80:112].rstrip(b"\0") != b"xiaozhi"):
        raise ValueError("Invalid CoolKit application")
    version = app[48:80].rstrip(b"\0").decode()
    if not version.startswith("1.7.4-desktop.") or not version.rsplit(".", 1)[1].isdigit():
        raise ValueError("Invalid desktop version")
    return version


def stage(target, bases, output):
    version = app_version(target)
    target_hash = digest(target)
    index = dict(v=1, target=target_hash, bytes=len(target), part_size=PART, parts=[], patches=[])
    output.mkdir(exist_ok=False, parents=True)
    for i, block in enumerate(chunks(target, PART)):
        (output / f"part-{i}.bin").write_bytes(block)
        index["parts"].append(digest(block))
    for base, required in bases:
        if app_version(base) == version:
            raise ValueError("A base and target share a version")
        elf = base[176:208].hex()
        if any(x["base_elf"] == elf for x in index["patches"]):
            raise ValueError("Duplicate baseline")
        patch = make_patch(base, target, index_stride=4)
        if len(patch) > PATCH_LIMIT or len(patch) >= len(target):
            if required:
                raise ValueError(f"{app_version(base)} cannot upgrade by legacy delta ({len(patch)} B)")
            continue
        if reconstruct(base, patch) != target:
            raise ValueError("Difference did not reconstruct its target")
        (output / f"from-{elf}.xzp").write_bytes(patch)
        index["patches"].append(dict(base_elf=elf, base_sha=digest(base),
                                     bytes=len(patch), sha256=digest(patch), chunk_size=CHUNK,
                                     chunks=[digest(chunk) for chunk in chunks(patch, CHUNK)]))
    raw = json.dumps(index, ensure_ascii=True, separators=(",", ":"), sort_keys=True).encode()
    if len(raw) > 32 * 1024:
        raise ValueError("Index exceeds firmware limit")
    (output / "index-v1.json").write_bytes(raw)
    return dict(version=version, sha256=target_hash, bytes=len(target), idx_sha256=digest(raw),
                idx_bytes=len(raw), patch_sizes={x["base_elf"]: x["bytes"] for x in index["patches"]})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--base", nargs=3, action="append", metavar=("FILE", "SHA256", "required|optional"), default=[])
    args = parser.parse_args()
    bases = []
    for path, sha, mode in args.base:
        image = read_image(Path(path))
        if digest(image) != sha or mode not in ("required", "optional"):
            raise ValueError(f"Unknown baseline: {path}")
        bases.append((image, mode == "required"))
    if not 1 <= len(bases) <= 4:
        parser.error("Provide one to four exact baselines")
    print(json.dumps(stage(read_image(args.target), bases, args.output), sort_keys=True))


if __name__ == "__main__":
    main()
