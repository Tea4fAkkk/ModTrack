"""Regression tests for ModTrack audit fixes (source-only, no build/install)."""
import hashlib
import json
import os
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from mod_manager import DuplicateModError, ModManager, inspect_mod  # noqa: E402
import pc_assets as assets  # noqa: E402
import pc_install as pc  # noqa: E402


def make_form(payload=b"game"):
    return b"FORM" + len(payload).to_bytes(4, "little") + payload


class ModTrackAuditFixes(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.m = ModManager(
            state_path=self.root / "state.json",
            game_dir=self.root / "game",
            library_dir=self.root / "Mods",
        )
        self.m.game_dir.mkdir(parents=True, exist_ok=True)
        self.m.data_win.write_bytes(make_form(b"clean_v1"))

    def _make_zip(self, zip_name: str, folder: str, code: str, *, manifest=None, extra=None) -> Path:
        zpath = self.root / zip_name
        with zipfile.ZipFile(zpath, "w") as z:
            z.writestr(f"{folder}/codes/gml_GlobalScript_{folder.lower().replace('-', '_')}.gml", code)
            if manifest is not None:
                z.writestr(f"{folder}/mod.json", json.dumps(manifest, ensure_ascii=False))
            if extra:
                for rel, data in extra.items():
                    z.writestr(f"{folder}/{rel}", data)
        return zpath

    def test_pc_core_mods_are_not_false_blocked(self):
        for name in ("01-VSTCrossplay", "Custom Songs Mod", "0CNTranslation"):
            z = self._make_zip(f"{name}.zip", name, "global.ok = true;")
            imported = self.m.import_zip(z)
            self.assertFalse(imported[0].blocked, f"{name} should not be blocked on PC")
            self.assertEqual(pc.unsupported_reason(imported[0]), "")
            self.m.set_enabled(imported[0].mod_id, True)

    def test_persistent_hash_cache_avoids_rehash_across_restarts(self):
        self.m.confirm_baseline()
        # Simulate fresh process by clearing in-memory hash cache.
        pc._HASH_CACHE.clear()
        pc._LOADED_CACHE_FILES.clear()
        with patch.object(pc, "sha256_file", side_effect=AssertionError("should hit disk hash cache")):
            plan = pc.preflight(self.m, [])
        self.assertEqual(plan["data_state"], "known_clean")
        self.assertTrue(bool(plan["data_sha256"]))

    def test_steam_update_after_baseline_can_be_reconfirmed(self):
        self.m.confirm_baseline()
        # Simulate Steam updating data.win with new content (no ModTrack receipt).
        self.m.data_win.write_bytes(make_form(b"steam_update_v2"))
        info = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir)
        self.assertEqual(info["status"], "external_modified")
        # Confirming new clean baseline must succeed and switch status back to known_clean.
        self.m.confirm_baseline()
        info2 = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir)
        self.assertEqual(info2["status"], "known_clean")

    def test_uncached_preflight_reports_checking_not_false_unknown(self):
        pc._HASH_CACHE.clear()
        pc._LOADED_CACHE_FILES.clear()
        info = pc.inspect_data_win(self.m.data_win, full=False, game_dir=self.m.game_dir)
        self.assertEqual(info["status"], "checking")

    def test_overwrite_update_preserves_enabled_and_order(self):
        z_a = self._make_zip("a1.zip", "ModA", "global.a = 1;", manifest={"id": "moda", "name": "Mod A", "version": "1.0.0"})
        z_b = self._make_zip("b1.zip", "ModB", "global.b = 1;", manifest={"id": "modb", "name": "Mod B", "version": "1.0.0"})
        self.m.import_zip(z_a)
        self.m.import_zip(z_b)
        self.m.set_enabled("moda", True)
        self.m.move("modb", -1)
        self.assertEqual(self.m.order, ["modb", "moda"])

        z_a2 = self._make_zip("a2.zip", "ModA", "global.a = 2;", manifest={"id": "moda", "name": "Mod A", "version": "2.0.0"})
        with self.assertRaises(DuplicateModError) as ctx:
            self.m.import_zip(z_a2)
        self.assertEqual(ctx.exception.conflicts[0]["old_version"], "1.0.0")
        self.assertEqual(ctx.exception.conflicts[0]["new_version"], "2.0.0")

        updated = self.m.import_zip(z_a2, replace_existing=True)
        self.assertEqual(updated[0].version, "2.0.0")
        self.assertTrue(updated[0].enabled)
        self.assertEqual(self.m.order, ["modb", "moda"])

    def test_remove_mod_deletes_folder_and_cleans_state(self):
        z_a = self._make_zip("rm_a.zip", "ModA", "global.a = 1;", manifest={"id": "moda", "name": "Mod A"})
        self.m.import_zip(z_a)
        self.m.set_enabled("moda", True)
        res = self.m.remove_mod("moda")
        self.assertEqual(res["removed"], "moda")
        self.assertFalse((self.m.library_dir / "ModA").exists())
        self.assertNotIn("moda", self.m.order)
        self.assertNotIn("moda", self.m.enabled)

    def test_generic_mod_json_requires_and_load_after(self):
        z_base = self._make_zip("base.zip", "CoreLib", "global.c = 1;", manifest={"id": "corelib", "name": "Core Lib"})
        z_ext = self._make_zip(
            "ext.zip", "ExtMod", "global.e = 1;",
            manifest={"id": "extmod", "name": "Ext Mod", "requires": ["corelib"], "load_after": ["corelib"]},
        )
        self.m.import_zip(z_base)
        self.m.import_zip(z_ext)
        self.m.confirm_baseline()
        self.m.set_enabled("extmod", True)
        plan1 = pc.preflight(self.m)
        self.assertIn("需要", plan1["backend_error"])

        self.m.set_enabled("corelib", True)
        self.m.set_order(["extmod", "corelib"])
        plan2 = pc.preflight(self.m)
        self.assertIn("上移", plan2["backend_error"])

        self.m.set_order(["corelib", "extmod"])
        plan3 = pc.preflight(self.m)
        self.assertNotIn("需要", plan3["backend_error"])
        self.assertNotIn("上移", plan3["backend_error"])

    def test_extensible_trusted_plugins_json(self):
        dll_bytes = b"MZ-fake-custom-plugin-v2"
        dll_sha = hashlib.sha256(dll_bytes).hexdigest()
        z = self._make_zip("plug.zip", "PlugMod", "global.p = 1;", extra={"raw/CustomHelper64.dll": dll_bytes})
        self.m.import_zip(z)
        infos = self.m.scan()
        with self.assertRaisesRegex(ValueError, "不允许写入"):
            assets.inventory(infos, trusted_dir=self.root)
        (self.root / "trusted_plugins.json").write_text(
            json.dumps({"CustomHelper64.dll": dll_sha}), encoding="utf-8"
        )
        raw, _, _, _ = assets.inventory(infos, trusted_dir=self.root)
        self.assertIn("CustomHelper64.dll", raw)

    def test_detect_known_mods_supports_own_backup_without_legacy_dir(self):
        # Write ModTrack's own backup (no legacy backup/data.win) and confirm baseline hash.
        clean_bytes = make_form(b"clean_base")
        self.m.backup_data_win.write_bytes(clean_bytes)
        self.m.data_win.write_bytes(make_form(b"modded_base"))
        clean_sha = hashlib.sha256(clean_bytes).hexdigest()
        (self.m.game_dir / "data.win.vstmod.baseline.json").write_text(
            json.dumps({"schema": 1, "sha256": clean_sha}), encoding="utf-8"
        )
        captured_temp_dirs = []

        def fake_run(cmd, cwd=None):
            # FORM split writes prefix file at cmd[3]
            out_path = Path(cmd[3])
            captured_temp_dirs.append(out_path.parent)
            out_path.write_bytes(b"FORM\x00\x00\x00\x00")
            return ""

        with patch.object(pc, "run", side_effect=fake_run), \
             patch.object(pc, "_changed_code_entries", return_value=({"gml_Script_vst_practice_sync_draw_cursor", "gml_Script_vst_practice_sync_song_start"}, {"gml_Script_vst_practice_sync_draw_cursor", "gml_Script_vst_practice_sync_song_start"})), \
             patch.object(pc, "_prefix_tokens", return_value=set()):
            res = pc.detect_known_mods(self.m, [])
        self.assertTrue(res["available"])
        self.assertEqual(Path(res["baseline"]), self.m.backup_data_win)
        self.assertEqual([x["id"] for x in res["suspected"]], ["VSTPractice"])
        self.assertTrue(all(d.parent == self.m.game_dir for d in captured_temp_dirs))

    def test_fast_delta_skips_full_rehash_and_backfills_in_background(self):
        import pc_transaction as tx
        self.m.backup_data_win.write_bytes(make_form(b"orig" * 2048))
        self.m.data_win.write_bytes(make_form(b"live" * 2048))
        orig_stamp = pc.stamp(self.m.backup_data_win)
        live_stamp = pc.stamp(self.m.data_win)
        orig_full = pc.sha256_file(self.m.backup_data_win, use_cache=False)
        orig_quick = pc.quick_fingerprint(self.m.backup_data_win)
        live_quick = pc.quick_fingerprint(self.m.data_win)
        old = {
            "original": orig_stamp,
            "active": live_stamp,
            "original_sha256": orig_full,
            "active_sha256": pc.sha256_file(self.m.data_win, use_cache=False),
            "original_quick_sha256": orig_quick,
            "active_quick_sha256": live_quick,
            "capacity": 0,
            "mods": ["a"],
        }
        pc.receipt(self.m).write_text(json.dumps(old), encoding="utf-8")

        # fast read_record must verify via quick_fingerprint without full sha256_file
        with patch.object(pc, "sha256_file", side_effect=AssertionError("fast read_record should not full-hash")):
            rec = pc.read_record(self.m, fast=True)
            self.assertEqual(rec["mods"], ["a"])

        # Same-stamp tamper must still be caught by fast read_record!
        tampered = make_form(b"XXXX" * 2048)
        self.m.data_win.write_bytes(tampered)
        os.utime(self.m.data_win, ns=(live_stamp[1], live_stamp[1]))
        with self.assertRaisesRegex(ValueError, "外部更新"):
            pc.read_record(self.m, fast=True)

        # Restore live bytes & test delta commit leaves active_sha256 empty until backfill
        self.m.data_win.write_bytes(make_form(b"live" * 2048))
        os.utime(self.m.data_win, ns=(live_stamp[1], live_stamp[1]))
        new_head = make_form(b"delt" * 2048)
        with patch.object(pc, "check_game_closed"), patch.object(pc, "run"), \
             patch.object(pc, "sha256_file", side_effect=AssertionError("delta commit should not full-hash")):
            tx.commit(self.m, old, {"mods": ["a", "b"], "capacity": 0}, "delta", [], new_head, live_stamp, original_sha256=orig_full)

        saved = json.loads(pc.receipt(self.m).read_text("utf-8"))
        self.assertEqual(saved["active_sha256"], "")
        self.assertTrue(bool(saved["active_quick_sha256"]))
        # UI inspect must immediately recognize own_install even before full backfill
        inspected = pc.inspect_data_win(self.m.data_win, full=False, game_dir=self.m.game_dir, receipt_path=pc.receipt(self.m))
        self.assertEqual(inspected["status"], "own_install")
        # Background backfill fills active_sha256 cleanly
        new_full = pc.sha256_file(self.m.data_win, use_cache=False)
        self.assertTrue(pc.backfill_receipt_hash(self.m, new_full, pc.stamp(self.m.data_win)))
        saved2 = json.loads(pc.receipt(self.m).read_text("utf-8"))
        self.assertEqual(saved2["active_sha256"], new_full)

    def test_build_modtrack_excludes_bloated_packages(self):
        src = (TOOLS / "build_modtrack.py").read_text("utf-8")
        for token in ("numpy", "PIL._avif", "_tcl_data/tzdata", "--exclude-module", "prune_dist"):
            self.assertIn(token, src)

    def test_vsml_excel_and_font_csv_parsers(self):
        # 1. Zero-dependency xlsx parser (sharedStrings + inlineStr + empty fallback)
        xlsx = self.root / "strings.xlsx"
        sst = (
            '<?xml version="1.0" encoding="UTF-8"?>'
            '<sst xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
            "<si><t>Hello</t></si><si><t>你好</t></si><si><t>KeepMe</t></si></sst>"
        )
        sheet = (
            '<?xml version="1.0" encoding="UTF-8"?>'
            '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData>'
            '<row r="1"><c r="A1" t="s"><v>0</v></c><c r="B1" t="s"><v>1</v></c></row>'
            '<row r="2"><c r="A2" t="inlineStr"><is><t>Inline</t></is></c><c r="B2" t="inlineStr"><is><t>内联</t></is></c></row>'
            '<row r="3"><c r="A3" t="s"><v>2</v></c><c r="B3" t="inlineStr"><is><t></t></is></c></row>'
            "</sheetData></worksheet>"
        )
        with zipfile.ZipFile(xlsx, "w") as z:
            z.writestr("xl/sharedStrings.xml", sst)
            z.writestr("xl/worksheets/sheet1.xml", sheet)
        self.assertEqual(assets.parse_excel_xlsx(xlsx), {"Hello": "你好", "Inline": "内联", "KeepMe": "KeepMe"})

        # 2. VSML font CSV parser (sorts glyphs and computes range_start / range_end)
        csv_p = self.root / "glyphs_fnt_test.csv"
        csv_p.write_text(
            '"SimHei";16;True;False;1;1;1.0;1.0\n'
            "65;0;0;10;12;11;0\n"
            "32;10;0;4;12;6;0\n"
            "20013;20;0;16;16;16;0\n",
            encoding="utf-8-sig",
        )
        meta = assets.parse_font_csv(csv_p)
        self.assertEqual(meta["display_name"], "SimHei")
        self.assertTrue(meta["bold"])
        self.assertFalse(meta["italic"])
        self.assertEqual(meta["range_start"], 32)
        self.assertEqual(meta["range_end"], 20013)
        self.assertEqual([g[0] for g in meta["glyphs"]], [32, 65, 20013])

    def test_vsml_directories_and_case_sensitive_code_conflicts(self):
        # Two mods with case-distinct GML scripts (Utils vs utils) must NOT conflict!
        a = self.m.library_dir / "ModA"
        b = self.m.library_dir / "ModB"
        (a / "codes").mkdir(parents=True)
        (b / "codes").mkdir(parents=True)
        (a / "codes" / "gml_GlobalScript_Utils.gml").write_text("function u1(){}\n", encoding="utf-8")
        (b / "codes" / "gml_GlobalScript_utils.gml").write_text("function u2(){}\n", encoding="utf-8")
        (a / "shaders" / "sh_test").mkdir(parents=True)
        (a / "shaders" / "sh_test" / "Type.txt").write_text("GLSL_ES", encoding="utf-8")
        (a / "objects").mkdir(parents=True)
        (a / "objects" / "o_new.json").write_text('{"visible": true}', encoding="utf-8")
        (a / "fonts").mkdir(parents=True)
        (a / "fonts" / "fnt_a.png").write_bytes(b"\x89PNG\r\n\x1a\n")
        (a / "excel").mkdir(parents=True)
        (a / "excel" / "tr.xlsx").write_bytes(b"PK")
        (a / "Documents").mkdir(parents=True)
        (a / "Documents" / "readme.pdf").write_bytes(b"%PDF")

        infos = self.m.scan()
        by_id = {x.mod_id: x for x in infos}
        self.assertTrue(by_id["ModA"].prefix_mod)
        self.assertEqual(pc.unsupported_reason(by_id["ModA"]), "")
        self.assertEqual(by_id["ModA"].resources.get("着色器"), 1)
        self.assertEqual(by_id["ModA"].resources.get("对象"), 1)
        self.assertEqual(by_id["ModA"].resources.get("字体"), 1)
        self.assertEqual(by_id["ModA"].resources.get("文本表"), 1)
        self.m.set_enabled("ModA", True, infos=infos)
        self.m.set_enabled("ModB", True, infos=infos)
        self.assertEqual(self.m.conflicts(), [])

        # Identical case script name MUST still conflict!
        (a / "codes" / "gml_GlobalScript_Shared.gml").write_text("function s1(){}\n", encoding="utf-8")
        (b / "codes" / "gml_GlobalScript_Shared.gml").write_text("function s2(){}\n", encoding="utf-8")
        self.assertEqual(len(self.m.conflicts()), 1)

    def test_read_record_consistent_after_fast_delta_for_restore(self):
        self.m.backup_data_win.write_bytes(make_form(b"orig" * 2048))
        self.m.data_win.write_bytes(make_form(b"delt" * 2048))
        rec = {
            "original": pc.stamp(self.m.backup_data_win),
            "active": pc.stamp(self.m.data_win),
            "original_sha256": pc.sha256_file(self.m.backup_data_win, use_cache=False),
            "active_sha256": "",  # fast delta leaves active_sha256 empty until backfill
            "original_quick_sha256": pc.quick_fingerprint(self.m.backup_data_win),
            "active_quick_sha256": pc.quick_fingerprint(self.m.data_win),
            "capacity": 0,
            "mods": ["a"],
        }
        pc.receipt(self.m).write_text(json.dumps(rec), encoding="utf-8")
        first = pc.read_record(self.m)
        second = pc.read_record(self.m, fast=True)
        self.assertTrue(bool(first["active_sha256"]))
        self.assertEqual(first, second)

    def test_confirm_baseline_clears_stale_receipt_after_external_restore(self):
        # Simulate ModTrack installed mods earlier, then another manager restored clean data.win.
        self.m.backup_data_win.write_bytes(make_form(b"oldbak" * 2048))
        self.m.data_win.write_bytes(make_form(b"modded" * 2048))
        rec = {
            "original": pc.stamp(self.m.backup_data_win),
            "active": pc.stamp(self.m.data_win),
            "original_sha256": pc.sha256_file(self.m.backup_data_win, use_cache=False),
            "active_sha256": pc.sha256_file(self.m.data_win, use_cache=False),
            "mods": ["autofish"],
        }
        pc.receipt(self.m).write_text(json.dumps(rec), encoding="utf-8")
        # While receipt is still active, confirm_baseline must still refuse
        with self.assertRaisesRegex(ValueError, "先还原游戏"):
            pc.confirm_baseline(self.m)

        # Now another mod manager restores a clean data.win (different size/stamp)
        self.m.data_win.write_bytes(make_form(b"clean_restored" * 2048))
        info = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir,
                                   receipt_path=pc.receipt(self.m), backup_path=self.m.backup_data_win)
        self.assertEqual(info["status"], "external_modified")
        self.assertTrue(info.get("stale_receipt"))

        # Confirming baseline clears stale receipt & stale backup cleanly
        res = pc.confirm_baseline(self.m)
        self.assertFalse(pc.receipt(self.m).exists())
        self.assertFalse(self.m.backup_data_win.exists())
        self.assertEqual(res["sha256"], pc.sha256_file(self.m.data_win, use_cache=False))
        after = pc.inspect_data_win(self.m.data_win, full=True, game_dir=self.m.game_dir,
                                    receipt_path=pc.receipt(self.m), backup_path=self.m.backup_data_win)
        self.assertEqual(after["status"], "known_clean")

    def test_game_version_detection_and_missing_script_message(self):
        (self.m.game_dir / "ver").write_text("6.2.0.1 [OLDVER]\n", encoding="utf-8")
        self.m.data_win.write_bytes(make_form(b"oldver" * 2048))
        pc.confirm_baseline(self.m)
        plan = pc.preflight(self.m, [])
        self.assertEqual(plan["game_version"], "6.2.0.1 [OLDVER]")

        # Create a mod targeting gml_Object_o_note_particlesystem_Draw_0
        mod_dir = self.m.library_dir / "04-VSTPractice"
        mod_dir.mkdir(parents=True)
        (mod_dir / "mod.json").write_text(json.dumps({
            "id": "04-VSTPractice", "name": "Practice+", "version": "1.2.6", "kind": "code",
        }), encoding="utf-8")
        (mod_dir / "codepatches.json").write_text(json.dumps([{
            "Entry": "gml_Object_o_note_particlesystem_Draw_0",
            "Type": 2,
            "Value": "var x = 1;",
        }]), encoding="utf-8")
        self.m.scan()
        self.m.set_enabled("04-VSTPractice", True)
        # Mock FORM split / media / code_map so install hits the missing-script diagnostic cleanly
        fake_form = self.m.game_dir.parent / "vst_pc_form.exe"
        fake_cli = self.m.game_dir.parent / "vst_mod_cli_pc.exe"
        fake_form.write_bytes(b"MZ")
        fake_cli.write_bytes(b"MZ")
        self.m.cli_path = fake_cli
        with patch.object(pc, "FORM", fake_form), \
             patch.object(pc, "check_game_closed"), \
             patch.object(pc, "run", side_effect=lambda cmd, cwd=None: Path(cmd[3]).write_bytes(make_form(b"p" * 64)) if len(cmd) >= 4 and cmd[1] == "split" else ""), \
             patch.object(pc.assets, "media_counts", return_value=(0, 0)), \
             patch.object(pc.assets, "plan_media_additions", return_value={"inplace_images": {}, "inplace_sounds": {}, "appended_txtrs": [], "appended_audos": [], "per_mod_fonts": {}, "per_mod_sprites": {}, "per_mod_audios": {}, "digest": "d"}), \
             patch.object(pc, "prepare", return_value=(["mod0"], 1, {"gml_Object_o_note_particlesystem_Draw_0": "exit;"}, set(), "k")), \
             patch.object(pc, "code_map", return_value={"gml_Object_other_Create_0": (100, 4)}):
            with self.assertRaises(ValueError) as ctx:
                pc.install(self.m)
        msg = str(ctx.exception)
        self.assertIn("gml_Object_o_note_particlesystem_Draw_0", msg)
        self.assertIn("Practice+", msg)
        self.assertIn("6.2.0.1 [OLDVER]", msg)
        self.assertIn("6.2.2.2", msg)

    def test_orphan_backup_and_missing_backup_are_recoverable(self):
        # Case 1: clean data.win + orphan data.win.vstmod.original without receipt
        self.m.data_win.write_bytes(make_form(b"clean_base" * 2048))
        pc.confirm_baseline(self.m)
        self.m.backup_data_win.write_bytes(make_form(b"orphan_old" * 2048))
        plan = pc.preflight(self.m, [])
        self.assertTrue(plan["orphan_backup"])
        self.assertFalse(plan["has_backup"])
        self.assertIn("data.win.vstmod.original", plan["backend_error"])
        # Confirming baseline clears the orphan backup cleanly
        pc.confirm_baseline(self.m)
        self.assertFalse(self.m.backup_data_win.exists())
        plan2 = pc.preflight(self.m, [])
        self.assertFalse(plan2["orphan_backup"])
        self.assertEqual(plan2["data_state"], "known_clean")

        # Case 2: receipt exists and matches data.win, but backup was deleted
        rec = {
            "original": [1234, 5678, 0],
            "active": pc.stamp(self.m.data_win),
            "active_sha256": pc.sha256_file(self.m.data_win, use_cache=False),
            "mods": ["autofish"],
        }
        pc.receipt(self.m).write_text(json.dumps(rec), encoding="utf-8")
        plan3 = pc.preflight(self.m, [])
        self.assertEqual(plan3["data_state"], "external_modified")
        self.assertTrue(plan3["stale_receipt"])
        self.assertFalse(plan3["has_backup"])
        pc.confirm_baseline(self.m)
        self.assertFalse(pc.receipt(self.m).exists())

    def test_ambiguous_sprite_frame_and_shared_tpag_routing(self):
        import struct
        from PIL import Image
        # Build a minimal valid FORM prefix with SPRT + SOND + TPAG + STRG containing
        # both `sp_v5_save_notif` (2 frames) and `sp_v5_save_notif_1` (2 frames),
        # plus `sp_shared_a` and `sp_shared_b` sharing one TPAG pointer.
        buf = bytearray(b"FORM\x00\x00\x00\x00")
        def add_str(s):
            pos = len(buf)
            buf.extend(s.encode("utf-8") + b"\x00")
            return pos
        # Place STRG first (or just raw strings inside STRG chunk)
        strg_off = len(buf)
        buf.extend(b"STRG\x00\x00\x00\x00\x00\x00\x00\x00")
        n_a = add_str("sp_v5_save_notif")
        n_a1 = add_str("sp_v5_save_notif_1")
        n_sh1 = add_str("sp_shared_a")
        n_sh2 = add_str("sp_shared_b")
        struct.pack_into("<I", buf, strg_off + 4, len(buf) - strg_off - 8)
        # TPAG entries (11 uint16s = 22 bytes each)
        tpag_off = len(buf)
        buf.extend(b"TPAG\x00\x00\x00\x00\x00\x00\x00\x00")
        def add_tpag(sheet):
            p = len(buf)
            buf.extend(struct.pack("<11H", 0, 0, 16, 16, 0, 0, 16, 16, 16, 16, sheet))
            return p
        tp_a0, tp_a1 = add_tpag(0), add_tpag(0)
        tp_a1_0, tp_a1_1 = add_tpag(1), add_tpag(1)
        tp_shared = add_tpag(2)
        struct.pack_into("<I", buf, tpag_off + 4, len(buf) - tpag_off - 8)
        # SPRT chunk
        sprt_off = len(buf)
        buf.extend(b"SPRT\x00\x00\x00\x00")
        buf.extend(struct.pack("<I", 4))
        ptr_table = len(buf)
        buf.extend(b"\x00" * 16)
        def add_sprt(slot, name_off, tpags):
            rec = len(buf)
            struct.pack_into("<I", buf, ptr_table + slot * 4, rec)
            buf.extend(struct.pack("<I", name_off))
            buf.extend(b"\x00" * 52)  # up to +56
            buf.extend(struct.pack("<I", len(tpags)))
            for tp in tpags:
                buf.extend(struct.pack("<I", tp))
        add_sprt(0, n_a, [tp_a0, tp_a1])
        add_sprt(1, n_a1, [tp_a1_0, tp_a1_1])
        add_sprt(2, n_sh1, [tp_shared])
        add_sprt(3, n_sh2, [tp_shared])
        struct.pack_into("<I", buf, sprt_off + 4, len(buf) - sprt_off - 8)
        # Empty SOND chunk
        buf.extend(b"SOND\x04\x00\x00\x00\x00\x00\x00\x00")
        struct.pack_into("<I", buf, 4, len(buf) - 8)
        prefix = bytes(buf)

        # Create a mod replacing all 4 frames + 1 shared TPAG sprite
        mod_dir = self.m.library_dir / "SpriteMod"
        (mod_dir / "sprites").mkdir(parents=True)
        for fn in ("sp_v5_save_notif_0.png", "sp_v5_save_notif_1.png",
                   "sp_v5_save_notif_1_0.png", "sp_v5_save_notif_1_1.png",
                   "sp_shared_a_0.png"):
            Image.new("RGBA", (16, 16), (255, 0, 0, 255)).save(mod_dir / "sprites" / fn)
        mods = self.m.scan()
        plan = pc.assets.plan_media_additions(prefix, mods, 10, 5)
        # All 4 non-shared frames map cleanly to distinct (sprite, frame) in-place edits
        self.assertEqual(
            sorted(plan["inplace_images"].keys()),
            [("sp_v5_save_notif", 0), ("sp_v5_save_notif", 1),
             ("sp_v5_save_notif_1", 0), ("sp_v5_save_notif_1", 1)],
        )
        # sprite_records must succeed with zero TPAG collision
        sheets = pc.assets.sprite_records(prefix, plan["inplace_images"])
        self.assertEqual(len(sheets[0]), 2)
        self.assertEqual(len(sheets[1]), 2)
        # Shared TPAG sprite must NOT go in-place; it routes cleanly to appended TXTR!
        self.assertEqual(len(plan["appended_txtrs"]), 1)
        self.assertEqual(plan["per_mod_sprites"][0][0]["name"], "sp_shared_a")


if __name__ == "__main__":
    unittest.main()
