<p align="center"><img src="docs/logo.png" width="72" height="72" alt="QuickSnip"></p>
<h1 align="center">QuickSnip(快截)</h1>
<p align="center">
  Windows原生截屏工具，支持滚动长截图、离线文字识别与桌面贴图。<br>
  A native Windows screenshot tool with scrolling capture, offline OCR, and pin-to-desktop.
</p>
<p align="center">
  <a href="https://github.com/1034701377-web/QuickSnip/releases/latest"><img src="https://img.shields.io/github/v/release/1034701377-web/QuickSnip?label=release&style=flat-square" alt="Release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-555?style=flat-square" alt="MIT License"></a>
  <img src="https://img.shields.io/badge/platform-Windows-555?style=flat-square" alt="Windows">
</p>

![QuickSnip演示](docs/demo.gif)

*按Alt+P开始截屏，指向窗口或拖出选区。*

![编辑与标注](docs/toolbar_preview.png)

*选区工具栏：绘制标记、遮盖内容、添加文字与序号。*

单个可执行文件约300KB。启动时仅加载常驻所需组件，GDI+等系统组件在首次使用时加载。后台空闲时实测物理内存约0.16MB，私有内存约1.6MB。

## 功能

- **托盘与热键**：默认按`Alt+P`截屏，可自定义全局热键，也可设为开机静默启动。
- **选区与取色**：选区自动吸附窗口。10倍像素放大镜显示指针处的颜色，按`C`复制色值，按`Shift`切换HEX/RGB。
- **标注**：矩形、椭圆、箭头、画笔、荧光笔、马赛克（像素化或模糊）、行内文字、序号。行内文字支持中文输入法，标注可撤销、重做。
- **滚动长截图**：默认随手动滚轮拼接，可一键切换为自动滚动。拼接时识别固定顶栏，到达页面底部时停止。
- **离线OCR**：调用Windows内置OCR引擎，在本机识别简体中文与英文。
- **桌面贴图**：将选区置顶悬浮，滚轮缩放，按住`Ctrl`滚动可调透明度；右键可复制或另存。

## 常用快捷键

|按键或操作|场景|作用|
|---|---|---|
|`Alt+P`|全局|开始截屏（可在设置中修改）|
|拖动鼠标 / 方向键|选区|手动框选 / 1px微调位置|
|`C` / `Shift`|取色|复制当前色值 / 切换HEX与RGB|
|`Ctrl+Z` / `Ctrl+Y`|标注|撤销 / 重做|
|`Enter` / 双击选区|编辑|完成并复制到剪贴板|
|`Ctrl+S` / `Esc`|编辑|另存为图片 / 取消退出|
|滚轮|长截图|手动滚动拼接（可一键切自动滚动）|
|滚轮 / `Ctrl`+滚轮|贴图|缩放 / 调整透明度|
|右键 / 双击|贴图|复制与另存菜单 / 关闭贴图|

## 定位对比

|工具|全局热键依赖|开源与体积|长截图、OCR、贴图与联网|
|---|---|---|---|
|QuickSnip|快截常驻|MIT，单文件约300KB|三项均可离线使用，无需授予网络访问权限|
|微信截屏|微信客户端常驻|闭源，随客户端分发|截图可在本地完成；长截图、文字提取与贴图入口随版本而异|
|Snipaste|Snipaste常驻|闭源，独立程序|侧重本地截屏与贴图；长截图与OCR需核对所用版本|
|PixPin|PixPin常驻|闭源，独立程序|支持长截图、OCR与贴图；本地截图与在线服务的联网需求不同|

## 下载与构建

从[Releases](https://github.com/1034701377-web/QuickSnip/releases/latest)下载`QuickSnip-win64.exe`，直接运行即可进入系统托盘，随时按`Alt+P`截屏。

源码构建需要CMake 3.20及以上版本和支持C++20的MSVC，在仓库根目录执行：

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DQUICKSNIP_STATIC_CRT=ON
cmake --build build --parallel
.\build\quicksnip_tests.exe
```

产物为`build/QuickSnip.exe`。

## 许可

[MIT License](LICENSE)