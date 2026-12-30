#!/usr/bin/env python3
"""Standalone Windows mod manager for vivid/stasis.

This tool is deliberately independent from the mobile client.  It manages the
PC mod directory, invokes the existing FORM patcher, and keeps a recoverable
backup of data.win.  The module is also used by the small Tk GUI in
``mod_manager_gui.py`` and is intentionally dependency-free.
"""

from __future__ import annotations

import argparse
import copy
import dataclasses
import datetime as _dt
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path
from typing import Any, Iterable, Optional


SCHEMA = 1
MAX_ZIP_FILES = 20_000
MAX_ZIP_TOTAL = 1_024 * 1024 * 1024
MAX_ZIP_FILE = 256 * 1024 * 1024
# PC Steam vivid/stasis does not bundle VSTCrossplay, Custom Songs Mod, or
# 0CNTranslation; keep the field for compatibility without false-blocking PC mods.
BLOCKED_IDS: set[str] = set()
MARKER_NAMES = {"mod.json", "codepatches.json", "codes", "audios", "sprites", "raw", "langs", "vst_christmas", "objects", "shaders", "fonts", "excel"}


class DuplicateModError(ValueError):
    """Raised when importing a ZIP that contains a mod already in the library with different bytes."""
    def __init__(self, message: str, conflicts: list[dict[str, str]]):
        super().__init__(message)
        self.conflicts = conflicts


def _default_project_root() -> Path:
    return Path(__file__).resolve().parents[1]


PROJECT_ROOT = _default_project_root()


def _client_metadata() -> tuple[str, int]:
    """Read the selected local release without tying the PC manager to one old build."""
    if getattr(sys,"frozen",False):return "PC",0
    path = PROJECT_ROOT / "tools" / "release_version.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8-sig"))
        return str(data.get("version_name") or "1.4.0"), int(data.get("build_number") or 1003022)
    except (OSError, ValueError, TypeError):
        return "1.4.0", 1003022


CLIENT_VERSION, CLIENT_BUILD = _client_metadata()


def default_cli_path() -> Path:
    if getattr(sys,"frozen",False):return Path(__file__).resolve().parent / "vst_mod_cli_pc.exe"
    candidates = [
        Path(__file__).resolve().parent / "vst_mod_cli_pc.exe",
        PROJECT_ROOT / "tools" / "vst_mod_cli.exe",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return candidates[0]


def default_source_index() -> Path:
    return PROJECT_ROOT / "datafiles" / "vst_mod_src.zip"


def default_library() -> Path:
    return PROJECT_ROOT / "tools" / "pc-mod-overrides" / "mods"


def default_game_dir() -> Path:
    candidates = [
        Path(r"D:\SteamLibrary\steamapps\common\vividstasis"),
        Path(r"C:\Program Files (x86)\Steam\steamapps\common\vividstasis"),
        Path(r"C:\Program Files\Steam\steamapps\common\vividstasis"),
    ]
    for candidate in candidates:
        if (candidate / "data.win").is_file():
            return candidate
    return candidates[0]


def state_path_default() -> Path:
    # Keep the manager state on the project volume.  This avoids adding a
    # second large cache on C: and makes the selected library reproducible.
    return PROJECT_ROOT / "tools" / "mod_manager_state.json"


def _safe_text(path: Path, limit: int = 2 * 1024 * 1024) -> str:
    try:
        with path.open(encoding="utf-8-sig", errors="replace") as stream:
            return stream.read(limit)
    except OSError:
        return ""


def _read_json(path: Path) -> tuple[Optional[Any], str]:
    try:
        if path.stat().st_size > 8 * 1024 * 1024:
            return None, "JSON 文件过大"
        text = path.read_text(encoding="utf-8-sig")
    except (OSError, UnicodeError) as exc:
        return None, str(exc)
    try:
        try:
            return json.loads(text), ""
        except json.JSONDecodeError:
            pass
        # Mod manifests in the wild sometimes contain comments and a trailing
        # comma.  The native patcher accepts those, so the manager does too.
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"(^|\s)//.*", r"\1", text)
        text = re.sub(r",\s*([}\]])", r"\1", text)
        return json.loads(text), ""
    except json.JSONDecodeError as exc:
        return None, f"line {exc.lineno}: {exc.msg}"


def _norm_rel(value: str) -> str:
    return value.replace("\\", "/").strip("/")


