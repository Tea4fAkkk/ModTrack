"""PC audio, sprite, font, excel, and media-tail replacements."""
import os, io, re, shutil, wave, struct, hashlib, bz2, zipfile
import xml.etree.ElementTree as ET
from pathlib import Path
from collections import defaultdict
from PIL import Image

TRUSTED={
    "vstimagepicker64.dll":"2e606b85c7b2d416a3644e21408d3bddbbdc11c8fb03ac60777afc0a2114f516",
    "vsttitleime64.dll":"d70a24450c237e9306b419ff168607a66dd567fe492d6d1e7e71aa50173a30b3",
}
RAW_EXT=set("png jpg jpeg bmp gif webp wav ogg mp3 flac ttf otf csv json txt ini xml yaml yml vsd dat bin vsc vsl srt mp4 webm tga fnt atlas lang strings vtt".split())

def trusted_plugins(extra_dir=None):
    merged=dict(TRUSTED)
    candidates=[]
    env_path=os.environ.get("MODTRACK_TRUSTED_PLUGINS")
    if env_path:candidates.append(Path(env_path))
    if extra_dir:candidates.append(Path(extra_dir)/"trusted_plugins.json")
    for cfg in candidates:
        if not cfg.is_file():continue
        try:
            import json
            raw=json.loads(cfg.read_text("utf-8-sig"))
            if isinstance(raw,dict):
                for k,v in raw.items():
                    if isinstance(k,str) and isinstance(v,str) and re.fullmatch(r"[0-9a-fA-F]{64}",v.strip()):
                        name=k.strip().lower()
                        if "/" not in name and "\\" not in name and name.endswith(".dll"):
                            merged[name]=v.strip().lower()
        except (OSError,ValueError):
            pass
    return merged

def sha(path):
    with path.open("rb") as f:return hashlib.file_digest(f,"sha256").hexdigest()

def safe_name(name, trusted=None):
    allowed=TRUSTED if trusted is None else trusted
    low=name.lower() if isinstance(name,str) else ""
    parts=low.split("/")
    return bool(name and len(name)<240 and
        not parts[0].startswith((".", "data.win", "backup","save","mods","profile","options.ini","steam_")) and
        not any(i in ("",".","..") or i.endswith(("."," ")) or "\\" in i or ":" in i or Path(i).is_reserved() for i in parts) and
        (low in allowed or Path(low).suffix.lower()[1:] in RAW_EXT))

def inventory(mods, *, trusted_dir=None):
    allowed=trusted_plugins(trusted_dir)
    raw,images,sounds={},{},{}
    raw_lower={}
    digest=hashlib.sha256()
    for mod in mods:
        root=mod.payload_root
        for folder in ("raw","vst_christmas","sprites","audios"):
            own_root = folder=="vst_christmas" and root.name.casefold()=="vst_christmas"
            base=root if own_root else root/folder
            if not base.is_dir():continue
            for f in sorted(base.rglob("*")):
                if f.is_dir():continue
                if f.is_symlink() or not f.resolve().is_relative_to(root.resolve()):raise ValueError("资源路径越界")
                rel_orig=f.relative_to(base).as_posix()
                rel=rel_orig.lower()
                key=(folder+"/"+rel if folder=="vst_christmas" else rel)
                if f.name.lower() in ("readme.md","thumbs.db",".ds_store"):continue
                media_folder=folder
                if folder=="vst_christmas":
                    if f.suffix.lower()==".png": media_folder="sprites"
                    else: media_folder="raw"
                if media_folder in ("sprites","audios"):
                    if media_folder=="sprites" and f.suffix.lower()==".png":dest=images
                    elif media_folder=="audios" and f.suffix.lower() in (".ogg",".wav"):dest=sounds
                    else:raise ValueError("无法识别内嵌资源 "+key)
                    # Preserve background subfolder hint when present (VSML SpriteReplacer)
                    is_bg = media_folder=="sprites" and f.parent.name.lower() in ("background","backgrounds")
                    mkey=("__bg__/"+f.stem.lower()) if is_bg else f.stem.lower()
                    if mkey in dest:raise ValueError("多个 Mod 修改同一个资源 "+mkey)
                    dest[mkey]=f
                    digest.update((folder+"/"+mkey+":"+sha(f)).encode())
                else:
                    dest_rel=(folder+"/"+rel_orig if folder=="vst_christmas" else rel_orig)
                    if not safe_name(dest_rel, allowed):raise ValueError("不允许写入该文件 "+dest_rel)
                    h=sha(f)
                    if key in allowed and h!=allowed[key]:raise ValueError("插件文件指纹不匹配 "+key)
                    if key in raw_lower and h!=raw_lower[key][1]:raise ValueError("同一外部文件存在冲突 "+dest_rel)
                    raw_lower[key]=(dest_rel,h)
                    raw[dest_rel]=(f,h)
    return raw,images,sounds,digest.hexdigest()

