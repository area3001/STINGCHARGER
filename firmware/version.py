"""The firmware's version, from git tags. One rule, used by both fw_version.py
(what the board reports) and webapp/make_manifest.py (what a published image is
called), so the two always agree.

Releases are tagged `vMAJOR.MINOR.PATCH`. The version only looks at the firmware
sources (SOURCES), so documentation commits never change it:

- **Release**: the newest reachable `v*` tag whose firmware sources are identical
  to this build's gives `MAJOR.MINOR.PATCH`, e.g. `0.1.0`. A tag on a later
  documentation-only commit still counts.
- **Development build**: source changes after the newest tag give the next patch
  as a pre-release, with the commit as build metadata: `0.1.1-dev+fed79c5`. By
  semver precedence that sorts after 0.1.0 and before 0.1.1, which is what it is.
  With no tag at all the base is 0.0.0, so `0.0.1-dev+<hash>`.
- **Uncommitted source changes** add `dirty` to the build metadata:
  `0.1.0+dirty`, `0.1.1-dev+fed79c5.dirty`.
"""
import re
import subprocess
from pathlib import Path

SOURCES = ["src", "lib", "platformio.ini", "fw_version.py", "version.py"]
TAG_RE = re.compile(r"^v(\d+)\.(\d+)\.(\d+)$")


def _git(firmware_dir, *args):
    return subprocess.check_output(["git", *args], cwd=firmware_dir,
                                   stderr=subprocess.DEVNULL, text=True).strip()


def _sources_commit(firmware_dir, rev):
    """The last commit at or before rev that touched the firmware sources."""
    return _git(firmware_dir, "log", "-1", "--format=%H", rev, "--", *SOURCES)


def compute(firmware_dir=None):
    """Returns (version, short_hash, dirty). Raises if git is unavailable."""
    d = str(firmware_dir or Path(__file__).resolve().parent)
    src = _sources_commit(d, "HEAD")
    short = _git(d, "rev-parse", "--short", src)
    dirty = bool(_git(d, "status", "--porcelain", "--", *SOURCES))

    tags = []
    for t in _git(d, "tag", "--merged", "HEAD", "--list", "v*").split():
        m = TAG_RE.match(t)
        if m:
            tags.append((tuple(int(x) for x in m.groups()), t))
    tags.sort(reverse=True)

    meta = []
    if tags and _sources_commit(d, tags[0][1]) == src:
        version = "%d.%d.%d" % tags[0][0]
    else:
        major, minor, patch = tags[0][0] if tags else (0, 0, 0)
        version = "%d.%d.%d-dev" % (major, minor, patch + 1)
        meta.append(short)
    if dirty:
        meta.append("dirty")
    if meta:
        version += "+" + ".".join(meta)
    return version, short, dirty