def _within(root: Path, candidate: Path) -> bool:
    try:
        candidate.resolve().relative_to(root.resolve())
        return True
    except ValueError:
        return False


def _payload_root(mod_dir: Path) -> Path:
    def marked(path: Path) -> bool:
        return any((path / marker).exists() for marker in MARKER_NAMES)

    if marked(mod_dir):
        return mod_dir
    try:
        children = list(mod_dir.iterdir())
    except OSError:
        return mod_dir
    for child in children:
        if child.is_dir() and marked(child):
            return child
    for child in children:
        if not child.is_dir():
            continue
        try:
            grandchildren = list(child.iterdir())
        except OSError:
            continue
        for grandchild in grandchildren:
            if grandchild.is_dir() and marked(grandchild):
                return grandchild
    return mod_dir


def _title_from_readme(root: Path, fallback: str) -> str:
    for name in ("README.md", "readme.md", "README.txt"):
        path = root / name
        if not path.is_file():
            continue
        for line in _safe_text(path, 64 * 1024).splitlines():
            match = re.match(r"^\s*#\s+(.+?)\s*$", line)
            if match:
                return match.group(1).strip()
    return fallback


def _manifest_value(manifest: dict[str, Any], *keys: str, default: str = "") -> str:
    for key in keys:
        value = manifest.get(key)
        if isinstance(value, str) and value.strip():
            return value.strip()
    return default


def _manifest_list(manifest: dict[str, Any], *keys: str) -> list[str]:
    result: list[str] = []
    for key in keys:
        value = manifest.get(key)
        if isinstance(value, str) and value.strip():
            result.append(value.strip())
        elif isinstance(value, list):
            for item in value:
                if isinstance(item, str) and item.strip():
                    result.append(item.strip())
                elif isinstance(item, dict):
                    dep_id = item.get("id") or item.get("mod_id") or item.get("name")
                    if isinstance(dep_id, str) and dep_id.strip():
                        result.append(dep_id.strip())
    return list(dict.fromkeys(result))


@dataclasses.dataclass
class PatchEntry:
    entry: str
    patch_type: int
    find: str
    external_file: str
    source: str
    preserves_anchor: bool = False
    function: str = ""
    on_miss: str = "Warn"

    @property
    def key(self) -> tuple[str, int, str]:
        return self.entry, self.patch_type, self.find


@dataclasses.dataclass
class ModInfo:
    mod_id: str
    path: Path
    payload_root: Path
    title: str
    version: str
    author: str
    kind: str
    enabled: bool = False
    valid: bool = True
    blocked: bool = False
    errors: list[str] = dataclasses.field(default_factory=list)
    warnings: list[str] = dataclasses.field(default_factory=list)
    code_files: list[str] = dataclasses.field(default_factory=list)
    patch_entries: list[PatchEntry] = dataclasses.field(default_factory=list)
    resources: dict[str, int] = dataclasses.field(default_factory=dict)
    compatibility: str = ""
    requires: list[str] = dataclasses.field(default_factory=list)
    load_after: list[str] = dataclasses.field(default_factory=list)

    @property
    def code_mod(self) -> bool:
        return bool(self.code_files or self.patch_entries)

    @property
    def prefix_mod(self) -> bool:
        return bool(self.code_mod or any(self.resources.get(k) for k in ("对象", "着色器", "字体", "文本表")))

    @property
    def status(self) -> str:
        if not self.valid:
            return "错误"
        if self.blocked:
            return "内置冲突"
        if self.enabled:
            return "已启用"
        return "已停用"

    def as_dict(self) -> dict[str, Any]:
        return {
            "id": self.mod_id,
            "path": str(self.path),
            "payload_root": str(self.payload_root),
            "title": self.title,
            "version": self.version,
            "author": self.author,
            "kind": self.kind,
            "enabled": self.enabled,
            "valid": self.valid,
            "blocked": self.blocked,
            "errors": list(self.errors),
            "warnings": list(self.warnings),
            "code_files": list(self.code_files),
            "patches": [dataclasses.asdict(p) for p in self.patch_entries],
            "resources": dict(self.resources),
            "compatibility": self.compatibility,
            "requires": list(self.requires),
            "load_after": list(self.load_after),
            "status": self.status,
        }


