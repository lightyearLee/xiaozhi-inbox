"""Generate a COPY/ADD patch and verify its reconstruction before publishing."""
import argparse
import hashlib
from pathlib import Path
import struct
from zipfile import ZipFile


def image(path):
    if path.suffix == ".zip":
        with ZipFile(path) as archive:
            return archive.read("xiaozhi.bin")
    return path.read_bytes()


def make_patch(base, target, *, index_stride=16):
    block = 16
    if not 1 <= index_stride <= block:
        raise ValueError("Invalid match index stride")
    index = {base[i:i + block]: i for i in range(0, len(base) - block + 1, index_stride)}
    patch = bytearray(b"XZP1" + struct.pack("<I", len(target)))
    pos = literal = 0
    while pos + block <= len(target):
        key = target[pos:pos + block]
        start = pos if key == base[pos:pos + block] else index.get(key)
        if start is None:
            pos += 1
            continue
        length = block
        for stride in (1024, 64, 8, 1):
            while (pos + length + stride <= len(target) and
                   target[pos + length:pos + length + stride] == base[start + length:start + length + stride]):
                length += stride
        # Recover bytes in the current literal before the first sampled match.
        if index_stride < block:
            while pos > literal and start > 0 and base[start - 1] == target[pos - 1]:
                pos -= 1
                start -= 1
                length += 1
        if pos > literal:
            patch.extend(struct.pack("<BI", 2, pos - literal))
            patch.extend(target[literal:pos])
        patch.extend(struct.pack("<BII", 1, start, length))
        pos += length
        literal = pos
    if literal < len(target):
        patch.extend(struct.pack("<BI", 2, len(target) - literal))
        patch.extend(target[literal:])
    return patch


def reconstruct(base, patch):
    if patch[:4] != b"XZP1":
        raise ValueError("Invalid patch header")
    size, = struct.unpack_from("<I", patch, 4)
    output = bytearray()
    pos = 8
    while pos < len(patch):
        op, n = struct.unpack_from("<BI", patch, pos)
        pos += 5
        if op == 1:
            length, = struct.unpack_from("<I", patch, pos)
            pos += 4
            output.extend(base[n:n + length])
        elif op == 2:
            output.extend(patch[pos:pos + n])
            pos += n
        else:
            raise ValueError("Invalid patch instruction")
    if len(output) != size or pos != len(patch):
        raise ValueError("Invalid reconstructed size")
    return output


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "target", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    base, target = image(args.base), image(args.target)
    patch = make_patch(base, target)
    if reconstruct(base, patch) != target:
        raise ValueError("Reconstructed image differs from target")
    args.output.write_bytes(patch)
    print(f"{len(target)} image bytes, {len(patch)} patch bytes, SHA-256 {hashlib.sha256(patch).hexdigest()}")
