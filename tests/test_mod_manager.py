import json
import tempfile
import unittest
import zipfile
from pathlib import Path

import sys

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from mod_manager import ModManager, inspect_mod  # noqa: E402


def write_mod(root: Path, name: str, *, entry: str = "gml_Object_test_Create_0", find: str = "") -> Path:
    path = root / name
    (path / "codes").mkdir(parents=True)
    (path / "codes" / f"{name}.gml").write_text("var mod_manager_test = 1;", encoding="utf-8")
    (path / "codepatches.json").write_text(json.dumps([{
        "Entry": entry,
        "Type": 1,
        "Find": find,
        "Value": "var mod_manager_patch = 1;",
    }]), encoding="utf-8")
    (path / "mod.json").write_text(json.dumps({"id": name.lower(), "name": name, "version": "1.0.0", "kind": "code"}), encoding="utf-8")
    return path


class ModManagerTests(unittest.TestCase):
    def test_defaults_follow_release_metadata(self):
        manager = ModManager(state_path=Path(tempfile.gettempdir()) / "vst-mod-manager-test-state.json")
        from mod_manager import CLIENT_VERSION, CLIENT_BUILD
        self.assertEqual(CLIENT_VERSION, "1.4.0")
        self.assertEqual(CLIENT_BUILD, 1003022)

    def test_scan_state_enable_order_and_conflict(self):
        with tempfile.TemporaryDirectory() as temp_name:
            temp = Path(temp_name)
            mods = temp / "mods"
            a = write_mod(mods, "A", find="same")
            b = write_mod(mods, "B", find="same")
            manager = ModManager(state_path=temp / "state.json", game_dir=temp, library_dir=mods, cli_path=temp / "cli.exe", source_index=temp / "src.zip")
            infos = manager.scan()
            self.assertEqual([x.mod_id for x in infos], ["a", "b"])
            manager.set_enabled("a", True)
            manager.set_enabled("b", True)
            self.assertEqual(manager.move("b", -1), ["b", "a"])
            conflicts = manager.conflicts()
            self.assertEqual(len(conflicts), 1)
            self.assertEqual(conflicts[0]["type"], "patch")
            manager2 = ModManager(state_path=temp / "state.json", game_dir=temp, library_dir=mods, cli_path=temp / "cli.exe", source_index=temp / "src.zip")
            infos2 = manager2.scan()
            self.assertEqual([x.mod_id for x in infos2], ["b", "a"])
            self.assertTrue(infos2[0].enabled)

    def test_rejects_path_escape_in_external_file(self):
        with tempfile.TemporaryDirectory() as temp_name:
            temp = Path(temp_name)
            mod = temp / "mods" / "escape"
            mod.mkdir(parents=True)
            (mod / "codepatches.json").write_text(json.dumps([{"Entry": "x", "Type": 3, "ExternalFile": "../../secret.gml"}]), encoding="utf-8")
            info = inspect_mod(mod)
            self.assertFalse(info.valid)
            self.assertTrue(any("越界" in error for error in info.errors))

    def test_imports_nested_package_and_rejects_zip_escape(self):
        with tempfile.TemporaryDirectory() as temp_name:
            temp = Path(temp_name)
            source_mod = temp / "source" / "mods" / "01-Test"
            write_mod(source_mod.parent, source_mod.name)
            archive = temp / "package.zip"
            with zipfile.ZipFile(archive, "w") as zf:
                for file in source_mod.rglob("*"):
                    if file.is_file():
                        zf.write(file, file.relative_to(temp / "source").as_posix())
            manager = ModManager(state_path=temp / "state.json", game_dir=temp, library_dir=temp / "installed", cli_path=temp / "cli.exe", source_index=temp / "src.zip")
            imported = manager.import_zip(archive)
            self.assertEqual(len(imported), 1)
            self.assertEqual(imported[0].title, "01-Test")
            self.assertTrue((temp / "installed" / "01-Test" / "codepatches.json").is_file())

            bad = temp / "bad.zip"
            with zipfile.ZipFile(bad, "w") as zf:
                zf.writestr("../escape.txt", "bad")
            with self.assertRaises(ValueError):
                manager.import_zip(bad)

    def test_dry_run_reports_missing_build_inputs(self):
        with tempfile.TemporaryDirectory() as temp_name:
            temp = Path(temp_name)
            mods = temp / "mods"
            write_mod(mods, "A")
            manager = ModManager(state_path=temp / "state.json", game_dir=temp, library_dir=mods, cli_path=temp / "missing.exe", source_index=temp / "missing.zip")
            manager.set_enabled("a", True)
            plan = manager.dry_run_build()
            self.assertFalse(plan["ready"])
            self.assertIn("a", plan["enabled_mods"])
            self.assertTrue(any("missing.exe" in x for x in plan["command"]))


if __name__ == "__main__":
    unittest.main()