def media_counts(base, base_start):
    """Return (orig_txtr_count, orig_audo_count) from base data.win in O(1)."""
    with Path(base).open("rb") as f:
        tx_hdr=read(f,base_start,12)
        if tx_hdr[:4]!=b"TXTR":raise ValueError("找不到 TXTR 块")
        tx_cnt=uint(tx_hdr,8)
        au_start=base_start+8+uint(tx_hdr,4)
        au_hdr=read(f,au_start,12)
        if au_hdr[:4]!=b"AUDO":raise ValueError("找不到 AUDO 块")
        au_cnt=uint(au_hdr,8)
    return tx_cnt,au_cnt

def parse_excel_xlsx(path):
    """Zero-dependency parser for VSML excel/*.xlsx (col A -> col B string replacements)."""
    mapping={}
    with zipfile.ZipFile(path) as z:
        shared=[]
        if "xl/sharedStrings.xml" in z.namelist():
            root=ET.fromstring(z.read("xl/sharedStrings.xml"))
            for si in root.iter():
                if si.tag.endswith("}si") or si.tag=="si":
                    parts=[t.text or "" for t in si.iter() if t.tag.endswith("}t") or t.tag=="t"]
                    shared.append("".join(parts))
        sheets=sorted(n for n in z.namelist() if re.fullmatch(r"xl/worksheets/sheet\d+\.xml",n))
        if not sheets:return mapping
        sroot=ET.fromstring(z.read(sheets[0]))
        for row in sroot.iter():
            if not (row.tag.endswith("}row") or row.tag=="row"):continue
            cols={}
            for c in row:
                if not (c.tag.endswith("}c") or c.tag=="c"):continue
                ref=c.attrib.get("r","")
                col="".join(ch for ch in ref if ch.isalpha()).upper()
                ctype=c.attrib.get("t","")
                val=""
                if ctype=="s":
                    v=next((x for x in c if x.tag.endswith("}v") or x.tag=="v"),None)
                    if v is not None and v.text is not None:
                        idx=int(v.text)
                        if 0<=idx<len(shared):val=shared[idx]
                elif ctype=="inlineStr":
                    val="".join(t.text or "" for t in c.iter() if t.tag.endswith("}t") or t.tag=="t")
                else:
                    v=next((x for x in c if x.tag.endswith("}v") or x.tag=="v"),None)
                    if v is not None and v.text is not None:val=v.text
                cols[col]=val
            if "A" in cols and "B" in cols and cols["A"]:
                mapping[cols["A"]]=cols["B"] if cols["B"] else cols["A"]
    return mapping