def inspect_mod(path: Path, enabled: bool = False) -> ModInfo:
    path = Path(path)
    root = _payload_root(path)
    inferred_id = path.name
    manifest: dict[str, Any] = {}
    errors: list[str] = []
    warnings: list[str] = []
    manifest_path = root / "mod.json"
    if manifest_path.is_file():
        parsed, error = _read_json(manifest_path)
        if error:
            errors.append(f"mod.json: {error}")
        elif isinstance(parsed, dict):
            manifest = parsed
        else:
            errors.append("mod.json 必须是对象")

    mod_id = _manifest_value(manifest, "id", "mod_id", default=inferred_id)
    title = _manifest_value(manifest, "name", "title", "display_name", default="")
    if not title:
        heading = _title_from_readme(root, inferred_id)
        match = re.match(r"^(.+?)\s+v?(\d+\.\d+(?:\.\d+)*)(?:\s*[·|—-]\s*(.+))?$", heading)
        if match:
            title = match[3] or match[1]
            manifest.setdefault("version", match[2])
        else:
            title = heading
    version = _manifest_value(manifest, "version", "mod_version", default="未知")
    author = _manifest_value(manifest, "author", "authors", "作者", default="未知")
    details = root / "codepatches" / "mod_info.gml"
    if details.is_file() and "mod_version" not in manifest and not manifest_path.exists():
        v = re.search(r"\bversion\s*:\s*(\d)(\d)(\d)\b", _safe_text(details))
        if v: version = ".".join(v.groups())
    kind = _manifest_value(manifest, "kind", "type", default="")

    code_files: list[str] = []
    codes = root / "codes"
    if codes.is_dir():
        for file in sorted(codes.rglob("*.gml")):
            if file.is_file():
                code_files.append(file.relative_to(root).as_posix())
    patch_entries: list[PatchEntry] = []
    cp = root / "codepatches.json"
    if cp.is_file():
        parsed, error = _read_json(cp)
        if error:
            errors.append(f"codepatches.json: {error}")
        elif not isinstance(parsed, list):
            errors.append("codepatches.json 必须是数组")
        else:
            for index, item in enumerate(parsed):
                if not isinstance(item, dict):
                    warnings.append(f"codepatches.json 第 {index + 1} 项不是对象")
                    continue
                def get_case(*names: str, default: Any = "") -> Any:
                    for name in names:
                        if name in item:
                            return item[name]
                    lower = {str(k).lower(): v for k, v in item.items()}
                    for name in names:
                        if name.lower() in lower:
                            return lower[name.lower()]
                    return default
                entry = str(get_case("Entry", "entry", default="")).strip()
                patch_type = get_case("Type", "type", default=0)
                if type(patch_type) is not int or patch_type not in range(4):
                    errors.append("不支持的补丁类型")
                    continue
                find = str(get_case("Find", "find", default=""))
                external = str(get_case("ExternalFile", "external_file", default=""))
                if not entry:
                    errors.append(f"codepatches.json 第 {index + 1} 项缺少 Entry")
                    continue
                if external:
                    external_path = (root / "codepatches" / external).resolve()
                    if not _within(root, external_path):
                        errors.append(f"ExternalFile 越界: {external}")
                    elif not external_path.is_file():
                        fallback = (root / external).resolve()
                        if _within(root, fallback) and fallback.is_file():
                            external_path = fallback
                        else:
                            errors.append(f"ExternalFile 不存在: {external}")
                replacement = get_case("Value", "value")
                function = str(get_case("Function", "function", default="")).strip()
                on_miss = str(get_case("OnMiss", "onmiss", default="Warn")).strip()
                preserves = bool(find and not external and isinstance(replacement,str)
                                 and replacement.count(find)==1 and
                                 (replacement.startswith(find+"\n") or replacement.endswith("\n"+find)))
                patch_entries.append(PatchEntry(entry, patch_type, find, external, str(cp), preserves, function, on_miss))

    resources: dict[str, int] = {}
    for directory, label, suffixes in (
        ("audios", "音频", {".ogg", ".wav"}),
        ("sprites", "贴图", {".png"}),
        ("fonts", "字体", {".png"}),
        ("shaders", "着色器", set()),
        ("objects", "对象", {".json"}),
        ("excel", "文本表", {".xlsx"}),
        ("raw", "原始资源", set()),
        ("vst_christmas","圣诞资源",set()),
        ("langs", "语言", {".json"}),
    ):
        base = root / directory
        if base.is_dir():
            if directory == "shaders":
                resources[label] = sum(1 for d in base.iterdir() if d.is_dir())
            else:
                resources[label] = sum(
                    1 for file in base.rglob("*")
                    if file.is_file() and (not suffixes or file.suffix.lower() in suffixes)
                )

    has_marker = any((root / marker).exists() for marker in MARKER_NAMES)
    if not has_marker:
        errors.append("没有找到 mod.json、codepatches.json、codes 或资源目录")
    if not code_files and not patch_entries and not any(resources.values()):
        errors.append("没有可加载的代码或资源")
    if not kind:
        kind = "代码" if code_files or patch_entries else "资源"
    blocked = any(token in mod_id.lower() for token in BLOCKED_IDS)
    if blocked:
        warnings.append("与底包内置功能冲突，无法直接安装")
    compatibility = _manifest_value(
        manifest, "game_version", "game_versions", "client_version", "compatibility", default=""
    )
    if isinstance(manifest.get("game_versions"), list):
        compatibility = ", ".join(str(v) for v in manifest["game_versions"])
    requires = _manifest_list(manifest, "requires", "dependencies", "depends")
    load_after = _manifest_list(manifest, "load_after", "after")
    valid = not errors
    return ModInfo(
        mod_id=mod_id,
        path=path,
        payload_root=root,
        title=title,
        version=version,
        author=author,
        kind=kind,
        enabled=enabled,
        valid=valid,
        blocked=blocked,
        errors=errors,
        warnings=warnings,
        code_files=code_files,
        patch_entries=patch_entries,
        resources=resources,
        compatibility=compatibility,
        requires=requires,
        load_after=load_after,
    )


