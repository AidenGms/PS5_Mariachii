# SPDX-License-Identifier: GPL-3.0-only
"""Offline checks for the corresponding-source and link-map guards."""
import io
import tarfile
import tempfile
import unittest
from hashlib import sha256
from pathlib import Path
from unittest.mock import patch

from package_release import (LIBRARIES, MEDIA, RUNTIME_LIBS, check_link_map, check_media,
                             check_recording_paths, check_runtime_link)
from package_source import SourceTar, project_file
from runtime_sources import BUILTINS, BUILTIN_FILES, RUNTIMES, check_runtime_sources, selected
from source_notices import LEDGER, OMIT, SHADER, credits, restore


class SourcePackageTest(unittest.TestCase):
    def setUp(self):
        self.tar = tarfile.open(fileobj=io.BytesIO(), mode="w")
        self.addCleanup(self.tar.close)
        self.out = SourceTar(self.tar)

    def test_build_products(self):
        for name in ("private.MFRAME", "library.a", "sample.nro", "test.spv", "capture.rdc",
                     "private.profdata", "dump.ppm", "example.lxtrace"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.out.add(name, b"sample")
        with self.assertRaises(ValueError):
            self.out.add("dump.dat", b"\x03\x02#\x07binary")
        self.out.add("source.h", b"constexpr unsigned shader[] = {0x07230203u};")

    def test_paths(self):
        self.out.add("LICENSE", b"example")
        for name in ("LICENSE", "/root", "../bad", ".git/HEAD", "a\nb", "cache//file"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.out.add(name, b"sample")
        with self.assertRaises(ValueError):
            self.out.add("sources/library/alias.h", "../../other")
        self.out.add("sources/library/include/alias.h", "../missing.h")
        with self.assertRaisesRegex(ValueError, "symlink"):
            self.out.finish()

    def test_incomplete_archive(self):
        with self.assertRaisesRegex(ValueError, "LICENSE"):
            self.out.finish()

    def test_example_hosts(self):
        # Keep the input intact when this test is itself exported.
        data = b"192." b"168.1.10 /home/" b"user/Desktop/PS5_Homebrews/example"
        self.assertEqual(project_file("example.md", data), b"192.0.2.1 ~/projects/example")
        self.assertEqual(project_file("example.cpp", data), data)

    def test_attribution(self):
        root = Path(__file__).resolve().parents[1]
        data = (root / LEDGER).read_bytes()
        lines = credits(data)
        self.assertEqual(len(lines), 197)
        with self.assertRaises(ValueError):
            credits(data.replace(b"2021", b"2011", 1))
        shader = (root / SHADER).read_bytes()
        self.out.add(SHADER, shader)
        with self.assertRaisesRegex(ValueError, "credit"):
            self.out.notices.check(SHADER, shader.replace(lines[SHADER], b""))
        with self.assertRaisesRegex(ValueError, "credited file"):
            self.out.notices.finish(self.out.paths)

    def test_restore_headers(self):
        for path, line in self.out.notices.lines.items():
            if path == SHADER:
                continue
            prefix = b"# " if path.endswith("CMakeLists.txt") else b"// "
            original = prefix + b"Other contributor\n" + prefix + b"SPDX-License-Identifier: GPL-2.0-or-later\n"
            result = restore(path, original, line)
            self.assertTrue(result.startswith(prefix + b"Other contributor\n"))
            self.assertIn(line + b"\n" + original.splitlines(keepends=True)[1], result)
            self.out.add(path, result)
            with self.assertRaises(ValueError):
                restore(path, result, line)
            with self.assertRaises(ValueError):
                self.out.notices.check(path, result + line + b"\n")
        with self.assertRaisesRegex(ValueError, "changed PS5_Lichii"):
            self.out.notices.finish(self.out.paths | {SHADER, LEDGER})

    def test_omitted_driver_files(self):
        for name in ("default", "mask", "offset", "shift", "other"):
            with self.assertRaisesRegex(ValueError, "Excluded source"):
                self.out.add(OMIT[0] + f"chip_{name}.h", b"header")
        for name in (OMIT[1], OMIT[2] + "nis_cache.h"):
            with self.assertRaisesRegex(ValueError, "Excluded source"):
                self.out.add(name, b"header")

    def test_link_map(self):
        example = "\n".join(f"  /tmp/lib{name}.a(file.o)" for name in LIBRARIES)
        check_link_map(example)
        for changed in [example + "\n  libunknown.a(file.o)", example.replace("libfmt.a", "fmt")]:
            with self.assertRaisesRegex(ValueError, "dependencies"):
                check_link_map(changed)

    def test_developer_recording_paths(self):
        check_recording_paths(b"/data/mariachii/launch.txt\0")
        for flag in ("capture.flag", "burst.flag", "pass_dump.flag", "record_inputs.flag", "recorded_script.txt",
                     "crop_f%llu_p%u.ppm", "shot_%04u_f%llu.ppm", "ui_preview.ppm", "ui_check_%s.ppm"):
            with self.assertRaisesRegex(ValueError, "Developer recording"):
                check_recording_paths(b"app\0/data/mariachii/" + flag.encode() + b"\0")

    def test_runtime_subset(self):
        self.assertTrue(selected(RUNTIMES, "libcxx/vendor/llvm/default_assertion_handler.in"))
        self.assertTrue(selected(RUNTIMES, "libunwind/src/dwarf2.h"))
        self.assertTrue(selected(RUNTIMES, "libcxxabi/LICENSE.TXT"))
        self.assertFalse(selected(RUNTIMES, "llvm/test/lit.cfg.py"))
        for unit in (*BUILTIN_FILES, "cpu_model/cpu_model.h"):
            self.assertTrue(selected(BUILTINS, "compiler-rt/lib/builtins/" + unit))
        self.assertFalse(selected(BUILTINS, "compiler-rt/lib/builtins/other.c"))
        with tempfile.TemporaryDirectory() as d, self.assertRaisesRegex(ValueError, "LLVM"):
            check_runtime_sources(Path(d))

    def test_runtime_link(self):
        with tempfile.TemporaryDirectory() as d, patch.dict(RUNTIME_LIBS):
            root = Path(d)
            lines = []
            for name in RUNTIME_LIBS:
                path = root / name
                path.write_bytes(name.encode())
                RUNTIME_LIBS[name] = sha256(path.read_bytes()).hexdigest()
                members = BUILTIN_FILES if name.startswith("libclang_rt") else ["file.cpp"]
                lines.extend(f"  {path}({Path(m).name}.o)" for m in members)
            text = "\n".join(lines)
            check_runtime_link(text)
            with self.assertRaisesRegex(ValueError, "mixed"):
                check_runtime_link(text + "\n /elsewhere/libc++.a(extra.o)")
            with self.assertRaisesRegex(ValueError, "compiler-rt"):
                check_runtime_link(text.replace("x86.c.o", "extra.c.o"))
            (root / "libc++.a").write_bytes(b"unreviewed replacement")
            with self.assertRaisesRegex(ValueError, "before release"):
                check_runtime_link(text)

    def test_release_media_origin(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            config = root / "build/media/ffmpeg-build/config.h"
            config.parent.mkdir(parents=True)
            config.write_text("".join(f"#define CONFIG_{k} 0\n" for k in ("GPL", "VERSION3", "NONFREE")))
            prefix = root / "build/media/install"
            settings = [f"MARIACHII_FFMPEG_PREFIX:PATH={prefix}"]
            text = "\n".join(f"  {prefix}/lib/lib{k}.a(file.o)" for k in MEDIA)
            check_media(root, settings, text)
            with self.assertRaisesRegex(ValueError, "prefix"):
                check_media(root, [], text)
            with self.assertRaisesRegex(ValueError, "archives"):
                check_media(root, settings, text + "\n  /elsewhere/libavcodec.a(extra.o)")
            config.write_text(config.read_text().replace("NONFREE 0", "NONFREE 1"))
            with self.assertRaisesRegex(ValueError, "NONFREE"):
                check_media(root, settings, text)


if __name__ == "__main__":
    unittest.main()