def parse_font_csv(csv_path):
    """Parse VSML FontReplacer glyphs_<name>.csv."""
    text=Path(csv_path).read_text("utf-8-sig",errors="replace")
    meta={"display_name":"","em_size":12.0,"bold":False,"italic":False,"charset":0,"antialiasing":0,
          "scale_x":1.0,"scale_y":1.0,"range_start":32,"range_end":127,"glyphs":[]}
    head=0
    for line in text.splitlines():
        parts=line.split(";")
        if all(not x for x in parts):continue
        try:
            if head==0:
                meta["display_name"]=parts[0].replace('"',"")
                meta["em_size"]=float(parts[1])
                meta["bold"]=parts[2].strip().lower()=="true"
                meta["italic"]=parts[3].strip().lower()=="true"
                meta["charset"]=int(parts[4])
                meta["antialiasing"]=int(parts[5])
                meta["scale_x"]=float(parts[6])
                meta["scale_y"]=float(parts[7])
                head=1
                continue
            if head==1:
                meta["range_start"]=int(parts[0])
                head=2
            ch=int(parts[0]);sx=int(parts[1]);sy=int(parts[2]);sw=int(parts[3]);sh=int(parts[4])
            shift=int(parts[5]);off=int(parts[6])
            meta["glyphs"].append([ch,sx,sy,sw,sh,shift,off])
            meta["range_end"]=ch
        except (ValueError,IndexError):
            continue
    meta["glyphs"].sort(key=lambda g:g[0])
    if meta["glyphs"]:
        meta["range_start"]=meta["glyphs"][0][0]
        meta["range_end"]=meta["glyphs"][-1][0]
    return meta

def _sprite_frame_list(b, q):
    ver = uint(b, q + 60)
    frames_off = q + 56
    if uint(b, frames_off) == 0xffffffff:
        if ver in (1, 2, 3) and uint(b, q + 64) == 0:
            frames_off = q + 76 + (ver - 1) * 4
        else:
            return 0, 0
    return frames_off, uint(b, frames_off)

def _resolve_sprite_target(stem, sprt_table, b):
    """Match VSML/UMT `<sprite_name>_<frame>.png` convention first.
    Avoid misparsing `<sprite>_1.png` as `<sprite_1>` frame 0 when both
    `<sprite>` (with >=2 frames) and `<sprite_1>` exist in SPRT.
    """
    low = stem.lower()
    mat = re.fullmatch(r"(.+)_(\d+)", stem)
    if mat:
        base_name = mat[1]
        base_key = base_name.lower()
        idx = int(mat[2])
        if base_key in sprt_table:
            _, fcnt = _sprite_frame_list(b, sprt_table[base_key])
            if idx < fcnt or low not in sprt_table:
                return base_name, base_key, idx
    if low in sprt_table:
        return stem, low, 0
    if mat:
        return mat[1], mat[1].lower(), int(mat[2])
    return stem, low, 0