def _is_mod_candidate(path: Path) -> bool:
    if not path.is_dir():
        return False
    root = _payload_root(path)
    return any((root / marker).exists() for marker in MARKER_NAMES)


class ModManager:
    def __init__(
        self,
        *,
        state_path: Optional[Path] = None,
        game_dir: Optional[Path] = None,
        library_dir: Optional[Path] = None,
        cli_path: Optional[Path] = None,
        source_index: Optional[Path] = None,
    ) -> None:
        self.state_path = Path(state_path or state_path_default())
        self.project_root = PROJECT_ROOT
        self.cli_path = Path(cli_path or default_cli_path())
        self.game_dir = Path(game_dir) if game_dir else default_game_dir()
        self.library_dir = Path(library_dir or default_library())
        self.source_index = Path(source_index or default_source_index())
        self.enabled: dict[str, bool] = {}
        self.order: list[str] = []
        self.last_build: dict[str, Any] = {}
        self._load_state()
        if not cli_path and self.cli_path == PROJECT_ROOT / "tools" / "vst_mod_cli.exe" and default_cli_path().name == "vst_mod_cli_pc.exe":
            self.cli_path = default_cli_path()

    def _load_state(self) -> None:
        data, _ = _read_json(self.state_path) if self.state_path.is_file() else (None, "")
        if not isinstance(data, dict):
            return
        for key, attr in (("game_dir", "game_dir"), ("library_dir", "library_dir"), ("cli_path", "cli_path"), ("source_index", "source_index")):
            value = data.get(key)
            if isinstance(value, str) and value:
                setattr(self, attr, Path(value))
        if isinstance(data.get("enabled"), dict):
            self.enabled = {str(k): bool(v) for k, v in data["enabled"].items()}
        if isinstance(data.get("order"), list):
            self.order = [str(x) for x in data["order"]]
        if isinstance(data.get("last_build"), dict):
            self.last_build = data["last_build"]

    def save_state(self) -> None:
        self.state_path.parent.mkdir(parents=True, exist_ok=True)
        payload = {
            "schema": SCHEMA,
            "client_version": CLIENT_VERSION,
            "client_build": CLIENT_BUILD,
            "game_dir": str(self.game_dir),
            "library_dir": str(self.library_dir),
            "cli_path": str(self.cli_path),
            "source_index": str(self.source_index),
            "enabled": self.enabled,
            "order": self.order,
            "last_build": self.last_build,
        }
        temporary = self.state_path.with_suffix(self.state_path.suffix + ".tmp")
        temporary.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
        os.replace(temporary, self.state_path)

    def scan(self) -> list[ModInfo]:
        self.library_dir.mkdir(parents=True, exist_ok=True)
        try:
            candidates = [p for p in self.library_dir.iterdir() if p.is_dir() and _is_mod_candidate(p)]
        except OSError:
            candidates = []
        found: dict[str, ModInfo] = {}
        for path in sorted(candidates, key=lambda p: p.name.lower()):
            info = inspect_mod(path, self.enabled.get(path.name, False))
            # Stable metadata id wins after the initial folder name.  Keep a
            # path-name fallback for duplicate manifests so one cannot replace
            # another in the manager state.
            if info.mod_id in found:
                info.warnings.append("重复 id，已按文件夹名区分")
                info.mod_id = path.name
                while info.mod_id in found:
                    info.mod_id += "_2"
            info.enabled = self.enabled.get(info.mod_id, self.enabled.get(path.name, False))
            found[info.mod_id] = info
            self.enabled.setdefault(info.mod_id, info.enabled)
        ids = list(found)
        ordered = [mod_id for mod_id in self.order if mod_id in found]
        ordered.extend(mod_id for mod_id in ids if mod_id not in ordered)
        self.order = ordered
        return [found[mod_id] for mod_id in ordered]

    def by_id(self, mod_id: str, *, infos=None) -> ModInfo:
        for info in (self.scan() if infos is None else infos):
            if info.mod_id == mod_id:
                return info
        raise KeyError(f"找不到 Mod: {mod_id}")

    def set_enabled(self, mod_id: str, enabled: bool, *, infos=None) -> ModInfo:
        info = self.by_id(mod_id, infos=infos)
        if enabled and (not info.valid or info.blocked):
            reason = "无效" if not info.valid else "与内置功能冲突"
            raise ValueError(f"不能启用 {info.mod_id}：{reason}")
        self.enabled[info.mod_id] = bool(enabled)
        self.save_state()
        return info

    def set_order(self, ids: Iterable[str]) -> list[str]:
        infos = self.scan()
        known = {info.mod_id for info in infos}
        requested = list(dict.fromkeys(str(mod_id) for mod_id in ids))
        unknown = [mod_id for mod_id in requested if mod_id not in known]
        if unknown:
            raise ValueError("未知 Mod: " + ", ".join(unknown))
        result = requested + [info.mod_id for info in infos if info.mod_id not in requested]
        self.order = result
        self.save_state()
        return result

    def disable_all(self, *, infos=None) -> list[str]:
        items = self.scan() if infos is None else infos
        changed = []
        for info in items:
            if self.enabled.get(info.mod_id, False):
                self.enabled[info.mod_id] = False
                info.enabled = False
                changed.append(info.mod_id)
        if changed:
            self.save_state()
        return changed

    def remove_mod(self, mod_id: str, *, infos=None) -> dict[str, Any]:
        info = self.by_id(mod_id, infos=infos)
        target = info.path
        lib_root = self.library_dir.resolve()
        if target.is_symlink() or (hasattr(target, "is_junction") and target.is_junction()):
            raise ValueError("拒绝删除符号链接目录")
        resolved = target.resolve()
        if resolved == lib_root or resolved.parent != lib_root:
            raise ValueError("Mod 目录不在库根目录内，拒绝删除")
        if target.exists():
            shutil.rmtree(target)
        self.enabled.pop(info.mod_id, None)
        self.enabled.pop(target.name, None)
        self.order = [x for x in self.order if x != info.mod_id]
        self.save_state()
        return {"removed": info.mod_id, "title": info.title, "path": str(target)}

    def move(self, mod_id: str, delta: int, *, infos=None) -> list[str]:
        info = self.by_id(mod_id, infos=infos)
        order = list(self.order)
        index = order.index(info.mod_id)
        target = max(0, min(len(order) - 1, index + delta))
        order[index], order[target] = order[target], order[index]
        self.order = order
        self.save_state()
        return order

    def conflicts(self, infos=None) -> list[dict[str, Any]]:
        if infos is None: infos = self.scan()
        enabled = [info for info in infos if info.enabled and info.valid and not info.blocked]
        conflicts: list[dict[str, Any]] = []
        seen: dict[tuple[str, int, str], list[PatchEntry]] = {}
        code_seen: dict[str, list[str]] = {}
        for info in enabled:
            for patch in info.patch_entries:
                if patch.patch_type in (0, 1):
                    seen.setdefault(patch.key, []).append(patch)
            for code in info.code_files:
                code_seen.setdefault(Path(code).name, []).append(info.mod_id)
        for key, entries in seen.items():
            # ``source`` is the mod's codepatches.json.  Its direct parent is
            # the payload root and therefore identifies the owning mod.
            owners = sorted({Path(entry.source).parent.name for entry in entries})
            # Ordered inserts can retain the exact same anchor for the next
            # mod. Still require every operation to match in the native build.
            if len(owners)>1 and all(e.preserves_anchor for e in entries):
                continue
            if len(owners) > 1:
                conflicts.append({"type": "patch", "key": list(key), "mods": owners, "message": f"同一补丁锚点被多个 Mod 修改: {key[0]}"})
        for filename, owners in code_seen.items():
            if len(owners) > 1:
                conflicts.append({"type": "code", "key": filename, "mods": sorted(owners), "message": f"同名代码文件会覆盖: {filename}"})
        return conflicts

    def import_zip(self, archive: Path, *, replace_existing: bool = False) -> list[ModInfo]:
        archive = Path(archive)
        if not archive.is_file():
            raise FileNotFoundError(archive)
        self.library_dir.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="vst-mod-import-", dir=str(self.library_dir.parent)) as temp_name:
            temp = Path(temp_name)
            total = 0
            count = 0
            names = set()
            with zipfile.ZipFile(archive) as zf:
                for item in zf.infolist():
                    if item.is_dir():
                        continue
                    count += 1
                    total += item.file_size
                    if count > MAX_ZIP_FILES:
                        raise ValueError("ZIP 文件数量超过安全上限")
                    if item.file_size > MAX_ZIP_FILE or total > MAX_ZIP_TOTAL:
                        raise ValueError("ZIP 解压大小超过安全上限")
                    name = item.filename.replace("\\", "/")
                    if (not name or name.casefold() in names or item.external_attr >> 28 == 10
                            or any(not part or part in (".","..") or part.rstrip(" .") != part
                                   or ":" in part or Path(part).is_reserved() for part in name.split("/"))):
                        raise ValueError(f"ZIP 路径越界或重名: {item.filename}")
                    names.add(name.casefold())
                    target = (temp / name).resolve()
                    if not _within(temp, target):
                        raise ValueError(f"ZIP 路径越界: {item.filename}")
                    target.parent.mkdir(parents=True, exist_ok=True)
                    with zf.open(item) as source, target.open("wb") as destination:
                        shutil.copyfileobj(source, destination, length=1024 * 1024)
            candidates: list[Path] = []
            for path in sorted(temp.rglob("*")):
                if path.is_dir() and _is_mod_candidate(path):
                    # Ignore a parent package when it only wraps actual mods.
                    children = [child for child in path.iterdir() if child.is_dir() and _is_mod_candidate(child)]
                    if not children:
                        candidates.append(path)
            if not candidates and _is_mod_candidate(temp):
                candidates = [temp]
            if not candidates:
                raise ValueError("ZIP 中没有发现可识别的 Mod 目录")
            import filecmp
            def matches(first, second):
                def files(folder):
                    result = {}
                    for f in folder.rglob("*"):
                        if f.is_symlink() or (hasattr(f,"is_junction") and f.is_junction()):
                            raise ValueError("Mod 目录不允许使用链接")
                        if f.is_file():
                            result[f.relative_to(folder)] = f
                    return result
                left, right = files(first), files(second)
                return left.keys()==right.keys() and all(filecmp.cmp(f, right[k], shallow=False) for k,f in left.items())
            # Numbered distribution folders and stand-alone ZIPs have the
            # same code. Only reuse a folder when every byte matches.
            def identity(name):
                return re.sub(r"^\d+-(?=vst)", "", name.casefold())
            existing_infos = self.scan()
            known = {identity(m.mod_id): m for m in existing_infos}
            installed: list[Path] = []
            pending: list[tuple[Path, Path, Optional[ModInfo]]] = []
            conflicts: list[dict[str, str]] = []
            for source in candidates:
                base_name = source.name if source != temp else archive.stem
                destination = self.library_dir / base_name
                info = inspect_mod(source)
                key = (info.mod_id if (source/"mod.json").is_file() else base_name).casefold()
                key = identity(key)
                existing_mod = known.get(key)
                other = existing_mod.path if existing_mod else destination
                if other in installed or any(other == dest for _, dest, _ in pending):
                    raise ValueError("压缩包内存在重复的 Mod ID")
                if other.exists():
                    if other.is_symlink() or (hasattr(other,"is_junction") and other.is_junction()):
                        raise ValueError("库中已有符号链接同名目录，拒绝覆盖")
                    if matches(source, other):
                        installed.append(other)
                        continue
                    if not replace_existing:
                        conflicts.append({
                            "id": existing_mod.mod_id if existing_mod else other.name,
                            "title": existing_mod.title if existing_mod else other.name,
                            "old_version": existing_mod.version if existing_mod else "未知",
                            "new_version": info.version,
                        })
                        continue
                    # Replace existing mod folder in-place (preserving path and state)
                    pending.append((source, other, existing_mod))
                    installed.append(other)
                    continue
                known[key] = info
                pending.append((source, destination, None))
                installed.append(destination)
            if conflicts:
                labels = "、".join(c["title"] for c in conflicts[:6])
                raise DuplicateModError(
                    f"库中已有不同内容的同名 Mod（{labels}），请确认覆盖更新或先移出旧版本",
                    conflicts,
                )
            replaced_backups: list[tuple[Path, Path]] = []
            moved_new: list[Path] = []
            try:
                for idx, (source, destination, old_mod) in enumerate(pending):
                    if destination.parent.resolve() != self.library_dir.resolve() or destination.name in ("", ".", ".."):
                        raise ValueError("无效的 Mod 目录")
                    if destination.exists():
                        stash = temp / f"_backup_{idx}"
                        destination.rename(stash)
                        replaced_backups.append((stash, destination))
                    source.rename(destination)
                    moved_new.append(destination)
            except BaseException:
                for dest in reversed(moved_new):
                    if dest.exists():
                        shutil.rmtree(dest, ignore_errors=True)
                for stash, dest in reversed(replaced_backups):
                    if stash.exists() and not dest.exists():
                        try:
                            stash.rename(dest)
                        except OSError:
                            pass
                raise
        by_path = {m.path: m for m in self.scan()}
        if pending and len(installed)>1 and all(re.match(r"^\d+-VST",f.name,re.I) for f in candidates):
            group = [by_path[path].mod_id for path in installed]
            # Preserve the positions of unrelated mods and the package order.
            ids=iter(group)
            self.order=[next(ids) if key in group else key for key in self.order]
        self.save_state()
        return [by_path[path] for path in installed]

    @property
    def data_win(self) -> Path:
        return self.game_dir / "data.win"

    @property
    def backup_data_win(self) -> Path:
        return self.game_dir / "data.win.vstmod.original"

    def _enabled_code_mods(self) -> list[ModInfo]:
        by_id = {info.mod_id: info for info in self.scan()}
        return [by_id[mod_id] for mod_id in self.order if mod_id in by_id and by_id[mod_id].enabled and by_id[mod_id].code_mod and by_id[mod_id].valid and not by_id[mod_id].blocked]

    def dry_run_build(self) -> dict[str, Any]:
        from pc_install import preflight
        return preflight(self)

    @staticmethod
    def _form_ok(path: Path) -> bool:
        try:
            with path.open("rb") as stream:
                head = stream.read(8)
                if len(head) < 8 or head[:4] != b"FORM":
                    return False
                declared = int.from_bytes(head[4:8], "little")
                size = path.stat().st_size
                return declared == size - 8 and size >= 16
        except OSError:
            return False

    def build(self, *, dry_run: bool = False, use_legacy_base: bool = False) -> dict[str, Any]:
        from pc_install import install
        if dry_run:
            return self.dry_run_build()
        return install(self, use_legacy_base=use_legacy_base)

    def restore_stock(self) -> dict[str, Any]:
        from pc_install import restore
        return restore(self)

    def verify(self) -> dict[str, Any]:
        from pc_install import audit_data_win
        return audit_data_win(self, full=True)

    def audit(self, *, full: bool = True) -> dict[str, Any]:
        from pc_install import audit_data_win
        return audit_data_win(self, full=full)

    def confirm_baseline(self) -> dict[str, Any]:
        from pc_install import confirm_baseline
        return confirm_baseline(self)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    try:
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
    except OSError:
        return ""
    return digest.hexdigest()


