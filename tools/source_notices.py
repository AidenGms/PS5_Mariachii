# SPDX-License-Identifier: GPL-3.0-only
"""Keep the PS5_Lichii credits attached to the reviewed distribution inputs."""
from hashlib import sha256
from pathlib import Path

LEDGER = "LICENSES/Lichii-history.txt"
LEDGER_HASH = "548391188e48d1a3e3c4f3eefe4c91b80f2a2ddcba5add3c7cb0486580797dd3"
# Sorted path, NUL and original file digest, before the notice-only edits.
INPUT_HASH = "ace0d285ccb9299356dd142d90431a4b3827740b585a74dd32329fe0a1b0c075"
SHADER = "gpu/shaders/astc_decoder.comp"
# These drivers and legacy RPC interfaces are outside the PS5 build.
OMIT = ("sources/PS5_Mesa/src/amd/vpelib/src/chip/vpe22/inc/asic/",
        "sources/PS5_Mesa/include/drm-uapi/rknpu_ioctl.h",
        "sources/PS5_PayloadSDK/include/freebsd/rpcsvc/")


def credits(data):
    if sha256(data).hexdigest() != LEDGER_HASH:
        raise ValueError(f"Review attribution changes in {LEDGER}")
    result = {}
    line = None
    for entry in data.splitlines():
        if entry.startswith((b"// SPDX-FileCopyrightText:", b"# SPDX-FileCopyrightText:")):
            line = entry
        elif line and entry.startswith(b"    "):
            path = entry.strip().decode()
            if path in result or (path != SHADER and not path.startswith("sources/PS5_Lichii/src/")):
                raise ValueError(f"Invalid credit path {path}")
            result[path] = line
    if len(result) != 197 or SHADER not in result:
        raise ValueError("Incomplete attribution list")
    return result


def notice_block(line):
    prefix = line.split(b" ", 1)[0] + b" "
    marker = prefix + b"SPDX-License-Identifier: GPL-2.0-or-later\n"
    edit = prefix + b"Mariachii (2026-12-20) restored the original copyright notice.\n"
    return marker, edit + line + b"\n" + marker


def restore(path, data, line):
    marker, block = notice_block(line)
    if (not isinstance(data, bytes) or data.count(marker) != 1 or marker not in data[:1024]
            or b"yuzu Emulator Project" in data):
        raise ValueError(f"Review changed upstream header in {path}")
    return data.replace(marker, block, 1)


class SourceNotices:
    def __init__(self):
        self.lines = credits((Path(__file__).resolve().parents[1] / LEDGER).read_bytes())
        self.inputs = {}

    def check(self, path, data):
        if path.startswith(OMIT):
            raise ValueError(f"Excluded source in distribution at {path}")
        if path == LEDGER:
            credits(data)
        if path not in self.lines:
            return
        line = self.lines[path]
        marker, block = notice_block(line)
        expected = line + b"\n" + marker if path == SHADER else block
        if (not isinstance(data, bytes) or expected not in data[:1024] or
                data.count(line + b"\n") != 1 or data.count(marker) != 1):
            raise ValueError(f"Missing or duplicate source credit in {path}")
        if path != SHADER:
            self.inputs[path] = sha256(data.replace(block, marker, 1)).digest()

    def finish(self, paths):
        missing = (self.lines.keys() | {LEDGER}) - paths
        if missing:
            raise ValueError(f"Missing credited file {min(missing)}")
        h = sha256()
        for path, digest in sorted(self.inputs.items()):
            h.update(path.encode() + b"\0" + digest)
        if h.hexdigest() != INPUT_HASH:
            raise ValueError("Review the changed PS5_Lichii source and notices")


def check_source_tree(root):
    notices = SourceNotices()
    for entry in OMIT:
        if (root / entry).exists() or (root / entry).is_symlink():
            raise ValueError(f"Excluded source in distribution at {entry}")
    paths = notices.lines.keys() | {LEDGER}
    for path in paths:
        file = root / path
        if file.is_symlink() or not file.is_file():
            raise ValueError(f"Missing credited file {path}")
        notices.check(path, file.read_bytes())
    notices.finish(paths)
