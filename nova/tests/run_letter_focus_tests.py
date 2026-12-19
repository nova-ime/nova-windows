"""Small focus/patch model tests; no installer helpers or Rime runtime required.

The Python model checks the focus boundary contract, not Lua execution. Use the
real-engine runner to verify the patched Lua against a prepared data directory.
"""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "letter-focus"
spec = importlib.util.spec_from_file_location(
    "patch_letter_focus", ROOT / "nova" / "win-setup" / "patch_letter_focus.py")
focus_patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(focus_patch)


def focus_model(text, cursor, marker="", segment_start=0):
    """Reference for three complete two-code syllables in a segment."""
    if cursor is None:
        return None
    before = marker == f"{text}|{cursor}"
    position = max(cursor - segment_start - (0 if before else 1), 0)
    return next((i for i in range(3) if 2 * i <= position < 2 * i + 2), None)


class LetterFocusTests(unittest.TestCase):
    def setUp(self):
        BUILD.mkdir(parents=True, exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(dir=BUILD)
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / "lua").mkdir()

    def fixture(self, patched=False):
        for filename in {row[0] for row in focus_patch.PATCHES}:
            source = "\n".join(row[2 if patched else 1] for row in focus_patch.PATCHES
                               if row[0] == filename)
            # Unrelated candidate construction and Space handling are opaque bytes.
            source += '\n-- untouched: 空格与候选\nif key == SPACE then return selected end\n'
            source += 'local PAGE_LIMIT, MAX_CHAR_ALTS = 64, 4\n'
            (self.root / "lua" / filename).write_bytes(source.encode())

    def snapshots(self):
        return {path.name: path.read_bytes() for path in (self.root / "lua").iterdir()}

    def test_exact_six_patches_and_idempotency(self):
        self.assertEqual(len(focus_patch.PATCHES), 6)
        self.fixture()
        expected = self.snapshots()
        for filename, old, new in focus_patch.PATCHES:
            expected[filename] = expected[filename].replace(old.encode(), new.encode(), 1)
        self.assertTrue(focus_patch.patch(self.root))
        self.assertEqual(self.snapshots(), expected)
        self.assertFalse(focus_patch.patch(self.root))
        self.assertEqual(self.snapshots(), expected)

    def test_ambiguous_source_is_rejected_without_writes(self):
        for filename, old, new in focus_patch.PATCHES:
            for state in ("duplicate old", "duplicate new", "mixed"):
                with self.subTest(filename=filename, anchor=old, state=state):
                    self.fixture(patched=state != "duplicate old")
                    path = self.root / "lua" / filename
                    path.write_bytes(path.read_bytes() + (new if state == "duplicate new" else old).encode())
                    before = self.snapshots()
                    with self.assertRaisesRegex(ValueError, "Unsupported"):
                        focus_patch.patch(self.root)
                    self.assertEqual(self.snapshots(), before)

    def test_unknown_anchor_even_last_one_does_not_write_earlier_files(self):
        for filename, old, _ in focus_patch.PATCHES:
            with self.subTest(filename=filename, anchor=old):
                self.fixture()
                path = self.root / "lua" / filename
                path.write_bytes(path.read_bytes().replace(old.encode(), b"unsupported source\n", 1))
                before = self.snapshots()
                with self.assertRaisesRegex(ValueError, "Unsupported"):
                    focus_patch.patch(self.root)
                self.assertEqual(self.snapshots(), before)

    def test_missing_late_file_does_not_write_earlier_files(self):
        self.fixture()
        (self.root / "lua" / "nova_quanpin.lua").unlink()
        before = self.snapshots()
        with self.assertRaises(FileNotFoundError):
            focus_patch.patch(self.root)
        self.assertEqual(self.snapshots(), before)

    def test_lifecycle_anchors_only_preserve_raw_click_focus(self):
        for _, _, new in focus_patch.PATCHES[1:4]:
            self.assertIn('ctx:set_property("nova_jump_before", "")', new)
        self.assertIn('if not keep_jump_focus then', focus_patch.PATCHES[4][2])
        self.assertIn('true, true)', focus_patch.PATCHES[5][2])
        self.assertIn('context.input .. "|" .. tostring(cursor)', focus_patch.NEW)

    def test_before_after_focus_model(self):
        text = "zfmele"
        self.assertIsNone(focus_model(text, None))
        for cursor, before_index, normal_index in ((0, 0, 0), (2, 1, 0), (4, 2, 1)):
            self.assertEqual(focus_model(text, cursor, f"{text}|{cursor}"), before_index)
            self.assertEqual(focus_model(text, cursor), normal_index)
        self.assertEqual(focus_model(text, 6), 2)
        self.assertIsNone(focus_model(text, 6, f"{text}|6"))
        self.assertEqual(focus_model(text, 4, f"{text}|4", segment_start=2), 1)
        self.assertEqual(focus_model(text, 4, segment_start=2), 0)

    def test_stale_input_or_cursor_cannot_revive_before_focus(self):
        self.assertEqual(focus_model("zfmele", 2, "zfmele|2"), 1)
        self.assertEqual(focus_model("zfmele", 2, "nihknimf|2"), 0)
        self.assertEqual(focus_model("zfmele", 2, "zfmele|0"), 0)
        self.assertEqual(focus_model("zfmele", 2, ""), 0)


if __name__ == "__main__":
    unittest.main()