def plan_media_additions(prefix_bytes, mods, orig_txtr_count, orig_audo_count):
    """Split mod fonts/sprites/audios into:
    - in-place overrides (fast delta path) when replacing existing same-size sprite or group-0 sound
    - appended media pages/blobs (fonts, new/resized/shared/empty-frame sprites, backgrounds, new sounds) with assigned TXTR/AUDO indices.
    """
    b=prefix_bytes
    sprt_table=records(b,b"SPRT")
    sond_table=records(b,b"SOND")
    # Count TPAG references across all sprites so shared TPAG frames are never
    # edited in-place (which would corrupt sibling frames or collide in sprite_records).
    tpag_refcount=defaultdict(int)
    for q in sprt_table.values():
        frames_off,fcnt=_sprite_frame_list(b,q)
        if not frames_off:continue
        for fi in range(fcnt):
            tp=uint(b,frames_off+4+fi*4)
            if tp:tpag_refcount[tp]+=1
    appended_txtrs=[]  # list of (Path_to_png, width, height)
    appended_audos=[]  # list of Path_to_audio
    per_mod_fonts={}
    per_mod_sprites={}
    per_mod_audios={}
    inplace_images={}  # (sprt_key_lower, frame_idx) -> Path
    inplace_tpags={}   # tpag_ptr -> (sprt_key_lower, frame_idx)
    inplace_sounds={}
    media_digest=hashlib.sha256()

    for idx,mod in enumerate(mods):
        root=mod.payload_root
        # 1. fonts/*.png + glyphs_<name>.csv
        fdir=root/"fonts"
        if fdir.is_dir():
            fmeta=[]
            for png in sorted(fdir.glob("*.png")):
                csv_p=fdir/f"glyphs_{png.stem}.csv"
                if not csv_p.is_file():continue
                with Image.open(png) as im:
                    if im.format!="PNG" or im.width*im.height>67108864:
                        raise ValueError("字体贴图必须是有效 PNG: "+png.name)
                    w,h=im.size
                parsed=parse_font_csv(csv_p)
                tx_idx=orig_txtr_count+len(appended_txtrs)
                appended_txtrs.append((png,w,h))
                parsed.update(name=png.stem,width=w,height=h,txtr_index=tx_idx)
                fmeta.append(parsed)
                media_digest.update(f"font:{png.stem}:{sha(png)}:{sha(csv_p)}".encode())
            if fmeta:per_mod_fonts[idx]=fmeta

        # 2. sprites/*.png (+ vst_christmas/*.png)
        ext_spr_groups=defaultdict(list)
        for folder in ("sprites","vst_christmas"):
            own_root=folder=="vst_christmas" and root.name.casefold()=="vst_christmas"
            base=root if own_root else root/folder
            if not base.is_dir():continue
            for png in sorted(base.rglob("*.png")):
                if not png.is_file() or png.is_symlink():continue
                is_bg=(folder=="sprites" and png.parent.name.lower() in ("background","backgrounds"))
                stem=png.stem
                if is_bg:
                    with Image.open(png) as im:
                        if im.format!="PNG":raise ValueError("背景贴图必须是 PNG: "+png.name)
                        w,h=im.size
                    tx_idx=orig_txtr_count+len(appended_txtrs)
                    appended_txtrs.append((png,w,h))
                    ext_spr_groups[("__bg__",stem)].append({"frame":0,"sx":0,"sy":0,"sw":w,"sh":h,"tx":0,"ty":0,"bw":w,"bh":h,"txtr_index":tx_idx})
                    media_digest.update(f"bg:{stem}:{sha(png)}".encode())
                    continue
                # Determine if this can use fast in-place atlas edit
                orig_name,key,frame=_resolve_sprite_target(stem,sprt_table,b)
                target_id=(key,frame)
                can_inplace=False
                tp=0
                if key in sprt_table:
                    frames_off,fcnt=_sprite_frame_list(b,sprt_table[key])
                    if frames_off and frame<fcnt:
                        tp=uint(b,frames_off+4+frame*4)
                        if tp and tpag_refcount.get(tp,0)==1 and (tp not in inplace_tpags or inplace_tpags[tp]==target_id):
                            x,y,w,h,dx,dy,dw,dh,ow,oh,sheet=struct.unpack_from("<11H",b,tp)
                            with Image.open(png) as im:
                                if im.format=="PNG" and min(dw,dh,w,h)>0 and im.size in [(ow,oh),(dw,dh),(w,h)]:
                                    can_inplace=True
                if can_inplace:
                    inplace_images[target_id]=png
                    inplace_tpags[tp]=target_id
                    media_digest.update(f"spr_in:{key}:{frame}:{sha(png)}".encode())
                else:
                    # Drop any earlier in-place override for the same target frame if a later mod replaces it via appended TXTR
                    if target_id in inplace_images:
                        del inplace_images[target_id]
                    # Append new TXTR page + TPAG + SPRT update/add (supports new/resized/shared/empty-frame sprites!)
                    with Image.open(png) as im:
                        if im.format!="PNG" or im.width*im.height>16777216:
                            raise ValueError("贴图必须是有效 PNG: "+png.name)
                        w,h=im.size
                    tx_idx=orig_txtr_count+len(appended_txtrs)
                    appended_txtrs.append((png,w,h))
                    ext_spr_groups[("__spr__",orig_name)].append({"frame":frame,"sx":0,"sy":0,"sw":w,"sh":h,"tx":0,"ty":0,"bw":w,"bh":h,"txtr_index":tx_idx})
                    media_digest.update(f"spr_ext:{orig_name}:{frame}:{sha(png)}".encode())
        if ext_spr_groups:
            smeta=[]
            for (kind,name),frames in ext_spr_groups.items():
                frames.sort(key=lambda x:x["frame"])
                smeta.append({"name":name,"is_background":kind=="__bg__","frames":frames})
            per_mod_sprites[idx]=smeta

        # 3. audios/*.ogg|wav
        adir=root/"audios"
        if adir.is_dir():
            ameta=[]
            for af in sorted(adir.iterdir()):
                if not af.is_file() or af.suffix.lower() not in (".ogg",".wav"):continue
                low_stem=af.stem.lower()
                if low_stem in sond_table and uint(b,sond_table[low_stem]+28)==0:
                    inplace_sounds[low_stem]=af
                    media_digest.update(f"aud_in:{low_stem}:{sha(af)}".encode())
                elif low_stem not in sond_table:
                    au_idx=orig_audo_count+len(appended_audos)
                    appended_audos.append(af)
                    dur=1.0
                    if af.suffix.lower()==".wav":
                        try:
                            with wave.open(str(af),"rb") as wr:
                                if wr.getframerate():dur=max(0.01,wr.getnframes()/wr.getframerate())
                        except Exception:pass
                    ameta.append({"name":af.stem,"filename":af.name,"ext":af.suffix.lower(),"audo_index":au_idx,"duration_sec":dur})
                    media_digest.update(f"aud_ext:{af.stem}:{sha(af)}".encode())
                else:
                    raise ValueError("暂不支持外部音频组内已有音频替换: "+af.name)
            if ameta:per_mod_audios[idx]=ameta

    return dict(
        appended_txtrs=appended_txtrs,
        appended_audos=appended_audos,
        per_mod_fonts=per_mod_fonts,
        per_mod_sprites=per_mod_sprites,
        per_mod_audios=per_mod_audios,
        inplace_images=inplace_images,
        inplace_sounds=inplace_sounds,
        digest=media_digest.hexdigest(),
    )

