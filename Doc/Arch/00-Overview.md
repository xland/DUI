# DUI 架构总纲

本文件只描述"要做什么、受什么约束"，具体取舍见 [01-Layering.md](./01-Layering.md) 与 [02-Decisions.md](./02-Decisions.md)。

## 1. 定位

仅 Windows 的 GUI 框架。目标按优先级排序：

1. **开发体验** —— API 易用、易学、易诊断（链式 API、控件自足、错误显式）。**开发者的使用方便优先于一切内部指标。**
2. **功能完备度** —— 能力覆盖优先。
3. **效率与资源** —— 内存、性能、体积**尽量做好**，不设硬性数值门槛，以观测指标跟踪回归（见 ADR-015）。

**无依赖**为硬性约束（不参与排序）：不引入任何第三方库，只依赖操作系统自带组件（d3d11 / dxgi / d2d1 / dwrite / dcomp / user32 / kernel32 等）。

当各项冲突时的默认取向：**开发体验 > 功能完备度 > 内存 ≈ 性能 ≈ 体积**。

## 2. 范围

### 2.1 平台

| 项 | 取值 | 备注 |
| --- | --- | --- |
| 操作系统 | Windows 10 起（含 Windows 11） | 具体最低版本见 ADR-009 |
| 架构 | **仅 x64**（不兼容 x86） | 工程需移除 Win32 配置（ADR-009） |
| 语言标准 | C++20 | 工程已设置 `stdcpp20` |
| 渲染 | Direct3D 11 + DXGI | 见 ADR-001 |
| 文本 | DirectWrite | 见 ADR-003 / ADR-004 |
| 窗口/输入 | Win32 | 见 ADR-010 |

### 2.2 能力清单（MVP）

- 窗口（含自定义标题栏、圆角、阴影）
- 常用控件：容器、按钮、文本、编辑框、滚动视图、列表（虚拟化）
- 布局、[样式](./03-Style.md)、主题
- 文本排版（含字体回退、复杂脚本）与[富文本](./11-Text.md)
- 图片显示
- [动画](./05-Animation.md)
- 输入与事件（[见 06-Events.md](./06-Events.md)）
- 高 DPI（Per-Monitor）

## 3. 设计原则

- **显式优于隐式**：对象生命周期、所有权、失效（invalidate）由调用方明确表达，框架不做隐式缓存失效扫描。
- **批量化**：所有绘制先收集成显示列表，再一次性光栅化，避免逐元素 Draw Call。
- **热路径零分配**：消息处理、布局、绘制主循环内不做堆分配；内存从预分配池/竞技场获取。
- **可裁剪**：按功能编译期开关（文本/图片/无障碍…），未启用模块不进入二进制。
- **不追求通用**：不为极低概率场景写容错，不为一次性功能搭抽象层。

## 4. 非目标

- 跨平台（不抽象 Linux/macOS，不为未来跨平台预留接口层）
- 内置浏览器 / WebView
- 设计器 / 可视化编辑器
- 脚本语言绑定（如 Lua/JS）
- XAML / HTML / CSS 类声明式界面描述语言——开发者直接用 C++ 组合控件，简化手段是提供大量可高度定制的控件（见 ADR-018）

> 提供 HTML 风格的**布局语义**（[04-Layout.md](./04-Layout.md)），但**不提供声明式描述语言**（无运行时解析器）；动画是命令式的，样式里没有 `transition` / `animation` 声明（[05-Animation.md](./05-Animation.md)）。

> 无障碍（UIA）：待定，见 ADR-017；SVG 已定案（Direct2D 内置子集 + `dui::Svg`，见 [16-Image.md](./16-Image.md) §4.4）；富文本编辑已定为目标（分阶段，见 [11-Text.md](./11-Text.md) 与 ADR-023）。

## 5. 文档地图

| 文件 | 内容 |
| --- | --- |
| [00-Overview.md](./00-Overview.md) | 目标、范围、原则、非目标 |
| [01-Layering.md](./01-Layering.md) | 分层与模块划分、一帧的生命周期 |
| [02-Decisions.md](./02-Decisions.md) | ADR 决策清单（待拍板） |
| [03-Style.md](./03-Style.md) | 样式系统：属性表、级联、复用、失效 |
| [04-Layout.md](./04-Layout.md) | 布局系统：HTML 风格语义、Flex/Grid/绝对定位、约束与失效 |
| [05-Animation.md](./05-Animation.md) | 动画系统：命令式 `Animate()`、句柄、缓动、统一 ticker |
| [06-Events.md](./06-Events.md) | 输入与事件：绑定、路由、焦点、命中测试 |
| [07-Threading.md](./07-Threading.md) | 线程与异步：Dispatcher、线程池、协程回投 |
| [10-Rendering.md](./10-Rendering.md) | 渲染：显示列表、脏区、批合并、按需呈现 |
| [11-Text.md](./11-Text.md) | 文本：排版引擎、富文本文档模型、编辑器控件分层 |
| [12-Windowing.md](./12-Windowing.md) | 窗口与高 DPI：感知级别、三套坐标、DPI 切换时序 |
| [15-Properties.md](./15-Properties.md) | 属性主表（唯一事实来源）：属性全集、标志位、运行时读路径 |
| [17-Dialogs.md](./17-Dialogs.md) | 系统对话框：打开/保存文件、选择文件夹、消息警告（分层、API、验收；使用说明见 `../Dialogs.md`） |

