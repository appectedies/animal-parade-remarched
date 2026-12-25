"""The standalone Mod Manager's logic, without a game: python3 tests/test_standalone.py"""
import json
import os
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from apmod import gamefiles   # noqa: E402
from apmod_gui import dolphin, modfile   # noqa: E402


def make_zip(path, files):
    with zipfile.ZipFile(path, "w") as z:
        for name, text in files.items():
            z.writestr(name, text)
    return path


class Zips(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.TemporaryDirectory()
        self.dir = Path(self.t.name)
        self.mods = self.dir / "mods"

    def tearDown(self):
        self.t.cleanup()

    def test_top_level(self):
        z = make_zip(self.dir / "Peach Pie.zip", {"mod.json": '{"name": "Pie"}', "art/pie.png": "x"})
        self.assertEqual(modfile.install_zip(z, self.mods), ["Peach Pie"])
        self.assertTrue((self.mods / "Peach Pie/art/pie.png").is_file())

    def test_nested_and_windows_slashes(self):
        z = make_zip(self.dir / "a.zip", {"x/y/pie/mod.json": "{}", "x/y/pie/a.opal": "1", "x/readme.txt": "no"})
        self.assertEqual(modfile.install_zip(z, self.mods), ["pie"])
        self.assertEqual(sorted(p.name for p in (self.mods / "pie").iterdir()), ["a.opal", "mod.json"])

    def test_replacing_keeps_choices_and_the_old_copy(self):
        one = make_zip(self.dir / "1.zip", {"pie/mod.json": '{"name": "one", "enabled": false}'})
        two = make_zip(self.dir / "2.zip", {"pie/mod.json": '{"name": "two", "enabled": true}'})
        modfile.install_zip(one, self.mods)
        modfile.Mod(self.mods / "pie").set_key("priority", 7)
        modfile.install_zip(two, self.mods)
        m = modfile.Mod(self.mods / "pie")
        self.assertEqual((m.name, m.enabled, m.priority), ("two", False, 7))
        old = list((self.dir / "mods-replaced").iterdir())
        self.assertEqual([modfile.Mod(o).name for o in old], ["one"])

    def test_nothing_escapes(self):
        z = make_zip(self.dir / "e.zip", {"pie/mod.json": "{}", "pie/../../evil.txt": "x", "/abs.txt": "x",
                                          "../evil2.txt": "x", "pie/C:evil3.txt": "x"})
        modfile.install_zip(z, self.mods)
        self.assertEqual([p.name for p in self.dir.rglob("*evil*")], [])

    def test_not_a_mod(self):
        with self.assertRaises(ValueError):
            modfile.install_zip(make_zip(self.dir / "n.zip", {"a.txt": ""}), self.mods)

    def test_broken_mod_replaces_nothing(self):
        modfile.install_zip(make_zip(self.dir / "1.zip", {"pie/mod.json": '{"name": "one"}'}), self.mods)
        with self.assertRaises(ValueError):
            modfile.install_zip(make_zip(self.dir / "2.zip", {"pie/mod.json": "{oops"}), self.mods)
        self.assertEqual(modfile.Mod(self.mods / "pie").name, "one")


class GameFiles(unittest.TestCase):
    def test_named(self):
        with tempfile.TemporaryDirectory() as t:
            for rel in ("b/X.cmp", "a/X.cmp", "a/Y.cmp"):
                (Path(t) / rel).parent.mkdir(exist_ok=True)
                (Path(t) / rel).touch()
            self.assertEqual([p.relative_to(t).as_posix() for p in gamefiles.named(t, "X.cmp")], ["a/X.cmp", "b/X.cmp"])
            self.assertEqual(gamefiles.named(t, "Z.cmp"), [])


class Dolphin(unittest.TestCase):
    def setUp(self):
        self.t = tempfile.TemporaryDirectory()
        self.dir = Path(self.t.name)

    def tearDown(self):
        self.t.cleanup()

    def test_image_ids(self):
        for ext, at in ((".iso", 0), (".wbfs", 0x200), (".rvz", 0x58), (".ciso", 0x8000)):
            p = self.dir / f"g{ext}"
            p.write_bytes(bytes(at) + b"RBIEE9" + bytes(32))
            self.assertEqual(dolphin.image_id(p), "RBIEE9")
        (self.dir / "bad.iso").write_bytes(bytes(64))
        self.assertIsNone(dolphin.image_id(self.dir / "bad.iso"))

    def test_portable(self):
        (self.dir / "portable.txt").touch()
        self.assertEqual(dolphin.user_folder(str(self.dir / "Dolphin.exe")), self.dir.resolve() / "User")

    def test_which_program_reads_what(self):
        cmd = dolphin.extract_command
        self.assertEqual(cmd("a.iso", "d", "wit", ["dt"])[0], "wit")
        self.assertEqual(cmd("a.RVZ", "d", "wit", ["dt"])[:2], ["dt", "extract"])
        self.assertIsNone(cmd("a.rvz", "d", "wit", None))

    def test_start_file(self):
        p = dolphin.write_start_file(self.dir / "s.json", "/g/Paradé.iso", self.dir / "user")
        d = json.loads(p.read_text(encoding="utf-8"))
        self.assertEqual(d["base-file"], "/g/Paradé.iso")
        self.assertTrue(d["riivolution"]["patches"][0]["xml"].endswith("user/Load/Riivolution/riivolution/apmod.xml"))


if __name__ == "__main__":
    unittest.main()
