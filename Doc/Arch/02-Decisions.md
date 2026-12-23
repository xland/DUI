# 决策清单（ADR）

影响维度缩写：`体`=二进制体积，`内`=内存占用，`性`=运行时性能，`复`=实现复杂度。

---

## ADR-001 渲染后端：D3D11 还是 D3D12

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **D3D11**（建议） | 体+++ 内+ 性○ 复+++ | 驱动成熟、代码量小、兼容性覆盖全 Win10；GUI 负载下 CPU 开销完全够用 |
| D3D12 | 体--- 内+ 性++ 复--- | 需自行管理命令列表、栅栏、描述符堆、资源屏障；代码量成倍增长 |

**已定：D3D11。** D3D12 的收益（减少驱动开销）在 GUI 场景体现不出来，代码量成倍增长。

---

## ADR-002 绘制原语的着色方式

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| 实例化 quad + 参数化像素着色（建议） | 体++ 内++ 性+ 复○ | 每个图元一个 instance（矩形/圆角矩形/边框/渐变/图片共用一个 shader），顶点量极小，圆角与边框用 SDF 在像素级求值，天然抗锯齿 |
| CPU 三角化 | 体+ 内-- 性-- 复+++ | 圆角需按半径细分，顶点数随复杂度增长，且需为每个圆角生成/缓存顶点 |
| Direct2D | — | 与"仅 D3D + DWrite"的目标冲突，且引入 D2D/DXGI 目标绑定复杂度 |

**建议：实例化 quad + 单像素着色器（含少量分支或按图元类型的多 shader 变体）。**

---

## ADR-003 文本光栅化方式

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **每缩放档 Alpha 图集**（建议起步） | 体+++ 复+++ | `CreateGlyphRunAnalysis` + `CreateAlphaTexture` 直接得到灰度/子像素位图；代码最少。代价：每个 (字号 × 缩放档) 一份图集，缩放档多时内存上升，非档位缩放会糊 |
| 轮廓三角化 + 解析式 AA | 体-- 复--- | `IDWriteFontFace::GetGlyphRunOutline` 取轮廓 → 三角化 + 覆盖像素着色；无级缩放质量最高，但需要完整 tessellator |
| SDF 图集 | 体○ 内++ 性○ 复○ | 每字形仅需一份小尺寸 SDF，任意缩放与旋转都清晰，但需要距离场生成代码（约数百行） |

**已定：Alpha 图集 + 缩放变化时重新光栅化。**

- 接口抽象为"按 (字体/字形, 像素尺寸) 取字形位图"，图集带容量上限与 LRU 淘汰。
- DPI / 字号 / 变换缩放均视为**离散事件**：按新尺度重新光栅化并更新缓存，不做跨尺度复用采样（复用才糊）。
- 超大字号可退化为轮廓绘制避免位图过大（阈值实现时定）。
- 行业对照：Qt Widgets、Skia/Avalonia（曾有 SDF 路径后移除）、Direct2D/WinUI3 均为此路线；SDF 是 Qt Quick / 游戏引擎的连续缩放方案，DUI 未来若出现画布类无级缩放需求再引入。

另需确定（待定）：是否支持子像素（ClearType）——子像素与"任意合成/半透明"冲突，倾向只做灰度 AA。

---

## ADR-004 排版自己做到什么程度

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **IDWriteTextLayout 直接用** | 体+++ 复+++ | 免费获得换行、双向、复杂脚本、字体回退；控制力弱（自定义换行策略、行距微调受限） |
| IDWriteTextAnalyzer 自排 | 体-- 复--- | 完全可控（可做逐字测量缓存、增量排版），但要自己处理换行/回退/BiDi，代码量大 |
| 纯自研（不用 DWrite） | — | 抛开 DWrite 需自带字体解析 + 成形，与既定技术栈不符 |

**已定：IDWriteTextLayout 起步**，对热路径（同一文本重复排版）加一层轻量测量缓存；若后续出现 Layout 创建开销瓶颈，再对简单场景走自排。

**细化（见 [11-Text.md](./11-Text.md) §3）**：以**段落**为 `IDWriteTextLayout` 的使用粒度，按段落缓存/失效 —— 这是富文本模型与编辑器的排版基座；命中测试用 DWrite 内置 HitTest API，内联对象用 `IDWriteInlineObject`。

---

## ADR-005 UI 模型：保留模式 / 立即模式 / 混合

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **保留模式**（建议） | 体○ 内+ 性+ 复○ | 元素树 + 脏矩形，空闲时零开销，最契合"空闲不干活" |
| 立即模式（IMGUI） | 体+++ 复+++ | 代码最少，但每帧全量重建 + 全量绘制，与"低 CPU/低内存"目标相悖 |
| 混合（IM 构建 + 保留树 diff） | 体- 复- | 开发体验好，但需引入 diff 与状态复用，复杂度上升 |

**已定：保留模式。**

---

## ADR-006 布局算法

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **自研简化 Flex（行/列 + 堆叠 + 绝对 + 网格）** | 体++ 复++ | 覆盖 90% 场景，代码可控 |
| 完整 Flexbox 兼容 | 体- 复-- | 规则与边缘情况多 |
| 约束求解（Cassowary 类） | 体-- 复--- | 表达力强但求解器本身不小 |
| 仅父控件硬编码布局 | 体+++ 复+++ | 最省，但控件复用性差 |

**已定：简化 Flex**（主轴/交叉轴 + 对齐 + 换行）+ Grid + 绝对定位；文本/图片用自然尺寸测量。

**细化（ADR-019 之后，见 [04-Layout.md](./04-Layout.md)）**：需求升级为"HTML 风格布局"。不引入独立 block/inline 引擎，而是用 **默认值组合** 呈现块级流语义（`display: Flex + Column + Stretch`），行内流 = `Row + Wrap`，内联混排归 Text 层；显式声明与 CSS 的差异（margin 不塌陷、无 float/表格、单遍约束近似、默认 `border-box`）。布局属性全表与失效规则见 [04-Layout.md](./04-Layout.md) §8。

