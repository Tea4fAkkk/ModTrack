"""Source-only regression checks. No desktop build or game install."""
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
import mod_manager_web
import pc_install as pc


class EmptyLibrary(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)

    def test_desktop_manual_import_and_reload(self):
        # Exercise the actual refresh method without opening a native window.
        import modtrack
        library = self.home / "Library"
        m = modtrack.manager(library, self.home)
        ui = SimpleNamespace(m=m)
        with patch.object(m,"import_zip",side_effect=AssertionError("unexpected import")):
            modtrack.Workbench.fresh(ui)
            self.assertEqual(ui.items, [])
            self.assertFalse(m.state_path.exists())
        source=self.home/"manual.zip"
        with zipfile.ZipFile(source,"w") as z:
            for name in ("Alpha","Beta"):
                z.writestr(name+"/raw/modtrack_test/"+name+".txt",name)
        m.import_zip(source)
        m.set_enabled("Beta",True)
        m.move("Beta",-1)
        before=m.state_path.read_bytes()
        ui.m=modtrack.manager(library,self.home)
        modtrack.Workbench.fresh(ui)
        self.assertEqual([(i.title,i.enabled) for i in ui.items],[("Beta",True),("Alpha",False)])
        self.assertEqual(m.state_path.read_bytes(),before)

    def test_legacy_entry_starts_empty(self):
        with patch.object(mod_manager_web, "HOME", self.home):
            manager=mod_manager_web.open_manager()
            self.assertEqual(manager.scan(),[])
            self.assertFalse(manager.state_path.exists())

    def test_build_inputs_exclude_mod_payloads(self):
        for file in ("modtrack.py","build_modtrack.py","mod_manager_web.py","mod_manager_html/index.html"):
            text=(TOOLS/file).read_text("utf8")
            for token in ("collection.zip","release137-mods","VST-ElevenMods","本机合集","/api/collection"):
                self.assertNotIn(token,text)
        targets=(TOOLS/"pc_source_targets.txt").read_text("ascii").splitlines()
        self.assertIn("gml_GlobalScript_define_options.gml",targets)
        self.assertEqual(len(targets),len(set(targets)))
        for entry in targets:
            self.assertRegex(entry,r"^gml_[a-zA-Z0-9_]+\.gml$")

    def test_empty_library_can_still_audit_external_signatures(self):
        keys=["gml_Script_"+s for s in pc.AUDIT_NAMES["VSTPractice"]]
        self.assertFalse(list(pc._signature_matches(keys[:1],[])))
        self.assertEqual([m["id"] for m in pc._signature_matches(keys,[])],["VSTPractice"])
        self.assertFalse(list(pc._signature_matches(keys,["04-VSTPractice"])))

    def test_render_does_not_hash_game_or_backup(self):
        m=mod_manager_web.ModManager(game_dir=self.home,library_dir=self.home/"Mods",
                                     state_path=self.home/"state.json")
        (self.home/"backup").mkdir()
        for f in (m.data_win,self.home/"backup"/"data.win"):
            f.write_bytes(b"FORM\x04\x00\x00\x00game")
        with patch.object(pc,"sha256_file",side_effect=AssertionError("synchronous full hash")):
            self.assertFalse(pc.preflight(m,[])["ready"])
