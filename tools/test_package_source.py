# SPDX-License-Identifier: GPL-3.0-only
"""Offline checks for the corresponding-source and link-map guards."""
import io
import tarfile
import unittest

from package_release import LIBRARIES, check_link_map
from package_source import SourceTar, project_file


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
        data = b"192.168.1.10 /home/user/Desktop/PS5_Homebrews/example"
        self.assertEqual(project_file("example.md", data), b"192.0.2.1 ~/projects/example")
        self.assertEqual(project_file("example.cpp", data), data)

    def test_link_map(self):
        example = "\n".join(f"  /tmp/lib{name}.a(file.o)" for name in LIBRARIES)
        check_link_map(example)
        for changed in [example + "\n  libunknown.a(file.o)", example.replace("libfmt.a", "fmt")]:
            with self.assertRaisesRegex(ValueError, "dependencies"):
                check_link_map(changed)


if __name__ == "__main__":
    unittest.main()