---

## ADR-007 语言特性开关

| 项 | 草案建议 | 理由 |
| --- | --- | --- |
| 异常 | **已定：关闭**（`/EHsc` → `/EHs-c-`） | 见 7.1 分析 |
| RTTI | **关闭**（`/GR-`） | 控件类型用自定义 TypeId（整数）而非 `typeid` |
| STL | **已定：边界用标准库、内核自研** —— 公开 API 接受 `std::vector` / `std::string_view` 等；框架热路径内部用自研 arena / 小容量容器 | 开发体验优先：不让开发者换一套容器；体积代价只落在边界，模板实例可控 |
| 错误传递 | **已定（随异常关闭联动）**：内部用轻量 `Result<T,E>`（或 `bool` + out 参数），仅在初始化阶段保留详细信息 | 异常已关闭，错误码是唯一通道 |
| 多线程 | UI 单线程 | 引用计数用非原子，省体积与开销 |

### 7.1 异常：为什么关闭（**已定**）

**收益**

1. **体积**：x64 异常的 unwind 信息（`.pdata`/`.xdata`）+ 每个可能抛出点的着陆垫代码，通常带来 5–15% 二进制增量，对"体积小"直接有效。
2. **控制流显式**：开异常后任何函数都可能在任意调用点隐式跳走，与"显式优于隐式"（00-Overview §3）冲突；消息/布局/绘制路径的正确性更易推理。
3. **错误模型匹配**：底层全是 Win32/HRESULT 错误码；框架内可预期错误集中在初始化与资源加载，`Result<T>` / `bool` 足够；程序员错误用断言而非异常。
4. **边界简单**：库不抛异常 → 用户回调边界无需 try/catch 屏障，用户可自由选择错误策略。
5. **生态对照**：Chromium、Google C++ 风格、多数游戏引擎与嵌入式 GUI 均禁用或避免异常。

**代价（需接受）**

1. 构造函数无法报错 → 资源类用 `Create()` / `Init()` 工厂或两阶段初始化。
2. STL 受限（`bad_alloc`、`at()`、`stoi` 等），与"STL 待定"项耦合——启用也只限不抛场景。
3. C++/WinRT 不可用（见 ADR-022 D1 的评估前提）。
4. 协程可用，但 `unhandled_exception` 只能 `terminate`（见 [07-Threading.md](./07-Threading.md) §4.2）。
5. OOM 策略：分配失败直接 abort（GUI 惯例），热路径由 arena 预分配兜底。

**反方案（保留异常）**：构造函数失败表达自然、STL 全量可用；代价是体积增加、回调边界需异常屏障、控制流隐式化。

> **联动生效**：异常已定关闭，以下结论随之生效 —— `Result<T>` 错误传递（03/07）、不用 C++/WinRT（07 D1）、`Create()`/`Init()` 构造模式（全局 API 风格）。RTTI 仍为草案，待拍板。

---

## ADR-008 CRT 链接方式

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **静态链接 `/MT`**（建议） | 体++ 复+++ | 交付单文件，无需分发 VC 运行库；体积增量可控（只链入用到的部分） |
| 完全不用 CRT（`/NODEFAULTLIB`） | 体+++ 复--- | 需自实现 `memcpy`/`new`/静态初始化/栈检查等，且与 C++20 特性冲突较多 |
| 动态链接 `/MD` | 体+ | 需随附 VC 运行库，与"无依赖"的观感冲突 |

**已定：`/MT` 静态链接**（交付单文件，无需分发 VC 运行库）；"不用 CRT"列为远期可选项而非初期目标。

---

## ADR-009 最低 Windows 版本与 API 集

**已定：基线取 Windows 10 1703（Creators Update）。** `WINVER` / `_WIN32_WINNT` = `0x0A00`；具体 API 的确切引入版本在实现时逐个核对 Microsoft 文档。

已核实：`DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` 与清单项 `<dpiAwareness>PerMonitorV2` 自 **1703** 引入，与基线正好对齐——这也是**不再下探**该基线的主要理由（更低版本没有 PMv2，跨屏只能位图拉伸，见 [12-Windowing.md](./12-Windowing.md) §7.1）。

**已定（补充）：仅生成 x64 平台，不兼容 x86**；工程移除 Win32 配置。

---

## ADR-010 窗口形态

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **普通 HWND 不透明**（建议默认） | 体+++ 性+++ 复+++ | Flip Model 交换链，性能与延迟最优；圆角/阴影需另想办法 |
| 普通 HWND + 自绘圆角（利用 DWM 区域裁剪或自绘到不透明背景） | 体++ 性++ | 由 DWM 处理圆角时需走非公开 API，需评估 |
| `WS_EX_LAYERED` + `UpdateLayeredWindowIndirect` | 性-- | 走 GDI 合成路径，大尺寸窗口下内存拷贝开销明显 |
| DirectComposition（dcomp.dll） | 体- 性++ 复- | 系统组件，属"无依赖"；可拿圆角/阴影/合成动画，但引入视觉树与 IDComposition 复杂度 |

**已定：DirectComposition（dcomp.dll，系统组件）承载窗口。** 圆角/阴影/透明为早期必须能力，故不走普通不透明 HWND 与 Layered Window 路线，直接采用 DComp 视觉树 + D3D11 交换链内容。代价（视觉树管理复杂度、少量内存）在当前优先级（开发体验优先）下可接受。
随之需确定（待定）：圆角/阴影由 DComp 特性提供还是自绘到透明像素；每窗口一个 DComp Device 还是进程级共享。

**已定（补充）：窗口形态清单 —— 普通 + 无边框 + Popup（菜单/下拉）+ 模态对话框；MDI 不做。**（其余窗口决策延后到 12-Windowing 逐条定）

---

