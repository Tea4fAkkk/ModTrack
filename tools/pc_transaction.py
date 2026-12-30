"""Persistent rollback log for desktop prefix patches and sidecar files."""
import hashlib, json, os, shutil, struct, secrets, re
from pathlib import Path
from pc_assets import sha, safe_name

BLOCK=65536

def synced(path, data):
    with path.open("xb") as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())

def linked(p):
    return p.is_symlink() or (hasattr(p,"is_junction") and p.is_junction())

def guarded(game, name):
    if not safe_name(name):raise ValueError("禁止的外部资源路径 "+name)
    dest=game/name
    for p in [dest,*dest.parents]:
        if p==game:break
        if linked(p):raise ValueError("外部文件路径含链接")
    if not dest.resolve().is_relative_to(game.resolve()):raise ValueError("路径越界")
    return dest

def raw_path(m):
    p=m.game_dir/".vst-originals"
    if linked(p):raise ValueError("备份路径异常")
    return p

def raw_backup(m,h):
    if not re.fullmatch("[0-9a-f]{64}",h):raise ValueError("损坏的备份记录")
    p=raw_path(m)/h
    if linked(p):raise ValueError("备份路径异常")
    return p

def store_file(m,f,h):
    p=raw_backup(m,h)
    if not p.exists():
        p.parent.mkdir(exist_ok=True)
        with f.open("rb") as src,p.open("xb") as dst:
            shutil.copyfileobj(src,dst,1<<20)
            dst.flush();os.fsync(dst.fileno())
    if sha(p)!=h:raise ValueError("备份校验失败")
    return p

def swap_file(dest,src,h):
    if not src:
        dest.unlink(missing_ok=True)
        return
    dest.parent.mkdir(exist_ok=True,parents=True)
    stage=dest.with_name(".vst-file-"+secrets.token_hex(10))
    try:
        with src.open("rb") as f,stage.open("xb") as out:
            shutil.copyfileobj(f,out,1<<20)
            out.flush();os.fsync(out.fileno())
        if sha(stage)!=h:raise ValueError("外部文件复制失败")
        os.replace(stage,dest)
    finally:stage.unlink(missing_ok=True)

def current(p):
    return sha(p) if p.exists() else None

def raw_plan(m,old,raw):
    previous=old.get("files",{})
    actions=[];after={}
    for key in sorted(set(previous)|set(raw)):
        dest=guarded(m.game_dir,key)
        if dest.exists() and (not dest.is_file() or dest.stat().st_size>256<<20):
            raise ValueError("外部文件无效或过大 "+key)
        now=current(dest)
        if key in previous:
            if previous[key]["installed"]!=now:raise ValueError("外部文件已被更改，停止覆盖 "+key)
            original=previous[key]["before"]
        else:original=now
        if key in raw:
            src,h=raw[key];after[key]=dict(before=original,installed=h)
        else:
            h=original;src=raw_backup(m,h) if h and h!=now else None
        if h!=now:
            if now:store_file(m,dest,now)
            actions.append((key,now,h,src))
    return after,actions

def logdir(m):return m.game_dir/".vst-transaction"
def unfinished(m):return (logdir(m)/"pending.json").exists()
def clean(m):
    d=logdir(m)
    if linked(d):raise ValueError("事务目录异常")
    for name in ("undo.bin","new.json","old.json","previous.win","pending.json"):
        (d/name).unlink(missing_ok=True)
    try:d.rmdir()
    except OSError:pass

def recover(m):
    from pc_install import stamp,receipt
    d=logdir(m)
    if not unfinished(m):return
    if linked(d) or any(linked(x) for x in d.iterdir()):raise ValueError("事务目录异常")
    plan=json.loads((d/"pending.json").read_text("utf8"))
    live=m.data_win
    if plan["mode"]=="delta":
        if stamp(live)[::2]!=plan["original"][::2]:raise ValueError("游戏文件发生变化，拒绝自动撤回")
        undo=d/"undo.bin"
        if sha(undo)!=plan["undo_sha"]:raise ValueError("增量恢复文件损坏")
        with undo.open("rb") as f,live.open("r+b") as out:
            while header:=f.read(8):
                offset,size=struct.unpack("<II",header)
                if not (0<size<=BLOCK and offset+size<=plan["original"][0]):raise ValueError("错误的回滚数据")
                old=f.read(size)
                if len(old)!=size:raise ValueError("回滚数据缺失")
                out.seek(offset);out.write(old)
            out.flush();os.fsync(out.fileno())
        os.utime(live,ns=(live.stat().st_atime_ns,plan["original"][1]))
    else:
        previous=m.backup_data_win if plan["first"] else d/"previous.win"
        if previous.exists():
            if stamp(previous)!=plan["original"]:raise ValueError("回滚来源已变化")
            if plan["mode"]=="restore" and not m.backup_data_win.exists() and live.exists():
                os.replace(live,m.backup_data_win)
            os.replace(previous,live)
        if stamp(live)!=plan["original"]:raise ValueError("无法确认原始文件")
    for key,before,new in plan["raw"]:
        dest=guarded(m.game_dir,key)
        cur=current(dest)
        if cur==before:continue
        if cur!=new:raise ValueError("中断后外部文件已修改 "+key)
        swap_file(dest,raw_backup(m,before) if before else None,before)
    if (d/"old.json").is_file():
        # Keep a copy for a second recovery if interrupted during rollback.
        shutil.copyfile(d/"old.json",d/"new.json")
        os.replace(d/"new.json",receipt(m))
    else:receipt(m).unlink(missing_ok=True)
    (d/"pending.json").unlink()
    clean(m)