def uint(b,i):
    return struct.unpack_from("<I",b,i)[0]
def put(b,i,v):
    struct.pack_into("<I",b,i,v)
def tag(b,name):
    k=8
    while k+8<=len(b):
        if b[k:k+4]==name:return k
        k+=8+uint(b,k+4)
    raise ValueError("找不到 "+name.decode())
def entries(b,kind):
    k=tag(b,kind)
    for i in range(uint(b,k+8)):
        pos=uint(b,k+12+i*4)
        if pos:yield pos
def records(b,kind):
    d={}
    for pos in entries(b,kind):
        at=uint(b,pos)
        name=b[at:b.index(0,at)].decode("utf-8").lower()
        d[name]=pos
    return d
def read(f,at,size):
    f.seek(at)
    value=f.read(size)
    if len(value)!=size:raise ValueError("资源数据被截断")
    return value
def copy_span(f,out,at,length):
    f.seek(at)
    while length>0:
        chunk=f.read(min(length,1<<20))
        if not chunk:raise ValueError("资源流提前结束")
        out.write(chunk);length-=len(chunk)
def align(out,n):
    out.write(bytes(-out.tell()%n))

def sound_records(b,sounds):
    if not sounds:return {}
    result={}
    table=records(b,b"SOND")
    for name,f in sounds.items():
        if name not in table:raise ValueError("找不到现有音频 "+name)
        q=table[name]
        if uint(b,q+28)!=0:raise ValueError("音频属于独立音频组 "+name)
        idx=uint(b,q+32)
        if idx in result:raise ValueError("音频数据别名冲突")
        if f.suffix.lower()==".ogg":
            with f.open("rb") as stream:head=stream.read(128)
            if head[:5]!=b"OggS\x00" or b"\x01vorbis" not in head:raise ValueError("需要 Ogg Vorbis 音频")
            put(b,q+4,102);put(b,q+8,0)
        else:
            with wave.open(str(f),"rb") as reader:
                if reader.getnchannels() not in (1,2) or reader.getsampwidth()!=2 or not reader.getnframes():raise ValueError("需要 16 位 PCM WAV 音频")
                if len(reader.readframes(min(reader.getnframes(),128)))<2:raise ValueError("音频数据错误")
            reference=next((p for p in table.values() if uint(b,p+4)==101 and uint(b,p+8)),None)
            if not reference:raise ValueError("底包不支持 WAV")
            put(b,q+4,101);put(b,q+8,uint(b,reference+8))
        result[idx]=f
    return result