## ADR-011 图片解码

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **WIC**（建议） | 体++ 复+++ | 系统组件（windowscodecs.dll），支持 PNG/JPEG/GIF/WebP?（WebP 需系统支持） |
| 自写 PNG 解码器 | 体○（约 10–20KB 目标）复○ | 只支持 PNG 时代码量可控，无外部依赖更彻底 |

**已定：WIC**，作为可裁剪模块；"零组件依赖"的自写 PNG 解码仅在未来体积出现硬需求时再评估。

---

## ADR-012 线程模型

| 方案 | 影响 | 说明 |
| --- | --- | --- |
| **单线程**（建议） | 体+++ 内++ 复+++ | 消息、布局、绘制同线程，无锁、无跨线程同步开销 |
| UI 线程 + 渲染线程 | 性++ 复-- | 需处理输入竞争与状态快照，收益在复杂场景下才明显 |

**已定：单线程**；仅把"耗时的字体/图片加载与解码"允许放到工作线程，结果回灌到 UI 线程。（该工作线程基础设施已泛化为通用后台任务机制，见 ADR-022 / [07-Threading.md](./07-Threading.md)）

---

## ADR-013 呈现策略（已定）

| 项 | 结论 |
| --- | --- |
| 交换链 | Flip Model（`DXGI_SWAP_EFFECT_FLIP_DISCARD`） |
| 同步 | **全时 `Present(0, 0)`**：不等 vblank 立即提交（2026-11 修订，推翻原「默认 VSync」草案，见下） |
| 触发 | **按需呈现**：只有在有脏区或动画运行时才进入绘制流程，空闲不 Present |
| 后台缓冲格式 | **已定：`B8G8R8A8_UNORM`（gamma 空间混合）** | 与 DWM/截图/远程桌面惯例及 D2D 互操作一致；详见 [10-Rendering.md](./10-Rendering.md) §5、§6.2 |
| 混合 | 全程 **预乘 Alpha**（premultiplied），避免半透明边缘错误 |

### 补充（2026-11）：同步策略改为全时 `Present(0, 0)`

- **动机**：`Present(1, 0)` 会阻塞到下一个 vblank（平均 8 ms、最多 16.7 ms），这期间到达的 `WM_MOUSEMOVE` 只能等下一轮消息循环 —— 拖动/滑块跟手延迟稳定多出一帧（"排空消息 → 渲染 → 等 VSync"的结构性积压，靠渲染前补读一次光标救不到）。立即提交后实测滑块跟手明显改善。
- **不撕裂**：内容经 `CreateSwapChainForComposition` 交给 DWM 合成，上屏时机由 DWM 的合成节拍决定，不走扫描输出直连，因此不等 vblank 也不会撕裂（该链本身也不支持 `ALLOW_TEARING`）。
- **代价一：节奏可预测性**。逻辑节拍 20 ms（50 Hz，ADR-020 统一 ticker）与 60 Hz 合成本就是非整倍数，judder 原本就存在；VSync 的**锁相**作用消失后，"多停一帧"从固定模式变成随相位漂移的随机分布，长距离**线性**位移动画更容易被看出来。补间按 `GetTickCount64()` 的真实毫秒推进，轨迹、时长、终值都不受影响（见 [05-Animation.md](./05-Animation.md) §7）。
- **代价二：功耗**。空闲不进帧、20 ms 定时器驱动的动画帧数不变 —— 这两类场景功耗不变；只有输入驱动的高频刷新（拖动/滚动）渲染量上升（2 缓冲背压下上限约 2×），且是短时增量。

---

## ADR-014 DPI 与缩放（已定）

- DPI 感知级别：**Per-Monitor V2**（基线 1703，与 ADR-009 对齐，不再下探）。
- 内部单位：全部使用 DIP（1/96 英寸），物理像素只出现在输入入口与呈现出口两个边界。
- 缩放档位：整数档优先；非整数档走**自绘**（几何按 `dip × scale` 直接计算，字形按像素尺寸离散光栅化），**不依赖系统位图缩放**。
- 用户级 UI 缩放（P2）：与系统 DPI **相乘**，不采用覆盖。

> 落地设计（三套坐标、`WM_DPICHANGED` 时序、各子系统响应、高保真纪律、`pixelSize` 取整与多倍图约定）见 [12-Windowing.md](./12-Windowing.md)。

---

## ADR-015 质量指标

**已定（拍板）：不设硬性数值门槛。** 总原则（同步更新 00-Overview §1）：**先保证开发者使用方便，效率、资源消耗与体积尽量做好**。

保留以下**观测指标**（参考值，用于回归对比与防无意识劣化，不作为验收门槛）：

| 指标 | 参考值（非门槛） |
| --- | --- |
| 库体积（Release / x64，含常用控件） | ~1 MB |
| 单窗口进程 RSS（空窗口） | ~15 MB |
| 启动到首帧时间 | ~100 ms |
| 典型界面单帧绘制耗时（CPU） | ~2 ms |
| 每窗口额外内存 | 观测 |

出现冲突时按"**开发体验 > 功能完备度 > 资源**"取舍（00-Overview §1）。

---

## ADR-016 工程结构

**已定（工程已创建）**：`DUI.slnx` 下两个工程 —— **DUI（库）+ Samples（示例）**，将来可能增加更多子工程。源码按 `Core / Graphics / UI / App` 分层（原 `Platform/` 层 2026-11-11 并入 Core；原 `Text/` 2026-11-11 并入 `Graphics/`，原 `RichText/` 并入 `UI/`）。

```
DUI.slnx                 解决方案
DUI/                     库工程（静态库 .lib）
  Core/ Graphics/ UI/ App/
Samples/                 示例工程（可按示例数量增子工程）
Doc/Arch/                文档
```

**已定：交付形态为静态库。** 链接器自动裁剪未引用代码，未启用模块不进二进制，最利于体积与集成。

