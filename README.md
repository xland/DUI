# DUI

仅支持Windows（1703），体积小（300KB），零依赖，性能好，内存占用低（37MB），使用方便，功能齐全的 C++ GUI 开发框架。

![Hello World](Doc/Images/helloworld.png)

> 基于 Direct3D 11、DirectWrite 技术，支持硬件加速。静息状态无CPU、GPU占用。

## 文档

- [事件系统指南](Doc/Event.md) —— 冒泡、捕获、滚轮、键盘、拖拽等。
- [布局使用指南](Doc/Layout.md) —— Flex、绝对定位、主轴、交叉轴、弹性布局等。
- [样式使用指南](Doc/Styles.md) —— 字体、颜色、圆角、边框、阴影、对齐、继承等。
- [输入控件指南](Doc/Input.md) —— 单行输入、多行编辑、富文本、撤销重做等。
- [对话框使用指南](Doc/Dialog.md) —— 打开/保存文件、选择文件夹、消息框等。
- [菜单使用指南](Doc/Menu.md) —— 系统原生弹出菜单：右键菜单、子菜单、复选项。
- [系统托盘指南](Doc/Tray.md) —— 托盘图标：关窗常驻、左键唤出窗口、右键菜单、图标设置。
- [异步使用指南](Doc/Async.md) —— 协程异步：后台线程干活，切回 UI 线程刷新界面。
- [窗口外观指南](Doc/Window.md) —— 自定义窗口边框与异形窗口：自绘标题栏、拖动缩放、圆形窗口。
- [字体指南](Doc/Font.md) —— 系统字体、自定义字体文件、exe 内置字体、族名与字重。
- [图标指南](Doc/Icon.md) —— 内置 `dui::Icon`、提供几十种常用图标，还可使用系统内置的字体图标。
- [图像指南](Doc/Image.md) —— 位图/GIF/SVG 控件、尺寸与 DPI、富文本插图、剪贴板图像与 data URI。
- [动画指南](Doc/Animation.md) —— 命令式属性动画：可动画属性、缓动、级联优先级、常见配方。
- [自定义控件指南](Doc/CustomCtrl.md) —— 派生 `Element`、重写 `OnPaint` 自绘、`Handle*` 钩子重写点击。

## 构建

用 Visual Studio 2026 （C++ 20）打开 `DUI.slnx`（x64）即可执行构建。

构建产物：

- `DUI.lib`（静态库）
- `Samples`（示例项目）
  - `HelloWorld`（最小窗口）
  - `Layout`（弹性布局）
  - `Style`（样式系统）
  - `Icon`（图标控件）
  - `Position`（定位方式）
  - `Canvas`（画布自绘）
  - `Input`（输入控件）
  - `Event`（事件路由）
  - `Scroller`（滚动容器）
  - `Dialog`（系统对话框）
  - `CircleWindow`（圆形窗口）
  - `CustomFrame`（自绘标题栏）
  - `CustomFont`（自定义字体）
  - `Menu`（弹出菜单）
  - `Tray`（系统托盘）
  - `Async`（协程异步）
  - `DataViewer`（固定表头表格）
  - `DataViewerVirtual`（虚拟化无限表格）
