#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build a matching source and PS5 ZIP pair locally from a trusted source archive."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

from package_homebrew import ARCHIVE, TITLE
from package_source import TOP

# Review the source path and binary notices when the linker starts using a new library.
LIBRARIES = set("""avcodec avutil bz2 c++ c++abi clang_rt.builtins-x86_64 curl dav1d expat
fmt freetype mbedcrypto mbedtls mbedx509 minizip opus png16 ps5platform shader_recompiler
sirit swscale unwind vulkan_radeon.ps5 zstd""".split())
BINARY = f"{TITLE}.zip"
SOURCE = "Mariachii-Source.tar.gz"


def check_link_map(text):
    found = set(re.findall(r"(?:^|[/\s])lib([^/\s()]+)\.a\(", text, re.MULTILINE))
    if found != LIBRARIES:
        raise ValueError(f"Review changed dependencies and notices. Added {sorted(found - LIBRARIES)}, "
                         f"missing {sorted(LIBRARIES - found)}")


def check_public_build(root):
    build = root / "build/ps5-public"
    settings = (build / "CMakeCache.txt").read_text().splitlines()
    if "MARIACHII_PUBLIC_BUILD:BOOL=1" not in settings or "MARIACHII_PGO_MODE:STRING=off" not in settings:
        raise ValueError("Expected a standalone public build without a private profile")
    config = (root / "build/media/ffmpeg-build/config.h").read_text().splitlines()
    for option in ("GPL", "VERSION3", "NONFREE"):
        if f"#define CONFIG_{option} 0" not in config:
            raise ValueError(f"Review the FFmpeg configuration and license for {option}")
    check_link_map((build / "bin/link/llvm-pie.map").read_text())
    binary = build / "bin/mariachii-ps5"
    symbols = subprocess.check_output(["llvm-nm", "-C", binary])
    if b"DebugServer::Start(" in symbols:
        raise ValueError("The developer listener is still linked")
    stamp = (root / "dist" / TITLE / ".mariachii_sha").read_text().strip()
    if stamp != hashlib.sha256(binary.read_bytes()).hexdigest():
        raise ValueError("The staged build does not match the public executable")


def package(source, dest, sdk_archive, jobs):
    if dest.exists():
        raise FileExistsError(f"Choose a new directory to preserve {dest}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        work = Path(tmp)
        pair = work / "pair"
        pair.mkdir()
        shutil.copyfile(source, pair / SOURCE)
        with tarfile.open(pair / SOURCE, "r:gz") as archive:
            archive.extractall(work / "build", filter="data")
        root = work / "build" / TOP
        if (root / "build").exists() or (root / "dist").exists():
            raise ValueError("Build outputs in source archive")
        env = {k: v for k, v in os.environ.items() if not k.startswith(("PS5_", "MARIACHII_"))}
        env.update(JOBS=str(jobs), CCACHE_DIR=str(work / "ccache"), MARIACHII_PUBLIC_BUILD="1")
        env.pop("MEDIA_ARCHIVES", None)

        def run(*argv):
            subprocess.run(argv, cwd=root, env=env, check=True)

        run("sha256sum", "--check", "--quiet", "SOURCE.sha256")
        if sdk_archive:
            shutil.copyfile(sdk_archive, root / "sources/ps5-payload-sdk.zip")
        run("./tools/prepare-source.sh")
        run("./tools/build-media.sh", "--prepare")
        run("./tools/build-media.sh", "--build")
        run("./tools/build.sh", f"-j{jobs}")
        run("python3", "-B", "tools/package_homebrew.py", "--check")
        check_public_build(root)
        run("sha256sum", "--check", "--quiet", "SOURCE.sha256")
        shutil.copyfile(root / "dist" / ARCHIVE.name, pair / BINARY)
        sums = subprocess.check_output(["sha256sum", BINARY, SOURCE], cwd=pair)
        (pair / "SHA256SUMS").write_bytes(sums)
        subprocess.run(["sha256sum", "--check", "SHA256SUMS"], cwd=pair, check=True)
        pair.rename(dest)
        print(f"Local release pair verified in {dest}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Trusted source archive from tools/package_source.py")
    parser.add_argument("output", type=Path, help="New directory for the ZIP, matching source and SHA256SUMS")
    parser.add_argument("--sdk-archive", type=Path, help="Optional local copy of the original v0.45 SDK ZIP")
    parser.add_argument("-j", "--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("Select at least one build job")
    try:
        package(args.source, args.output.resolve(), args.sdk_archive, args.jobs)
    except (OSError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        raise SystemExit(f"Release build failed. {exc}") from exc