**编译基线已落地并验证**（Debug/Release 均构建通过，产物 `DUI.lib`）：x64 only、`/MT`(`/MTd`)、无 `/EH` 开关（异常关闭）、`/GR-`、`/std:c++20` + `/permissive-`、`/W4`、`/sdl`、`/utf-8`、`WIN32_LEAN_AND_MEAN` + `NOMINMAX`（无 `_CONSOLE`）。

**编译基线统一由 `Build/DUI.props` 提供**，库工程与示例工程共同 import —— 避免 `/MT` 与 `/MD` 混用触发 `LNK2038`。

**Samples 工程已建**（`Samples/Samples.vcxproj`，控制台子系统，将来可增子工程）：内含**三栏阅读器示例**（左菜单 / 中列表 / 右正文），同时充当"目标 API 的可执行规格"。现状：`DUI.lib` 可构建；示例因缺 `DUI/DUI.h` 暂不可编译（预期，待库实现）。

---

## ADR-017 暂缓事项

- 无障碍（UIA 支持）：暂列为非目标还是 MVP 内？
- ~~SVG 图标~~ **已定案**：WIC 无系统内置 SVG 解码器，改走 Direct2D 内置 SVG 解析（Win10 1703+，图标级子集），新增 `dui::Svg` 控件；不自写 XML 解析器、不抬高系统基线。详见 [16-Image.md](./16-Image.md) §4.4
- ~~富文本编辑~~ **已定为长期目标**，分层路线见 [11-Text.md](./11-Text.md) 与 ADR-023；文本选择的完整程度（跨控件选择等）仍待定
- **虚拟化列表**（MVP 能力清单内的"列表（虚拟化）"）尚无设计：元素复用 vs 重建、滚动锚定、状态保持、回收时机都需要定，属于控件层第一份设计文档

---

## ADR-018 开发者界面编写方式

**已定：纯 C++ 直接编写界面，不提供 XAML / HTML / CSS 等声明式描述语言。**

- 界面 = C++ 代码组合控件（构造 → 设置属性 → 添加子元素）。无运行时 UI 描述解析器：省体积、省启动开销，界面结构的类型安全由编译期保证。
- 简化写界的手段是**提供大量可高度定制的控件**，而非描述语言。定制点分层：
  1. 属性 / 样式覆盖（颜色、圆角、间距、字号等）
  2. 自定义绘制钩子（接管或追加绘制）
  3. 布局参数（见 ADR-006 的布局模型）
  4. 继承派生新控件
- **提供**链式 builder：`Style` 构造期与控件属性/事件侧（返回 `Element&`）均提供，见 [03-Style.md](./03-Style.md) §6 与 [06-Events.md](./06-Events.md) D3。
- 待定：主题/资源是否需要运行时文件形态（[03-Style.md](./03-Style.md) D4 建议 MVP 用编译期常量 + 运行时替换接口）。

---

## ADR-019 样式系统模型

需求：框架自带样式规则（`backgroundColor` / `color` / `textAlign` / `fontSize` …），且样式可在界面元素间复用。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 属性存储 | **稀疏 `{PropId, Value}` 数组** | 只存设置过的；"共享 + 派生 + 局部覆盖"本质是表达差异集，与稀疏结构同构 |
| `Style` 可变性 | **不可变、可共享、可派生；名字可选**（具名仅为注册表键 + 调试标识，不参与匹配） | 不可变才敢被 N 个元素共享；默认匿名免去起名负担与静态初始化期驻留。共享经 `Intern` 内容寻址落地（18-StyleSharing） |
| 解析结果 | **混合**：继承属性走遍历期 `StyleContext` 栈，非继承属性用按需 `Style::Resolve`（ADR-024） | 遍历内零开销；遍历外（事件/命中测试/动画）也需要读路径，按需上溯足够便宜 |
| 复用机制 | 共享 `Style`（内容寻址 hash-cons）+ 派生差异 + 属性继承，**不做选择器** | 控件内置默认 `Style` 已等价于类型选择器，零成本 |
| 主题 | MVP 编译期常量 + `SetTheme()` 整体替换 | 不做文件解析，控体积 |
| 失效粒度 | 属性元数据带 `Layout` / `Text` / `Paint` / `Inherit` 标志，按标志标脏 | 改颜色不触发重排（R7） |
| 状态变体归属 | **`Style::When`**（变体是样式方案的一部分，随方案共享）；元素只持状态位，`Element::When` 已删除 | 变体属于外观定义，和静态声明一起共享 —— 同类元素 hover 变体只存一份；运行时状态位仍在元素上（18-StyleSharing） |

**已定：按上表。** 完整设计见 [03-Style.md](./03-Style.md)，其中 D1–D4、属性清单、待确认项仍需逐条确认。

---

## ADR-020 动画系统（已定：改为命令式）

需求：提供属性动画能力，但**不支持声明式动画**（推翻早期 CSS 风格草案 v0.1）。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 形态 | **只做命令式**：`element->Animate(AnimProp<T>, target, AnimConfig)` → `AnimationHandle` | 样式里不做 `Transition` / `Keyframes` / `animation` 属性；声明式草案的死代码（`Style::Transition` / `TransitionSpec` / `transitions_`）已删除 |
| 接入方式 | 动画值写入样式级联第 1 层 `Element::animated_`，不写本地覆盖 | 复用 `TryResolveElement` 使遍历内/外两条读路径一致，且不污染 `Set()` |
| 属性范围 | 强类型标签白名单：Paint 类标量（float / Color）+ Paint 级 transform 标量；`Width` / `Height` 作为布局尺寸对照开放 | 编译期拒绝不可插值属性；布局/文本类每帧重排代价高 |
| 配置 | 聚合 `AnimConfig{ .durationMs, .easing }`（C++20 指派初始化） | 比链式 Builder 更短，默认值够用，无堆分配、无注册表 |
| 中断语义 | 新动画从**当前显示值**起播，同 (元素, 属性) 唯一 | 快速反向不跳变；旧句柄作废且不触发回调 |
| 完成语义 | fill forwards：终值留在动画槽；`OnFinished` 一次 | 避免淡出后跳回基值；`Cancel()` 用于回落 |
| 生命周期 | `Cancel()` 幂等；元素销毁经 `Lifetime` 令牌使句柄自动失效 | 回调不会派发到已销毁元素 |
| 驱动 | 复用统一 `AnimationClock`（GIF 帧动画 / 光标闪烁 / 属性动画），App 层一个定时器 | 有帧动画或属性动画 20ms、只有闪烁 500ms、空闲停表，不牺牲 ADR-013 |
| 缓动 | 四个枚举预设，二次多项式近似 | 零分配、够用；不做贝塞尔 LUT / Spring |
| transform | **已定：做 Paint 级 2D transform**（`TranslationX` / `TranslationY` / `Rotation` / `Scale`） | 见下方补充；不改布局盒、不重排，直接由 `Animate` 驱动 |
| DComp / 元素级合成树 / 可裁剪宏 | **不做** | 不引入合成树；不做 `DUI_ENABLE_ANIMATION` |