随讨论推进，将与实现相关的细节拆分为：`13-Memory.md`、`14-Build.md`。

## 6. 当前工程状态

```
DUI.slnx                 解决方案：x64 单一平台，十九个工程（1 库 + 18 示例）
DUI/                     库工程（DUI.vcxproj，静态库）
  DUI.h                  公共入口（业务代码唯一 include）
  Core/                  Result、String/Color/Rect/Thickness、协程 Task<T>/Task<void> + PostUi 安全回投 + 剪贴板 Clipboard（M5.32）+ Dispatcher/Threading + Json/Utf8
  UI/                    Style（声明集 + 链式构造合一）、Element、Panel、Text/Button（Text 支持 user-select 文本选择，M5.63）、Icon（内置图标：MDL2 字体 + 矢量回退）、TextBox/TextArea、Image/Gif/Svg、Canvas/Scroller、Focus、事件（M1 骨架）+ 富文本文档模型 RichDoc/CssValue/RichDocJson（M7；2026-11-11 由 RichText/ 并入）
  App/                   App、Window/WindowOptions（M1 骨架）+ 窗口壳 NativeWindow（M2；2026-11-11 由 Core 迁入）+ 系统对话框 Dialog（M7）+ 原生弹出菜单 Menu（M5.34）+ 渲染管线 Frame
  Graphics/              Device（D3D11/Flip Model/BGRA8）+ Painter（有序绘制指令 + 状态槽 / SDF 圆角矩形 / 字形 / 形状 / 图像）（M3/M5/M5.6/B2）+ ImageCodec（WIC）/ SvgRaster（Direct2D SVG 光栅化）+ DWrite 排版 + GlyphAtlas 灰度图集（M5；2026-11-11 由 Text/ 并入）
Samples/                 示例工程（每个示例一个子目录 = 一个工程）
  HelloWorld/            最小示例：窗口正中一行“你好，World”
  Layout/               布局能力演示（FlexGrow / 定宽+弹性 / FlexShrink / JustifyContent+AlignItems / Gap / 嵌套 / Grid 轨道 / justify 六取值 / alignSelf·End·Baseline / flexBasis / 行列间距 / visible·overflow·letterSpacing）
  Style/                 样式能力演示（复用与派生 / 继承属性 / 状态变体 / 级联优先级 / 视觉属性集 / Margin / TextAlign / 运行时 Set / 四角独立圆角 + 边框 / Shadow / 斜体与文本装饰）
  Icon/                  内置图标演示（MDL2 字体图标 + 矢量回退 / 9 个 IconName / 自由尺寸 / Color 继承与 hover 换色 / 运行时 SetIcon）
  Position/             定位能力演示（Relative / Absolute / Fixed 含 Scroller 内 / 最近定位祖先 / zIndex 层叠排序）
  Canvas/                2D 绘图控件演示（直线/折线/多边形/矩形/圆角矩形/圆/椭圆/圆弧）
  Scroller/              滚动容器演示（纵向列表 / 双向滚动 / 嵌套滚动）
  CustomFont/            自定义字体演示（加载未安装的 iconfont.ttf 渲染字体图标）
  Event/                 元素级事件示例集（冒泡顺序 / handled 终止 / 直达事件 / 键盘冒泡 / 滚轮拦截）
  TextInput/             文本输入演示（单行 TextBox / 密码框 / 多行 TextArea + 焦点与 Tab 链）
  Image/                 图像控件演示（dui::Image：WIC 解码 / 自然尺寸 / 拉伸 / 透明度）
  CustomFrame/           自定义窗口边框与标题栏演示（WindowOptions::frameless + DWM 阴影 + 拖动移动 + 拖边框缩放 + 矢量 Icon 标题栏按钮）
  CircleWindow/          圆形半透明窗口（WindowOptions::transparent + DirectComposition / SetWindowRgn 圆裁剪 / 全窗口 HTCAPTION 拖动 / Canvas 细线圆边框）
  Menu/                  系统原生弹出菜单（dui::Menu 链式构建 / 分隔条 / 多级子菜单 / 多个复选勾 / 右键 PointerEvent::button 触发）
  Tray/                  系统托盘示例（Tray + SetQuitOnLastWindowClosed(false)：关窗不退出 / 左键重开窗 / 右键菜单退出）
  CustomCtrl/            自定义控件演示（派生 Element：自然尺寸 / OnPaint 自绘 / 指针拖拽 / 状态变体 / 变更回调）
  Animation/             动画示例集（属性补间 / 缓动 / 句柄 / 位置·旋转·缩放 / 布局尺寸对照 / 组合动画）
  Async/                 异步示例（协程 Background/Foreground：子线程跑任务，过程中切回 UI 更新界面）
  Dialog/                系统对话框示例（打开/保存文件、选择文件夹、消息警告 + 带背景/hover 的按钮 + MessageBox 宏兼容守卫）
Build/                   产物根：Build\<工程>\<配置>\ 最终产物；Build\Temp\<工程>\<配置>\ 中间产物
DUI.props                公共编译基线（库与子工程共同 import，根目录）
Doc/Arch/                本文档集
```