def _json_print(value: Any) -> None:
    print(json.dumps(value, ensure_ascii=False, indent=2, default=str))


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="vivid/stasis 独立 Mod 管理器")
    parser.add_argument("--state", type=Path, default=state_path_default())
    parser.add_argument("--game-dir", type=Path)
    parser.add_argument("--mods", dest="library_dir", type=Path)
    parser.add_argument("--cli", dest="cli_path", type=Path)
    parser.add_argument("--src", dest="source_index", type=Path)
    parser.add_argument("--json", action="store_true", help="以 JSON 输出")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("scan", help="扫描 Mod")
    sub.add_parser("status", help="显示构建前检查")
    sub.add_parser("conflicts", help="检测启用 Mod 冲突")
    sub.add_parser("verify", help="验证当前 data.win")
    sub.add_parser("audit", help="只读审计 data.win 状态")
    sub.add_parser("confirm-baseline", help="明确确认当前 data.win 是干净底包")
    enable = sub.add_parser("enable", help="启用 Mod"); enable.add_argument("id")
    disable = sub.add_parser("disable", help="停用 Mod"); disable.add_argument("id")
    order = sub.add_parser("order", help="设置加载顺序"); order.add_argument("ids", nargs="+")
    move = sub.add_parser("move", help="移动加载顺序"); move.add_argument("id"); move.add_argument("direction", choices=("up", "down"))
    imp = sub.add_parser("import", help="导入 ZIP Mod"); imp.add_argument("zip_path", type=Path); imp.add_argument("--replace", action="store_true", help="覆盖同名旧版本 Mod")
    rem = sub.add_parser("remove", help="从库中移除 Mod"); rem.add_argument("id")
    build = sub.add_parser("build", help="构建并应用到 data.win"); build.add_argument("--dry-run", action="store_true")
    sub.add_parser("restore", help="从原版备份恢复 data.win")
    return parser