**已定：按上表。** 契约见 [05-Animation.md](./05-Animation.md)；早期草案的 D1–D4（声明式 transform 三件套、Fill 模式、合成器边界、Spring）随声明式方案一并作废。

### 补充（2026-11）：Paint 级 transform 落地

推翻上表原"transform 三件套不做"的结论——这里做的不是声明式 CSS transform，也不是合成树，而是**四个普通 Paint 类属性**：

- 变换在 `Graphics.Painter` 发射 quad 时烘进 4 个角点的 `x,y`；局部 SDF 字段（`lx,ly` / 形状参数）保持原值，故着色器、顶点格式、VB/IB 编排全部不动（[10-Rendering.md](./10-Rendering.md) §6.4）。
- 属性标脏为 `kFlagPaint` → 动画每帧只重收集顶点，`Measure/Arrange` 完全跳过；`Bounds()` 与布局结果不变。
- `ElementTransform()` 由绘制与命中测试共用；`HitTest` 沿祖先链逐层逆变换，保证视觉位置与命中一致。
- 旋转单位 = 度，支点 = 元素盒中心，缩放为等比（不做 `ScaleX/ScaleY` / `TransformOrigin`），以避免非等比缩放破坏 SDF 的 1px AA 过渡带。
- 仍不做：DirectComposition 动画、离屏层 / 元素级合成树、窗口级动画、指针事件局部坐标（旋转的交互文本框光标定位列为后续项）。

---

## ADR-021 输入与事件

需求：开发者能方便地为界面元素绑定事件处理程序，并保留底层事件控制能力。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 绑定形态 | `btn->OnClick(fn)` / `OnClick(this, &T::Method)` / `OnXxx(fn, dui::Phase::Tunnel)` | 具名绑定覆盖全部可路由事件，末尾可选 `Phase` 声明阶段 |
| 处理器存储 | 具名槽 + `std::function<void(E&)>`，`Handlers` 惰性分配 | 派发期只做槽判空 + 直调，无事件 ID 查表、无堆分配 |
| 路由 | **冒泡 + 捕获（隧道）双阶段** + `handled` + 直达事件；`Phase` 参数声明阶段 | 拦截/预判是常见需求；不引入事件 ID 表与成对 Preview 事件 |
| 指针捕获 | `Element::SetCapture()`，拖拽基础 | 抬起前 Move/Up 直达捕获者 |
| 焦点 | 唯一焦点 + Tab 链（树序 + `focusable`/`tabStop`）；焦点态自动写 `State::Focused` 联动样式 | 焦点视觉零成本接入样式系统 |
| 分发期改树 | 允许修改/标脏；销毁走延迟删除队列 | 不把生命周期复杂度转嫁给开发者 |
| 生命周期 | 处理器随元素销毁自动摘除；ctx 裸指针由开发者负责，weak token 列 P2 | 简单显式，反馈频繁再托管 |
| 链式 API | `OnClick` 等返回 `Element&`，**收敛 ADR-018 悬案：提供链式** | 事件绑定是链式最高价值场景 |

**已定：按上表方向。** 完整设计见 [06-Events.md](./06-Events.md)，其中 D1–D5、语义事件清单、Click 合成参数等仍需逐条确认。

---

## ADR-022 线程与异步

需求：开发者能方便地在自己的代码（如事件处理函数）中切到子线程处理业务，并方便地回 UI 线程更新界面。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| WinRT 引入 | **不引入其实现，自研精简 Dispatcher；API 按易用性自定，不刻意对齐 WinRT 命名** | C++/WinRT 全面依赖异常，与 ADR-007（已定）冲突；裸 COM 需背负 RoInitialize/apartment，收益不抵复杂度 |
| 双通道 | UI `Dispatcher`（PostMessage 唤醒，帧循环排空）+ 固定线程池（min(4, 硬件并发)） | 与消息泵零摩擦；行为可预期 |
| 风格 | **协程风格为体验主路径**（`dui::Task<T>` + `co_await dui::Background()` / `dui::Foreground()`，与回调风格平级，建议 P0 落地最小集）；回调风格并存 | R3；协程切换点为命名空间内函数，调用点即"动作"；协程体内不用异常，错误走 `Result<T>`（对齐 ADR-007） |
| 线程规则 | 后台只碰纯数据，碰 UI 必经 `ui.Post` 回投 | 不破坏 ADR-012 单线程 UI |
| 生命周期安全 | 取消令牌；`Lifetime` 安全回投（元素销毁自动作废，联动 ADR-021 D5） | 消除"回调时界面已销毁"悬挂 |
| 队列上限 | 固定池（1024），满则丢最旧 + 告警 | 拒绝无限队列 |

**已定：按上表方向。** 完整设计见 [07-Threading.md](./07-Threading.md)，其中 D1–D5、并发度、组合子范围等仍需逐条确认。

