"""Textures taken from the player's own game ("game:<file>#<texture>"): no game files needed."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from apmod import model_write  # noqa: E402

MODEL = {"textures": ["first", "second", None], "texture_names": ["T_A", None, "T_C"]}


class GameTextures(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.files = Path(tmp.name) / "files"
        self.files.mkdir()
        (self.files / "a.cmp").write_bytes(b"model")
        (Path(tmp.name) / "outside.cmp").write_bytes(b"model")

    def load(self, source):
        with mock.patch.object(model_write.M, "load", return_value=MODEL):
            return model_write.load_texture(self.files, "mod", source)

    def test_by_number_and_name(self):
        self.assertEqual([self.load("game:a.cmp" + k) for k in ("", "#1", "#T_A")], ["first", "second", "first"])

    def test_what_is_not_there(self):
        for source in ("game:b.cmp#0", "game:a.cmp#9", "game:a.cmp#T_X", "game:a.cmp#2", "game:../outside.cmp#0"):
            with self.assertRaises(ValueError, msg=source):
                self.load(source)

    def test_only_the_mods_own_files_can_be_missing(self):
        spec = {"model": "x.glb", "textures": {"0": "x.png", "1": "game:a.cmp#1"}}
        self.assertEqual([p.name for p in model_write.missing_files(self.files, spec)], ["x.glb", "x.png"])


if __name__ == "__main__":
    unittest.main()
