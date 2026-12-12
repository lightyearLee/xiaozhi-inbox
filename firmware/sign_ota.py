"""Sign one verified CoolKit application archive for OTA distribution."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import subprocess
from zipfile import ZipFile

COMPATIBLE = {
    "partition-table.bin": "4593d7cebf5129c15bac94f76c60c36ff357fb3eb5fc586251f00f2b96594798",
    "srmodels.bin": "243978f55ce4ede7b86cb30747e3bdd88fd0d7c3e7f4af75741e81a98b7093f1",
}


def openssl(*args, data=None):
    return subprocess.run(["openssl", *args], input=data, capture_output=True, check=True).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--key", required=True, type=Path, help="Local EC P-256 private key")
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--asset-id", help="GitHub release asset ID for the verified xiaozhi.bin")
    parser.add_argument("--index", type=Path, help="Verified index-v1.json for this application")
    args = parser.parse_args()
    if args.asset_id is not None and not re.fullmatch(r"[1-9][0-9]{0,19}", args.asset_id):
        parser.error("--asset-id must be a positive numeric GitHub asset ID")
    with ZipFile(args.archive) as archive:
        for name, expected in COMPATIBLE.items():
            if hashlib.sha256(archive.read(name)).hexdigest() != expected:
                parser.error(f"{name} changed. Install this build by USB.")
        app = archive.read("xiaozhi.bin")
        checksums = archive.read("SHA256SUMS").decode().splitlines()

    digest = hashlib.sha256(app).hexdigest()
    if [digest, "xiaozhi.bin"] not in [line.split() for line in checksums]:
        parser.error("Application does not match SHA256SUMS")
    if len(app) > 0x600000 or app[0] != 0xE9 or app[12:14] != b"\x09\x00":
        parser.error("Application must be an ESP32-S3 image within the OTA slot")
    version = app[48:80].rstrip(b"\0").decode()
    if app[32:36] != b"\x32\x54\xcd\xab" or app[80:112].rstrip(b"\0") != b"xiaozhi" or not re.fullmatch(
        r"1\.7\.4-desktop\.[1-9][0-9]*", version
    ):
        parser.error("Invalid CoolKit application descriptor")

    public_key = Path(__file__).with_name("ota_public.pem").read_bytes()
    if openssl("pkey", "-in", str(args.key), "-pubout") != public_key:
        parser.error("Private key does not match the firmware's public key")

    fields = {
        "board": "coolkit-xz-02",
        "version": version,
        "bytes": len(app),
        "sha256": digest,
    }
    if args.asset_id:
        fields["asset_id"] = args.asset_id
    if args.index:
        raw = args.index.read_bytes()
        index = json.loads(raw)
        if (not 0 < len(raw) <= 32768 or index.get("v") != 1
                or index.get("target") != digest or index.get("bytes") != len(app)
                or index.get("part_size") != 262144):
            parser.error("OTA index does not match the candidate")
        fields["idx_sha256"] = hashlib.sha256(raw).hexdigest()
        fields["idx_bytes"] = len(raw)
    payload = json.dumps(fields, separators=(",", ":")).encode()
    if len(payload) > 512:
        parser.error("Payload exceeds the legacy firmware limit")
    signature = openssl("dgst", "-sha256", "-sign", str(args.key), data=payload)
    envelope = {
        "payload": base64.b64encode(payload).decode(),
        "signature": base64.b64encode(signature).decode(),
    }
    args.output.write_text(json.dumps(envelope, indent=2) + "\n")
    print(f"coolkit-ota-{version}-{digest[:16]}")


if __name__ == "__main__":
    main()
