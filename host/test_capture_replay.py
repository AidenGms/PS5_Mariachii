"""Exercise capture, corruption detection, cold and restored rendering against one present."""
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    runner, replay, rom, *modes = sys.argv[1:]
    history = Path(rom).stem == "gpu_history"
    heavy = "--heavy" in modes
    frame_number = "2" if history else "1"
    with tempfile.TemporaryDirectory(prefix="mariachii-replay-") as tmp:
        path = Path(tmp)
        frame, live, result = path / "test.mframe", path / "live.png", path / "replay.png"
        reference, manifest = path / "reference.png", path / "manifest.tsv"
        probes = []
        if history:
            for rgb in ("480,270,48,96,216,5", "1440,270,208,88,40,5",
                        "480,810,136,56,192,5", "1440,810,24,184,136,5"):
                probes.extend(["--expect-rgb", rgb])
        subprocess.run([runner, rom, "--arg", " ".join([Path(rom).name, "--ctest", *modes]),
                        "--frames", "2" if history else "4", "--expect-exit", "--expect-nonblack",
                        "--expect-varies", "--capture-first", frame, "--capture-frame", frame_number,
                        "--out", live, *probes], check=True)
        data = frame.read_bytes()
        if data[:8] != b"MFRAME04":
            sys.exit("Missing version 4 envelope")
        subprocess.run([replay, frame, "--coverage", "--expect-complete", "--manifest", manifest,
                        "--reference-out", reference], check=True)
        rows = manifest.read_text().splitlines()
        if not rows[0].startswith("version\t4\tframe\t" + frame_number + "\ttruncated\t0"):
            sys.exit("Wrong present or incomplete capture")
        if not any(row.startswith("image\t") for row in rows):
            sys.exit("Missing image payload")
        sources = [row.split("\t") for row in rows if row.startswith(("draw\t", "compute\t"))]
        if any(len(fields) != 9 or not int(fields[8], 16) for fields in sources):
            sys.exit("Missing shader lookup fingerprint")
        if heavy and (sum(row.startswith("storage\t") for row in rows) != 6400 or
                      sum(row.startswith("draw\t") for row in rows) != 9600):
            sys.exit("Heavy workload lost GPU-written ranges or indirect draws")
        subprocess.run([replay, frame, "--repeat", "3", "--compare-targets", "--expect-stable", "--expect-complete",
                        "--expect-reference", "--expect-nonblack", "--out", result], check=True)
        if live.read_bytes() != reference.read_bytes() or reference.read_bytes() != result.read_bytes():
            sys.exit("Live, reference and replay PNGs differ")
        # Check a separate process with no inherited render targets or buffer state.
        subprocess.run([replay, frame, "--expect-reference", "--expect-complete",
                        "--out", path / "independent.png"], check=True)
        broken = path / "broken.mframe"
        body = bytearray(data)
        body[len(body) // 2] ^= 0x40
        for bad in (data[:-1], data[:len(data) // 2], data + b"x", body):
            broken.write_bytes(bad)
            if subprocess.run([replay, broken, "--coverage", "--expect-complete"]).returncode != 1:
                sys.exit("Corrupt capture accepted or reader crashed")


if __name__ == "__main__":
    main()
