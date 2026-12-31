"""ModTrack desktop. No browser, loopback listener or online dependencies."""
from pathlib import Path
import os,sys,ctypes,threading,time,queue,shutil,traceback,json
import tkinter as tk
from tkinter import ttk,messagebox,filedialog,font
from tkinterdnd2 import TkinterDnD,DND_FILES
from mod_manager import ModManager,DuplicateModError,default_game_dir
import pc_install as pc
import pc_assets as resources

ROOT=Path(__file__).resolve().parent
FROZEN=getattr(sys,"frozen",False)
HOME=Path(sys.executable).parent if FROZEN else ROOT.parents[1]/"ModTrack"
DATA=HOME/"Library"
BG="#0a0e17";BAR="#101624";FIELD="#070a12";LINE="#1e2940";ROW="#0e1422"
FG="#f2f6fc";SUB="#b0bdd4";MUTE="#7b8ba6"
ACC="#3db5ff";ACC_BG="#1d6fe8";ACC_HI="#3385ff";WHITE="#ffffff"
RED="#f43060";RED_TXT="#ff547d";RED_BG="#281322";RED_BG_HI="#3d1a30";RED_LINE="#732444"
BTN="#172034";BTN_HI="#212e4a";BTN_LINE="#273654";BTN_DIS="#111726";BTN_DIS_FG="#51607a"
SEL="#152642";HOVER="#1b263d";BAD="#ff547d";WARN="#f5b856"
CN="Microsoft YaHei UI"
def f(sz=14,b=False):return (CN,-sz,'bold' if b else 'normal')
def mono(sz=13):return ("Consolas",-sz)
def fmt(n):
    return "%.2f GiB"%(n/2**30) if n>=2**30 else "%.2f MiB"%(n/2**20) if n>=2**20 else "%.0f KiB"%(n/1024) if n else "0 B"
def summary(m):
    a=[]
    if m.code_mod:a.append("脚本")
    for name,n in m.resources.items():
        if n:a.append({"圣诞资源":"外部资源","原始资源":"RAW"}.get(name,name))
    return " + ".join(a) or "未知"
def frame(parent,bg=BG,**kw):return tk.Frame(parent,bg=bg,bd=0,highlightthickness=0,**kw)
def text(parent,s,fg=FG,ft=None,**kw):
    return tk.Label(parent,text=s,font=ft or f(),fg=fg,bg=parent["bg"],bd=0,anchor="w",padx=0,pady=0,**kw)
def line(parent):frame(parent,LINE,height=1).pack(fill='x')
def glyph(c,k,x,y,color):
    def l(*pts):c.create_line(*[v+(x if i%2==0 else y) for i,v in enumerate(pts)],width=1.6,fill=color,joinstyle="round",capstyle="round")
    if k=="plus":l(-6,0,6,0);l(0,-6,0,6)
    if k=="up":l(-5,2,0,-3,5,2)
    if k=="down":l(-5,-2,0,3,5,-2)
    if k=="bolt":l(1,-7,-6,1,-1,1,-2,7,6,-2,1,-2,1,-7)
    if k=="folder":l(-7,-5,-2,-5,0,-3,7,-3,7,5,-7,5,-7,-5);l(-7,-1,7,-1)
    if k=="check":l(-6,0,-1,5,7,-5)
    if k=="list":
        for i in (-5,0,5):l(-6,i,-5,i);l(-1,i,6,i)
    if k=="restore":l(-6,-6,-6,-1,-1,-1);l(-6,-1,-2,-5,3,-5,6,-2,6,2,3,5,-3,5)
    if k=="search":c.create_oval(x-6,y-6,x+3,y+3,outline=color,width=1.5);l(2,2,6,6)
    if k=="reload":l(6,-6,6,-1,1,-1);l(6,-1,2,-5,-3,-5,-6,-2,-6,2,-3,5,3,5,5,3)
    if k=="trash":l(-5,-4,5,-4);l(-2,-6,2,-6);l(-4,-4,-3,6,3,6,4,-4);l(-1,-1,-1,3);l(1,-1,1,3)
    if k=="info":c.create_oval(x-6,y-6,x+6,y+6,outline=color,width=1.5);l(0,-3,0,-3);l(0,0,0,4)
    if k=="clear":l(-5,-5,5,5);l(5,-5,-5,5)
def rect(c,x,y,w,h,r,b,border=None):
    if border:
        c.create_polygon(x+r,y,x+w-r,y,x+w,y,x+w,y+r,x+w,y+h-r,x+w,y+h,x+w-r,y+h,x+r,y+h,x,y+h,x,y+h-r,x,y+r,x,y,fill=border,smooth=True,splinesteps=12)
        x+=1;y+=1;w-=2;h-=2;r=max(1,r-1)
    c.create_polygon(x+r,y,x+w-r,y,x+w,y,x+w,y+r,x+w,y+h-r,x+w,y+h,x+w-r,y+h,x+r,y+h,x,y+h,x,y+h-r,x,y+r,x,y,fill=b,smooth=True,splinesteps=12)

def draw_brand_logo(c,x,y,size=26):
    s=size/64.0
    def pts(*coords):
        out=[]
        for px,py in coords:out.extend((x+px*s,y+py*s))
        return out
    c.create_polygon(*pts((32,1),(47.5,16.5),(32,32),(16.5,16.5)),fill="#ff006a",outline="")
    c.create_polygon(*pts((16.5,16.5),(32,32),(16.5,47.5),(1,32)),fill="#b8004d",outline="")
    c.create_polygon(*pts((47.5,16.5),(63,32),(47.5,47.5),(32,32)),fill="#00a8b8",outline="")
    c.create_polygon(*pts((32,32),(47.5,47.5),(32,63),(16.5,47.5)),fill="#00f0ff",outline="")
    c.create_line(*pts((16.5,16.5),(47.5,47.5)),fill="#141926",width=max(1.0,1.4*s))
    c.create_line(*pts((16.5,47.5),(47.5,16.5)),fill="#07080d",width=max(1.2,2.2*s))
    c.create_polygon(*pts((32,1),(63,32),(32,63),(1,32)),fill="",outline="#07080d",width=max(1.2,2.2*s))