---

## ADR-023 文本能力与富文本编辑器

需求：① 文字渲染、排版能力尽可能丰富；② 框架将来提供富文本编辑器控件（所见即所得，类似 Web 富文本编辑器）。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 能力分层 | L1 排版引擎（无状态）/ L2 富文本文档模型 / L3 编辑器控件 | 各层可独立测试与裁剪；控件阶梯 Label → TextBlock → TextBox → RichEditor |
| 排版基座 | `IDWriteTextLayout` **段落级**使用 + 段落缓存/失效（确认 ADR-004） | 免费获得换行/BiDi/复杂脚本/回退/命中测试/内联对象 |
| 富文本属性 | **内容属性，不进样式系统**（ADR-019）；文档默认值由元素样式注入 | 内容样式随文本走（复制/序列化），元素样式管外观，二者解耦 |
| 编辑数据结构 | 段落 = 文本 + 属性区间表；MVP run 数组，piece table P2 | 简单优先，接口不变可后换 |
| RichEditor 排期 | 控件 P2；L1 能力清单与 L2 数据结构**自现在起预留** | "将来提供"= 交互后置、能力先行，避免返工 |
| 剪贴板/序列化 | MVP 纯文本；内部格式 P2；HTML/RTF 导入导出 P2 且可裁剪 | HTML 解析体积可观，不用不链接 |
| 属性集与范围 | **已拍板**：核心可支持的均列入目标 —— 背景高亮、链接（P1）、基础竖排（P2）；需自实现的（上下标）与编辑器周边（拼写检查/协同编辑）先不实现 | 拍板原则：不支持的先不实现，其他都进目标 |

**已定：按上表方向。** 完整设计见 [11-Text.md](./11-Text.md)（§9 已拍板记录），文本选择的完整程度仍待定。

---

## ADR-024 属性主表与运行时读路径

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 属性清单归属 | **集中到 [15-Properties.md](./15-Properties.md)，唯一事实来源**；03/04/05/11 只写消费与语义 | 三处清单重复且出现"在 03 之外新增却重复列 `display`"的矛盾；属性表是首份要写的代码 |
| 遍历内读取 | 继承属性走 `StyleContext` 栈；非继承属性查元素自身链 O(1–3) | 常驻内存为零 |
| 遍历外读取 | `Style::Resolve(element, Prop)`：非继承 O(1–3)，继承 O(树深)（不缓存） | 事件、命中测试、动画必须能在遍历外读 |
| 动画值槽 | 命令式 `Animate()` 的结果稀疏存于 `Element::animated_`；不设"过渡旧值槽" | 无动画的元素零开销 |
| 一致性 | 两条路径**均经 `TryResolveElement`** 查级联第 1 层，同帧结果必须一致 | 避免两套解析逻辑 |

**已定：按上表。** 细则见 [15-Properties.md](./15-Properties.md) §5。

---

## ADR-025 跨线程对象所有权与引用计数

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 可引用对象 | **仅 UI 线程持有**（元素/样式/纹理/字体/资源） | 与 ADR-007"引用计数非原子"自洽，省体积 |
| 工作线程职责 | 只处理**纯数据**（字节、解码后的位图内存），不得持有任何带引用计数的对象 | 消除数据竞争 |
| 跨线程传递 | **move 所有权**（UI → 工作线程 → UI） | 无锁、无原子计数 |
| 违例检测 | Debug 下 `AssertUiThread()` + 对象构造期线程校验 | 尽早暴露误用 |

**已定：按上表。** 与 ADR-022 的双通道模型配套（[07-Threading.md](./07-Threading.md) §3.1）。

---

## ADR-026 字符串编码约定

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| API 与内部编码 | **统一 UTF-16**：`const wchar_t*` / `StringView`（UTF-16）；字面量用 `L"..."` | DWrite、Win32 W 系列、剪贴板（`CF_UNICODETEXT`）、IME 全是 UTF-16，边界零转码 |
| UTF-8 的位置 | 仅在外部边界（文件、网络、JSON、日志），经 `String::FromUtf8` / `ToUtf8` **显式**转换 | 不让两种索引空间渗进内部 |
| 索引语义 | 文本位置/范围/命中测试一律 **UTF-16 code unit**，与 `DWRITE_TEXT_RANGE` 一一对应 | 富文本编辑器的选区、光标、撤销栈前提；避免"字节偏移 ↔ 码元偏移"映射表与切半字符的 bug |
| 源文件编码 | `/utf-8` 为**强制前提**（已落地） | 否则 `L"中文"` 按系统代码页解读会乱码 |
| 内存 | 中文界面 UTF-16 更省（2 B/字 vs UTF-8 3 B/字） | 纯 ASCII 时相反，量级可忽略 |

**已定：按上表。** 与 [11-Text.md](./11-Text.md) §4 的"模型内部 UTF-16"一致；示例与文档片段已统一改为 `L"..."`。

---

## ADR-027 UI 线程的 COM 单元（M7.1，已定并实测）

**背景**：M7 初版沿用 `Graphics/ImageCodec.cpp` 的进程级 `CoInitializeEx(COINIT_MULTITHREADED)`。`Samples/Dialog` 实测点击「打开/保存/选择文件夹」后进程无响应、且枚举不到任何对话框窗口（卡在 `IFileDialog::Show` 内部）；`MessageBoxW` 不受影响。Common Item Dialog 与 Shell 扩展是 STA 组件，MTA 线程跑其模态循环会死锁。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 初始化 | `App::Run` 起始调用 `OleInitialize(nullptr)`，建立 **STA（主 STA / `APTTYPE_MAINSTA`）**，进程级持有不配对 Uninitialize | STA + OLE 是 Win32 UI 线程的常规形态，覆盖 Shell 拖放 / 扩展 |
| 顺序 | 必须早于任何可能初始化 COM 的组件（尤其 WIC 的 MTA 尝试） | COM 单元在本线程一旦建立不能改；WIC 随后请求 MTA 只返回 `RPC_E_CHANGED_MODE`，COM 仍可用，WIC 在 STA 下同样工作 |
| 兜底 | `App/Dialog.cpp` 弹窗前用 `CoGetApartmentType` 校验，放行 `APTTYPE_STA` / `APTTYPE_MAINSTA`，其余返回 `Error` | 自定义宿主若先把 UI 线程建成 MTA，宁可显式报错也不挂界面 |
| 背景线程 | 不变：不初始化 COM；WIC 若在工作线程首次使用，其自身的 MTA 初始化照旧 | 后台只碰纯数据（ADR-022 / 07-Threading §3.1） |

