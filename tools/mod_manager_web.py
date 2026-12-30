"""Local PC workspace, available only to its own loopback page."""
from __future__ import annotations
import json, os, secrets, tempfile, threading, webbrowser, urllib.request, zipfile, hashlib, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from mod_manager import ModManager, default_game_dir
from pc_install import preflight, unsupported_reason

ROOT = Path(__file__).resolve().parent
PAGE = ROOT / "mod_manager_html" / "index.html"
PORT = 47832
HOME = ROOT.parents[1] / "ModManager"

def open_manager():
    return ModManager(state_path=HOME/"pc.json",library_dir=HOME/"Mods",game_dir=default_game_dir())

def serialise(manager,infos=None):
    if infos is None:infos=manager.scan()
    plan=preflight(manager,infos)
    items=[]
    for m in infos:
        row=m.as_dict()
        reason=unsupported_reason(m)
        if reason:
            row["blocked"]=True
            row["errors"]=[reason]
            row["warnings"]=[]
        row["patch_count"]=len(row.pop("patches"))
        row["code_count"]=len(row.pop("code_files"))
        row["installed"]=m.mod_id in plan["installed"]
        items.append(row)
    return {"ok":True,"mods":items,"plan":plan,"library_dir":str(manager.library_dir)}

class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def send_value(self, data, status=200, html=False):
        body=(data if html else json.dumps(data,ensure_ascii=False)).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type",("text/html" if html else "application/json")+"; charset=utf-8")
        self.send_header("Content-Length",str(len(body)))
        self.send_header("Cache-Control","no-store")
        self.send_header("X-Frame-Options","DENY")
        self.send_header("X-Content-Type-Options","nosniff")
        self.send_header("Content-Security-Policy","default-src 'none'; connect-src 'self'; script-src 'nonce-"+self.server.token+"'; style-src 'unsafe-inline'; img-src data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
        self.end_headers()
        self.wfile.write(body)
    def do_GET(self):
        if self.headers.get('Host')!=self.server.address:
            return self.send_error(403)
        if self.path=="/":
            return self.send_value(PAGE.read_text("utf-8").replace("__SESSION__",self.server.token),html=True)
        if self.path=="/app-id":
            return self.send_value({"id":"vst-pc-form"})
        self.send_error(404)
    def do_POST(self):
        if (self.headers.get("Host")!=self.server.address or
            self.headers.get("Origin")!="http://"+self.server.address or
            self.headers.get("X-VST")!=self.server.token):
            return self.send_value({"error":"请刷新本地页面"},403)
        if self.path=="/api/pulse":
            self.server.last_seen=time.monotonic()
            return self.send_value({"ok":True})
        if not self.server.lock.acquire(False):
            return self.send_value({"error":"正在安装，请稍候"},409)
        try:
            self.connection.settimeout(30)
            length=int(self.headers["Content-Length"])
            m=self.server.manager
            extra={}
            # Toggle and order edit only the visible selection. Refresh, import
            # and every build must re-read the real files, even if the tab is old.
            cached=self.server.visible if self.path in ("/api/move","/api/toggle") else None
            if self.path in ("/api/import","/api/quick"):
                if not 0<length<=256*1024**2:raise ValueError("ZIP 大小应在 256 MiB 以内")
                # No base64. Copy the request in bounded pieces and unpack once.
                with tempfile.TemporaryDirectory(dir=m.library_dir.parent) as dirname:
                    path=Path(dirname)/("Mod-"+secrets.token_hex(3)+".zip")
                    digest=hashlib.sha256()
                    with path.open("wb") as out:
                        while length:
                            chunk=self.rfile.read(min(length,1024*1024))
                            if not chunk:raise ValueError("ZIP 上传中断")
                            digest.update(chunk)
                            out.write(chunk);length-=len(chunk)
                    key=digest.hexdigest()[:16]
                    archive=path.with_name("Mod-"+key+".zip")
                    path.rename(archive)
                    try: imported=m.import_zip(archive)
                    except zipfile.BadZipFile: raise ValueError("ZIP 损坏或格式不正确")
                extra["imported"]=[x.mod_id for x in imported]
                if self.path=="/api/quick":
                    old=m.enabled.copy()
                    try:
                        for x in imported:
                            reason=unsupported_reason(x)
                            if reason:raise ValueError(x.title+" "+reason)
                            m.enabled[x.mod_id]=True
                        m.save_state()
                        extra["result"]=m.build(use_legacy_base=self.headers.get("X-Base")=="legacy")
                    except Exception as e:
                        m.enabled=old;m.save_state()
                        raise ValueError("已导入库，未安装。"+str(e)) from e
            else:
                if not 0<=length<=8192:raise ValueError("请求大小异常")
                data=json.loads(self.rfile.read(length))
                if self.path=="/api/state":pass
                elif self.path=="/api/open-folder":os.startfile(m.library_dir)
                elif self.path=="/api/toggle":
                    if type(data.get("enabled"))!=bool:raise ValueError("状态值错误")
                    if data["enabled"]:
                        error=unsupported_reason(m.by_id(data["id"],infos=cached))
                        if error:raise ValueError(error)
                    m.set_enabled(data["id"],data["enabled"],infos=cached)
                elif self.path=="/api/move":
                    if data["delta"] not in (-1,1):raise ValueError("排序方向错误")
                    m.move(data["id"],data["delta"],infos=cached)
                elif self.path=="/api/install":
                    extra["result"]=m.build(use_legacy_base=data.get("legacy") is True)
                elif self.path=="/api/restore":
                    if data.get("confirm") is not True:raise ValueError("请先确认还原")
                    extra["result"]=m.restore_stock()
                else:raise ValueError("未知操作")
            if cached is None:
                self.server.visible=m.scan()
            else:
                by_id={x.mod_id:x for x in cached}
                self.server.visible=[by_id[key] for key in m.order if key in by_id]
                for item in self.server.visible:item.enabled=m.enabled.get(item.mod_id,False)
            self.send_value({**serialise(m,self.server.visible),**extra})
        except Exception as exc:
            self.server.visible=None
            self.send_value({"ok":False,"error":str(exc)},400)
        finally:
            self.server.last_seen=time.monotonic()
            self.server.lock.release()

def server_for(manager,port=0):
    host=ThreadingHTTPServer(("127.0.0.1",port),Handler)
    host.daemon_threads=False
    host.address="127.0.0.1:"+str(host.server_port)
    host.token=secrets.token_hex(24)
    host.manager=manager
    host.visible=None
    host.lock=threading.Lock()
    host.last_seen=time.monotonic()
    return host

def main():
    import sys
    if "--check" in sys.argv:
        state=serialise(open_manager())
        if not (PAGE.is_file() and state["ok"] and Path(state["plan"]["cli"]).is_file() and (ROOT/"vst_pc_form.exe").is_file()):
            raise RuntimeError("本地组件不完整")
        with server_for(open_manager()):pass
        return
    url=f"http://127.0.0.1:{PORT}/"
    try:server=server_for(open_manager(),PORT)
    except OSError:
        if json.load(urllib.request.urlopen(url+"app-id",timeout=2)).get("id")!="vst-pc-form":raise
        if "--no-browser" not in sys.argv:webbrowser.open(url)
        return
    if "--no-browser" not in sys.argv:webbrowser.open(url)
    with server:
        server.timeout=4
        while time.monotonic()-server.last_seen<150 or server.lock.locked():
            server.handle_request()

if __name__=="__main__":
    try: main()
    except Exception as error:
        import sys
        if sys.stderr is None and "--check" not in sys.argv:
            import ctypes
            ctypes.windll.user32.MessageBoxW(None,str(error),"vivid/silent · Mod 管理器",16)
        raise
