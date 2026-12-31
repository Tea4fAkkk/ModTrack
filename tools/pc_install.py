"""Local PC installer. A short-lived Rust process handles the media tail.
Compile only a bounded VM17 prefix. Never feed desktop patches mobile sources.
"""
from pathlib import Path
from contextlib import contextmanager
import sys
import pc_assets as assets
import ctypes, hashlib, json, os, re, shutil, struct, subprocess, tempfile, time, zipfile

TOOLS = Path(__file__).resolve().parent
FORM = TOOLS / "vst_pc_form.exe"
SOURCES = TOOLS / "pc_sources.zip" if getattr(sys,"frozen",False) else TOOLS.parents[1] / "en_gml"
# The supplied PC dump and matching pre-panel 6.2.2.2 baseline. No automatic
# fallback to a different set of scripts if Steam or another loader changes it.
# These are compiler-prefix profiles, not file sizes.  A prefix profile is
# used only after the complete file has passed the local baseline check.
PC_BASES = {"554e1501c130be7ed1e4d61390c6c3e9c31633ec856fbdecb5e56fa7cfa006da"}
# Keep exact known clean files as optional profiles.  Other Steam builds are
# deliberately reported as unknown until the user confirms a clean baseline.
KNOWN_BASE_SHA256 = {
    "0e7c387bdeb31429e9f06afd64b1eb9be3d5afbc706d3f6f318150a7aa97f06c":
        {"id": "pc-6.2.2.2-known", "label": "已知的 6.2.2.2 PC 干净底包"},
}
EXTERNAL_MARKERS = (
    "data.win.bak", "data.win.backup", "data.win.orig", "data.win.original",
    "data.win.vanilla", "data.win.modded", "modloader", "bepinex", "plugins",
)
_HASH_CACHE = {}
_LOADED_CACHE_FILES = set()
HASH_CACHE_LIMIT = 32
QUICK_FULL_LIMIT = 64 << 20
QUICK_HEAD_DEFAULT = 24 << 20
QUICK_SAMPLE_WINDOWS = 64
QUICK_WINDOW_SIZE = 64 << 10
WORD_TOKEN = re.compile(rb"[A-Za-z_][A-Za-z0-9_]{5,}")
COMMON_CODE_TOKENS = {
    "device_mouse_check_button_released", "device_mouse_check_button_pressed",
    "mouse_check_button_pressed", "mouse_check_button_released",
    "draw_text_transformed_color", "program_directory", "show_debug_message",
}
SIGNATURE_PREFIXES = {
    "vstcrossplay": ("vstm", "vst_net_", "vst_account_", "vst_online_"),
    "vstcustomsongs": ("custom_episode", "customchart", "vst_net_song_", "vst_seek_"),
    "vstpractice": ("vstp_", "vst_pr_", "vst_practice_"),
    "vstprofilestudio": ("vsps_", "vstprofilestudio", "vstimagepicker"),
    "vstrandomcourse": ("vsrc_", "vstrandomcourse"),
    "vstsettingspanel": ("vsopt_", "vstsettingspanel"),
    "vstsongpanel": ("vssong_", "vstsongpanel"),
}
# Read-only names, independent of the installed library. No payload is needed
# to identify distinctive new function entries in a third-party installation.
AUDIT_NAMES = {
    "VSTCrossplay": ("vstm_sync_missing_commit_acks", "vstm_reuse_ui_room_block_list", "vst_cp_online_accept_message"),
    "VSTGaugeFramework": ("vst_gauge_is_enabled", "vst_gauge_register", "vst_gauge_begin"),
    "VSTPractice": ("vst_practice_sync_draw_cursor", "vst_practice_sync_song_start", "vst_practice_ensure_density"),
    "VSTPixelWalk": ("vst_px_tile_entity_blocked", "vst_px_sync_tiles", "vst_px_can_stand"),
    "VSTFlowMap": ("vsfm_flow_target", "vsfm_flow_input", "vsfm_flow_card"),
    "VSTProfileStudio": ("vsps_portrait_draw", "vsps_image_scale", "vsps_edit_image"),
    "VSTSettingsPanel": ("vsopt_keyboard_close", "vsopt_layout_buttons", "vsopt_settings_input"),
    "VSTSongPanel": ("vssong_keyboard_close", "vssong_layout_buttons", "vssong_layout_switch"),
    "VSTRandomCourse": ("vsrc_course_position", "vsrc_course_assign", "vsrc_picker_choose"),
}
LIMIT = 128 << 20
CREATE = getattr(subprocess, "CREATE_NO_WINDOW", 0)
ENTRY = re.compile(r"gml_(?:GlobalScript|Object|Script|Room|RoomCC|RoomCreationCode|Timeline)_[a-zA-Z0-9_]+")
TOKEN = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\bgml_Script_(?=\w+)|@@array_get@@|\bc_white\b|\bfa_right\b|\bbuffer_(?:u8|s8|u16|s16|u32|s32|f16|f32|f64|bool|string|u64|text)\b''', re.S)
BUFFER_CONSTS = {
    "buffer_u8": "1", "buffer_s8": "2", "buffer_u16": "3", "buffer_s16": "4",
    "buffer_u32": "5", "buffer_s32": "6", "buffer_f16": "7", "buffer_f32": "8",
    "buffer_f64": "9", "buffer_bool": "10", "buffer_string": "11", "buffer_u64": "12", "buffer_text": "13",
}
EVENT_TYPE_MAP = {
    "Create": 0, "Destroy": 1, "Alarm": 2, "Step": 3, "Collision": 4,
    "Keyboard": 5, "Mouse": 6, "Other": 7, "Draw": 8, "KeyPress": 9,
    "KeyRelease": 10, "Trigger": 11, "CleanUp": 12, "Gesture": 13, "PreCreate": 14,
}

def run(cmd, cwd=None):
    result = subprocess.run(cmd, cwd=cwd, creationflags=CREATE, capture_output=True,
                            encoding="utf-8", errors="replace", timeout=240)
    log = (result.stdout + result.stderr).strip()
    if result.returncode:
        raise ValueError("构建失败，游戏文件未替换。 " + log[-1000:])
    return log

def stamp(path):
    s = path.stat()
    return [s.st_size, s.st_mtime_ns, s.st_ino]

def hash_cache_path(m):
    state = getattr(m, "state_path", None)
    if state:
        return Path(state).parent / "hash_cache.json"
    return None

def record_hash_cache(path, digest, file_stamp=None):
    if not digest:
        return
    p = Path(path)
    st = tuple(file_stamp) if file_stamp is not None else tuple(stamp(p))
    key = (str(p.resolve()), st)
    _HASH_CACHE[key] = digest
    while len(_HASH_CACHE) > HASH_CACHE_LIMIT:
        _HASH_CACHE.pop(next(iter(_HASH_CACHE)))

def load_hash_cache(m_or_path):
    cache_file = m_or_path if isinstance(m_or_path, (str, Path)) else hash_cache_path(m_or_path)
    if not cache_file:
        return
    cache_file = Path(cache_file)
    resolved = str(cache_file.resolve())
    if resolved in _LOADED_CACHE_FILES or not cache_file.is_file():
        return
    _LOADED_CACHE_FILES.add(resolved)
    try:
        data = json.loads(cache_file.read_text("utf-8"))
        entries = data.get("entries", []) if isinstance(data, dict) else []
        for item in entries:
            if (isinstance(item, dict) and isinstance(item.get("path"), str)
                    and isinstance(item.get("stamp"), list) and len(item["stamp"]) == 3
                    and isinstance(item.get("sha256"), str)
                    and re.fullmatch(r"[0-9a-f]{64}", item["sha256"])):
                key = (item["path"], tuple(item["stamp"]))
                _HASH_CACHE.setdefault(key, item["sha256"])
        while len(_HASH_CACHE) > HASH_CACHE_LIMIT:
            _HASH_CACHE.pop(next(iter(_HASH_CACHE)))
    except (OSError, ValueError, json.JSONDecodeError):
        pass

def save_hash_cache(m_or_path):
    cache_file = m_or_path if isinstance(m_or_path, (str, Path)) else hash_cache_path(m_or_path)
    if not cache_file:
        return
    cache_file = Path(cache_file)
    try:
        cache_file.parent.mkdir(parents=True, exist_ok=True)
        entries = [
            {"path": p, "stamp": list(st), "sha256": digest}
            for (p, st), digest in list(_HASH_CACHE.items())[-HASH_CACHE_LIMIT:]
        ]
        payload = {"schema": 1, "entries": entries}
        tmp = cache_file.with_suffix(cache_file.suffix + ".tmp")
        tmp.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
        os.replace(tmp, cache_file)
        _LOADED_CACHE_FILES.add(str(cache_file.resolve()))
    except OSError:
        pass

def quick_fingerprint(path, *, capacity=0):
    """Fast structural + prefix + tail-sampled SHA-256 (~30-45 MiB read on 2.6 GiB data.win).
    For files <= 64 MiB, hashes the entire file. Used for sub-second delta verification;
    full SHA-256 is still computed for first install, restore, manual audit, and background backfill.
    """
    path = Path(path)
    st = stamp(path)
    size = st[0]
    digest = hashlib.sha256()
    digest.update(struct.pack("<Q", size))
    with path.open("rb") as f:
        if size <= QUICK_FULL_LIMIT:
            for block in iter(lambda: f.read(4 * 1024 * 1024), b""):
                digest.update(block)
        else:
            head_len = min(size, max(QUICK_HEAD_DEFAULT, int(capacity or 0)))
            head_len = min(head_len, LIMIT)
            rem = head_len
            while rem > 0:
                chunk = f.read(min(rem, 4 * 1024 * 1024))
                if not chunk:
                    raise ValueError("读取 data.win 头部失败")
                digest.update(chunk)
                rem -= len(chunk)
            if capacity and capacity + 12 <= size:
                pos = int(capacity)
                for expected_tag in (b"TXTR", b"AUDO"):
                    if pos + 12 > size:
                        break
                    f.seek(pos)
                    hdr = f.read(12)
                    if len(hdr) < 12 or hdr[:4] != expected_tag:
                        break
                    chunk_len = struct.unpack_from("<I", hdr, 4)[0]
                    count = struct.unpack_from("<I", hdr, 8)[0]
                    if count <= 100000:
                        table_size = min(size - pos, 12 + count * (32 if expected_tag == b"TXTR" else 4))
                        f.seek(pos)
                        digest.update(f.read(table_size))
                    pos += 8 + chunk_len
            tail_start = head_len
            tail_end = max(tail_start, size - (1 << 20))
            span = max(0, tail_end - tail_start)
            if span > 0:
                step = max(QUICK_WINDOW_SIZE, span // QUICK_SAMPLE_WINDOWS)
                for i in range(QUICK_SAMPLE_WINDOWS):
                    off = tail_start + i * step
                    if off >= tail_end:
                        break
                    f.seek(off)
                    digest.update(f.read(min(QUICK_WINDOW_SIZE, tail_end - off)))
            f.seek(max(0, size - (1 << 20)))
            digest.update(f.read(1 << 20))
    if stamp(path) != st:
        raise ValueError("快速校验期间文件已改变，请刷新后重试")
    return digest.hexdigest()

def backfill_receipt_hash(m, full_sha256, expected_stamp):
    """Safely backfill full active_sha256 into receipt after a fast delta install."""
    if not full_sha256:
        return False
    rec_path = receipt(m)
    if not rec_path.is_file():
        return False
    import msvcrt
    lock_path = m.game_dir / "data.win.vstmod.lock"
    try:
        with lock_path.open("a+b") as lock:
            try:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError:
                return False
            try:
                if not m.data_win.is_file() or stamp(m.data_win) != list(expected_stamp):
                    return False
                rec = json.loads(rec_path.read_text("utf-8"))
                if not isinstance(rec, dict) or rec.get("active") != list(expected_stamp):
                    return False
                if rec.get("active_sha256"):
                    return False
                qhash = rec.get("active_quick_sha256")
                if qhash and quick_fingerprint(m.data_win, capacity=rec.get("capacity", 0)) != qhash:
                    return False
                rec["active_sha256"] = full_sha256
                tmp = rec_path.with_suffix(rec_path.suffix + ".backfill")
                tmp.write_text(json.dumps(rec, ensure_ascii=False), encoding="utf-8")
                os.replace(tmp, rec_path)
                save_hash_cache(m)
                return True
            finally:
                msvcrt.locking(lock.fileno(), msvcrt.LK_UNLCK, 1)
    except (OSError, ValueError, json.JSONDecodeError):
        return False

def sha256_file(path, *, use_cache=True):
    """Hash a file once per unchanged stamp.  Full hashes are only requested
    for install/audit, never for the normal ModTrack row refresh."""
    path = Path(path)
    key = (str(path.resolve()), tuple(stamp(path)))
    if use_cache and key in _HASH_CACHE:
        return _HASH_CACHE[key]
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(8 * 1024 * 1024), b""):
            digest.update(block)
    value = digest.hexdigest()
    if tuple(stamp(path)) != key[1]:
        raise ValueError("校验期间文件已改变，请刷新后重试")
    # Fresh audits refresh the same small cache.  Normal UI checks can then
    # reuse the result without hashing the multi-gigabyte file again.
    _HASH_CACHE[key] = value
    # Bound the process cache so repeatedly selecting game folders does not
    # turn the manager into another memory-heavy tool.
    while len(_HASH_CACHE) > HASH_CACHE_LIMIT:
        _HASH_CACHE.pop(next(iter(_HASH_CACHE)))
    return value

def form_header(path):
    """Cheap FORM sanity check.  It intentionally does not claim a file is a
    clean game, only that it has a plausible GameMaker container header."""
    try:
        size = Path(path).stat().st_size
        with Path(path).open("rb") as stream:
            head = stream.read(8)
        if len(head) != 8 or head[:4] != b"FORM":
            return False
        declared = int.from_bytes(head[4:8], "little")
        return declared > 0 and declared <= size - 8
    except (OSError, ValueError):
        return False

def read_game_version(game_dir):
    """Read vivid/stasis's local `ver` file (e.g. '6.2.2.2 [F3D3B703]') if present."""
    if not game_dir:
        return ""
    try:
        p = Path(game_dir) / "ver"
        if not p.is_file() or p.stat().st_size > 4096:
            return ""
        for line in p.read_text("utf-8", errors="replace").splitlines():
            s = line.strip()
            if s:
                return s[:64]
    except OSError:
        pass
    return ""

def inspect_data_win(path, *, full=False, fresh=True, game_dir=None, receipt_path=None,
                     backup_path=None):
    """Return a conservative state for a user's data.win.

    `unknown_baseline` is intentional.  A different Steam build can be a
    perfectly good clean file while still being impossible to prove clean from
    a fixed size or timestamp.  Only exact known hashes, a matching ModTrack
    receipt, or a user-confirmed per-install baseline are trusted.
    """
    path = Path(path)
    gdir = Path(game_dir) if game_dir is not None else path.parent
    info = {"path": str(path), "exists": path.is_file(), "status": "missing",
            "form_ok": False, "size": 0, "stamp": None, "full_sha256": "",
            "game_version": read_game_version(gdir),
            "known_profile": None, "external_markers": [], "reason": "未找到 data.win"}
    if not path.is_file():
        return info
    info["stamp"] = stamp(path)
    info["size"] = info["stamp"][0]
    info["form_ok"] = form_header(path)
    if not info["form_ok"]:
        info.update(status="invalid", reason="data.win 不是有效的 FORM 文件")
        return info
    info["status"] = "unknown_baseline"
    info["reason"] = "文件有效，但无法证明它是干净底包"
    if game_dir is None:
        game_dir = path.parent
    markers = [name for name in EXTERNAL_MARKERS if (Path(game_dir) / name).exists()]
    info["external_markers"] = markers
    cache_key = (str(path.resolve()), tuple(info["stamp"]))
    cached_hash = _HASH_CACHE.get(cache_key)
    if full or cached_hash:
        info["full_sha256"] = sha256_file(path, use_cache=not fresh) if full else cached_hash
        profile = KNOWN_BASE_SHA256.get(info["full_sha256"])
        if profile:
            info["known_profile"] = profile
            info.update(status="known_clean", reason=profile["label"])
    user_baseline = None
    baseline_path = Path(game_dir) / "data.win.vstmod.baseline.json"
    try:
        if baseline_path.is_file():
            user_baseline = json.loads(baseline_path.read_text("utf-8"))
    except (OSError, ValueError, json.JSONDecodeError):
        user_baseline = None
    rec = None
    try:
        if receipt_path and Path(receipt_path).is_file():
            rec = json.loads(Path(receipt_path).read_text("utf-8"))
    except (OSError, ValueError, json.JSONDecodeError):
        rec = None
    if rec:
        expected = rec.get("active_sha256")
        expected_quick = rec.get("active_quick_sha256")
        backup_missing_or_changed = bool(
            backup_path is not None and (
                not Path(backup_path).is_file()
                or not rec.get("original")
                or rec.get("original") != stamp(Path(backup_path))
            )
        )
        if backup_missing_or_changed:
            info["stale_receipt"] = True
            if info.get("full_sha256") in KNOWN_BASE_SHA256:
                info["known_clean_current"] = True
            info.update(status="external_modified", reason="安装前备份（data.win.vstmod.original）丢失或已被修改；若确认当前 data.win 干净，可点“确认干净底包”清理旧记录")
        elif expected and rec.get("active") == info["stamp"] and expected == info["full_sha256"]:
            info.update(status="own_install", reason="当前文件与 ModTrack 安装记录一致")
        elif rec.get("active") == info["stamp"] and not expected and expected_quick:
            info.update(status="own_install", reason="当前文件与 ModTrack 快速指纹一致")
        elif rec.get("active") == info["stamp"] and not expected:
            info.update(status="own_install", reason="已登记，安装时会补做内容校验")
        elif rec.get("active") != info["stamp"] or (expected and info["full_sha256"] and expected != info["full_sha256"]):
            info["stale_receipt"] = True
            if info.get("full_sha256") in KNOWN_BASE_SHA256:
                info["known_clean_current"] = True
                info.update(status="external_modified", reason="检测到当前 data.win 已在外部恢复为干净原版（残留旧安装记录），请点“确认干净底包”清理旧记录")
            else:
                info.update(status="external_modified", reason="已登记的 data.win 内容或文件状态发生变化；若确认当前文件干净，可点“确认干净底包”重置旧记录")
        elif expected:
            info.update(status="checking", reason="正在核对已安装文件")
    else:
        if (full or cached_hash) and isinstance(user_baseline, dict) and user_baseline.get("sha256") == info.get("full_sha256"):
            info["known_profile"] = {"id": "user-confirmed", "label": "用户确认的干净底包"}
            info.update(status="known_clean", reason="用户已确认这是干净底包")
        elif (full or cached_hash) and isinstance(user_baseline, dict) and user_baseline.get("sha256"):
            info.update(status="external_modified", reason="已确认的底包内容发生变化（可能是 Steam 更新或外部 Mod 改动）")
        elif markers:
            info.update(status="external_modified", reason="发现疑似其他 Mod 管理器留下的文件或目录")
        elif not full and not cached_hash:
            info.update(status="checking", reason="正在后台核对 data.win 指纹")
        elif info["status"] == "unknown_baseline":
            info["reason"] = "文件有效，但无法证明它是干净底包。可能来自其他版本或 Mod 管理器"
    if backup_path and Path(backup_path).is_file() and not rec:
        info["backup_present"] = True
        info["orphan_backup"] = True
        if info["status"] == "unknown_baseline":
            info["reason"] += "，同时存在未登记的 backup 文件"
    return info

def audit_data_win(m, *, full=True):
    """Read-only audit suitable for saving as a support report."""
    path = m.data_win
    info = inspect_data_win(path, full=full, fresh=full, game_dir=m.game_dir,
                            receipt_path=receipt(m), backup_path=m.backup_data_win)
    info["game_dir"] = str(m.game_dir)
    info["receipt"] = str(receipt(m))
    info["receipt_present"] = receipt(m).is_file()
    if info["receipt_present"]:
        try:
            receipt_data = json.loads(receipt(m).read_text("utf-8"))
            info["receipt_mods"] = list(receipt_data.get("mods", [])) if isinstance(receipt_data, dict) else []
        except (OSError, ValueError, json.JSONDecodeError):
            info["receipt_mods"] = []
    else:
        info["receipt_mods"] = []
    info["backup"] = str(m.backup_data_win)
    info["backup_present"] = m.backup_data_win.is_file()
    if m.backup_data_win.is_file():
        own_hash = sha256_file(m.backup_data_win, use_cache=False) if full else ""
        info["own_backup"] = {"path": str(m.backup_data_win), "size": m.backup_data_win.stat().st_size,
                              "sha256": own_hash, "form_ok": form_header(m.backup_data_win),
                              "known_clean": own_hash in KNOWN_BASE_SHA256}
    baseline_path = m.game_dir / "data.win.vstmod.baseline.json"
    info["baseline"] = str(baseline_path)
    info["baseline_present"] = baseline_path.is_file()
    if m.game_dir.joinpath("backup", "data.win").is_file():
        legacy = m.game_dir / "backup" / "data.win"
        legacy_hash = sha256_file(legacy, use_cache=False) if full else ""
        info["legacy_backup"] = {"path": str(legacy), "size": legacy.stat().st_size,
                                  "sha256": legacy_hash,
                                  "form_ok": form_header(legacy),
                                  "known_clean": legacy_hash in KNOWN_BASE_SHA256}
    if full:
        save_hash_cache(m)
        try:
            info["mod_detection"] = detect_known_mods(m, audit=info)
        except Exception as exc:
            # Auditing must remain read-only and useful even if a source index
            # is incomplete.  The error is reported instead of blocking the
            # caller or pretending that no external changes exist.
            info["mod_detection"] = {"available": False, "error": str(exc),
                                      "confirmed": [], "suspected": [],
                                      "unknown_changed_entries": []}
    return info

def _mod_tokens(info):
    """Extract stable identifier tokens from a Mod payload, avoiding source
    formatting.  Only the resulting identifiers are searched in compiled
    prefix bytes, never arbitrary source snippets."""
    values = set()
    root = getattr(info, "payload_root", None)
    if not root or not Path(root).is_dir():
        return values
    for path in Path(root).rglob("*"):
        if not path.is_file() or path.suffix.lower() not in (".gml", ".json", ".txt"):
            continue
        try:
            values.update(x.decode("ascii", "ignore") for x in WORD_TOKEN.findall(path.read_bytes()))
        except OSError:
            continue
    return {x for x in values if x not in COMMON_CODE_TOKENS}

def _code_targets(info):
    targets = {Path(x).stem for x in getattr(info, "code_files", ())}
    targets.update(getattr(x, "entry", "") for x in getattr(info, "patch_entries", ()))
    return {x for x in targets if x}

def _prefix_tokens(path):
    raw = Path(path).read_bytes()
    return {x.decode("ascii", "ignore") for x in WORD_TOKEN.findall(raw)}

def _changed_code_entries(before, after):
    old = code_map(Path(before)); new = code_map(Path(after))
    changed = set()
    with Path(before).open("rb") as a, Path(after).open("rb") as b:
        for name in set(old) & set(new):
            if old[name][1] != new[name][1]:
                changed.add(name)
                continue
            a.seek(old[name][0]); b.seek(new[name][0])
            if a.read(old[name][1]) != b.read(new[name][1]):
                changed.add(name)
    added = new.keys() - old.keys()
    return changed | added, added

def _identity(name):
    return re.sub(r"[^a-z0-9]", "", re.sub(r"^\d+[-_ ]+", "", name.lower()))

def _signature_matches(new_entries, already_listed):
    seen = {_identity(name) for name in already_listed}
    for name, functions in AUDIT_NAMES.items():
        if _identity(name) in seen:
            continue
        hits = ["gml_Script_"+f for f in functions if "gml_Script_"+f in new_entries]
        if len(hits) >= 2:
            yield {"id": name, "title": name, "evidence": {"new_functions": hits}}

def detect_known_mods(m, infos=None, *, audit=None):
    """Best-effort inventory for files that were installed without a receipt.

    A known clean prefix is required.  Matching is based on changed compiled
    code entries plus stable Mod-specific identifiers.  Results are reported as
    suspected until a ModTrack receipt confirms the exact install order.  This
    avoids claiming that a third-party manager's arbitrary binary edit is a
    cryptographically proven Mod identity.
    """
    if infos is None:
        infos = m.scan()
    rec_path = receipt(m)
    rec = None
    if rec_path.is_file():
        try: rec = json.loads(rec_path.read_text("utf-8"))
        except (OSError, ValueError, json.JSONDecodeError): rec = None
    confirmed = []
    if isinstance(rec, dict) and m.data_win.is_file() and rec.get("active") == stamp(m.data_win):
        if rec.get("active_sha256"):
            digest = audit["full_sha256"] if audit else sha256_file(m.data_win, use_cache=False)
            if rec["active_sha256"] == digest:
                confirmed = list(rec.get("mods", []))
        elif rec.get("active_quick_sha256"):
            if quick_fingerprint(m.data_win, capacity=rec.get("capacity", 0)) == rec["active_quick_sha256"]:
                confirmed = list(rec.get("mods", []))
    baseline_meta = None
    baseline_path = m.game_dir / "data.win.vstmod.baseline.json"
    try:
        if baseline_path.is_file():
            baseline_meta = json.loads(baseline_path.read_text("utf-8"))
    except (OSError, ValueError, json.JSONDecodeError):
        baseline_meta = None
    user_confirmed_sha = baseline_meta.get("sha256") if isinstance(baseline_meta, dict) else None
    rec_orig_sha = rec.get("original_sha256") if isinstance(rec, dict) else None

    def _trusted_base_file():
        # Check ModTrack's own pristine backup first, then legacy backup\data.win.
        candidates = []
        if m.backup_data_win.is_file():
            own_h = (audit.get("own_backup", {}).get("sha256") if isinstance(audit, dict) else None) or sha256_file(m.backup_data_win, use_cache=False)
            candidates.append((m.backup_data_win, own_h, True))
        legacy_path = m.game_dir / "backup" / "data.win"
        if legacy_path.is_file():
            leg_h = (audit.get("legacy_backup", {}).get("sha256") if isinstance(audit, dict) else None) or sha256_file(legacy_path, use_cache=False)
            candidates.append((legacy_path, leg_h, False))
        for cand, h, is_own in candidates:
            if not form_header(cand):
                continue
            if h in KNOWN_BASE_SHA256 or (user_confirmed_sha and h == user_confirmed_sha) or (is_own and rec_orig_sha and h == rec_orig_sha):
                return cand
        return None

    if not m.data_win.is_file() or not form_header(m.data_win):
        return {"available": False, "reason": "缺少有效的 data.win",
                "confirmed": confirmed, "suspected": [], "unknown_changed_entries": []}
    baseline_file = _trusted_base_file()
    if baseline_file is None:
        reason = "backup data.win 未匹配已知或用户确认的干净基线" if (m.backup_data_win.is_file() or (m.game_dir / "backup" / "data.win").is_file()) else "缺少可验证的干净 data.win 基线"
        return {"available": False, "reason": reason,
                "confirmed": confirmed, "suspected": [], "unknown_changed_entries": []}
    # Keep temporary split prefixes on the game volume, never on C: TEMP.
    temp_root = m.game_dir if m.game_dir.is_dir() else Path(tempfile.gettempdir())
    with tempfile.TemporaryDirectory(dir=temp_root, prefix=".vst-audit-") as td:
        td = Path(td); old_prefix = td / "old.prefix.win"; new_prefix = td / "new.prefix.win"
        run([FORM, "split", baseline_file, old_prefix]); run([FORM, "split", m.data_win, new_prefix])
        old_tokens = _prefix_tokens(old_prefix); new_tokens = _prefix_tokens(new_prefix)
        changed_tokens = new_tokens - old_tokens
        changed_entries, added_entries = _changed_code_entries(old_prefix, new_prefix)
    suspected = []
    all_claimed = set()
    known_ids = {_identity(x) for x in confirmed}
    for info in infos:
        mod_id = str(getattr(info, "mod_id", ""))
        key = _identity(mod_id)
        if not key or key in known_ids:
            continue
        patterns = SIGNATURE_PREFIXES.get(key, (key,))
        tokens = _mod_tokens(info)
        hits = sorted(x for x in tokens if x in changed_tokens and
                      any(x.lower().startswith(p) for p in patterns))
        targets = _code_targets(info)
        touched = sorted(targets & changed_entries)
        coverage = len(touched) / len(targets) if targets else 0.0
        # A single shared target is weak evidence.  Multiple Mod-specific
        # identifiers or broad target coverage is enough for a useful suspect.
        if len(hits) >= 2 or (hits and coverage >= 0.5) or (coverage >= 0.8 and len(targets) >= 4):
            confidence = min(0.99, 0.35 + 0.08 * len(hits) + 0.45 * coverage)
            suspected.append({"id": mod_id, "title": getattr(info, "title", mod_id),
                              "confidence": round(confidence, 2), "evidence": {
                                  "signature_hits": hits[:24], "changed_targets": touched[:40],
                                  "target_count": len(targets), "coverage": round(coverage, 3)}})
            all_claimed.update(touched)
    for item in _signature_matches(added_entries, confirmed + [s["id"] for s in suspected]):
        suspected.append(item)
        all_claimed.update(item["evidence"]["new_functions"])
    unknown = sorted(changed_entries - all_claimed)
    return {"available": True, "baseline": str(baseline_file), "confirmed": confirmed,
            "suspected": suspected, "unknown_changed_entries": unknown[:200],
            "changed_entry_count": len(changed_entries),
            "note": "没有 receipt 的结果是基于编译代码指纹的疑似匹配，不能证明第三方 Mod 的安装顺序"}

def confirm_baseline(m, source=None):
    """Record a user's explicit clean-baseline decision without copying a
    second multi-gigabyte file.  The next install still creates ModTrack's own
    rollback backup and rechecks the content hash before replacing anything."""
    source = Path(source or m.data_win)
    if not source.is_file():
        raise ValueError("找不到要确认的 data.win")
    if not form_header(source):
        raise ValueError("这个文件不是有效的 GameMaker data.win")
    rec_path = receipt(m)
    stale_receipt = False
    if rec_path.is_file():
        try:
            rec_obj = json.loads(rec_path.read_text("utf-8"))
        except (OSError, ValueError, json.JSONDecodeError):
            rec_obj = None
        active_live = (
            isinstance(rec_obj, dict)
            and rec_obj.get("active") == stamp(m.data_win)
            and m.backup_data_win.is_file()
            and rec_obj.get("original") == stamp(m.backup_data_win)
        )
        if active_live:
            raise ValueError("已经有 ModTrack 安装记录，请先还原游戏后再确认新的底包")
        stale_receipt = True
    digest = sha256_file(source, use_cache=False)
    if source.resolve() != m.data_win.resolve():
        # A selected clean file is copied only when it is explicitly chosen as
        # the active game file.  No automatic overwrite is performed here.
        raise ValueError("请把确认过的 data.win 放进游戏目录后再点确认，避免静默替换游戏文件")
    if stale_receipt or m.backup_data_win.exists():
        # Clear superseded ModTrack receipt/backup after external restore or Steam update.
        with exclusive(m):
            if rec_path.exists():
                rec_path.unlink(missing_ok=True)
            if m.backup_data_win.exists():
                m.backup_data_win.unlink(missing_ok=True)
    target = m.game_dir / "data.win.vstmod.baseline.json"
    payload = {"schema": 1, "sha256": digest, "size": source.stat().st_size,
               "source": "user-confirmed", "confirmed_at": int(time.time())}
    temporary = target.with_suffix(target.suffix + ".tmp")
    temporary.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
    os.replace(temporary, target)
    save_hash_cache(m)
    return payload

def receipt(m):
    return m.game_dir / "data.win.vstmod.json"

def read_record(m, *, verify_content=True, fast=False):
    path = receipt(m)
    if not path.exists():
        if m.backup_data_win.exists():
            raise ValueError("游戏目录中残留了未登记的旧备份（data.win.vstmod.original），已停止写入以保留备份。如确认当前 data.win 干净，请先点击“确认干净底包”清理旧备份后再安装")
        return {}
    rec = json.loads(path.read_text("utf8"))
    if not rec.get("original") or not m.backup_data_win.is_file() or rec["original"] != stamp(m.backup_data_win):
        raise ValueError("安装前备份（data.win.vstmod.original）丢失或已被修改；确认当前 data.win 干净后可点击“确认干净底包”重置记录")
    if rec.get("active") != stamp(m.data_win):
        raise ValueError("data.win 已被外部更新，已停止覆盖。请检查 Steam 版本和备份")
    if verify_content:
        cap = rec.get("capacity", 0)
        old_orig_quick = rec.get("original_quick_sha256")
        old_act_quick = rec.get("active_quick_sha256")
        if old_orig_quick and quick_fingerprint(m.backup_data_win, capacity=cap) != old_orig_quick:
            raise ValueError("安装前备份内容已被修改，已停止覆盖")
        if old_act_quick and quick_fingerprint(m.data_win, capacity=cap) != old_act_quick:
            raise ValueError("data.win 内容已被外部更新，已停止覆盖")
        if fast and old_orig_quick and old_act_quick and rec.get("original_sha256"):
            return rec
        current_original = sha256_file(m.backup_data_win, use_cache=False)
        current_active = sha256_file(m.data_win, use_cache=False)
        old_original = rec.get("original_sha256")
        old_active = rec.get("active_sha256")
        if old_original and old_original != current_original:
            raise ValueError("安装前备份内容已被修改，已停止覆盖")
        if old_active and old_active != current_active:
            raise ValueError("data.win 内容已被外部更新，已停止覆盖")
        # Receipts written by the first ModTrack builds had stamps only, or a
        # fast delta install left active_sha256 for lazy backfill.  Persist the
        # verified hashes in place without replacing the user's game file.
        needs_migration = not old_original or not old_active or not old_orig_quick or not old_act_quick
        legacy_receipt = not old_original and not old_orig_quick and not old_active and not old_act_quick
        returned = dict(rec) if legacy_receipt else rec
        if needs_migration:
            rec["original_sha256"] = current_original
            rec["active_sha256"] = current_active
            rec["original_quick_sha256"] = old_orig_quick or quick_fingerprint(m.backup_data_win, capacity=cap)
            rec["active_quick_sha256"] = old_act_quick or quick_fingerprint(m.data_win, capacity=cap)
            temporary = path.with_suffix(path.suffix + ".migrating")
            temporary.write_text(json.dumps(rec, ensure_ascii=False, indent=2), encoding="utf-8")
            os.replace(temporary, path)
            save_hash_cache(m)
            # Keep the legacy in-memory shape for callers that compare their
            # pre-migration receipt.  The next read gets the persisted hashes.
            return returned
    return rec

SUPPORTED_DIRS = {"codes", "codepatches", "sprites", "audios", "fonts", "shaders", "objects", "excel", "raw", "vst_christmas"}
IGNORED_DOC_DIRS = {"documents", "docs", "doc", "文档", "说明", "readme"}
IGNORED_DOC_EXTS = {".txt", ".md", ".pdf", ".rtf", ".url", ".json", ".png", ".jpg", ".jpeg", ".webp", ".gif", ".gml"}

def unsupported_reason(info):
    if info.blocked: return "与底包内置功能冲突，不能重复安装"
    if not info.valid: return " · ".join(info.errors) or "Mod 无效"
    if info.resources.get("语言"):return "语言表请作为 raw 文件导入"
    for f in info.payload_root.iterdir():
        if f.is_dir():
            low = f.name.lower()
            if low not in SUPPORTED_DIRS and low not in IGNORED_DOC_DIRS:
                return "含暂不支持的内容 "+f.name+"，不会部分安装"
            if low == "shaders":
                bad = next((x.name for x in f.iterdir() if x.is_file() and x.suffix.lower() not in (".txt", ".md")), None)
                if bad:
                    return "含暂不支持的内容 shaders/"+bad+"，不会部分安装"
        elif f.is_file() and f.suffix.lower() not in IGNORED_DOC_EXTS:
            return "含暂不支持的内容 "+f.name+"，不会部分安装"
    return ""

def preflight(m,infos=None):
    load_hash_cache(m)
    if infos is None: infos=m.scan()
    active = [x for x in infos if x.enabled]
    conflicts = m.conflicts(infos)
    problems = []
    try:
        rec = read_record(m, verify_content=False)
    except (OSError, ValueError) as e:
        rec = {}
        problems.append(str(e))
    base = m.backup_data_win if rec else m.data_win
    legacy = m.game_dir / "backup" / "data.win"
    # The desktop UI calls preflight during every redraw.  Full hashing is
    # performed by the background fingerprint job and by install/audit, never
    # synchronously on the first frame.
    legacy_info = inspect_data_win(legacy, full=False, game_dir=m.game_dir) if legacy.is_file() else {"status": "missing"}
    legacy_available = legacy_info.get("status") == "known_clean"
    data_info = inspect_data_win(m.data_win, full=False, game_dir=m.game_dir,
                                 receipt_path=receipt(m), backup_path=m.backup_data_win)
    data_warning = ""
    data_needs_baseline = data_info["status"] not in ("own_install", "known_clean")
    if data_info["status"] == "checking":
        problems.append(data_info["reason"])
    elif data_info["status"] in ("external_modified", "invalid"):
        if legacy_available and data_info["status"] == "external_modified":
            data_warning = data_info["reason"] + "。可在确认后改用已识别的 backup\\data.win"
        else:
            problems.append(data_info["reason"])
    elif not rec and data_info["status"] != "known_clean":
        if legacy_available:
            data_warning = data_info["reason"] + "。可在确认后改用已识别的 backup\\data.win"
        else:
            problems.append(data_info["reason"] + "。请先让 Steam 验证文件，或选择你确认干净的 data.win")
    order=[_identity(x.mod_id) for x in active]
    by_norm={_identity(x.mod_id): x for x in active}
    for info in active:
        me=_identity(info.mod_id)
        for req in getattr(info, "requires", ()):
            dep=_identity(req)
            if dep and dep not in by_norm:
                problems.append(f"{info.title} 需要先启用依赖 Mod：{req}")
            elif dep and order.index(dep) > order.index(me):
                problems.append(f"请将依赖 Mod {by_norm[dep].title} 上移到 {info.title} 之前")
        for after in getattr(info, "load_after", ()):
            dep=_identity(after)
            if dep and dep in by_norm and order.index(dep) > order.index(me):
                problems.append(f"请将 {by_norm[dep].title} 上移到 {info.title} 之前")
    if "vstsongpanel" in by_norm and not getattr(by_norm["vstsongpanel"], "requires", ()):
        for dep in ("vstgaugeframework","vstpractice"):
            if dep not in order or order.index(dep)>order.index("vstsongpanel"):
                problems.append("请在单人选歌面板前启用 "+("血条框架" if dep=="vstgaugeframework" else "Practice+"))
    if "vstpractice" in by_norm and "vstrandomcourse" in by_norm and not getattr(by_norm["vstrandomcourse"], "load_after", ()):
        if order.index("vstpractice")>order.index("vstrandomcourse"):
            problems.append("请将 Practice+ 上移到随机段位之前，避免结算脚本冲突")
    if not active: problems.append("尚未启用 Mod")
    if not m.data_win.is_file(): problems.append("未找到游戏目录中的 data.win")
    if not FORM.is_file() or not m.cli_path.is_file() or m.cli_path.name != 'vst_mod_cli_pc.exe':
        problems.append("缺少 PC 原生组件")
    if conflicts:
        first=conflicts[0]
        problems.append("、".join(first["mods"])+" 冲突。"+first["message"])
    for info in active:
        error=unsupported_reason(info)
        if error:problems.append(info.title+" "+error)
    if data_warning: problems.append(data_warning)
    return dict(ready=not problems or (bool(data_warning) and not [x for x in problems if x != data_warning]), backend="pc-vm17", backend_error=" · ".join(problems),
                enabled_mods=[x.mod_id for x in active], conflicts=conflicts,
                data_size=m.data_win.stat().st_size if m.data_win.is_file() else 0,
                game_dir=str(m.game_dir), data_win=str(m.data_win), cli=str(m.cli_path),
                source_index=str(SOURCES), command=[str(m.cli_path),"build","--base","prefix.win"],
                installed=rec.get("mods",[]), has_backup=bool(rec), legacy=legacy_available,
                previous_base=rec.get("legacy",False), data_state=data_info["status"],
                data_reason=data_info["reason"], data_sha256=data_info.get("full_sha256", ""),
                game_version=data_info.get("game_version", ""),
                stale_receipt=bool(data_info.get("stale_receipt")),
                orphan_backup=bool(data_info.get("orphan_backup")),
                known_clean_current=bool(data_info.get("known_clean_current")),
                legacy_info=legacy_info, requires_legacy=data_needs_baseline and legacy_available,
                data_warning=data_warning)

# Exact label lists from the two language editions of the same 6.2.2.2
# scripts. Match whole lines only; the mod replacement stays unmodified.
LABELS = {
    ("gml_GlobalScript_define_options",'values: ["不显示", "连击数", "EX分数", "准确度分数", "最大分数", "准确度", "X-准确度"],'):
      'values: ["No Display", "Combo", "EX Score", "Acc. Score", "Max Score", "Accuracy", "X-Accuracy"],',
    ("gml_GlobalScript_define_options",'values: ["禁用", "CRIT及以下", "GREAT及以下"],'):
      'values: ["Disabled", "CRIT or Below", "GREAT or Below"],',
    ("gml_Object_o_songselect_newconfirm_Create_0",'choices: ["关闭", "连击数", "EX分数", "准确率分数", "理论值分数", "准确率", "X-准确率"],'):
      'choices: ["OFF", "COMBO", "EX SCORE", "ACC. SCORE", "MAX SCORE", "ACCURACY", "X-ACCURACY"],',
}

def resolve_sources(override=None):
    candidates = []
    if override:
        candidates.append(Path(override))
    env_src = os.environ.get("MODTRACK_PC_SOURCES")
    if env_src:
        candidates.append(Path(env_src))
    if getattr(sys, "frozen", False):
        exe_dir = Path(sys.executable).parent
        candidates.extend([exe_dir / "pc_sources.zip", exe_dir / "pc_sources"])
    candidates.append(SOURCES)
    for cand in candidates:
        if cand.is_dir() or (cand.is_file() and cand.suffix.lower() == ".zip"):
            return cand
    return SOURCES

def _normalize_at_string(find_text):
    """Convert legacy Underanalyzer `@@string@@("{0}...{1}", a, b)` into `$"{a}...{b}"`."""
    if "@@string@@(" not in find_text:
        return find_text
    out = find_text
    while True:
        idx = out.find("@@string@@(")
        if idx < 0:
            break
        # Find matching ')'
        depth = 1; in_s = False; esc = False; pos = idx + len("@@string@@(")
        end = -1
        while pos < len(out):
            ch = out[pos]
            if in_s:
                if esc: esc = False
                elif ch == "\\": esc = True
                elif ch == '"': in_s = False
            else:
                if ch == '"': in_s = True
                elif ch == "(": depth += 1
                elif ch == ")":
                    depth -= 1
                    if depth == 0:
                        end = pos; break
            pos += 1
        if end < 0:
            break
        inner = out[idx + len("@@string@@("):end]
        # Split top-level comma args
        args = []; cur = []; depth = 0; in_s = False; esc = False
        for ch in inner:
            if in_s:
                cur.append(ch)
                if esc: esc = False
                elif ch == "\\": esc = True
                elif ch == '"': in_s = False
            else:
                if ch == '"': in_s = True; cur.append(ch)
                elif ch in "([{": depth += 1; cur.append(ch)
                elif ch in ")]}": depth -= 1; cur.append(ch)
                elif ch == "," and depth == 0:
                    args.append("".join(cur).strip()); cur = []
                else: cur.append(ch)
        if cur: args.append("".join(cur).strip())
        if len(args) >= 2 and args[0].startswith('"') and args[0].endswith('"'):
            tmpl = args[0][1:-1]
            for ai, aval in enumerate(args[1:]):
                tmpl = tmpl.replace("{" + str(ai) + "}", "{" + aval + "}")
            out = out[:idx] + '$"' + tmpl + '"' + out[end + 1:]
        else:
            break
    return out

def _normalize_pc_gml(data):
    def normal(t):
        return {"gml_Script_":"", "@@array_get@@":"array_get"}.get(t[0],t[0])
    return TOKEN.sub(normal,data)

def pc_source(entry, *, source_root=None, archive=None):
    if not ENTRY.fullmatch(entry): raise ValueError("无效的代码名")
    try:
        if archive is not None:
            data=archive.read(entry+".gml").decode("utf-8-sig")
        else:
            src=resolve_sources(source_root)
            if src.suffix.lower()==".zip":
                with zipfile.ZipFile(src) as z:
                    data=z.read(entry+".gml").decode("utf-8-sig")
            else:
                data=(src/(entry+".gml")).read_text("utf-8-sig")
    except (KeyError,FileNotFoundError):raise ValueError("缺少对应 PC 脚本 " + entry)
    return _normalize_pc_gml(data)

def prepare(mods, tmp, *, trusted_dir=None, source_root=None, media_plan=None):
    from mod_manager import _read_json
    allowed_plugins = assets.trusted_plugins(trusted_dir)
    sources, targets, seen, names = {}, set(), set(), []
    count = 0
    total = 0
    def read_code(path):
        nonlocal total
        size=path.stat().st_size
        total+=size
        if size>(8<<20) or total>(32<<20):raise ValueError("Mod 脚本过大")
        return path.read_text("utf-8-sig")
    digest = hashlib.sha256()
    for i,mod in enumerate(mods):
        root = mod.payload_root
        dest = tmp / ("mod%d"%i)
        dest.mkdir()
        names.append(dest.name)
        if root.is_symlink() or any(p.is_symlink() or (hasattr(p,"is_junction") and p.is_junction()) for p in root.rglob("*")):
            raise ValueError("Mod 目录含链接")
        if any(f.suffix.lower() in (".dll",".exe",".bat",".ps1",".cmd",".so",".asi") and not
               (f.parent==root/"raw" and f.name.lower() in allowed_plugins and assets.sha(f)==allowed_plugins[f.name.lower()]) for f in root.rglob("*")):
            raise ValueError("不支持可执行文件或动态库")
        for rel in mod.code_files:
            path = root/rel
            entry = path.stem
            if not ENTRY.fullmatch(entry):
                raise ValueError("无效的 GML 文件名 "+entry)
            targets.add(entry)
            (dest/"codes").mkdir(exist_ok=True)
            (dest/"codes"/(entry+".gml")).write_text(read_code(path),encoding="utf8")
        # Copy VSML objects/*.json
        obj_dir = root / "objects"
        if obj_dir.is_dir():
            (dest / "objects").mkdir(exist_ok=True)
            for of in sorted(obj_dir.glob("*.json")):
                if of.is_file():
                    shutil.copyfile(of, dest / "objects" / of.name)
        # Copy VSML shaders/<name>/*
        sh_dir = root / "shaders"
        if sh_dir.is_dir():
            for sd in sorted(sh_dir.iterdir()):
                if not sd.is_dir(): continue
                out_sd = dest / "shaders" / sd.name
                out_sd.mkdir(parents=True, exist_ok=True)
                for sf in sorted(sd.iterdir()):
                    if sf.is_file():
                        shutil.copyfile(sf, out_sd / sf.name)
        # Parse VSML excel/*.xlsx -> string_replacements.json
        ex_dir = root / "excel"
        if ex_dir.is_dir():
            repls = {}
            for xf in sorted(ex_dir.glob("*.xlsx")):
                if xf.is_file():
                    repls.update(assets.parse_excel_xlsx(xf))
            if repls:
                (dest / "string_replacements.json").write_text(json.dumps(repls, ensure_ascii=False), encoding="utf-8")
        # Write staged font/sprite/audio metadata from media_plan (if any)
        if media_plan:
            if i in media_plan.get("per_mod_fonts", {}):
                (dest / "fonts_meta.json").write_text(json.dumps(media_plan["per_mod_fonts"][i], ensure_ascii=False), encoding="utf-8")
            if i in media_plan.get("per_mod_sprites", {}):
                (dest / "sprites_meta.json").write_text(json.dumps(media_plan["per_mod_sprites"][i], ensure_ascii=False), encoding="utf-8")
            if i in media_plan.get("per_mod_audios", {}):
                (dest / "audios_meta.json").write_text(json.dumps(media_plan["per_mod_audios"][i], ensure_ascii=False), encoding="utf-8")
    src_path = resolve_sources(source_root)
    zf_ctx = zipfile.ZipFile(src_path) if src_path.is_file() and src_path.suffix.lower() == ".zip" else None
    try:
        for mod,name in zip(mods,names):
            root = mod.payload_root
            ops = []
            if (root/"codepatches.json").exists():
                records,error = _read_json(root/"codepatches.json")
                if error or not isinstance(records,list): raise ValueError("补丁清单损坏")
                for item in records:
                    if not isinstance(item,dict): raise ValueError("无效补丁")
                    fields={k.lower():v for k,v in item.items()}
                    entry=fields.get("entry","")
                    if not ENTRY.fullmatch(entry): raise ValueError("无效的目标脚本")
                    kind=fields.get("type",0)
                    if type(kind)!=int or kind not in range(4):
                        raise ValueError("不支持的补丁类型")
                    func_name=str(fields.get("function") or "").strip()
                    on_miss=fields.get("onmiss", 1)
                    if entry not in targets and entry not in sources:
                        sources[entry]=pc_source(entry, source_root=src_path, archive=zf_ctx)
                    value=fields.get("value","")
                    external=fields.get("externalfile",fields.get("external_file",""))
                    if external:
                        ext_norm = external.replace("\\", "/")
                        while ext_norm.startswith("./"): ext_norm = ext_norm[2:]
                        if ":" in ext_norm or ext_norm.startswith("/") or any(k in ("",".","..") for k in ext_norm.split("/")):
                            raise ValueError("补丁路径不合法")
                        path=root/"codepatches"/ext_norm
                        if not path.exists(): path=root/ext_norm
                        if not path.resolve().is_relative_to(root.resolve()): raise ValueError("补丁路径越界")
                        value=read_code(path)
                    find=fields.get("find","")
                    if not isinstance(value,str) or not isinstance(find,str) or (kind<2 and not find) or (kind>=2 and not value.strip()):
                        raise ValueError("补丁内容不完整")
                    if kind<2 and entry in sources and find not in sources[entry]:
                        tok_map={"c_white":"16777215","fa_right":"2","@@array_get@@":"array_get","gml_Script_":"",**BUFFER_CONSTS}
                        normalized=_normalize_at_string(find)
                        normalized=TOKEN.sub(lambda t:tok_map.get(t[0],t[0]),normalized)
                        normalized=LABELS.get((entry,normalized),normalized)
                        if normalized in sources[entry]: find=normalized
                    op_dict=dict(Entry=entry,Type=kind,Find=find,Value=value)
                    if func_name: op_dict["Function"]=func_name
                    if on_miss != 1: op_dict["OnMiss"]=on_miss
                    ops.append(op_dict)
                    count+=1
                (tmp/name/"codepatches.json").write_text(json.dumps(ops,ensure_ascii=False),encoding="utf8")
    finally:
        if zf_ctx is not None:
            zf_ctx.close()
    with zipfile.ZipFile(tmp/"src.zip","w") as out:
        for entry,src in sources.items():
            out.writestr(entry+".gml",src)
            digest.update(src.encode())
    for name in names:
        for path in sorted((tmp/name).rglob("*")):
            if path.is_file():
                digest.update(str(path.relative_to(tmp)).encode())
                digest.update(hashlib.sha256(path.read_bytes()).digest())
    for path in (FORM,TOOLS/"vst_mod_cli_pc.exe"):
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    return names,count,sources,targets,digest.hexdigest()

def code_map(prefix):
    b=prefix.read_bytes()
    def u(i):return struct.unpack_from("<I",b,i)[0]
    pos=8
    while pos<len(b) and b[pos:pos+4]!=b"CODE":
        pos+=8+u(pos+4)
    if pos>=len(b): raise ValueError("缺少 CODE")
    mapping={}
    for i in range(u(pos+8)):
        at=u(pos+12+i*4)
        start=u(at)
        key=b[start:b.index(0,start)].decode("utf8")
        address=at+12+struct.unpack_from("<i",b,at+12)[0]
        length=u(at+4)
        if address<0 or address+length>len(b): raise ValueError("代码地址越界")
        mapping[key]=(address,length)
    return mapping

def replace(live, new, saved):
    if saved.exists(): raise ValueError("保留已有备份，拒绝覆盖")
    fn=ctypes.WinDLL("kernel32",use_last_error=True).ReplaceFileW
    fn.argtypes=[ctypes.c_wchar_p]*3+[ctypes.c_uint32,ctypes.c_void_p,ctypes.c_void_p]
    fn.restype=ctypes.c_int
    if not fn(str(live),str(new),str(saved),0,None,None):
        err=ctypes.get_last_error()
        if not live.exists() and saved.exists(): os.replace(saved,live)
        raise ctypes.WinError(err)

def check_game_closed():
    # Query the process snapshot without tasklist.exe or a console window.
    from ctypes import wintypes as w
    class Proc(ctypes.Structure):
        _fields_=[("size",w.DWORD),("usage",w.DWORD),("pid",w.DWORD),
                  ("heap",ctypes.c_size_t),("mod",w.DWORD),("threads",w.DWORD),
                  ("parent",w.DWORD),("prio",w.LONG),("flags",w.DWORD),("name",w.WCHAR*260)]
    api=ctypes.WinDLL("kernel32",use_last_error=True)
    snapshot=api.CreateToolhelp32Snapshot
    snapshot.argtypes=(w.DWORD,w.DWORD)
    snapshot.restype=w.HANDLE
    handle=snapshot(2,0)
    if handle==ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        entry=Proc()
        entry.size=ctypes.sizeof(entry)
        for fn in (api.Process32FirstW,api.Process32NextW):
            fn.argtypes=[w.HANDLE,ctypes.POINTER(Proc)]
            fn.restype=w.BOOL
        first=True
        while (api.Process32FirstW if first else api.Process32NextW)(handle,ctypes.byref(entry)):
            if entry.name.lower()=="vividstasis.exe":
                raise ValueError("请先退出 vivid/stasis")
            first=False
        if ctypes.get_last_error()!=18:
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        api.CloseHandle(w.HANDLE(handle))

@contextmanager
def exclusive(m):
    import msvcrt
    with (m.game_dir/"data.win.vstmod.lock").open("a+b") as lock:
        msvcrt.locking(lock.fileno(),msvcrt.LK_NBLCK,1)
        try:
            check_game_closed()
            yield
        finally: msvcrt.locking(lock.fileno(),msvcrt.LK_UNLCK,1)

def recover_pending(m):
    import pc_transaction as tx
    if tx.unfinished(m):
        with exclusive(m):tx.recover(m)

def install(m,*,use_legacy_base=False):
    import pc_transaction as tx
    started=time.perf_counter()
    if not m.data_win.exists() and not tx.unfinished(m):raise ValueError("请先选择游戏目录")
    with exclusive(m), tempfile.TemporaryDirectory(dir=m.game_dir,prefix=".vst-build-") as work:
        tx.recover(m)
        tmp=Path(work)
        infos=m.scan()
        # Cold starts and quick install cannot rely on the UI's background job.
        # Revalidate the actual input before accepting any cached preflight.
        # Repeat installs with quick fingerprints validate prefix + chunk tables
        # + tail samples in ~0.1s instead of re-reading 5+ GiB synchronously.
        old=read_record(m, fast=True)
        live=m.data_win
        initial=stamp(live)
        base=m.backup_data_win if old else live
        if use_legacy_base:
            base=m.game_dir/"backup"/"data.win"
        base_check = None
        if use_legacy_base or not old:
            base_check=inspect_data_win(base,full=True,fresh=True,game_dir=m.game_dir)
            if base_check["status"]!="known_clean":
                raise ValueError("所选底包未通过完整校验。"+base_check["reason"])
        user_confirmed_base = bool(base_check and isinstance(base_check.get("known_profile"), dict)
                                   and base_check["known_profile"].get("id") == "user-confirmed")
        verified_original_sha = (old.get("original_sha256", "") if old else
                                 (base_check.get("full_sha256", "") if base_check else ""))
        if not user_confirmed_base and verified_original_sha:
            bpath = m.game_dir / "data.win.vstmod.baseline.json"
            try:
                if bpath.is_file() and json.loads(bpath.read_text("utf-8")).get("sha256") == verified_original_sha:
                    user_confirmed_base = True
            except (OSError, ValueError, json.JSONDecodeError):
                pass
        plan=preflight(m,infos)
        if not plan["ready"]: raise ValueError(plan["backend_error"])
        if plan.get("requires_legacy") and not use_legacy_base:
            raise ValueError("当前 data.win 未被证明是干净底包，必须使用已识别的 backup\\data.win 或先确认底包")
        if use_legacy_base and not plan["legacy"]: raise ValueError("无法使用旧备份")
        base_stamp=stamp(base)
        mods=[x for x in infos if x.enabled]
        ids=[x.mod_id for x in mods]
        code=[x for x in mods if x.code_mod]
        if any(x.payload_root.is_symlink() or (hasattr(x.payload_root,"is_junction") and x.payload_root.is_junction())
               or any(f.is_symlink() or (hasattr(f,"is_junction") and f.is_junction()) for f in x.payload_root.rglob("*")) for x in mods):
            raise ValueError("Mod 目录不允许使用链接")
        trusted_dir = Path(m.state_path).parent if getattr(m, "state_path", None) else None
        raw,_,_,media_raw=assets.inventory(mods,trusted_dir=trusted_dir)
        files,actions=tx.raw_plan(m,old,raw)
        prefix=tmp/"prefix.win"
        run([FORM,"split",base,prefix])
        prefix_bytes=prefix.read_bytes()
        orig_txtr_cnt,orig_audo_cnt=assets.media_counts(base,len(prefix_bytes))
        media_plan=assets.plan_media_additions(prefix_bytes,mods,orig_txtr_cnt,orig_audo_cnt)
        images=media_plan["inplace_images"]
        sounds=media_plan["inplace_sounds"]
        appended_txtrs=media_plan["appended_txtrs"]
        appended_audos=media_plan["appended_audos"]
        media=hashlib.sha256((media_raw+media_plan["digest"]).encode()).hexdigest()
        has_prefix_work=any(x.prefix_mod for x in mods) or bool(media_plan["per_mod_fonts"] or media_plan["per_mod_sprites"] or media_plan["per_mod_audios"])
        names,count,sources,targets,key=prepare(mods if has_prefix_work else [],tmp,trusted_dir=trusted_dir,media_plan=media_plan)
        key=hashlib.sha256((key+media+"-layout3").encode()).hexdigest()
        reusable=old and old["base"]==base_stamp and old["legacy"]==use_legacy_base
        if reusable and key==old['key'] and old["mods"]==ids and not actions and files==old.get("files",{}):
            return dict(ok=True,cached=True,mode="cached",written=0,mods=ids,compiled=old["compiled"],patches=old["patches"],elapsed_seconds=round(time.perf_counter()-started,3))
        if (sources or use_legacy_base) and not user_confirmed_base and hashlib.sha256(prefix_bytes).hexdigest() not in PC_BASES:
            raise ValueError("当前 data.win 与内置 6.2.2.2 PC 脚本库不匹配。若确认是干净底包请先点击“确认干净底包”，或使用匹配的旧备份")
        compiled=0
        patch_warnings=[]
        updated=prefix
        if has_prefix_work:
            before=code_map(prefix)
            missing=sorted(set(sources)-before.keys())
            if missing:
                missing_set=set(missing)
                culprits=sorted({x.title for x in mods if any(p.entry in missing_set for p in x.patch_entries)})
                ver_str=read_game_version(m.game_dir)
                sample="、".join(missing[:3])+(f" 等共 {len(missing)} 个" if len(missing)>3 else "")
                who=f"（由 {'、'.join(culprits[:4])} 使用）" if culprits else ""
                ver_hint=f"当前目录游戏版本为「{ver_str}」；" if ver_str else ""
                raise ValueError(
                    f"data.win 中缺少补丁目标脚本：{sample}{who}。\n\n"
                    f"{ver_hint}ModTrack 内置脚本库及当前 Mod 适配 Steam 6.2.2.2 正版干净底包（约 2.61 GiB）。"
                    f"如果使用的是旧版（如 6.2.0/6.2.1）或其他修改过的底包，请先在 Steam 更新至 6.2.2.2 并验证游戏文件完整后再安装。"
                )
            for entry in targets-before.keys():
                if not entry.startswith("gml_GlobalScript_") and not re.fullmatch(r"gml_Object_\w+_(?:"+"|".join(EVENT_TYPE_MAP)+r")_\d+",entry):
                    raise ValueError("无法绑定新事件或单独的函数 "+entry)
            cmd=[m.cli_path.resolve(),"build","--base","prefix.win","--src","src.zip","--out","updated.win"]
            for name in names: cmd+=["--mod",name]
            log=run(cmd,tmp)
            for line in log.splitlines():
                s=line.strip()
                if s.startswith("WARN:"):
                    patch_warnings.append(s[5:].strip())
            result=re.search(r"ok=1 modded=1 mods=(\d+) compiled=(\d+) patches=(\d+)",log)
            if not result:
                raise ValueError("构建未成功，已取消替换。 "+log[-750:])
            compiled=int(result[2])
            applied_patches=int(result[3])
            skipped_patches = applied_patches < count
            if skipped_patches:
                # Non-fatal OnMiss=Warn/Notice patches may be skipped; log count matches applied.
                count = applied_patches
            updated=tmp/"updated.win"
            after=code_map(updated)
            for entry in targets:
                if entry not in after or after[entry][0]<prefix.stat().st_size or not after[entry][1]:
                    raise ValueError("没有生成有效代码 "+entry)
            for entry in sources.keys():
                if entry in after and not after[entry][1]:
                    raise ValueError("没有生成有效代码 "+entry)
                if not skipped_patches and entry in after and after[entry][0]<prefix.stat().st_size:
                    raise ValueError("没有生成有效代码 "+entry)
            recompiled_count = sum(1 for entry in (targets|sources.keys()) if entry in after and after[entry][0]>=prefix.stat().st_size)
            if recompiled_count < compiled:
                raise ValueError("编译条目数量与输出代码段不一致")
            additions=[entry for entry in targets-before.keys() if entry.startswith("gml_Object_")]
            if additions:
                table=updated.read_bytes()
                code_ids={name:i for i,name in enumerate(after)}
                objects=assets.records(table,b"OBJT")
                u=lambda p:assets.uint(table,p)
                for entry in additions:
                    m_ev=re.fullmatch(r"gml_Object_(.+)_("+"|".join(EVENT_TYPE_MAP)+r")_(\d+)",entry)
                    if not m_ev: continue
                    obj,ev_name,sub=m_ev.group(1),m_ev.group(2),int(m_ev.group(3))
                    ev_idx=EVENT_TYPE_MAP[ev_name]
                    q=objects.get(obj.lower())
                    if not q or u(q+84)!=15:raise ValueError("对象事件布局不匹配 "+obj)
                    ev_list=u(q+88+ev_idx*4)
                    bound=False
                    for i in range(u(ev_list)):
                        event=u(ev_list+4+i*4)
                        if u(event)==sub and u(event+4)==1 and u(u(event+8)+32)==code_ids[entry]:bound=True
                    if not bound:raise ValueError("对象事件未绑定 "+entry)
                del table
            del before,after
        b=bytearray(updated.read_bytes())
        sheets=assets.sprite_records(b,images)
        audio=assets.sound_records(b,sounds)
        cap=max(20<<20,((len(b)+8+(1<<20)-1)>>20)<<20)
        if cap>LIMIT:raise ValueError("代码段超出 PC 版上限")
        has_appended_media=bool(appended_txtrs or appended_audos)
        tail_media=media_plan["digest"]
        tail_unchanged=bool(reusable and ((old.get("tail_media")==tail_media) if "tail_media" in old else (old.get("media")==media)) and bool(old.get("has_appended_media"))==has_appended_media)
        delta=(reusable and len(b)+8<=old.get("capacity",0)<=LIMIT and (tail_unchanged or (not has_appended_media and not old.get("has_appended_media"))))
        spans=[]
        if delta and not tail_unchanged:
            run([FORM,"verify",live])
            spans=assets.media_ranges(base,len(prefix_bytes),live,old["capacity"],old,sheets,audio,tmp,FORM,run)
            delta=spans is not None
        if delta:
            cap=old["capacity"]
            with live.open("rb") as f:
                if assets.read(f,cap,4)!=b"TXTR":raise ValueError("增量区域与记录不一致")
            content=assets.padded(b,cap,initial[0])
            mode="delta"
        else:
            mode="full"
            extra_bytes=sum(p.stat().st_size for p,_,_ in appended_txtrs)+sum(p.stat().st_size for p in appended_audos)
            if shutil.disk_usage(tmp).free<base_stamp[0]+cap+extra_bytes:
                raise ValueError("首次安装或媒体重建的游戏盘空间不足")
            content=tmp/"candidate.win"
            if sheets or audio or has_appended_media:
                assets.rebuild_media(base,len(prefix_bytes),b,cap,content,sheets,audio,tmp,FORM,run,
                                     appended_txtrs=appended_txtrs,appended_audos=appended_audos)
            else:
                run([FORM,"join",base,updated,content,str(cap)])
        if stamp(base)!=base_stamp or stamp(live)!=initial: raise ValueError("游戏文件在构建期间发生变化")
        rec=dict(key=key,mods=ids,base=base_stamp,legacy=use_legacy_base,compiled=compiled,
                 patches=count,files=files,media=media,tail_media=tail_media,capacity=cap,images=len(images)+len(appended_txtrs),sounds=len(sounds)+len(appended_audos),
                 sheet_ids=sorted(sheets),sound_ids=sorted(audio),has_appended_media=has_appended_media)
        tx.commit(m,old,rec,mode,actions,content,initial,spans or (),original_sha256=verified_original_sha)
        return dict(ok=True,elapsed_seconds=round(time.perf_counter()-started,3),warnings=patch_warnings,**rec)

def restore(m):
    import pc_transaction as tx
    with exclusive(m):
        tx.recover(m)
        original=read_record(m)
        if not original:raise ValueError("未找到本管理器的安装记录")
        run([FORM,"verify",m.backup_data_win])
        _,actions=tx.raw_plan(m,original,{})
        if read_record(m, fast=True)!=original:raise ValueError("正在还原的文件已变化")
        tx.commit(m,original,{},"restore",actions,m.backup_data_win,original["active"])
        for key in m.enabled:m.enabled[key]=False
        m.save_state()
        return dict(ok=True,restored=str(m.data_win),mods=[],mode="restore",written=0)
