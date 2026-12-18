# JustSnip

一款极致轻量、毫秒级响应、纯原生开发的 Windows 独立截图与标注工具，完整复刻并强化微信内置截图体验。

- **单文件便携**：纯 C++20 + Win32 + Direct2D / DirectWrite + WIC 静态编译，成品 `JustSnip.exe` 仅 **~420 KB**，**零第三方 DLL 与 VC++ 运行库依赖**。
- **超低占用与零闪烁响应**：常驻系统托盘待机内存仅 **`< 3 MB`**、CPU `0%`；按下全局热键瞬间**先抓帧后弹窗**，完整冻结右键菜单与悬停提示。
- **纯内存“暂存区”不落盘**：完成截图直接以 `CF_DIB` + `PNG` 双格式写入系统剪贴板，可在微信、QQ、飞书、Word、浏览器、IDE 中直接 `Ctrl + V` 粘贴，绝不在硬盘留存临时文件；仅在点击“另存为”或按 `Ctrl + S` 时按需导出 `PNG / JPG / BMP`。

---

## 核心特性

- **多屏与混合高分屏原生适配**：启用 `Per-Monitor DPI Awareness V2`，1:1 物理像素渲染，支持多显示器负坐标及 100% / 125% / 150% / 200% 混合缩放。
- **DWM 无阴影智能窗口探测**：抓图瞬间按 Z-Order 快照所有可见窗口与子区域，自动剥离 Win10/11 透明阴影边（`DWMWA_EXTENDED_FRAME_BOUNDS`）并过滤后台挂起 UWP 幽灵窗（`DWMWA_CLOAKED`）。
- **微信同款光标放大镜取色**：10 倍最近邻像素网格、选区尺寸与坐标实时提示，按 `C` 复制色值，按 `Shift` 切换 `#HEX` / `RGB`。
- **完整矢量标注与二次编辑**：
  - 支持 **矩形、圆圈/椭圆、微信渐变填充箭头、平滑贝塞尔涂鸦、GPU 马赛克画笔、透明内联中文文字（原生 IME 跟随）**；
  - 支持点击已画标注进行**二次拖动、8 控制点缩放、箭头端点调整、实时改色/改粗细、`Delete` 删除**；
  - 支持全链路 **`Ctrl + Z` 撤销 / `Ctrl + Y` 重做**。
- **零体积离线文字识别（OCR）**：直接调用 Windows 10/11 原生 `Windows.Media.Ocr` 引擎在内存中提取选区文字，内置中文多余空格清洗，支持一键复制。
- **自定义全局快捷键与托盘守护**：默认快捷键 `Ctrl + Alt + A`，支持托盘右键可视化录制更换快捷键、冲突提醒、开机自启及单实例防多开。

---

## 快捷键一览

| 操作 | 快捷键 / 交互 |
| :--- | :--- |
| **唤起截图** | `Ctrl + Alt + A`（默认，可自定义）或左键单击托盘图标 |
| **自动选窗 / 自由框选** | 移动鼠标自动贴合窗口；单击确认整窗，按住拖拽自由框选；滚轮 / `Tab` 切换子区域与整窗 |
| **完成截图（存入剪贴板）** | 双击选区 / 按 `Enter` / 点击工具栏绿色 `✓` |
| **另存到本地文件夹** | 点击工具栏下载图标 / 按 `Ctrl + S` |
| **提取选区文字 (OCR)** | 点击工具栏 OCR 扫描图标 |
| **标注二次编辑** | 点击已画图形拖动、缩放、改色；按 `Delete` 删除；双击文字重新编辑 |
| **撤销 / 重做** | `Ctrl + Z` / `Ctrl + Y` |
| **放大镜取色** | 选窗或框选时按 `C` 复制色值，按 `Shift` 切换 `#HEX` / `RGB` |
| **微调选区 / 标注** | 方向键 `↑ ↓ ← →` 逐像素微调 |
| **重新选区 / 退出** | 已选区时右键退回重选；未选区时右键或任意时刻按 `Esc` 退出 |

---

## 下载使用

前往本仓库右侧 **[Releases](https://github.com/DarkFlameMaster219/JustSnip/releases)** 页面直接下载独立版 `JustSnip.exe`，双击即可运行（无需安装任何依赖）。

---

## 从源码编译（Windows 10/11 + Visual Studio 2022）

### 环境要求
- Windows 10 / 11 x64
- Visual Studio 2022（安装“使用 C++ 的桌面开发”工作负载 + Windows 10/11 SDK）
- CMake 3.20+（Visual Studio 自带）

### 构建命令
在 **x64 Native Tools Command Prompt for VS 2022** 中运行：

```bat
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

编译完成后，单文件可执行程序位于 `build\JustSnip.exe`。

---

## 项目结构

```text
JustSnip/
├── CMakeLists.txt
├── resources/
│   ├── app.manifest            # PerMonitorV2 DPI 感知与 Common Controls v6 清单
│   ├── JustSnip.rc             # 资源脚本
│   └── justsnip.ico            # 6 档分辨率透明应用图标
├── src/
│   ├── main.cpp                # 单实例守护与程序入口
│   ├── app/                    # 托盘常驻、热键配置与设置窗口
│   ├── capture/                # 多屏物理像素抓图与 DWM 窗口探测
│   ├── annotation/             # 矢量标注模型、二次编辑、撤销栈与 Direct2D 渲染器
│   ├── overlay/                # Direct2D 全屏交互覆盖层、透明内联 IME 文字与悬浮工具栏
│   ├── export/                 # 离屏 WIC 合成、CF_DIB+PNG 双格式剪贴板与另存为
│   └── ocr/                    # Windows.Media.Ocr 离线识别与结果弹窗
└── tests/
    └── test_main.cpp           # 核心模块自动化单元测试
```