def sprite_records(b,images):
    groups=defaultdict(list)
    if not images:return groups
    sprites=records(b,b"SPRT")
    used=set()
    for name,path in images.items():
        if isinstance(name,tuple):
            key,frame=name
            label=f"{key}_{frame}"
        else:
            _,key,frame=_resolve_sprite_target(name,sprites,b)
            label=name
        if key not in sprites:raise ValueError("找不到现有贴图 "+label)
        q=sprites[key]
        frames,fcnt=_sprite_frame_list(b,q)
        if not frames:raise ValueError("不支持骨骼或矢量图 "+key)
        if frame>=fcnt:raise ValueError("贴图帧超出范围 "+label)
        p=uint(b,frames+4+frame*4)
        if not p or p in used:raise ValueError("空帧或共享贴图重复修改 "+label)
        used.add(p)
        x,y,w,h,dx,dy,dw,dh,ow,oh,sheet=struct.unpack_from("<11H",b,p)
        if min(dw,dh,w,h)==0:raise ValueError("空贴图 "+label)
        groups[sheet].append((path,(x,y,w,h),(dx,dy,dw,dh,ow,oh)))
    return groups

def decode(data,work,form,run):
    if data[:4]==b"\x89PNG":
        with Image.open(io.BytesIO(data)) as im:
            if im.width*im.height>16777216:raise ValueError("纹理页过大")
            return im.convert("RGBA")
    if data[:4]==b"2zoq":
        w,h,size=struct.unpack_from("<HHI",data,4)
        if not 0<size<=84*1024**2:raise ValueError("纹理数据超过限制")
        decoder=bz2.BZ2Decompressor()
        data=decoder.decompress(data[12:],max_length=size+1)
        if not decoder.eof or len(data)!=size:raise ValueError("压缩纹理损坏")
    if data[:4]!=b"fioq":raise ValueError("无法识别纹理页格式")
    w,h=struct.unpack_from("<HH",data,4)
    (work/"in.qoi").write_bytes(data)
    run([form,"qoi-decode",work/"in.qoi",work/"out.rgba",str(w),str(h)])
    return Image.frombytes("RGBA",(w,h),(work/"out.rgba").read_bytes())
def updated_page(data,edits,work,form,run):
    work.mkdir()
    canvas=decode(data,work,form,run)
    for f,(x,y,w,h),(dx,dy,dw,dh,ow,oh) in edits:
        if x+w>canvas.width or y+h>canvas.height:raise ValueError("纹理帧越界")
        with Image.open(f) as im:
            if im.format!="PNG" or im.size not in [(ow,oh),(dw,dh),(w,h)] or im.width*im.height>16777216:
                raise ValueError(f"{f.name} 需要 {ow}×{oh} 或 {w}×{h} 的 PNG")
            patch=im.convert("RGBA")
            if im.size==(ow,oh) and (dw,dh)!=(ow,oh):
                # Keep the full replacement visible. The old atlas frame is
                # the destination rectangle, so resize instead of silently
                # clipping newly drawn pixels outside the old bounding box.
                pass
            if patch.size!=(w,h):patch=patch.resize((w,h),Image.Resampling.LANCZOS)
            canvas.paste(patch,(x,y))
    result=work/"page"
    if data[:4]==b"\x89PNG":
        canvas.save(result,format="PNG")
    else:
        (work/"patch.rgba").write_bytes(canvas.tobytes())
        run([form,"qoi-encode",work/"patch.rgba",work/"patch.qoi",str(canvas.width),str(canvas.height)])
        if data[:4]==b"2zoq":
            with result.open("wb") as out, (work/"patch.qoi").open("rb") as src:
                out.write(data[:8]+struct.pack("<I",os.fstat(src.fileno()).st_size))
                compress=bz2.BZ2Compressor(6)
                while block:=src.read(1<<20):out.write(compress.compress(block))
                out.write(compress.flush())
        else:shutil.copyfile(work/"patch.qoi",result)
    return result