def cli_main(argv: Optional[list[str]] = None) -> int:
    parser = build_parser()
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    # Accept the convenient ``scan --json`` form as well as argparse's usual
    # ``--json scan`` form.  The GUI and shell users tend to put output flags
    # after the subcommand.
    if "--json" in raw_argv and raw_argv.index("--json") > 0:
        raw_argv.remove("--json")
        raw_argv.insert(0, "--json")
    args = parser.parse_args(raw_argv)
    manager = ModManager(state_path=args.state, game_dir=args.game_dir, library_dir=args.library_dir, cli_path=args.cli_path, source_index=args.source_index)
    try:
        if args.command == "scan":
            result: Any = [info.as_dict() for info in manager.scan()]
        elif args.command == "status":
            result = manager.dry_run_build()
        elif args.command == "conflicts":
            result = manager.conflicts()
        elif args.command == "verify":
            result = manager.verify()
        elif args.command == "audit":
            result = manager.audit(full=True)
        elif args.command == "confirm-baseline":
            result = manager.confirm_baseline()
        elif args.command == "enable":
            result = manager.set_enabled(args.id, True).as_dict()
        elif args.command == "disable":
            result = manager.set_enabled(args.id, False).as_dict()
        elif args.command == "order":
            result = manager.set_order(args.ids)
        elif args.command == "move":
            result = manager.move(args.id, -1 if args.direction == "up" else 1)
        elif args.command == "import":
            result = [info.as_dict() for info in manager.import_zip(args.zip_path, replace_existing=args.replace)]
        elif args.command == "remove":
            result = manager.remove_mod(args.id)
        elif args.command == "build":
            result = manager.build(dry_run=args.dry_run)
        elif args.command == "restore":
            result = manager.restore_stock()
        else:
            parser.error("未知命令")
            return 2
    except Exception as exc:
        if args.json:
            _json_print({"ok": False, "error": str(exc)})
        else:
            print(f"错误: {exc}", file=sys.stderr)
        return 1
    if args.json:
        _json_print(result)
    elif isinstance(result, list):
        for item in result:
            if isinstance(item, dict):
                print(f"{item.get('id', item.get('type', ''))}  {item.get('status', item.get('message', ''))}")
            else:
                print(item)
    elif isinstance(result, dict):
        for key, value in result.items():
            if key in {"output", "command", "conflicts"}:
                continue
            print(f"{key}: {value}")
    else:
        print(result)
    return 0


if __name__ == "__main__":
    raise SystemExit(cli_main())