class Button(tk.Canvas):
    def __init__(self,p,s,k,cmd,w,h=36,primary=False,variant=None):
        super().__init__(p,width=w,height=h,bg=p["bg"],bd=0,highlightthickness=0,takefocus=True,cursor="hand2")
        self.cmd,self.s,self.k,self.w,self.h=cmd,s,k,w,h
        self.variant=variant or ("primary" if primary else "default")
        self.primary=self.variant=="primary"
        self.enabled=True;self.hover=False
        self.bind("<Enter>",lambda e:self.draw(True));self.bind("<Leave>",lambda e:self.draw(False))
        self.bind("<Button-1>",lambda e:self.click());self.bind("<Return>",lambda e:self.click())
        self.bind("<space>",lambda e:self.click());self.bind("<FocusIn>",lambda e:self.draw(True))
        self.bind("<FocusOut>",lambda e:self.draw(False));self.draw()
    def click(self):
        if self.enabled:self.cmd()
    def active(self,flag):
        self.enabled=flag;self.configure(cursor="hand2" if flag else "arrow");self.draw()
    def draw(self,hover=False):
        self.delete("all")
        if not self.enabled:
            color,icon_col,back,border=BTN_DIS_FG,BTN_DIS_FG,BTN_DIS,"#1a2234"
        elif self.variant=="primary":
            color,icon_col=WHITE,WHITE
            back,border=(ACC_HI,"#66c4ff") if hover else (ACC_BG,"#368cff")
        elif self.variant=="red":
            color,icon_col=WHITE,WHITE
            back,border=("#ff4778","#ff759c") if hover else (RED,"#ff4d79")
        elif self.variant=="danger":
            color,icon_col=("#ffd8e2" if hover else "#f5b8c8"),(RED_TXT if hover else "#e8547a")
            back,border=(RED_BG_HI,"#9e2d56") if hover else (RED_BG,RED_LINE)
        else:
            color,icon_col=FG,(ACC if hover else SUB)
            back,border=(BTN_HI,"#3a5280") if hover else (BTN,BTN_LINE)
        rect(self,0,0,self.w,self.h,6,back,border)
        if self.k:glyph(self,self.k,18 if self.s else self.w/2,self.h/2,icon_col)
        if self.s:self.create_text(self.w/2+(10 if self.k else 0),self.h/2,text=self.s,font=f(13,self.variant in ("primary","red")),fill=color)