def padded(prefix,capacity,size):
    buf=bytearray(prefix)
    if capacity<len(buf)+8 or capacity%128!=0:raise ValueError("代码段容量不足")
    buf+=b"HELP"+struct.pack("<I",capacity-len(buf)-8)
    buf+=bytes(capacity-len(buf))
    put(buf,4,size-8)
    return buf

def rebuild_media(base,base_start,b,cap,outpath,sheets,sounds,tmp,form,run,*,appended_txtrs=(),appended_audos=()):
    # Keep existing media indexes. Only reencode edited sheets; stream untouched records and append any new TXTR/AUDO entries.
    with base.open("rb") as src,outpath.open("xb") as out:
        out.write(padded(b,cap,cap))
        start=base_start
        for kind,edits,appends in ((b"TXTR",sheets,appended_txtrs),(b"AUDO",sounds,appended_audos)):
            header=read(src,start,12)
            end=start+8+uint(header,4)
            n=uint(header,8)
            if header[:4]!=kind or n>100000 or any(i>=n for i in edits):raise ValueError("媒体索引异常")
            texture=kind==b"TXTR"
            total_n=n+len(appends)
            orig_header_size=12+n*(32 if texture else 4)
            orig_table=bytearray(read(src,start,orig_header_size))
            dest=out.tell()
            if texture:
                # Layout: 4CC + size + total_n + total_n*4 ptrs + total_n*28 entry structs
                table=bytearray(12+total_n*32)
                table[:8]=orig_table[:8]
                put(table,8,total_n)
                entry_base_off=12+4*total_n
                for i in range(n):
                    orig_off=uint(orig_table,12+4*i)-start
                    new_off=entry_base_off+28*i
                    put(table,12+4*i,dest+new_off)
                    table[new_off:new_off+28]=orig_table[orig_off:orig_off+28]
                for k,(png_path,pw,ph) in enumerate(appends):
                    i=n+k
                    new_off=entry_base_off+28*i
                    put(table,12+4*i,dest+new_off)
                    put(table,new_off+0,1)  # scaled
                    put(table,new_off+4,0)  # generatedMips
                    put(table,new_off+8,png_path.stat().st_size)
                    put(table,new_off+12,pw)
                    put(table,new_off+16,ph)
                    put(table,new_off+20,0) # indexInGroup
                    put(table,new_off+24,0) # blob ptr patched below
            else:
                table=bytearray(12+total_n*4)
                table[:8]=orig_table[:8]
                put(table,8,total_n)
                table[12:12+4*n]=orig_table[12:12+4*n]
            out.write(table)
            for i in range(n):
                if texture:
                    off=12+4*total_n+28*i
                    length=uint(table,off+8)
                    pos=uint(table,off+24)
                    if not pos:
                        if i in edits:raise ValueError("贴图存放在外部文件")
                        continue
                    align(out,128);put(table,off+24,out.tell())
                    if i in edits:
                        if length>96<<20:raise ValueError("纹理页过大")
                        page=updated_page(read(src,pos,length),edits[i],tmp/("sheet%d"%i),form,run)
                        put(table,off+8,page.stat().st_size)
                        with page.open("rb") as handle:shutil.copyfileobj(handle,out,1<<20)
                        out.seek(max(0,length-page.stat().st_size)+(128<<10),1)
                    else:copy_span(src,out,pos,length)
                else:
                    ptr=12+4*i
                    pos=uint(orig_table,ptr)
                    align(out,4);put(table,ptr,out.tell())
                    if i in edits:
                        f=edits[i]
                        out.write(struct.pack("<I",f.stat().st_size))
                        with f.open("rb") as handle:shutil.copyfileobj(handle,out,1<<20)
                        out.seek(max(0,uint(read(src,pos,4),0)-f.stat().st_size)+(64<<10),1)
                    else:copy_span(src,out,pos,4+uint(read(src,pos,4),0))
            # Write appended new textures/audios
            for k,item in enumerate(appends):
                i=n+k
                if texture:
                    png_path,pw,ph=item
                    off=12+4*total_n+28*i
                    align(out,128);put(table,off+24,out.tell())
                    put(table,off+8,png_path.stat().st_size)
                    with png_path.open("rb") as handle:shutil.copyfileobj(handle,out,1<<20)
                else:
                    af=item
                    ptr=12+4*i
                    align(out,4);put(table,ptr,out.tell())
                    out.write(struct.pack("<I",af.stat().st_size))
                    with af.open("rb") as handle:shutil.copyfileobj(handle,out,1<<20)
            align(out,16)
            after=out.tell();out.truncate(after)
            if after>0xffffffff:raise ValueError("安装后文件超过 4 GiB")
            put(table,4,after-dest-8);out.seek(dest);out.write(table);out.seek(after)
            start=end
        out.seek(4);out.write(struct.pack("<I",after-8));out.flush();os.fsync(out.fileno())
    run([form,"verify",outpath])