**里程碑 1–4 已完成**（M1 API 骨架；M2 窗口/消息循环/PMv2 清单；M3 样式级联 + Flex +
D3D11 矩形渲染 + 最小输入；M4 Dispatcher + 线程池 + 真协程 + Click 阈值合成）。
示例界面按样式真实呈现（圆角矩形、hover/selected 状态切换、点击命中），
异步加载经真实线程池回投，空闲时零 CPU（按需渲染 + WaitMessage）。

后续里程碑（每个里程碑不改变既有签名，只填实现）：

| 里程碑 | 内容 | 对应文档 |
| --- | --- | --- |
| M2 | ✅ Platform.Window（HWND）+ 消息循环 + OnCreate/Show 时序（交换链归 M3） | 12-Windowing |
| M3 | ✅ 样式解析（级联/状态优先级）+ Flex 布局 + 失效标脏 + 矩形绘制 | 03-Style / 04-Layout / 10-Rendering |
| M4 | ✅ Dispatcher + 线程池 + 协程真实异步 + 输入命中/路由（隧道与指针捕获于 M6 补齐） | 06-Events / 07-Threading |
| M5 | ✅ DirectWrite 文本（shape/layout/raster + 灰度图集）+ DPI 切换分级失效（完整字形重光栅随窗口 DPI 走，见 Todo M5） | 11-Text / 12-Windowing |
| M5.5 | ✅ 2D 绘图控件 `dui::Canvas` + Graphics 形状批（SDF 图元） | 10-Rendering / 03-Style |
| M5.6 | ✅ 滚动容器 `dui::Scroller`（横纵滚动条 + 绘制单元裁剪） | 04-Layout / 06-Events / 10-Rendering |
| M5.7 | ✅ 自定义字体文件（`dui::LoadFontFamily`）+ 布局换行 `FlexWrap` + 样式 API 合并 | 03-Style / 15-Properties |
| M5.8 | ✅ 元素级指针事件（移入/移出/移动/按下/弹起/滚轮，冒泡 + handled） | 06-Events |
| M5.9 | ✅ 键盘事件（KeyDown/KeyUp/Char 冒泡）+ 焦点与 Tab 链 + `dui::TextBox`/`dui::TextArea` | 06-Events / 11-Text |
| M5.10 | ✅ 图像控件 `dui::Image`（WIC 解码 + 图像批 + 纹理仓库） | 16-Image / 10-Rendering |
| M6 | ✅ 命令式属性动画（`Animate` / `AnimationHandle`）+ 统一 ticker；观测指标待做 | 05-Animation / 10-Rendering |
| M7 | ✅ 系统对话框：打开/保存文件、选择文件夹、消息警告（三态结果 + C++20 `std::span` + `MessageBox` 宏兼容）；M7.1 修 MTA 死锁，UI 线程 COM 固定 STA（ADR-027）；人工实测待做 | 17-Dialogs / 02-Decisions |

编译基线**已落地并验证**（Debug/Release 均可构建，产物 `DUI.lib`）：

| 项 | 设置 | 来源 |
| --- | --- | --- |
| 平台 | x64 only（无 Win32/x86 配置） | ADR-009 |
| 产物 | 静态库 `DUI.lib` | ADR-016 |
| CRT | `/MT`（Release）/ `/MTd`（Debug） | ADR-008 |
| 异常 | 无 `/EH` 开关（关闭） | ADR-007 |
| RTTI | `/GR-` | ADR-007 |
| 标准 | `/std:c++20`、`/permissive-` | 00-Overview §2.1 |
| 警告 | `/W4`、`/sdl` | — |
| 源码编码 | `/utf-8` | — |
| 宏 | `WIN32_LEAN_AND_MEAN`、`NOMINMAX`、`_UNICODE`（无 `_CONSOLE`） | — |
