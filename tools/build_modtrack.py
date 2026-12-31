"""Offline build, requires pyinstaller, tkinterdnd2, pillow and prebuilt PC tools."""
import shutil,sys,os,subprocess,zipfile,re,sysconfig
from pathlib import Path
from PIL import Image,ImageDraw
tools=Path(__file__).resolve().parent
root=tools.parents[1]
stage=Path(os.environ["TEMP"])/"modtrack-desktop-build"
stage.mkdir(parents=True,exist_ok=True)
dest=Path(os.environ.get("MODTRACK_DEST", str(root/"releases"/"ModTrack"/"1.0.0-rc9.4")))
dist=dest/"ModTrack"
if dist.exists() and any(p.name not in {"_internal","ModTrack.exe","Licenses","README.md"} for p in dist.iterdir()):raise RuntimeError("鐠囬攱娲块幑銏＄€铏规窗瑜版洩绱濇穱婵堟殌閻滅増婀?Mod 鎼?)
# Include all original PC scripts from en_gml so third-party code-patch mods
# can target any script in the game, not only a fixed subset.  Validate that
# the core baseline targets are all present.
required_targets=(tools/"pc_source_targets.txt").read_text("ascii").splitlines()
if not required_targets or len(required_targets)!=len(set(required_targets)):
    raise ValueError("閸樼喎顫?PC 閼存碍婀扮槐銏犵穿娑撹櫣鈹栭幋鏍ㄦ箒闁插秴顦叉い?)
gml_dir=Path(os.environ.get("MODTRACK_GML_DIR", str(root/"en_gml")))
all_scripts=sorted(p for p in gml_dir.glob("gml_*.gml") if p.is_file() and re.fullmatch(r"gml_[a-zA-Z0-9_]+\.gml", p.name))
available_names={p.name for p in all_scripts}
missing_required=[name for name in required_targets if name not in available_names]
if missing_required:
    raise ValueError("en_gml 缂傚搫鐨箛鍛存付閻?PC 閼存碍婀? "+", ".join(missing_required[:10]))
with zipfile.ZipFile(stage/"pc_sources.zip","w",zipfile.ZIP_DEFLATED,compresslevel=6) as z:
    for script in all_scripts:
        z.write(script,script.name)
    print("PC scripts",len(z.namelist()),"zip bytes", (stage/"pc_sources.zip").stat().st_size if (stage/"pc_sources.zip").exists() else 0)
# Program icon: vivid/silent website four-facet diamond logo (matches public/favicon.svg).
def render_site_logo(size: int = 256) -> Image.Image:
    s = 16  # 1024x1024 supersample from 64x64 viewBox
    im = Image.new("RGBA", (64 * s, 64 * s), (0, 0, 0, 0))
    g = ImageDraw.Draw(im)
    def pts(*coords):
        return [(x * s, y * s) for x, y in coords]
    g.polygon(pts((32, 1), (47.5, 16.5), (32, 32), (16.5, 16.5)), fill="#ff006a")
    g.polygon(pts((16.5, 16.5), (32, 32), (16.5, 47.5), (1, 32)), fill="#b8004d")
    g.polygon(pts((47.5, 16.5), (63, 32), (47.5, 47.5), (32, 32)), fill="#00a8b8")
    g.polygon(pts((32, 32), (47.5, 47.5), (32, 63), (16.5, 47.5)), fill="#00f0ff")
    overlay = Image.new("RGBA", im.size, (0, 0, 0, 0))
    og = ImageDraw.Draw(overlay)
    og.line(pts((16.5, 16.5), (47.5, 47.5)), fill=(7, 8, 13, 122), width=round(1.6 * s))
    im = Image.alpha_composite(im, overlay)
    g = ImageDraw.Draw(im)
    border_w = round(2.2 * s)
    g.line(pts((16.5, 47.5), (47.5, 16.5)), fill="#07080d", width=border_w)
    outer = pts((32, 1), (63, 32), (32, 63), (1, 32), (32, 1))
    g.line(outer, fill="#07080d", width=border_w, joint="curve")
    return im.resize((size, size), Image.Resampling.LANCZOS)

im = render_site_logo(256)
ico_sizes = [(i, i) for i in (16, 24, 32, 48, 64, 128, 256)]
im.save(stage/"modtrack.ico", sizes=ico_sizes)
im.save(tools/"modtrack.ico", sizes=ico_sizes)
# Resolve the actual import location.  On a portable build host the package
# may live on PYTHONPATH (for example on D: to keep C: free), so sysconfig's
# global site-packages path is not reliable.
import tkinterdnd2
tkdnd=Path(tkinterdnd2.__file__).resolve().parent/"tkdnd"/"win-x64"
lib=Path(sysconfig.get_paths()["purelib"])
if not tkdnd.is_dir():
    raise RuntimeError("缂傚搫鐨?tkinterdnd2 閻?Windows 閸樼喓鏁撶紒鍕")
EXCLUDE_MODULES=(
    # Heavy third-party packages accidentally pulled in via Pillow/env hooks
    "numpy","scipy","pandas","matplotlib","cv2","torch","IPython","jupyter",
    "yaml","psutil","win32com","win32api","win32con","pywintypes","pythoncom",
    "charset_normalizer","certifi","requests","lxml","cffi","pycparser","cryptography",
    # Unused Pillow codecs & UI bridges (ModTrack only reads/writes PNG via PIL.Image)
    "PIL.AvifImagePlugin","PIL._avif","PIL.WebPImagePlugin","PIL._webp",
    "PIL.ImageQt","PIL.ImageTk","PIL._imagingtk","PIL._imagingcms",
    "PIL._imagingft","PIL._imagingmath","PIL._imagingmorph","PIL.ImageGrab",
    "PIL.PdfImagePlugin","PIL.PdfParser","PIL.EpsImagePlugin","PIL.FpxImagePlugin",
    "PIL.MicImagePlugin","PIL.PsdImagePlugin","PIL.SpiderImagePlugin",
    # Unused heavy stdlib modules
    "unittest","pydoc","doctest","pdb","test","lib2to3","sqlite3","asyncio",
    "multiprocessing","concurrent","xmlrpc","ftplib","smtplib","imaplib","poplib",
    "ssl","_ssl","curses","venv","ensurepip","distutils","setuptools","pkg_resources",
    "pip","turtle","turtledemo","idlelib","tkinter.tix","tkinter.scrolledtext",
)

def prune_dist(dist: Path):
    """Remove unused binaries and hundreds of Tcl/Tk tzdata/locale files after PyInstaller."""
    internal=dist/"_internal"
    if not internal.is_dir():return
    for pattern in (
        "numpy*","scipy*","yaml*","psutil*","win32*","pywin32*","charset_normalizer*",
        "libssl*","PIL/_avif*","PIL/_webp*","PIL/_imagingtk*","PIL/_imagingcms*",
        "PIL/_imagingft*","PIL/_imagingmath*","PIL/_imagingmorph*",
    ):
        for p in internal.glob(pattern):
            if p.is_dir():shutil.rmtree(p,ignore_errors=True)
            else:p.unlink(missing_ok=True)
    for rel in ("_tcl_data/tzdata","_tk_data/demos","_tk_data/images"):
        d=internal/rel
        if d.is_dir():shutil.rmtree(d,ignore_errors=True)
    for msg_dir in (internal/"_tcl_data"/"msgs", internal/"_tk_data"/"msgs"):
        if not msg_dir.is_dir():continue
        for f in msg_dir.glob("*.msg"):
            low=f.name.lower()
            if not (low.startswith(("en","zh")) or low=="c.msg"):
                f.unlink(missing_ok=True)

cmd=[sys.executable,"-m","PyInstaller","--noconfirm","--windowed","--onedir","--noupx","--name","ModTrack",
     "--icon",str(stage/"modtrack.ico"),"--distpath",str(dest),"--specpath",str(stage),"--workpath",str(stage/"work"),
     "--add-data",str(tkdnd)+";tkinterdnd2/tkdnd/win-x64"]
for mod in EXCLUDE_MODULES:
    cmd.extend(["--exclude-module",mod])
for file in ("pc_sources.zip","modtrack.ico"):
    cmd.extend(["--add-data",str(stage/file)+";."])
for file in ("vst_pc_form.exe","vst_mod_cli_pc.exe"):
    cmd.extend(["--add-binary",str(tools/file)+";."])
cmd.append(str(tools/"modtrack.py"))
subprocess.run(cmd,cwd=stage,check=True)
prune_dist(dist)
notices=dist/"Licenses"
notices.mkdir(exist_ok=True)
for name in ("pillow","tkinterdnd2","pyinstaller"):
    for f in [*lib.glob(name+"-*.dist-info/**/LICENSE*"),*lib.glob(name+"-*.dist-info/**/COPYING*")]:
        if f.is_file():shutil.copyfile(f,notices/(name+"-"+f.name))
for f in [Path(sys.base_prefix)/"LICENSE.txt",root/"tmp/pc-zlib/LICENSE"]:
    if f.is_file():shutil.copyfile(f,notices/("Python.txt" if f.suffix else "zlib.txt"))
for key in ["tk8.6","tcl8.6"]:
    f=Path(sys.base_prefix)/"tcl"/key/"license.terms"
    if f.exists():shutil.copyfile(f,notices/(key+".txt"))
files=[f for f in dist.rglob("*") if f.is_file()]
print(dist, len(files), "files", sum(f.stat().st_size for f in files), "bytes", flush=True)