def media_ranges(base,base_start,live,live_start,old,sheets,sounds,tmp,form,run):
    """Return bounded nonoverlapping patch spans, or None if new media outgrow a slot."""
    if "sheet_ids" not in old or "sound_ids" not in old:return None
    changes=[]
    budget=64<<20
    with base.open("rb") as src,live.open("rb") as current:
        original=base_start
        active=live_start
        for kind,edits,prior in ((b"TXTR",sheets,old["sheet_ids"]),(b"AUDO",sounds,old["sound_ids"])):
            orig=read(src,original,12)
            now=read(current,active,12)
            n=uint(orig,8)
            if n>100000 or orig[:4]!=kind or now[:4]!=kind or n!=uint(now,8):return None
            original_end=original+8+uint(orig,4)
            active_end=active+8+uint(now,4)
            is_texture=kind==b"TXTR"
            header=12+n*(32 if is_texture else 4)
            first=read(src,original,header)
            layout=read(current,active,header)
            def address(table,index,start):
                offset=uint(table,12+index*4)
                if not is_texture:return offset
                if offset!=start+12+4*n+28*index:raise ValueError("纹理表偏移异常")
                return uint(table,offset-start+24)
            for i in sorted(set(prior)|set(edits)):
                if i<0 or i>=n:return None
                at=address(layout,i,active)
                original_at=address(first,i,original)
                if not at or not original_at:return None
                until=active_end
                for j in range(i+1,n):
                    limit=address(layout,j,active)
                    if limit:
                        until=limit
                        break
                if not (active+header<=at<until<=active_end and original+header<=original_at<original_end):
                    raise ValueError("资源区域异常")
                if is_texture:
                    field=uint(layout,12+4*i)+8
                    length=uint(first,uint(first,12+4*i)-original+8)
                    if length>budget or original_at+length>original_end:return None
                    data=read(src,original_at,length)
                    if i in edits:
                        path=updated_page(data,edits[i],tmp/("slot%d"%i),form,run)
                        if path.stat().st_size>min(until-at,budget):return None
                        data=path.read_bytes()
                    changes.append((field,struct.pack("<I",len(data))))
                elif i in edits:
                    length=edits[i].stat().st_size
                    if length+4>min(until-at,budget):return None
                    data=struct.pack("<I",length)+edits[i].read_bytes()
                else:
                    length=uint(read(src,original_at,4),0)+4
                    if length>budget or original_at+length>original_end:return None
                    data=read(src,original_at,length)
                if len(data)>min(until-at,budget):return None
                changes.append((at,data));budget-=len(data)
            original=original_end
            active=active_end
        if active!=os.fstat(current.fileno()).st_size:return None
    return sorted(changes)
