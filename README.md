# ModTrack

[![License: MITNC-1.1](https://img.shields.io/badge/License-MITNC--1.1-red.svg)](https://github.com/the-shop/mitnc/blob/v1.1/LICENSE)

轻量、快速、离线可用的 *vivid/stasis* PC 版 Mod 管理器。  
无需安装 .NET 或 UndertaleModTool，解压即用。

---

## 玩家快速上手（3 步）

> **前提**：请确保 Steam 版 *vivid/stasis* 已更新至 **6.2.2.2** 且为干净底包（如果不确定，先在 Steam 右键游戏 → 属性 → 已安装文件 → **验证游戏文件的完整性**）。

1. 前往右侧 **[Releases](https://github.com/Tea4fAkkk/ModTrack/releases)** 下载最新版 `ModTrack-*-win64.zip`，解压到任意英文或中文目录，双击 **`ModTrack.exe`**。
2. 将 Mod 的 `.zip` 压缩包直接拖进窗口（或点击 **导入 ZIP** / **快速安装**），勾选想启用的 Mod，支持直接拖动调整加载顺序。
3. 关闭游戏，点击右下角 **应用更改** 完成安装。想恢复原版时，点击 **还原游戏** 即可一键无损还原。

---

## 主要特点

- **轻量极速**：解压约 34 MB；底层由原生 C++17 编译器与 Rust 补丁器驱动，日常增删或开关 Mod 秒级增量完成。
- **全面兼容**：支持主流 VSML 与 ModTrack 格式的 Mod（代码补丁、脚本、对象、Shader、贴图、音频、字体、Excel 文本表与 `raw/` 外部资源）。
- **安全可还原**：自动核对游戏版本与 SHA-256 指纹，拒绝误覆写陌生/已被外部修改的 `data.win`；支持原子写入、崩溃自动恢复与一键还原干净原版。
- **纯粹离线**：原生桌面界面，不内置浏览器壳、不监听本地端口、不上传用户数据。

---

## 常见问题

- **提示「未识别，可能有外部 Mod」怎么办？**  
  先在 Steam 验证游戏文件完整性；确认是干净原版后点击 **确认干净底包** 即可。
- **提示「data.win 中缺少补丁目标脚本」怎么办？**  
  说明当前游戏目录不是 Steam **6.2.2.2**（例如旧版 6.2.0 / 6.2.1 或已打过其他不兼容补丁）。请在 Steam 更新至 6.2.2.2 并验证文件完整后重试。
- **卸载其他 Mod 管理器后无法直接安装怎么办？**  
  若之前用 ModTrack 安装过且后来在外部还原了游戏，点击 **确认干净底包** 即可清理旧记录并以当前原版重新建立基准。

---

## 开发者构建指南

本仓库为纯源码仓库，**不包含** *vivid/stasis* 的任何游戏资源或原版脚本。

### 运行单元测试（Python 3.10+）

```powershell
py -3 -m unittest discover -s tests -p "test_*mod*.py" -v
py -3 -m unittest discover -s tests -p "test_pc_*.py" -v
```

### 编译原生组件（C++17 + Rust）

需要 LLVM-MinGW、Rust (`rustc`)、zlib 源码与 GameMaker 2024.14 runtime：

```powershell
.\tools\build_pc_installer.ps1 `
  -Llvm "<llvm-mingw-dir>" `
  -Zlib "<zlib-src-dir>" `
  -Runtime "<gm-runtime-dir>"
```

### 打包独立桌面版

准备本地从正版游戏提取的原始脚本目录（`en_gml/`）：

```powershell
$env:MODTRACK_GML_DIR = "<extracted-en_gml-dir>"
$env:MODTRACK_DEST    = "<output-dir>"
py -3 tools\build_modtrack.py
```

---

## 许可协议 / License

本项目采用 **[MITNC-1.1（MIT + No Capture License）](LICENSE)** 许可协议（`SPDX-License-Identifier: LicenseRef-MITNC-1.1`）：

- 对非排除对象提供 MIT 风格的自由使用、修改、分发与商用权限（需保留版权及完整协议声明）；
- 保留全部文本与数据挖掘（TDM）权利，禁止存在不对称研究限制或 VIP 封锁行为的排除 AI 实体及其受控集团抓取、训练或使用（详见 [LICENSE](LICENSE) 与 [the-shop/mitnc](https://github.com/the-shop/mitnc)）。

> 免责声明：本项目为社区工具，与 *vivid/stasis* 官方及 Hajimeli / Team Vividstasis 无隶属关系。请支持正版游戏。
