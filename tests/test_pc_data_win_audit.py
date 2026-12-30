import json
import os
import sys
import tempfile
import unittest
from types import SimpleNamespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import pc_install as pc
from mod_manager import ModManager


def form(payload=b"game"):
    return b"FORM" + len(payload).to_bytes(4, "little") + payload


class DataWinAudit(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.m = ModManager(state_path=root / "state.json", game_dir=root,
                            library_dir=root / "Mods")
        self.m.data_win.write_bytes(form(b"clean"))

    def test_valid_different_size_is_unknown_until_confirmed(self):
        info = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir)
        self.assertEqual(info["status"], "unknown_baseline")
        self.assertEqual(info["size"], len(form(b"clean")))
        self.m.confirm_baseline()
        confirmed = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir)
        self.assertEqual(confirmed["status"], "known_clean")
        self.assertEqual(confirmed["known_profile"]["id"], "user-confirmed")

    def test_same_size_and_mtime_external_change_is_detected(self):
        self.m.confirm_baseline()
        before = pc.stamp(self.m.data_win)
        self.m.data_win.write_bytes(form(b"chang"))
        os.utime(self.m.data_win, ns=(before[1], before[1]))
        info = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir)
        self.assertEqual(info["status"], "external_modified")
        self.assertIn("变化", info["reason"])

    def test_receipt_hash_catches_replaced_content_with_same_stamp(self):
        original = self.m.game_dir / "data.win.vstmod.original"
        original.write_bytes(form(b"original"))
        active_stamp = pc.stamp(self.m.data_win)
        original_stamp = pc.stamp(original)
        rec = {"active": active_stamp, "original": original_stamp,
               "active_sha256": pc.sha256_file(self.m.data_win),
               "original_sha256": pc.sha256_file(original), "mods": []}
        pc.receipt(self.m).write_text(json.dumps(rec), encoding="utf-8")
        self.m.data_win.write_bytes(form(b"chang"))
        os.utime(self.m.data_win, ns=(active_stamp[1], active_stamp[1]))
        with self.assertRaisesRegex(ValueError, "内容已被外部更新"):
            pc.read_record(self.m)

    def test_invalid_form_is_never_a_baseline(self):
        self.m.data_win.write_bytes(b"not-a-game")
        info = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir)
        self.assertEqual(info["status"], "invalid")
        self.assertFalse(info["form_ok"])

    def test_mod_signature_tokens_are_stable_identifiers(self):
        import pc_install as install
        root = self.m.game_dir / "Mods" / "Practice"
        (root / "codes").mkdir(parents=True)
        (root / "codes" / "gml_GlobalScript_practice.gml").write_text(
            'vst_practice_sync_cursor(device_mouse_check_button_pressed());', encoding="utf8")
        info = SimpleNamespace(payload_root=root)
        tokens = install._mod_tokens(info)
        self.assertIn("vst_practice_sync_cursor", tokens)
        self.assertNotIn("device_mouse_check_button_pressed", tokens)


if __name__ == "__main__":
    unittest.main()
