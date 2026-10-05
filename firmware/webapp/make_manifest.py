#!/usr/bin/env python3
"""Prepare a firmware image for publishing next to the web panel.

Copies the built image to `stingcharger-<version>.bin` in the output folder and
writes `firmware.json` beside it, which the panel's "Published firmware" option
reads: file name, version, commit, commit date, size and SHA-256. The panel
refuses an image whose size or hash does not match, so upload both files together.

The version comes from ../version.py, the same rule fw_version.py uses for what
the board reports (release tags vX.Y.Z; X.Y.(Z+1)-dev+<hash> between them), so
the panel can compare the two. Refuses to run if the firmware sources have
uncommitted changes, or if the image does not carry that version string, because
the published name would then claim a build it is not. Tag a release first
(`git tag -a v0.1.0`) unless a development build is meant.

Usage, from firmware/:
    pio run -e release
    python3 webapp/make_manifest.py .pio/build/release/firmware.bin --out publish/
Then upload publish/firmware.json and publish/stingcharger-<version>.bin next to
index.html.
"""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

FIRMWARE_DIR = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(FIRMWARE_DIR))
import version  # noqa: E402  - the rule shared with fw_version.py


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("image", help="built image, e.g. .pio/build/release/firmware.bin")
    p.add_argument("--out", default="publish", help="output folder (default: publish)")
    args = p.parse_args()

    fw, commit, dirty = version.compute(FIRMWARE_DIR)
    if dirty:
        sys.exit("firmware sources have uncommitted changes; commit them and rebuild first")
    date = subprocess.check_output(["git", "log", "-1", "--format=%cs", commit],
                                   cwd=FIRMWARE_DIR, text=True).strip()

    data = Path(args.image).read_bytes()
    if b"\0" + fw.encode() + b"\0" not in data:
        sys.exit("%s does not carry version %s; rebuild after committing or tagging"
                 % (args.image, fw))
    # "+" is legal in a URL path but some hosts and tools mangle it.
    name = "stingcharger-%s.bin" % fw.replace("+", "_")
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(args.image, out / name)
    manifest = {"file": name, "version": fw, "commit": commit, "date": date, "size": len(data),
                "sha256": hashlib.sha256(data).hexdigest()}
    (out / "firmware.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))
    print("upload %s and %s next to index.html" % (out / "firmware.json", out / name))


if __name__ == "__main__":
    main()