def commit(m,old,rec,mode,actions,content,initial,extra=(),*,original_sha256=""):
    from pc_install import stamp,receipt,replace,check_game_closed,run,FORM
    d=logdir(m);live=m.data_win
    if linked(d) or linked(live) or linked(m.backup_data_win) or linked(receipt(m)):raise ValueError("安装目标含链接")
    if unfinished(m):raise ValueError("上次安装中断，请先恢复")
    if d.exists():
        if (d/"previous.win").exists() and not live.exists():raise ValueError("存在需恢复的文件")
        clean(m)
    d.mkdir()
    if old:synced(d/"old.json",receipt(m).read_bytes())
    saved=m.backup_data_win if not old else d/"previous.win"
    plan=dict(mode=mode,original=initial,first=not old,raw=[a[:3] for a in actions])
    changes=[]
    if mode=="delta":
        with live.open("rb") as f,(d/"undo.bin").open("xb") as undo:
            spans=[(0,content),*extra]
            end=0
            for idx,(start,buf) in enumerate(spans):
                if start<end or start+len(buf)>initial[0]:raise ValueError("增量写入区域越界")
                end=start+len(buf)
                f.seek(start)
                for i in range(0,len(buf),BLOCK):
                    part=memoryview(buf)[i:i+BLOCK]
                    previous=f.read(len(part))
                    if len(previous)!=len(part):raise ValueError("目标文件不完整")
                    if previous!=part:
                        changes.append((start+i,part))
                        undo.write(struct.pack("<II",start+i,len(part)));undo.write(previous)
            undo.flush();os.fsync(undo.fileno())
        plan["undo_sha"]=sha(d/"undo.bin")
    check_game_closed()
    if stamp(live)!=initial:raise ValueError("游戏文件已变化")
    synced(d/"new.json",json.dumps(plan).encode())
    os.replace(d/"new.json",d/"pending.json")
    try:
        if mode=="delta":
            with live.open("r+b") as out:
                for offset,part in changes:
                    out.seek(offset);out.write(part)
                out.flush();os.fsync(out.fileno())
                for offset,part in changes:
                    out.seek(offset)
                    if out.read(len(part))!=part:raise ValueError("增量写入验证失败")
            run([FORM,"verify",live])
            written=sum(len(part) for _,part in changes)
        else:
            replace(live,content,saved)
            written=0 if mode=="restore" else live.stat().st_size
        for key,before,h,src in actions:
            dest=guarded(m.game_dir,key)
            if current(dest)!=before:raise ValueError("资源在安装时发生变化 "+key)
            swap_file(dest,src,h)
        if mode=="restore":
            receipt(m).unlink()
            from pc_install import save_hash_cache
            save_hash_cache(m)
        else:
            # Store fast structural+prefix+tail fingerprints synchronously (~0.1s)
            # so delta installs finish in ~1s instead of re-reading 2.6 GiB.
            # Full installs also record full active_sha256 immediately; delta
            # installs leave active_sha256 empty for non-blocking background backfill.
            from pc_install import sha256_file, quick_fingerprint, record_hash_cache, save_hash_cache
            cap = rec.get("capacity", 0)
            backup_stamp=stamp(m.backup_data_win)
            live_stamp=stamp(live)
            if original_sha256 and (not old or old.get("original")==backup_stamp):
                orig_hash=original_sha256
                record_hash_cache(m.backup_data_win, orig_hash, backup_stamp)
            else:
                orig_hash=sha256_file(m.backup_data_win)
            orig_quick=(old.get("original_quick_sha256") if old and old.get("original")==backup_stamp and old.get("original_quick_sha256")
                        else quick_fingerprint(m.backup_data_win, capacity=cap))
            active_quick=quick_fingerprint(live, capacity=cap)
            active_hash="" if mode=="delta" else sha256_file(live, use_cache=False)
            rec.update(original=backup_stamp, active=live_stamp,
                       original_sha256=orig_hash,
                       active_sha256=active_hash,
                       original_quick_sha256=orig_quick,
                       active_quick_sha256=active_quick,
                       written=written, mode=mode)
            synced(d/"new.json",json.dumps(rec,ensure_ascii=False).encode())
            os.replace(d/"new.json",receipt(m))
            save_hash_cache(m)
        (d/"pending.json").unlink()
    except BaseException:
        recover(m)
        raise
    try:
        clean(m)
        # Backups are content-addressed. Only release our own obsolete copies.
        keep={x["before"] for x in rec.get("files",{}).values()}
        for h in {x[1] for x in actions}|{x["before"] for x in old.get("files",{}).values()}:
            if h and h not in keep:raw_backup(m,h).unlink(missing_ok=True)
        if raw_path(m).exists():raw_path(m).rmdir()
    except OSError:pass

