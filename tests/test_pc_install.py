"""Portable checks plus opt-in full Windows integration on disposable files."""
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
if __package__:
    from . import pc_test_archives as archive
else:
    import pc_test_archives as archive
from mod_manager import ModManager
import pc_install as pc


class PCInstaller(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        self.manager = ModManager(state_path=self.dir / "pc.json",
                                  game_dir=self.dir, library_dir=self.dir / "Mods")
        self.manager.data_win.write_bytes(b"not a game")
        self.original = pc.stamp(self.manager.data_win)

    def archive(self, name, content="global.ready=true;", extra=None):
        f = self.dir/"incoming.zip"
        with zipfile.ZipFile(f, "w") as z:
            z.writestr(name+"/codes/gml_GlobalScript_"+name.split("-")[-1]+".gml", content)
            if extra:
                z.writestr(name+"/"+extra, b"extra")
        return f

    def test_flat_import_reuses_identical_numbered_copy(self):
        manager = self.manager
        manager.import_zip(self.archive("VSTPractice"))
        manager.set_enabled("VSTPractice", True)
        second = manager.import_zip(self.archive("04-VSTPractice"))
        self.assertEqual(len(manager.scan()), 1)
        self.assertTrue(second[0].enabled)
        with self.assertRaisesRegex(ValueError, "不同内容"):
            manager.import_zip(self.archive("04-VSTPractice", "different();"))
        self.assertEqual(pc.stamp(manager.data_win), self.original)

    def test_unsupported_payload_never_installs_partially(self):
        self.manager.import_zip(self.archive("One", extra="shaders/a.glsl"))
        self.manager.set_enabled("One", True)
        plan = self.manager.dry_run_build()
        self.assertFalse(plan["ready"])
        self.assertIn("不支持", plan["backend_error"])
        self.assertTrue(pc.unsupported_reason(self.manager.scan()[0]))

    def test_order_warning_in_numbered_package(self):
        for name in ("11-VSTRandomCourse", "04-VSTPractice"):
            self.manager.import_zip(self.archive(name))
            self.manager.set_enabled(name,True)
        self.assertIn("上移", self.manager.dry_run_build()["backend_error"])
        self.manager.move("04-VSTPractice",-1)
        self.assertNotIn("上移", self.manager.dry_run_build()["backend_error"])

    def test_prevent_overwriting_external_update(self):
        m = self.manager
        m.backup_data_win.write_bytes(b"saved")
        pc.receipt(m).write_text(json.dumps(dict(active=self.original,original=pc.stamp(m.backup_data_win))))
        m.data_win.write_bytes(b"steam update")
        with self.assertRaisesRegex(ValueError, "外部更新"):
            pc.read_record(m)
        self.assertFalse(m.dry_run_build()["ready"])
        self.assertEqual(m.backup_data_win.read_bytes(),b"saved")

    def test_bad_zip_paths(self):
        for name in ("a:ads", "../outside", "CON", "/absolute", "a. "):
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.manager.import_zip(self.archive(name))
        self.assertEqual(self.manager.scan(), [])

    def test_external_paths_and_known_plugins(self):
        import pc_assets as a
        for blocked in ("data.win","data.win.vstmod.json","../app.ini","backup/data.win",
                        "a/bat.exe","images/untrusted.dll","/etc/config.ini","a:stream.png"):
            self.assertFalse(a.safe_name(blocked))
        self.assertTrue(a.safe_name("folder/中文.png"))
        self.manager.import_zip(self.archive("Third",extra="raw/VSTTitleIME64.dll"))
        with self.assertRaisesRegex(ValueError,"插件"):
            a.inventory(self.manager.scan())

    def test_crash_recovery_delta(self):
        import pc_transaction as tx
        from unittest.mock import patch
        m=self.manager
        m.data_win.write_bytes(b"q"*(tx.BLOCK*4))
        live=pc.stamp(m.data_win)
        m.backup_data_win.write_bytes(b"pristine")
        old=dict(active=live,original=pc.stamp(m.backup_data_win))
        pc.receipt(m).write_text(json.dumps(old))
        with patch.object(pc,"check_game_closed"),patch.object(pc,"run",side_effect=RuntimeError("interrupt")),patch.object(tx,"recover"):
            with self.assertRaisesRegex(RuntimeError,"interrupt"):
                tx.commit(m,old,{},"delta",[],b"B"*tx.BLOCK,live)
        self.assertTrue(tx.unfinished(m))
        self.assertEqual(m.data_win.read_bytes()[:1],b"B")
        tx.recover(m)
        self.assertFalse(tx.unfinished(m))
        self.assertEqual(m.data_win.read_bytes(),b"q"*(tx.BLOCK*4))
        self.assertEqual(pc.read_record(m),old)

    def test_dedup_unchanged_raw_and_foreign_change(self):
        import pc_transaction as tx
        from pc_assets import sha
        m=self.manager
        dest=self.dir/"image.png"
        dest.write_bytes(b"same")
        files,actions=tx.raw_plan(m,{},{"image.png":(dest,sha(dest))})
        self.assertEqual(actions,[])
        dest.write_bytes(b"edited")
        with self.assertRaisesRegex(ValueError,"已被更改"):
            tx.raw_plan(m,{"files":files},{})

    @unittest.skipUnless(os.environ.get("VST_PC_TEST_BASE"),"requires local 6.2.2.2 backup")
    def test_bundle_on_disposable_pc_game(self):
        m=self.manager
        shutil.copyfile(os.environ["VST_PC_TEST_BASE"],m.data_win)
        original=pc.stamp(m.data_win)
        for name in archive.SEEDS:
            m.import_zip(archive.BUNDLED/name)
        imported=m.import_zip(archive.PACKAGE)
        self.assertEqual(len(m.scan()),11)
        self.assertEqual(m.order,[mod.mod_id for mod in imported])
        m.enabled={mod.mod_id: not pc.unsupported_reason(mod) for mod in imported}
        r=m.build()
        self.assertEqual((len(r["mods"]),r["compiled"],r["patches"]),(10,106,229))
        active=pc.stamp(m.data_win)
        self.assertTrue(m.build()["cached"])
        self.assertEqual(pc.stamp(m.data_win),active)
        self.assertEqual(pc.stamp(m.backup_data_win),original)
        pc.run([pc.FORM,"verify",m.data_win])
        m.restore_stock()
        self.assertEqual(pc.stamp(m.data_win),original)
        self.assertFalse(pc.receipt(m).exists())


if __name__ == "__main__":
    unittest.main()