class Workbench:
    def __init__(self,root,m):
        self.root=root;self.m=m;self.items=[];self.visible=[];self.plan={}
        self.selected="";self.filter=0;self.busy=False;self.q=queue.Queue();self.controls=[]
        self._fp_q=queue.Queue();self._fp_pending=False;self._fp_dirty=False;self._fp_key=None;self._fp_seq=0
        self._drag_id=None;self._drag_start_y=0;self._dragging=False
        self._full_message="";self._full_info=""
        root.title("ModTrack    ·    Mod 管理器");root.configure(bg=BG)
        root.geometry("1104x740");root.minsize(880,580)
        if (ROOT/"modtrack.ico").exists():root.iconbitmap(str(ROOT/"modtrack.ico"))
        root.update_idletasks()
        try:
            hwnd=ctypes.windll.user32.GetParent(root.winfo_id())
            mode=ctypes.c_int(1)
            ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd,20,ctypes.byref(mode),4)
            caption=ctypes.c_int(0x00241610)  # BAR #101624 in BGR for Win11 seamless titlebar
            ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd,35,ctypes.byref(caption),4)
        except Exception:pass
        root.protocol("WM_DELETE_WINDOW",self.close)
        accent_strip=tk.Canvas(root,height=2,bg=BAR,bd=0,highlightthickness=0);accent_strip.pack(fill="x")
        def draw_strip(e=None):
            accent_strip.delete("all")
            w=max(2,accent_strip.winfo_width())
            steps=24
            for i in range(steps):
                t=i/(steps-1)
                r=int(244+(46-244)*t);g=int(36+(168-36)*t);b=int(118+(255-118)*t)
                x0=int(w*i/steps);x1=int(w*(i+1)/steps)+1
                accent_strip.create_rectangle(x0,0,x1,2,fill=f"#{r:02x}{g:02x}{b:02x}",outline="")
        accent_strip.bind("<Configure>",draw_strip)
        top=frame(root,BAR);top.pack(fill="x")
        head=frame(top,BAR);head.pack(fill="x",padx=20,pady=11)
        brand=tk.Canvas(head,width=126,height=36,bg=BAR,bd=0,highlightthickness=0)
        brand.pack(side="left",padx=(0,12))
        draw_brand_logo(brand,1,5,26)
        brand.create_text(35,18,anchor="w",text="Mod",font=f(15,True),fill=RED_TXT)
        brand.create_text(70,18,anchor="w",text="Track",font=f(15,True),fill=ACC)
        brand.create_line(124,6,124,30,fill=LINE,width=1)
        self.btn(head,"导入 ZIP","plus",self.import_zip,106).pack(side="left")
        self.btn(head,"快速安装","bolt",lambda:self.import_zip(True),110,variant="red").pack(side="left",padx=(8,0))
        self.btn(head,"Mod 文件夹","folder",lambda:os.startfile(m.library_dir),124).pack(side="left",padx=(8,0))
        self.btn(head,"刷新","reload",self.scan,82).pack(side="left",padx=(8,0))
        search=tk.Frame(head,bg=FIELD,height=36,width=206,bd=0,highlightthickness=1,highlightbackground=BTN_LINE,highlightcolor=ACC)
        search.pack(side="right",fill="y");search.pack_propagate(False)
        mag=tk.Canvas(search,width=34,height=34,highlightthickness=0,bg=FIELD);mag.pack(side="left");glyph(mag,"search",17,17,MUTE)
        self.query=tk.StringVar()
        self.entry=tk.Entry(search,bd=0,bg=FIELD,fg=FG,font=f(13),insertbackground=ACC,textvariable=self.query)
        self.entry.pack(side="left",fill="both",expand=True,padx=(0,8))
        self.placeholder=text(search,"搜索 Mod     Ctrl+F",MUTE,f(13));self.placeholder.place(x=34,y=7)
        self.placeholder.bind("<Button-1>",lambda e:self.entry.focus_set())
        self.entry.bind("<FocusIn>",lambda e:(self.placeholder.place_forget(),search.configure(highlightbackground=ACC)))
        self.entry.bind("<FocusOut>",lambda e:(search.configure(highlightbackground=BTN_LINE),self.placeholder.place(x=34,y=7) if not self.query.get() else None))
        self.entry.bind("<Escape>",lambda e:(self.query.set(""),self.canvas.focus_set()))
        self.query.trace_add("write",lambda *_:self.render())
        line(root)
        foot=frame(root,BAR);foot.pack(side="bottom",fill="x")
        status=frame(foot,BAR);status.pack(side="bottom",fill="x",padx=20,pady=12)
        self.apply_btn=self.btn(status,"应用更改","check",self.apply,136,40,True);self.apply_btn.pack(side="right")
        self.restore_btn=self.btn(status,"还原游戏","restore",self.restore,112,40,variant="danger");self.restore_btn.pack(side="right",padx=(8,12))
        self.message=text(status,"正在读取 Mod 库",SUB,f(13));self.message.pack(fill="x",expand=True)
        self.message.configure(cursor="hand2");self.message.bind("<Button-1>",lambda e:self.show_full_status())
        self.target=text(status,"",MUTE,mono(12));self.target.pack(fill="x",expand=True,pady=(4,0))
        line(foot)
        detail=frame(root);detail.pack(side="bottom",fill="x",padx=20,pady=12)
        self.audit_btn=self.btn(detail,"审计 data.win","list",self.audit_data,116);self.audit_btn.pack(side="right",padx=(8,0))
        self.baseline_btn=self.btn(detail,"确认干净底包","check",self.confirm_baseline,128);self.baseline_btn.pack(side="right",padx=(8,0))
        self.choose_btn=self.btn(detail,"游戏目录","folder",self.choose,108);self.choose_btn.pack(side="right",padx=(8,0))
        self.remove_btn=self.btn(detail,"移除","trash",self.remove_selected,78,variant="danger");self.remove_btn.pack(side="right",padx=(8,0))
        self.detail_btn=self.btn(detail,"详情","info",self.show_details,78);self.detail_btn.pack(side="right")
        self.info=text(detail,"",SUB,f(13));self.info.pack(fill="x",expand=True,pady=6)
        self.info.configure(cursor="hand2");self.info.bind("<Button-1>",lambda e:self.show_details())
        line_bottom=frame(root,LINE,height=1);line_bottom.pack(side="bottom",fill="x")
        middle=frame(root);middle.pack(fill="x",padx=20,pady=10)
        self.tabs=[];self.tab_bars=[]
        for i,name in enumerate(("全部","已启用","已安装","需处理")):
            wrap=frame(middle);wrap.pack(side="left",padx=(0,22))
            widget=text(wrap,name,MUTE,f(14));widget.pack(side="top",ipady=5)
            bar=frame(wrap,BG,height=2);bar.pack(side="top",fill="x")
            widget.configure(cursor="hand2");widget.bind("<Button-1>",lambda e,i=i:self.tab(i))
            self.tabs.append(widget);self.tab_bars.append(bar)
        self.down=self.btn(middle,"下移","down",lambda:self.move(1),80,32);self.down.pack(side="right")
        self.up=self.btn(middle,"上移","up",lambda:self.move(-1),80,32);self.up.pack(side="right",padx=(8,8))
        self.disable_all_btn=self.btn(middle,"全部停用","clear",self.disable_all,100,32,variant="danger");self.disable_all_btn.pack(side="right",padx=(8,0))
        self.count=text(middle,"",MUTE,f(12));self.count.pack(side="right",padx=(0,8))
        self.titles=tk.Canvas(root,bd=0,height=36,highlightthickness=0,bg=BAR);self.titles.pack(fill="x")
        table=frame(root);table.pack(fill="both",expand=True)
        style=ttk.Style(root)
        style.theme_use("clam")
        style.configure("Vertical.TScrollbar",background="#263552",troughcolor=BG,arrowcolor=MUTE,lightcolor=BG,darkcolor=BG,bordercolor=BG,width=12,arrowsize=12)
        style.map("Vertical.TScrollbar",background=[("active","#38507a")])
        self.scroll=ttk.Scrollbar(table,orient="vertical");self.scroll.pack(side="right",fill="y")
        self.canvas=tk.Canvas(table,bg=BG,bd=0,highlightthickness=0,yscrollcommand=self.scroll.set,takefocus=True)
        self.canvas.pack(fill="both",expand=True);self.scroll.configure(command=self.canvas.yview)
        self.canvas.bind("<Configure>",lambda e:self.rows())
        self.canvas.bind("<Button-1>",self.select)
        self.canvas.bind("<B1-Motion>",self.drag_motion)
        self.canvas.bind("<ButtonRelease-1>",self.drag_release)
        self.canvas.bind("<Double-Button-1>",self.double)
        self.canvas.bind("<Button-3>",self.menu)
        self.canvas.bind("<MouseWheel>",lambda e:self.canvas.yview_scroll(-int(e.delta/120)*2,"units"))
        self.canvas.bind("<space>",lambda e:self.toggle())
        self.canvas.bind("<Return>",lambda e:self.toggle())
        self.canvas.bind("<Delete>",lambda e:self.remove_selected())
        self.canvas.bind("<Up>",lambda e:self.step(-1));self.canvas.bind("<Down>",lambda e:self.step(1))
        root.bind("<Alt-Up>",lambda e:self.move(-1));root.bind("<Alt-Down>",lambda e:self.move(1))
        root.bind("<Control-f>",lambda e:self.entry.focus_set())
        root.bind("<Control-i>",lambda e:self.show_details())
        root.bind("<Control-o>",lambda e:self.import_zip())
        root.bind("<Control-Return>",lambda e:self.apply());root.bind("<F5>",lambda e:self.scan())
        root.drop_target_register(DND_FILES);root.dnd_bind("<<Drop>>",self.drop)
        self.rowh=40;self.measure=font.Font(font=f(14))
        self.root.after(80,self._poll_fingerprint)
        self.scan()
    def btn(self,*args,**kw):
        b=Button(*args,**kw);self.controls.append(b);return b
    def close(self):
        if not self.busy:self.root.destroy()
        else:self.report("操作进行中，请稍候再退出",WARN)
    def report(self,s,color=SUB):
        self._full_message=s
        clean=s.replace("\n"," ")
        shown=(clean[:78]+"…（点击查看全部）") if len(clean)>80 else clean
        self.message.configure(text=shown,fg=color)
    def show_full_status(self):
        if self._full_message and len(self._full_message.replace("\n"," "))>60:
            messagebox.showinfo("状态详情",self._full_message,parent=self.root)
    def fresh(self):
        pc.recover_pending(self.m)
        self.items=self.m.scan()
    def scan(self):
        self.work("读取本地文件",self.fresh,False)
    def work(self,description,fn,rescan=True):
        if self.busy:return
        self.busy=True;self.report(description+"…",ACC)
        for b in self.controls:b.active(False)
        def run():
            try:
                result=fn()
                if rescan:self.fresh()
                self.q.put((result,None))
            except Exception as error:
                self.q.put((None,error))
        threading.Thread(target=run,daemon=False).start()
        self.root.after(50,self.finish)
    def finish(self):
        if self.q.empty():self.root.after(50,self.finish);return
        result,error=self.q.get();self.busy=False
        for b in self.controls:b.active(True)
        if error is not None:
            self.items=self.m.scan()
        self.render()
        if error is None and self.m.data_win.is_file():
            self.schedule_fingerprint()
        if error is not None:
            if isinstance(error,DuplicateModError) and getattr(error,"_import_ctx",None):
                ctx=error._import_ctx
                lines=[f"• {c['title']}（现有：{c['old_version']}  →  新版：{c['new_version']}）" for c in error.conflicts[:10]]
                if len(error.conflicts)>10:lines.append(f"… 共 {len(error.conflicts)} 项")
                ask=messagebox.askyesno("覆盖更新已有 Mod",
                    "Mod 库中已存在以下 Mod 的不同版本，是否覆盖更新（保留启用状态和加载顺序）？\n\n"+"\n".join(lines),
                    parent=self.root)
                if ask:
                    self.import_zip(ctx["quick"],ctx["paths"],replace_existing=True)
                    return
                self.report("已取消覆盖导入",SUB)
                return
            msg=str(error)
            self.report("操作未完成，"+msg,BAD)
            messagebox.showerror("操作未完成",msg,parent=self.root)
        elif isinstance(result,str):self.report(result,ACC)
        elif isinstance(result,dict):
            if "audit_path" in result:
                confirmed=result.get("confirmed",[])
                names=result.get("suspected",[])
                confirmed_label="、".join(confirmed[:8]) if confirmed else "无 receipt 确认项"
                label="、".join(names[:8]) if names else "无疑似匹配"
                extra=("，另有未知代码改动" if result.get("unknown_count") else "")
                self.report("审计完成：确认 "+str(len(confirmed))+" 个，疑似 "+str(len(names))+" 个"+extra,ACC)
                messagebox.showinfo("data.win 审计",
                    "receipt 已确认的 Mod\n\n"+confirmed_label+
                    "\n\n内容指纹疑似匹配\n\n"+label+
                    ("\n\n发现未知代码改动，可能来自未收录的 Mod 或其他版本。" if result.get("unknown_count") else "")+
                    "\n\n完整报告已保存到\n"+result["audit_path"],parent=self.root)
                return
            if "removed" in result:
                tip="（若已安装到游戏，请点“应用更改”或“还原游戏”生效）" if result.get("was_installed") else ""
                self.report(f"已从 Mod 库移除 {result['title']}{tip}",ACC)
                return
            if "mode" not in result:
                self.report("已记录当前 data.win 的干净底包指纹",ACC)
                return
            mode=result["mode"]
            if mode=="restore":self.report("已还原安装前的游戏文件和外部资源",ACC)
            else:
                s={"delta":"增量安装","cached":"配置未变化","full":"完整写入"}[mode]
                warns=result.get("warnings") or []
                tail=f"   ·   {len(warns)} 条补丁提示\n" + "\n".join(f"• {w}" for w in warns[:20]) if warns else ""
                self.report(f"{s}   ·   data.win 写入 {fmt(result['written'])}   ·   {result['elapsed_seconds']:.2f} 秒   ·   {len(result['mods'])} 个 Mod{tail}",WARN if warns else ACC)
        else:self.hint()
    def schedule_fingerprint(self):
        if not self.m.data_win.is_file():return
        path=self.m.data_win
        key=(str(path.resolve()),tuple(pc.stamp(path)))
        if key==self._fp_key and not self._fp_dirty:return
        if self._fp_pending:
            self._fp_dirty=True
            return
        self._fp_pending=True;self._fp_dirty=False;self._fp_seq+=1
        seq=self._fp_seq
        game_dir=self.m.game_dir
        receipt_path=pc.receipt(self.m)
        backup_path=self.m.backup_data_win
        cache_path=pc.hash_cache_path(self.m)
        def worker():
            error=None
            try:
                info=pc.inspect_data_win(path,full=True,fresh=False,game_dir=game_dir,
                                         receipt_path=receipt_path,backup_path=backup_path)
                if info.get("full_sha256") and info.get("stamp"):
                    pc.backfill_receipt_hash(self.m, info["full_sha256"], info["stamp"])
                legacy=game_dir/"backup"/"data.win"
                if legacy.is_file():pc.inspect_data_win(legacy,full=True,fresh=False,game_dir=game_dir)
                if cache_path:pc.save_hash_cache(cache_path)
            except Exception as exc:
                error=str(exc)
            self._fp_q.put((seq,key,error))
        threading.Thread(target=worker,daemon=True).start()
    def _poll_fingerprint(self):
        try:
            while not self._fp_q.empty():
                seq,key,error=self._fp_q.get_nowait()
                self.finish_fingerprint(seq,key,error)
        except Exception:pass
        try:self.root.after(80,self._poll_fingerprint)
        except Exception:pass
    def finish_fingerprint(self,seq,key,error):
        self._fp_pending=False
        path=self.m.data_win
        if not path.is_file():return
        if self._fp_dirty or key!=(str(path.resolve()),tuple(pc.stamp(path))):
            self._fp_dirty=False
            if not self.busy:self.schedule_fingerprint()
            return
        if error:
            self.report("底包指纹后台检查失败，点“审计 data.win”查看详情",WARN)
            return
        self._fp_key=key
        self.render()
        if not self.busy:self.hint()
    def tab(self,index):
        if self.busy:return
        self.filter=index;self.canvas.yview_moveto(0);self.render()
    def hint(self):
        p=self.plan
        if not p.get("data_size"):self.report("请先选择含 data.win 的游戏目录",WARN)
        elif not p.get("enabled_mods") and p.get("has_backup"):self.report("要移除全部 Mod，请点“还原游戏”")
        elif p.get("backend_error") and p.get("backend_error")!="尚未启用 Mod":self.report(p["backend_error"],WARN)
        elif not p.get("enabled_mods"):self.report("勾选要安装的 Mod，或拖入 ZIP 文件")
        elif p.get("enabled_mods")==p.get("installed"):self.report("当前选择与上次安装顺序一致")
        else:self.report("有尚未应用的更改，关闭游戏后可安装",ACC)
    def render(self):
        if self.busy:return
        self.plan=p=pc.preflight(self.m,self.items)
        self.errors={i.mod_id:pc.unsupported_reason(i) for i in self.items}
        self.enabled=p['enabled_mods'];self.installed=p['installed']
        lists=[self.items,[i for i in self.items if i.enabled],[i for i in self.items if i.mod_id in self.installed],[i for i in self.items if self.errors[i.mod_id]]]
        for i,label in enumerate(["全部","已启用","已安装","需处理"]):
            active_tab=self.filter==i
            is_err_tab=(i==3 and len(lists[3])>0)
            tab_fg=(RED_TXT if i==3 else ACC) if active_tab else (RED_TXT if is_err_tab else MUTE)
            self.tabs[i].configure(text=label+"  "+str(len(lists[i])),fg=tab_fg,font=f(14,active_tab))
            self.tab_bars[i].configure(bg=(RED if i==3 else ACC) if active_tab else BG)
        q=self.query.get().lower().strip()
        self.visible=[m for m in lists[self.filter] if q in (m.mod_id+" "+m.title).lower()]
        if not any(m.mod_id==self.selected for m in self.visible):
            self.selected=self.visible[0].mod_id if self.visible else ""
        labels={"checking":"正在后台核对指纹","own_install":"ModTrack 已管理", "known_clean":"已识别干净底包",
                "unknown_baseline":"未识别，可能有外部 Mod", "external_modified":"检测到外部修改/版本变化",
                "invalid":"文件格式无效", "missing":"未找到 data.win"}
        state=labels.get(p.get("data_state"),p.get("data_state","未知状态"))
        ver=p.get("game_version") or ""
        digest=(p.get("data_sha256") or "")[:16]
        parts=[str(self.m.data_win), fmt(p["data_size"])]
        if ver: parts.append(ver)
        parts.append(state)
        if digest: parts.append(digest)
        self.target.configure(text="   ·   ".join(parts))
        self.baseline_btn.active((p.get("data_state") in ("unknown_baseline","external_modified") or p.get("orphan_backup")) and not p.get("has_backup"))
        self.apply_btn.active(p["ready"]);self.restore_btn.active(p["has_backup"])
        self.disable_all_btn.active(bool(self.enabled))
        self.count.configure(text="拖动排序 / Alt+↑↓")
        self.rows()
    def current(self):
        return next((m for m in self.visible if m.mod_id==self.selected),None)
    def rows(self):
        if not self.plan or self.busy:return
        c=self.canvas;c.delete("all");self.titles.delete("all")
        width=c.winfo_width()
        if width<160:return
        xs=max(560,width-116);xf=xs-48;xp=xf-74;xtype=max(300,xp-224);xversion=max(220,xtype-88)
        for x,s in [(20,"启用"),(76,"顺序"),(140,"Mod 名称"),(xversion,"版本"),(xtype,"内容"),(xp,"补丁"),(xf,"文件"),(xs,"游戏状态")]:
            self.titles.create_text(x,18,anchor="e" if x in (xp,xf) else "w",text=s,font=f(12),fill=MUTE)
        c.configure(scrollregion=(0,0,width,max(1,len(self.visible)*self.rowh)),yscrollincrement=self.rowh)
        if len(self.visible)*self.rowh<=c.winfo_height():
            c.yview_moveto(0);self.scroll.pack_forget()
        elif not self.scroll.winfo_ismapped():self.scroll.pack(side="right",fill="y",before=c)
        if not self.visible:
            c.create_text(width//2,84,text=("无匹配项，试试其他关键词" if self.query.get() else "此筛选下暂无 Mod") if self.items else "将 Mod 压缩包拖到这里，或点击「导入 ZIP」",fill=SUB,font=f(15))
        self.up.active(False);self.down.active(False)
        self.detail_btn.active(False);self.remove_btn.active(False)
        self._full_info=""
        self.info.configure(text="空格切换启用，拖动或 Alt+↑/↓ 调整顺序，右键查看更多操作",fg=SUB)
        for j,m in enumerate(self.visible):
            key=m.mod_id;err=self.errors[key];n=self.m.order.index(key);hot=key==self.selected
            active=key in self.installed
            y=j*self.rowh;mid=y+self.rowh//2
            base=SEL if hot else (ROW if j%2 else BG)
            c.create_rectangle(0,y,width,y+self.rowh,fill=base,outline="")
            if hot:
                c.create_rectangle(0,y,3,mid,fill=RED,outline="")
                c.create_rectangle(0,mid,3,y+self.rowh,fill=ACC,outline="")
                self.up.active(n>0);self.down.active(n<len(self.m.order)-1)
                self.detail_btn.active(True);self.remove_btn.active(True)
                desc=err or f"{m.title}     /     {len(m.code_files)} 个脚本    {len(m.patch_entries)} 个补丁    {sum(m.resources.values())} 个资源文件"
                self._full_info=desc
                shown=(desc[:68]+"…（点此查看详情）") if len(desc)>70 else desc
                self.info.configure(text=shown,fg=RED_TXT if err else SUB)
            rect(c,26,mid-8,16,16,4,ACC_BG if m.enabled else "#3b4c6e" if not err else "#4a2434")
            if m.enabled:glyph(c,"check",34,mid,WHITE)
            else:rect(c,27,mid-7,14,14,3,base)
            def put(x,s,col=SUB,font_=None,right=False):
                c.create_text(x,mid,text=s,anchor="e" if right else "w",font=font_ or f(13),fill=col)
            put(92,f'{n+1:02}',MUTE,mono(),True)
            name=m.title
            measure=self.measure
            max_name_w=max(80,xversion-156)
            if measure.measure(name)>max_name_w:
                while name and measure.measure(name+"…")>max_name_w:name=name[:-1]
                name+="…"
            put(140,name,FG if not err else MUTE,f(14))
            put(xversion,m.version[:11] if m.version!="未知" else "—",MUTE,mono())
            kind_txt=summary(m)
            max_type_w=max(80,xp-xtype-24)
            if measure.measure(kind_txt)>max_type_w:
                while kind_txt and measure.measure(kind_txt+"…")>max_type_w:kind_txt=kind_txt[:-1]
                kind_txt+="…"
            put(xtype,kind_txt,SUB)
            put(xp,str(len(m.patch_entries)),SUB,mono(),True);put(xf,str(sum(m.resources.values())),SUB,mono(),True)
            state="需处理" if err else ("已安装" if m.enabled else "待移除") if active else "待安装" if m.enabled else "未启用"
            if active and m.enabled and self.enabled.index(key)!=self.installed.index(key):state="顺序有变"
            state_col=RED_TXT if (err or state=="待移除") else WARN if state=="顺序有变" else ACC if state=="已安装" else "#8ecaff" if m.enabled else MUTE
            put(xs,state,state_col)
    def select(self,e):
        if self.busy:return
        self.canvas.focus_set()
        row=int(self.canvas.canvasy(e.y)//self.rowh)
        self._drag_id=None;self._dragging=False
        if 0<=row<len(self.visible):
            self.selected=self.visible[row].mod_id
            if e.x<=64 and e.num==1:self.toggle()
            else:
                if e.num==1 and self.filter==0 and not self.query.get().strip():
                    self._drag_id=self.selected;self._drag_start_y=e.y
                self.rows()
    def drag_motion(self,e):
        if self.busy or not self._drag_id or self.filter!=0 or self.query.get().strip():return
        if not self._dragging and abs(e.y-self._drag_start_y)<10:return
        self._dragging=True
        target_row=max(0,min(len(self.visible)-1,int(self.canvas.canvasy(e.y)//self.rowh)))
        cur_row=next((i for i,m in enumerate(self.visible) if m.mod_id==self._drag_id),None)
        if cur_row is not None and target_row!=cur_row:
            delta=1 if target_row>cur_row else -1
            self.move(delta)
    def drag_release(self,e):
        self._drag_id=None;self._dragging=False
    def double(self,e):
        if e.x>64 and 0<=self.canvas.canvasy(e.y)//self.rowh<len(self.visible):self.toggle()
    def step(self,d):
        if not self.visible or self.busy:return
        i=max(0,min(len(self.visible)-1,self.visible.index(self.current())+d))
        self.selected=self.visible[i].mod_id;self.rows();self.scroll_to(i)
    def scroll_to(self,i):
        top=int(self.canvas.canvasy(0)//self.rowh)
        n=self.canvas.winfo_height()//self.rowh
        if i<top or i>=top+n:self.canvas.yview_moveto(max(0,i-n+1 if i>top else i)/max(1,len(self.visible)))
    def menu(self,e):
        if self.busy or not self.visible:return
        self.select(e);item=self.current()
        if not item:return
        menu=tk.Menu(self.root,tearoff=0,font=f(13),bg=BAR,fg=FG,activebackground=SEL,activeforeground=FG,bd=0)
        menu.add_command(label="停用" if item.enabled else "启用",command=self.toggle)
        menu.add_command(label="查看详情与诊断",command=self.show_details)
        menu.add_separator()
        menu.add_command(label="上移",command=lambda:self.move(-1))
        menu.add_command(label="下移",command=lambda:self.move(1))
        menu.add_separator()
        menu.add_command(label="打开文件夹",command=lambda:os.startfile(item.payload_root))
        menu.add_command(label="从 Mod 库移除…",command=self.remove_selected)
        menu.tk_popup(e.x_root,e.y_root)
    def show_details(self):
        if self.busy:return
        m=self.current()
        if not m:return
        err=self.errors.get(m.mod_id,"")
        conflicts=[c["message"] for c in self.plan.get("conflicts",[]) if m.mod_id in c.get("mods",[]) or m.payload_root.name in c.get("mods",[])]
        lines=[
            f"名称：{m.title}",
            f"Mod ID：{m.mod_id}",
            f"版本：{m.version}",
            f"作者：{m.author}",
            f"类型：{m.kind}（{summary(m)}）",
            f"状态：{'已启用' if m.enabled else '未启用'} / {'已安装到游戏' if m.mod_id in self.installed else '未安装到游戏'}",
            f"路径：{m.payload_root}",
        ]
        if m.compatibility:lines.append(f"兼容版本：{m.compatibility}")
        if getattr(m,"requires",None):lines.append("必需依赖："+"、".join(m.requires))
        if getattr(m,"load_after",None):lines.append("加载顺序（位于其后）："+"、".join(m.load_after))
        lines.append("")
        lines.append(f"包含内容：{len(m.code_files)} 个脚本，{len(m.patch_entries)} 个补丁，{sum(m.resources.values())} 个资源文件")
        if m.resources:
            lines.append("资源分类："+"，".join(f"{k} {v} 个" for k,v in m.resources.items() if v))
        if err:
            lines.extend(["","【需处理原因】",err])
        if m.errors:
            lines.extend(["","【校验错误】",*[f"• {x}" for x in m.errors]])
        if m.warnings:
            lines.extend(["","【警告】",*[f"• {x}" for x in m.warnings]])
        if conflicts:
            lines.extend(["","【冲突提示】",*[f"• {x}" for x in conflicts]])
        if m.code_files:
            lines.extend(["",f"【脚本文件（前 25 项）】",*[f"• {x}" for x in m.code_files[:25]]])
            if len(m.code_files)>25:lines.append(f"… 共 {len(m.code_files)} 项")
        if m.patch_entries:
            entries=sorted({p.entry for p in m.patch_entries})
            lines.extend(["",f"【补丁目标脚本（共 {len(entries)} 个）】",*[f"• {x}" for x in entries[:25]]])
            if len(entries)>25:lines.append(f"… 共 {len(entries)} 项")
        dlg=tk.Toplevel(self.root)
        dlg.title(f"Mod 详情  ·  {m.title}")
        dlg.configure(bg=BG);dlg.geometry("640x480");dlg.minsize(480,320)
        if (ROOT/"modtrack.ico").exists():dlg.iconbitmap(str(ROOT/"modtrack.ico"))
        dlg.transient(self.root);dlg.grab_set()
        box=frame(dlg,BG);box.pack(fill="both",expand=True,padx=16,pady=14)
        sc=ttk.Scrollbar(box,orient="vertical");sc.pack(side="right",fill="y")
        txt=tk.Text(box,bg=FIELD,fg=FG,font=f(13),bd=0,highlightthickness=1,highlightbackground=LINE,
                    wrap="word",padx=12,pady=10,yscrollcommand=sc.set)
        txt.pack(fill="both",expand=True);sc.configure(command=txt.yview)
        txt.insert("1.0","\n".join(lines));txt.configure(state="disabled")
        bar=frame(dlg,BG);bar.pack(fill="x",padx=16,pady=(0,14))
        Button(bar,"关闭","",dlg.destroy,88,34,True).pack(side="right")
        Button(bar,"打开目录","folder",lambda:os.startfile(m.payload_root),112,34).pack(side="right",padx=(0,8))
        dlg.bind("<Escape>",lambda e:dlg.destroy())
    def disable_all(self):
        if self.busy or not self.enabled:return
        self.m.disable_all(infos=self.items)
        self.render();self.hint()
    def remove_selected(self):
        if self.busy:return
        m=self.current()
        if not m:return
        was_installed=m.mod_id in self.installed
        extra="\n\n注意：该 Mod 当前已安装到游戏，移除库文件后需点击“应用更改”或“还原游戏”才会从游戏内卸载。" if was_installed else ""
        if not messagebox.askyesno("从 Mod 库移除",f"确定要删除 Mod 库中的「{m.title}」吗？\n目录：{m.path}{extra}",parent=self.root):
            return
        def do_remove():
            res=self.m.remove_mod(m.mod_id)
            res["was_installed"]=was_installed
            return res
        self.work("移除 Mod",do_remove)
    def toggle(self):
        if self.busy:return
        m=self.current()
        if not m:return
        if not m.enabled and self.errors[m.mod_id]:self.report(self.errors[m.mod_id],WARN);return
        self.m.set_enabled(m.mod_id,not m.enabled,infos=self.items)
        m.enabled=not m.enabled;self.render();self.hint()
    def move(self,delta):
        if self.busy or not self.selected:return
        self.m.move(self.selected,delta,infos=self.items)
        self.items.sort(key=lambda x:self.m.order.index(x.mod_id));self.render();self.hint()
        if self.current():self.scroll_to(self.visible.index(self.current()))
    def choose(self):
        if self.busy:return
        folder=filedialog.askdirectory(title="选择包含 data.win 的游戏目录",mustexist=True)
        if not folder:return
        if not (Path(folder)/"data.win").is_file():
            self.report("此目录没有 data.win",BAD);return
        self.m.game_dir=Path(folder);self.m.save_state();self._fp_key=None;self._fp_dirty=True;self.scan()
    def confirm_baseline(self):
        if self.busy:return
        if self.plan.get("has_backup") or (self.plan.get("data_state") not in ("unknown_baseline","external_modified") and not self.plan.get("orphan_backup")):
            self.report("当前文件不需要重新确认底包",WARN);return
        if self.plan.get("orphan_backup"):
            prompt=(
                "检测到游戏目录中残留了未登记的旧备份文件（data.win.vstmod.original），但缺少对应的安装记录。\n\n"
                "请确认当前 data.win 已是干净原版。点击确定后将清理残留的旧备份文件，并以当前 data.win 作为干净底包基准。"
            )
        elif self.plan.get("stale_receipt"):
            if self.plan.get("known_clean_current"):
                prompt=(
                    "已检测到当前 data.win 已在外部恢复为官方干净原版，但游戏目录中残留了旧的 ModTrack 安装记录与旧备份。\n\n"
                    "点击确定后将清理旧记录与旧备份（data.win.vstmod.original），并以当前干净的 data.win 作为新基准。"
                )
            else:
                prompt=(
                    "检测到 data.win 已被 Steam 更新或其他 Mod 管理器改动，旧的 ModTrack 安装记录已失效。\n\n"
                    "请只在确认当前 data.win 是干净底包时继续。点击确定后将清理旧记录与旧备份（data.win.vstmod.original），并以当前 data.win 作为新基准。"
                )
        else:
            prompt=(
                "请只在 Steam 已验证游戏文件完整，且你确认没有其他 Mod 管理器改动时继续。\n\n"
                "若游戏刚刚经过 Steam 更新，确认后会以当前新版本的 data.win 作为新的干净底包基准。\n"
                "ModTrack 会记录完整 SHA-256，不会自动删除或合并其他管理器的文件。"
            )
        ver=self.plan.get("game_version") or ""
        ver_warn=""
        if ver and not ver.startswith("6.2.2.2"):
            ver_warn=(
                f"⚠ 注意：检测到当前目录游戏版本为「{ver}」，而 ModTrack 内置脚本库适配 Steam 6.2.2.2。\n"
                "非 6.2.2.2 底包安装代码补丁 Mod 可能会因脚本不匹配而报错或异常，建议先在 Steam 更新至 6.2.2.2。\n\n"
            )
        ok=messagebox.askokcancel("确认干净底包",ver_warn+prompt,parent=self.root)
        if ok:self.work("记录干净底包指纹",self.m.confirm_baseline,False)
    def audit_data(self):
        if self.busy:return
        def write_report():
            report=pc.audit_data_win(self.m,full=True)
            out=HOME/"Reports";out.mkdir(parents=True,exist_ok=True)
            path=out/("ModTrack-audit-"+time.strftime("%Y%m%d-%H%M%S")+".json")
            path.write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding="utf-8")
            detection=report.get("mod_detection",{})
            suspected=detection.get("suspected",[]) if isinstance(detection,dict) else []
            unknown=detection.get("unknown_changed_entries",[]) if isinstance(detection,dict) else []
            confirmed=detection.get("confirmed",[]) if isinstance(detection,dict) else []
            return {"audit_path":str(path), "confirmed":confirmed,
                    "suspected":[x.get("title",x.get("id","")) for x in suspected],
                    "unknown_count":len(unknown),
                    "available":bool(detection.get("available"))}
        self.work("读取 data.win 内容指纹",write_report,False)
    def clear(self):
        self.filter=0;self.query.set("");self.canvas.yview_moveto(0)
    def drop(self,e):
        paths=self.root.tk.splitlist(e.data)
        if paths:self.import_zip(False,paths)
    def import_zip(self,quick=False,paths=None,*,replace_existing=False):
        if self.busy:return
        if not paths:paths=filedialog.askopenfilenames(title="选择 Mod 压缩包",filetypes=[("ZIP 文件","*.zip")])
        if not paths:return
        paths=list(paths)
        if any(Path(p).suffix.lower()!=".zip" for p in paths):self.report("只支持 ZIP 压缩包",BAD);return
        self.clear()
        legacy=None
        if quick:
            import zipfile
            try:
                has_dll=False
                for path in paths:
                    with zipfile.ZipFile(path) as z:has_dll|=any(n.lower().endswith(".dll") for n in z.namelist())
                legacy=self.confirm(True,has_dll)
                if legacy is None:return
            except Exception as ex:self.report(str(ex),BAD);return
        def add():
            before=self.m.enabled.copy();order=list(self.m.order)
            before_dirs={p.resolve() for p in self.m.library_dir.iterdir() if p.is_dir()} if self.m.library_dir.is_dir() else set()
            incoming=[]
            try:
                for file in paths:
                    incoming.extend(self.m.import_zip(Path(file),replace_existing=replace_existing))
            except DuplicateModError as dup:
                dup._import_ctx={"paths":paths,"quick":quick}
                raise
            if quick:
                try:
                    for m in incoming:
                        reason=pc.unsupported_reason(m)
                        if reason:
                            # Clean up newly unpacked unsupported mod folders on failed quick-install.
                            for item in incoming:
                                if item.path.resolve() not in before_dirs and item.path.exists():
                                    shutil.rmtree(item.path,ignore_errors=True)
                            raise ValueError(reason)
                        self.m.enabled[m.mod_id]=True
                    self.m.save_state()
                    return self.m.build(use_legacy_base=legacy)
                except Exception:
                    self.m.enabled=before;self.m.order=order;self.m.save_state();raise
            verb="已覆盖更新" if replace_existing else "已加入 Mod 库"
            return f"{verb}，共 {len(incoming)} 项"
        self.work(("覆盖更新并安装" if replace_existing else "导入并安装") if quick else ("正在覆盖更新 ZIP" if replace_existing else "正在导入 ZIP"),add)
    def confirm(self,quick=False,has_dll=False):
        p=self.plan
        if not p.get("data_size"):self.report("请先选择游戏目录",WARN);return None
        if p.get("data_state") in ("unknown_baseline", "external_modified") and not p.get("legacy"):
            self.report("当前 data.win 未被证明是干净底包，不能直接覆盖",WARN)
            messagebox.showwarning("不能直接安装",
                "当前 data.win 可能来自其他 Mod 管理器或不同 Steam 版本。\n\n"
                "请先在 Steam 中验证文件，或提供一个确认干净的 backup\\data.win。\n"
                "ModTrack 不会自动合并或删除其他管理器留下的内容。",parent=self.root)
            return None
        legacy=p["previous_base"]
        trusted_names=resources.trusted_plugins(self.m.state_path.parent)
        has_dll=has_dll or any(m.enabled and any((m.payload_root/"raw"/key).exists() for key in trusted_names) for m in self.items)
        msg=["只安装来自可信来源的 Mod。"]
        if quick:msg.append("选中的 ZIP 将与当前启用项一起安装。")
        if has_dll:msg.append("所选 Mod 含 DLL。安装前会核对文件指纹，通过后写入游戏目录。")
        if p["legacy"] and not legacy:
            msg.append("检测到旧版 Mod。建议使用 backup\\data.win 作为底包，当前文件会单独保留，旧 Mod 不会自动合并。\n\n选“是”使用旧备份，选“否”使用当前文件。")
            choice=messagebox.askyesnocancel("选择底包并安装","\n\n".join(msg),parent=self.root)
            if p.get("requires_legacy") and choice is False:
                messagebox.showwarning("必须使用已识别底包","当前 data.win 未被证明是干净底包。请使用已识别的 backup\\data.win，或先完成 Steam 验证。",parent=self.root)
                return None
            return choice
        if quick or has_dll or not p["has_backup"]:
            msg.append("将更新 "+str(self.m.data_win)+"，可以还原。继续安装？")
            if not messagebox.askokcancel("确认安装","\n\n".join(msg),parent=self.root):return None
        return legacy
    def apply(self):
        if self.busy or not self.plan.get("ready"):return
        legacy=self.confirm()
        if legacy is not None:self.work("正在编译脚本并校验资源",lambda:self.m.build(use_legacy_base=legacy))
    def restore(self):
        if messagebox.askokcancel("还原游戏","恢复首次安装前的 data.win 和外部资源，停用所有 Mod，保留库内文件。",parent=self.root):
            self.work("还原安装前文件",self.m.restore_stock)

def manager(data,game=None):
    data.mkdir(exist_ok=True,parents=True)
    m=ModManager(state_path=data/"state.json",library_dir=data/"Mods",game_dir=game or default_game_dir())
    m.library_dir=data/"Mods";m.cli_path=ROOT/"vst_mod_cli_pc.exe"
    m.source_index=pc.SOURCES
    if game:m.game_dir=game
    return m

def main():
    try:ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except Exception:pass
    # Single running instance per directory. A second process must not
    # accidentally write a stale enabled list over the active one.
    import hashlib
    testing="--desktop-check" in sys.argv
    key=hashlib.sha256(str(HOME).lower().encode()).hexdigest()[:12]
    kernel=ctypes.WinDLL("kernel32",use_last_error=True)
    kernel.CreateMutexW.restype=ctypes.c_void_p
    mutex=kernel.CreateMutexW(None,False,"Local\\ModTrack-"+key+("-test" if testing else ""))
    if ctypes.get_last_error()==183:
        hwnd=ctypes.windll.user32.FindWindowW(None,"ModTrack    ·    Mod 管理器")
        if hwnd:
            ctypes.windll.user32.ShowWindow(hwnd,9);ctypes.windll.user32.SetForegroundWindow(hwnd)
        return
    root=TkinterDnD.Tk()
    root.withdraw()
    try:
        if testing:
            import tempfile
            temp=tempfile.TemporaryDirectory()
            data=Path(temp.name)
            m=manager(data,data)
        else:
            m=manager(DATA)
        app=Workbench(root,m)
        if testing:
            def check():
                if app.busy:root.after(100,check);return
                try:
                    assert not app.items and not app.enabled and not m.state_path.exists()
                    # Exercise explicit ZIP import in the disposable test library only.
                    import zipfile
                    fixture=data/"manual.zip"
                    with zipfile.ZipFile(fixture,"w") as z:
                        for item in ("Alpha","Beta"):
                            z.writestr(item+"/raw/modtrack_test/"+item+".txt",item)
                    m.import_zip(fixture)
                    app.fresh();app.render()
                    assert len(app.items)==2 and not app.enabled
                    app.selected=app.items[1].mod_id
                    app.toggle();assert app.current().enabled
                    app.move(-1);assert app.current() is app.items[0]
                    app.query.set("Beta");assert len(app.visible)==1
                    app.query.set("");app.tab(1);assert len(app.visible)==1;app.tab(0)
                    app.move(1)
                    app.selected=app.items[0].mod_id;app.toggle()
                    if "--preview" in sys.argv:
                        m.game_dir=default_game_dir();app.render()
                    app.hint();app.rows()
                    assert len(app.enabled)==2
                    assert pc.FORM.is_file() and m.cli_path.is_file()
                    pc.run([m.cli_path,"selftest"])
                    assert pc.pc_source("gml_GlobalScript_define_options")
                    log={"items":len(app.items),"enabled":len(app.enabled),"frozen":FROZEN,"version":"1.0.0-rc9.3","initial_items":0}
                    if "--preview" in sys.argv:
                        from PIL import ImageGrab
                        root.update()
                        screen=ImageGrab.grab(window=ctypes.windll.user32.GetParent(root.winfo_id()))
                        screen.save(HOME/"desktop.png")
                    if "--verify-copy" in sys.argv:
                        root.withdraw()
                        source=default_game_dir()/"backup"/"data.win"
                        if not source.exists():raise ValueError("测试需要匹配的备份")
                        m.game_dir=data
                        shutil.copyfile(source,m.data_win)
                        original=pc.stamp(m.data_win)
                        selected=m.enabled.copy()
                        m.enabled={app.items[0].mod_id:True}
                        def report(r):
                            return {k:r.get(k) for k in ("mode","written","compiled","patches","elapsed_seconds")}
                        log["full"]=report(m.build())
                        m.enabled=selected
                        log["incremental"]=report(m.build())
                        log["repeat"]=report(m.build())
                        m.restore_stock()
                        log["restored"]=original==pc.stamp(m.data_win)
                        if not log["restored"] or log["repeat"]["mode"]!="cached":raise ValueError("回读验证失败")
                    (HOME/"desktop-check.json").write_text(json.dumps(log),"utf8")
                except Exception:
                    (HOME/"desktop-error.txt").write_text(traceback.format_exc(),"utf8")
                finally:root.destroy()
            root.after(800,check)
        if not testing or "--preview" in sys.argv:root.deiconify()
        root.mainloop()
        if testing:temp.cleanup()
    except Exception as exc:
        if testing:(HOME/"desktop-error.txt").write_text(traceback.format_exc(),"utf8")
        else:messagebox.showerror("ModTrack",str(exc))
        raise

if __name__=="__main__":main()