**不采用**：专用 STA 线程 + 跨线程 owner + 同步等待（复杂度高、owner 归属易错）。

**验证**：改 STA 后四类系统对话框均能弹出、关闭后主循环恢复、进程响应正常；15 个示例（含 WIC 的 `Image`）启动无回归。注意 `OleInitialize` 得到的是 `APTTYPE_MAINSTA`，只判断 `APTTYPE_STA` 会把合法单元误判成错误 → 弹窗静默不出现（`../Pitfalls.md §4.11`）。

---

## ADR-028 目录层级收敛：Text 并入 Graphics、RichText 并入 UI（2026-11-11）

**背景**：原目录树 `Core / Graphics / Text / UI / App` 的层级与真实依赖不完全一致，且层次过碎：

- `Text` 只依赖 `Graphics`（`TextEngine.cpp` 用 `Painter` 画字形图集），不反向依赖 → 单独成层没有边界价值。
- `RichText` 是纯文档模型（只依赖 Core），唯一消费者是 `UI/RichEditor` 与 `UI/CssValue` → 与 UI 同族。
- 一个小控件要跨三个目录取头文件成为常态（`UI/RichEditor.cpp` 同时 include `RichText/`、`Text/`、`Graphics/`）。

**决策**：

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 依赖链 | `App ──→ UI ──→ Graphics ──→ Core` | 与真实依赖一致，目录即依赖图 |
| `Text/` | 并入 `Graphics/`（`TextEngine.*` / `GlyphAtlas.*`） | 文字排版是渲染的一部分，与 GPU 侧同层；原层不构成独立边界 |
| `RichText/` | 并入 `UI/`（`RichDoc*` / `CssValue.*`） | 文档模型是 UI 控件的私有数据结构，与控件同族 |
| Graphics 的公共性 | `Graphics/Graphics.h` + `Graphics/ImageCodec.h` 聚合进 `DUI/DUI.h`，Graphics 升格为正式公共层 | `dui::graphics::Painter` 是业务可见的自绘 API（自定义控件要用），此前示例需额外暴露 `$(SolutionDir)DUI\` 内部头目录才能拿到完整类型；升格后示例只 include `DUI/DUI.h` |
| 命名空间 | 不动（`dui::text` / `dui::richtext` 保持原样） | 本次只收敛目录；命名空间迁移会波及全部控件与示例，收益不抵风险 |

**不采用**（曾评估）：把 UI / Text / RichText / Graphics 全部合并成一层 —— `Painter` 是业务可见的自绘 API，合并会让这层扩展面更难发现，且「合并易、拆分贵」。

**落地**：`git mv` 保留历史；全仓 include 路径重写；`DUI.vcxproj` / `.filters` 路径更新（`Text` / `RichText` filter 节点删除，并补登记此前漏登的 `RichDocEditor.*`）；`Samples/CustomCtrl` 取消额外内部头目录、`main.cpp` 去掉多余 include。Debug + Release 编译通过。

---

## ADR-029 窗口热区声明化：`app-region` 样式 + `resizable` 窗口项（2026-11-17）

**背景**：无边框窗口的"哪里能拖、哪里能缩"原先只能由业务重写 `OnNcHitTest` 手算坐标 —— `Samples/CustomFrame` 写死了标题栏高度、按钮宽度、边框厚度（与布局处重复定义），窗口改尺寸 / 换 DPI / 调字体宽度就与布局脱节；每个 frameless 示例都要重写一遍同样的 40 行。

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 拖动区的声明方式 | **样式属性 `app-region`**（`Prop::AppRegion`，值域 `None` / `Drag` / `NoDrag`） | 拖动区是**内容**的属性（哪块是标题栏），不是窗口坐标 —— 与布局同源，改一处即两处生效；CSS 侧无对应物，但 Electron 的 `-webkit-app-region` 是同样的心智模型 |
| 传播语义 | **继承属性**：父设 `Drag` → 子默认继承；子设 `NoDrag` 即挖洞（对子树生效） | 直接复用框架既有的"沿父链取最近设置者"读路径（`ResolveProperty` 遍历外读 + `IsInherited`），**不新增任何机制**；父传子符合直觉（点标题文字也能拖窗），子覆盖父提供挖洞 |
| 缩放热区 | **窗口项 `WindowOptions::resizable`**，默认 `false`，**仅 frameless 有效** | 缩放是**窗口**级能力，不是元素级；有边框窗口用系统自带缩放，框架不插手。默认 false 保证既有 frameless 应用行为零变化（边缘像素仍归业务） |
| 热区厚度 | 取系统度量 `SM_CXSIZEFRAME + SM_CXPADDEDBORDER`（按窗口 DPI 查询，`GetSystemMetricsForDpi`） | 与原生窗口的可缩放边框同厚、随 DPI 自适应；示例原先写死 6 DIP 并不准 |
| 判定顺序 | 缩放热区 → 拖动区 → 客户区（框架固定） | 缩放热区必须在最前，否则窗口上边那条窄带会被拖动区整条吃掉，只剩"移动"没有"缩放"（旧示例踩过这个坑） |
| 区域缓存 | **不做**：复用元素命中测试（`HitTest`）+ 沿父链取最近设置者 | 命中测试已处理 transform 逆变换 / 滚动偏移 / Fixed 层 → 滚动、旋转、缩放下的拖动区自动正确，**无需失效管理**；缓存矩形反而要在滚动 / transform 下失效 |
| 与业务的优先级 | 框架算默认值 → 写入 `OnNcHitTest` 的 `hit` 入参 → 业务改写后返回 `true` 即覆盖，返回 `false` 沿用默认 | 旧写法（业务直接给 `hit` 赋值）**行为完全不变**；不规则形状（圆、多边形）等特殊需求仍可完全接管 |
| 有边框窗口 | 框架不介入，业务不接管则交回 `DefWindowProc` | 系统自带缩放与标题栏，框架插手只会打架 |

**不采用**（曾评估）：

- **把 `app-region` 做成非继承、每元素独立**：点标题文字就拖不动窗（文字是子元素），且要到处重复标注。
- **让"绑定了交互的元素"自动视为 `NoDrag`**：行为不透明（同一元素有时可点有时不可），排查困难。
- **预收集矩形区域做点-矩形测试**：transform 下区域不是矩形，滚动后失效，徒增缓存与失效复杂度。
- **在 `Element` 上加 `SetAppRegion()` 专用方法绕过样式系统**：破坏"所有外观 / 布局属性统一走 Style"的一致性，且继承链要另写一套。

**落地**：`Style.h` / `Style.cpp`（枚举 + 属性 + 链式方法）、`StyleResolve.cpp`（`IsInherited` + `PropFlagsOf` = `kFlagNone`）、`App/App.h`（`WindowOptions::resizable`）、`App/App.cpp`（`WindowHostAdapter::OnNcHitTest` 调度 + `DefaultNcHitTest` + `ResizeBorderDip`）；示例 `Samples/CustomFrame`（标题栏 `Drag` + 按钮 `NoDrag` + `resizable`，删掉 40 行手写几何）、`Samples/CircleWindow`（根容器 `Drag`，删掉 `OnNcHitTest` 覆写）；文档：`12-Windowing` §6.1/§6.2、`15-Properties` §4.6、`Doc/Window.md` §4。Debug + Release 编译通过。

---

## ADR-030 盒模型固定为 BorderBox-only，并支持圆角内容裁剪（2026-12-18）

**背景**：旧默认盒模型让 `BorderWidth` 成为内描边且不参与布局，子元素从元素盒外缘开始布局；子元素 Hover 背景会画到父边框带上，直接覆盖父边框。`BoxSizing::BorderBox` 虽可缓解，但要求调用方每次记得切换，且“边框是否占盒”成为全局二义性。

**决策**：

| 决策项 | 结论 | 理由 |
| --- | --- | --- |
| 盒模型 | 固定 **BorderBox-only**：`Width/Height = border + padding + content`，内容区恒为盒 − 边框 − padding | 设计稿给的是外框尺寸；边框应从布局上避开内容，而不是靠绘制顺序补救 |
| `BoxSizing` API | 删除 `Prop::BoxSizing`、`dui::BoxSizing`、`Style::BoxSizing()` 与全部运行时分支；**不留废弃占位**，接受 `Prop` ID 后续漂移 | 用户明确要求彻底移除；当前版本无属性持久化 / 跨模块 ABI 依赖 |
| `BorderWidth` 失效 | 从 Paint 改为 `Layout + Paint`；动画仍开放但每帧重排 | 边框宽度改变内容盒、子元素位置、文本折行、滚动视口，同时改变边框绘制 |
| 绝对定位基准 | `Absolute` 相对最近定位祖先的 **padding box**；`Fixed` 仍相对窗口 | 与 CSS 直觉一致，避免 `Left=0/Top=0` 的绝对子元素压在父边框上 |
| 溢出裁剪 | `Overflow::Hidden/Scroll` 裁到 padding box；有 `CornerRadius` 时按边框内缘圆角裁剪 | 子元素背景不得覆盖父边框，也不得从圆角四角漏出 |
| 圆角裁剪实现 | 绘制单元增加 per-unit 圆角 SDF（PS `cbuffer b1`），所有像素着色器统一乘覆盖率；scissor 仍负责轴对齐边界 | 不引入离屏纹理 / 合成层；保持有序显示列表与零第三方依赖 |
| transform 下裁剪 | 非恒等 transform 时圆角 SDF 退化为矩形 AABB scissor | 旋转后的圆角无法用当前 axis-aligned per-unit 常量表达；避免错误形状，保留旧行为 |

**不采用**（曾评估）：

- 在子元素之后再画一遍父边框：只是遮盖结果，不改变子元素真实布局与命中区域。
- 子元素绘制到离屏纹理再套父圆角：成本、缓存失效与透明度语义复杂度都过高。
- 保留 `BoxSizing` 双模式：重新引入“调用方记得切开关”的二义性，原始覆盖问题仍会重现。

**落地**：`DUI/UI/Style.h/.cpp`、`StyleResolve.cpp`、`Layout.cpp`、`Element.h`、`Text.cpp`、`TextBox.cpp`、`Scroller.cpp/.h`、`Animation.h`；`DUI/App/Frame.cpp`（padding box 布局裁剪、圆角裁剪形状组合、per-unit 裁剪提交）；`DUI/Graphics/Graphics.h/.cpp`（`ClipShape`、PS `b1` 圆角 SDF、clip constant buffer）；示例 `Samples/DataViewer`、`Samples/DataViewerVirtual`、`Samples/Style` 删除 `BoxSizing` 调用与文案；文档 `Doc/Styles.md`、`Doc/Layout.md`、`Doc/Arch/04-Layout.md`、`Doc/Arch/15-Properties.md`、`Doc/Animation.md`、`Doc/Arch/05-Animation.md`。验证：Debug / Release 全量构建通过（0 error / 0 warning）；视觉回归待执行：边框 Hover 覆盖、圆角裁剪、文本折行、滚动视口与绝对定位。
