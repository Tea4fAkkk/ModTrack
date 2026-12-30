# ModTrack

轻量、快速、离线优先的 Windows *vivid/stasis* Mod 管理器。  
A lightweight, fast, offline-first Windows mod manager for *vivid/stasis*.

---

## 核心特性 / Features

- **原生 C++17 GML 编译器与 FORM 补丁器** (`native/vst_mod_core/`)
  - 无 .NET / UndertaleModTool 运行时依赖，完整覆盖 GM 2024.14 语义（990 个官方常量、2,984 个内置函数、180 个内置变量、18 个引擎数组、原生 `[array] Pop.v.v`、构造函数继承 `@@CopyStatic@@`、`@@SetStatic@@`、`with` 早返回栈平衡、`try/catch/finally` 栈展开、函数提升与嵌套局部函数、`globalvar`、跨脚本 `enum` 等）。
  - 结构化补丁命中/缺失诊断提示，避免静默漏打补丁。
- **完整 VSML 生态兼容** (`tools/pc_assets.py`, `tools/pc_install.py`)
  - 支持 `codepatches.json`、`codes/`（区分大小写冲突检测）、`objects/`、`shaders/`（含 HLSL11 二进制）、`fonts/`（PNG + `glyphs_*.csv`）、`excel/*.xlsx`、`sprites/` / `background/`（支持替换与新增/尺寸扩展）、`audios/`（支持替换与新增）及 `raw/` 外部资源。
- **极速增量安装与原子事务** (`tools/pc_transaction.py`, `tools/mod_manager_rust/src/pc_form.rs`)
  - Rust 原生处理 `data.win` 尾段媒体区块；尾部资源未变时仅重写前缀代码区实现秒级增量切换。
  - 完整 SHA-256 底包核对、后台指纹缓存、外部修改/Steam 更新自动识别、原子提交与崩溃自动恢复、一键无损还原原版。
- **原生轻量桌面端** (`tools/modtrack.py`)
  - 纯 Tkinter + TkinterDnD 原生界面，无内置浏览器或本地监听端口，支持拖入 ZIP、一键快速安装、拖拽排序、`data.win` 审计与一键详情诊断；精简打包体积仅 ~34 MiB（ZIP 约 15 MiB）。

---

## 目录结构 / Repository Layout

```text
ModTrack/
├── native/vst_mod_core/          # Pure C++17 GM 2024.14 GML compiler & FORM patcher
├── tools/
│   ├── modtrack.py               # Standalone Tkinter desktop UI
│   ├── mod_manager.py            # Mod library scanner, ZIP importer, conflict & order manager
│   ├── pc_install.py             # Full/delta data.win builder, baseline verifier & auditor
│   ├── pc_assets.py              # VSML & ModTrack asset compiler (sprites/audio/fonts/shaders/xlsx/raw)
│   ├── pc_transaction.py         # Atomic staged commits & crash recovery
│   ├── mod_manager_rust/         # Rust FORM media-tail utility (vst_pc_form)
│   ├── build_pc_installer.ps1    # Build native C++ & Rust binaries
│   └── build_modtrack.py         # Build slim frozen Windows package via PyInstaller
└── tests/                        # Unit & regression tests
```

---

## 构建与测试 / Build & Test

### 1. 运行单元测试 / Run Unit Tests

需要 Python 3.10+（推荐 3.12）及 `Pillow`、`tkinterdnd2`：

```powershell
py -3 -m unittest discover -s tests -p "test_*mod*.py" -v
py -3 -m unittest discover -s tests -p "test_pc_*.py" -v
```

### 2. 编译原生组件 / Build Native Binaries

需要 LLVM-MinGW (`clang++` / `clang`)、Rust (`rustc`)、zlib 源码与 GameMaker runtime（用于提取函数表）：

```powershell
.\tools\build_pc_installer.ps1 `
  -Llvm "<path-to-llvm-mingw>" `
  -Zlib "<path-to-zlib-src>" `
  -Runtime "<path-to-gm-runtime-2024.14>"
```

编译产物会输出到 `tools/vst_mod_cli_pc.exe` 与 `tools/vst_pc_form.exe` 并自动运行 `vst_mod_cli_pc.exe selftest`。

### 3. 打包桌面端 / Build Frozen Desktop App

准备你本地从正版游戏提取的原始 GML 脚本目录（`en_gml/`，本仓库不包含任何游戏本体资源），设置环境变量后执行：

```powershell
$env:MODTRACK_GML_DIR = "<path-to-extracted-en_gml>"
$env:MODTRACK_DEST    = "<output-dir>"
py -3 tools\build_modtrack.py
```

---

## 免责声明 / Disclaimer

本仓库仅包含 Mod 管理器与编译器源码，**不包含** *vivid/stasis* 的任何游戏资源、原版脚本或二进制数据文件。用户需拥有正版游戏并自行对本地文件进行操作。

## License

[MIT](LICENSE)
