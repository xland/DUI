# 输入与事件

需求来源：开发者能**方便地为界面元素绑定事件处理程序**（点击、键盘、悬停……），并支持精确的底层事件控制。

相关：[01-Layering.md](./01-Layering.md)（Platform.Input → UI.Event）、[03-Style.md](./03-Style.md)（状态位由事件维护、状态变体由 `Style::When` 定义在样式方案上，元素只切状态位）、[05-Animation.md](./05-Animation.md)（transform 需作用于命中测试）、ADR-018（纯 C++、链式 API 倾向）。

## 1. 需求

| 编号 | 需求 | 验收口径 |
| --- | --- | --- |
| R1 | 便捷绑定 | 一行代码绑定最常见事件：`btn->OnClick(fn)`；无需继承、无需实现接口 |
| R2 | 多种绑定形态 | 无捕获 lambda、成员函数 + 上下文、自由函数均可直接绑定 |
| R3 | 分层可深可浅 | 常用语义事件开箱即用；需要时也能拿到原始 `PointerMove` 等底层事件 |
| R4 | 路由可控 | 事件支持**捕获（隧道）与冒泡双阶段**，可标记"已处理"终止传播；父容器能拦截子元素事件 |
| R5 | 焦点与键盘导航 | 焦点切换（点击/Tab）、焦点态驱动样式（`State::Focused`） |
| R6 | 拖拽可用 | 按下后即使指针移出元素，后续事件仍送达该元素（指针捕获） |
| R7 | 生命周期安全 | 元素销毁自动摘除其处理器；分发过程中销毁元素不崩溃 |
| R8 | 热路径零分配 | 分发路径无堆分配；注册期（构建界面时）允许少量分配 |

### 1.1 约束（沿用既定决策）

- 单线程（ADR-012）：事件分发在 UI 线程同步完成，无队列、无锁。
- 无异常（ADR-007 **已定**）/ 无 RTTI（同条 ADR 草案，待拍板）：事件按具体类型分发，绑定槽用 `std::function` 且按需分配（见 §4.2 / D1）。
- 输入归一化在 Core 窗口壳完成（Win32 消息 → 归一化事件，[01-Layering.md](./01-Layering.md) §2），UI 层不接触 `HWND`/`WPARAM`。
- 动画 transform（[05-Animation.md](./05-Animation.md) §6）必须参与命中测试 —— 事件与绘制的坐标变换保持一致。

---

## 2. 总体思路

```
Win32 消息 ──Platform.Input──▶ 归一化事件 ──UI.Event──▶ 命中测试 → 路由 → 处理器
                                                                        │
                                                        修改状态 / 标脏 → 布局 → 绘制
```

- **事件是只读描述 + 一个可写标志**：分发时在栈上构造事件对象（无堆分配），处理器读取细节、设置 `handled`。
- **处理器存在元素上**：随元素创建/销毁，天然满足 R7 的一半（销毁即摘除）。
- **一层 API + 阶段参数**：具名语义糖（`OnClick` / `OnPointerDown` / `OnKeyDown` /
  `OnDropFiles`…）直接承载全部**内建**可路由事件，末尾可选 `Phase` 参数声明阶段（默认
  `Phase::Bubble`，`Phase::Tunnel` 为隧道）。内建事件按具体类型分发、不引入事件 ID 表（R1/R3，见 §5.1）；
  应用自定义的具名事件走进程级事件总线 `Core/EventBus`（`dui::On<T>` / `dui::Emit`，
  面向使用者的说明见 [Event.md](../Event.md) §9.1）：按名广播、无元素树路由、
  任意线程可发射，元素注册自动绑 `Lifetime`；与内建固定槽二者并存。
- **拖放文件（M5.84/85）**：建窗时框架 `RegisterDragDrop`（独立 COM 对象 `App/DropTarget`，
  自计数、STA）。`DragEnter/DragOver` 取 `CF_HDROP` 路径 + 屏幕坐标转客户区 DIP，经
  `OnDragEnterFiles/OnDragOverFiles` → `HitTest` → `DragOverFilesEvent`（双阶段），控件
  置 `handled` 接受（DROPEFFECT_COPY）；`RichEditor` 借此显示插入光标预览（`PaintOverlay`，
  独立 dropCursor 态，绕开 HasFocus）。`DragLeave`/`Drop` 递归清预览；`Drop` 走 `OnDropFiles`
  → `DropFilesEvent`，`RichEditor` 把图插到预览落点（所见即所得）。非图像扩展名不消费。

### 2.1 与 CSS/WPF/浏览器的对照

| 概念 | CSS / DOM | WPF | DUI |
| --- | --- | --- | --- |
| 绑定 | `addEventListener` | `+=` 委托 | `OnClick(fn)` / `OnXxx(fn, dui::Phase::Tunnel)` |
| 冒泡 | 是（`stopPropagation`） | 是（`Handled`） | 是（`e.handled = true`） |
| 捕获阶段 | `capture: true` | `Preview*` 隧道 | `Phase::Tunnel`（已落地，D2） |
| 指针捕获 | `setPointerCapture` | `CaptureMouse` | `Element::SetCapture()` / `ReleaseCapture()` |

---

## 3. 事件清单

| 类别 | 事件 | 说明 |
| --- | --- | --- |
| 指针 | `PointerDown / Move / Up / Cancel` | 坐标为**命中元素所在单元空间**（见 §4.4）；含按键掩码 |
| 指针 | `PointerEnter / Leave` | 直达事件，不走路由；由命中测试差分驱动（含 transform 变化） |
| 指针 | `Wheel` | 滚动增量，双阶段路由；无人处理后由滚动容器消费 |
| 语义 | `Click / DoubleClick / RightClick` | 控件级：按下 + 抬起同元素且未拖出（阈值内） |
| 键盘 | `KeyDown / KeyUp / Char` | 从焦点元素出发，隧道 + 冒泡（加速键场景） |
| 焦点 | `GotFocus / LostFocus` | 直达事件 |
| 文本 | `TextInput / Composition*` | IME 组合串事件，与 Text 编辑联动（见 [11-Text.md](./11-Text.md) §5） |
| 生命周期 | `Loaded / Unloaded` | 元素进入/离开可见树（注册全局资源、启动动画的钩子） |

> 触摸/触控笔在 Core 窗口壳归一化为指针事件 + 压力/倾斜扩展字段，UI 层不区分设备类型（与 [01-Layering.md](./01-Layering.md) 输入归一化一致）。

### 3.1 滚轮与滚动条拖拽（M5.6 落地）

`Wheel` 事件已进入通用双阶段路由；未被任何处理器 `handled` 时，由 App 层适配器
继续路由到滚动容器：

| 输入 | 平台层 | App 层路由 |
| --- | --- | --- |
| 滚轮 | `WM_MOUSEWHEEL` → `NativeWindowHost::OnMouseWheel(ptDip, delta, horizontal)`（屏幕坐标换算客户区 DIP；`horizontal` 由 Shift 判定） | 命中元素沿祖先链找最近的 `Scroller`（`FindScroller`）→ 纵向滚动（Shift → 横向） |
| 滑块拖拽 | 复用指针按下/移动/抬起 | 按下命中滚动条 → `BeginBarDrag`（轨道空白处跳页）；移动 → `UpdateBarDrag`；抬起 → `EndBarDrag`。拖拽中**不参与 Click 合成** |

- 滚动条区域在命中测试里**优先命中滚动容器自身**（否则会穿透到被裁剪的内容）。
- 命中测试进入滚动容器时把指针换算到内容坐标（`+滚动偏移`，见 [04-Layout.md](./04-Layout.md) §6.3）。
- 窗口级 `Fixed` 层在 `HitTest` 入口**优先于普通树遍历**命中：用原始窗口坐标测，不受祖先 transform 与 Scroller `+偏移` 换算影响；仍受祖先 `Display::None` / `ContentClipRect` 约束，Scroller 视口不裁它（[04-Layout.md](./04-Layout.md) §4.3）。收集顺序与 `App/Frame.cpp` 的两趟绘制一致（流内子项先、`Absolute` 子树后，Fixed 在树序原位记录），倒序命中即"后画者在上"；普通树遍历跳过 Fixed，避免 `+off` 换算误命中窗口坐标的 `Bounds()`。布局期 Fixed 计数为 0 时绘制与命中两侧都整段短路，零额外遍历与属性解析。

- `Absolute` 与 `zIndex`（04-Layout §4.3）：脱离流项的命中顺序改由 `ZOrderedOutOfFlow()`
  提供（归属同一 CB 的 Absolute 按 `zIndex` 升序、同值按锚点顺序），倒序命中即
  "值大者后画、先命中"；与 `App/Frame.cpp` 两处收集、`CollectFixedLayer` 预扫共用同一
  有序列表。跨中间容器的 Absolute 在 CB 处用 CB 的坐标上下文命中，故不受中间
  Scroller 的 `+off` 换算影响。`UseOrderedOutOfFlow() == false` 时四处都走原两趟，零额外遍历。

### 3.2 元素级指针事件（M5.8 落地）

元素可绑定 6 类指针事件（`DUI/UI/Element.h`，派发在 `DUI/UI/Event.cpp`）：

| 绑定 | 事件对象 | 路由语义 |
| --- | --- | --- |
| `OnPointerEnter` / `OnPointerLeave` | `PointerEvent` | **直达事件**：按"悬停链"差分触发（进入新链 → 移入；离开旧链 → 移出）。移到子元素上不算离开父元素 |
| `OnPointerMove` / `OnPointerDown` / `OnPointerUp` | `PointerEvent` | **双阶段**：隧道（根 → 命中）+ 冒泡（命中 → 根）；默认冒泡，传 `Phase::Tunnel` 绑隧道；任一阶段置 `ev.handled` 终止后续派发 |
| `OnWheel` | `WheelEvent`（`delta` 格数 / `horizontal` / `handled`） | 同上；置 `handled` 则该次滚轮不再交给滚动容器消费 |

- 全部可路由事件（`OnClick`、指针 `Move/Down/Up`、`OnWheel`、键盘 `OnKeyDown/OnKeyUp/OnChar`）都支持 `Phase`；`Enter/Leave` 是直达事件，无阶段。
- 同一元素可在两个阶段各绑一个处理器（槽互不覆盖）。
- **按键覆盖左键、右键与中键**（M5.72）：平台层 `WM_LBUTTONDOWN/UP`、`WM_RBUTTONDOWN/UP`、`WM_MBUTTONDOWN/UP` 都进 `OnPointerButton` → `DispatchPointerDown/Up`，按键由 `PointerEvent::button` 区分。**只有左键改框架状态**（`State::Pressed`、焦点、窗口捕获、Click 合成）；右键 / 中键按下**只派事件**，不动这些状态（否则右键会点亮按钮、抢焦点，并覆盖左键的 `pressed_` 让 Click 合成失效）。
- 绑定形态与 `OnClick` 同构：成员函数 + 上下文，或 `std::function`。
- 派发**只经过有绑定者的元素**（未绑定直接跳过，不产生调用开销）；不做防抖与节流（由开发者自行处理）。
- 处理器存储按需分配（元素未绑定任何事件时不占这部分内存）。
- 滚轮顺序：先派发元素级 `Wheel`，无人 `handled` 时才由滚动容器按"最近可滚祖先"消费。
- 滚动条上的按压走滑块拖拽，**不派发**元素级按下/弹起（与 Click 合成口径一致）。

### 3.3 键盘事件与焦点（M5.9 落地）

**元素级键盘事件**（`DUI/UI/Element.h`，派发在 `DUI/UI/Event.cpp`）：

| 绑定 | 事件对象 | 路由语义 |
| --- | --- | --- |
| `OnKeyDown` / `OnKeyUp` | `KeyEvent`（`key` = VK_* 虚拟键码，`ctrl/shift/alt`） | 从焦点元素出发，双阶段（隧道 根 → 焦点，冒泡 焦点 → 根）；置 `ev.handled` 终止后续派发 |
| `OnChar` | `KeyEvent`（`ch` = UTF-16 字符） | 同上；IME 提交亦走此路 |

- 平台层：`WM_KEYDOWN/WM_KEYUP/WM_CHAR/WM_SYSCHAR/WM_IME_CHAR` → `NativeWindowHost::OnKeyDown/OnKeyUp/OnChar`；`WM_IME_CHAR` 被吃掉（否则 `DefWindowProc` 会再生成一个 `WM_CHAR`，同一字符插入两次）。
- 控件内部行为与外部绑定**并存**：`Element::HandleKeyDown/HandleKeyUp/HandleChar` 等受保护虚函数是控件自身行为（TextBox 的编辑逻辑走这里）；派发时钩子先执行，钩子消费（返回 true）则不再向上冒泡，但同一元素上的外部绑定仍会收到该事件（可见 `ev.handled` 已被置位）。
- **滚轮钩子 `Element::HandleWheel`**（M5.74 新增）：`TextArea` 靠它消费滚轮、滚自己的内容（内容溢出时）；钩子消费 → 滚轮不再交给祖先 `Scroller`；不消费（内容没溢出）→ 滚轮照常冒泡给祖先 `Scroller`。滚轮钩子与指针钩子一样**只在冒泡阶段**执行。
- **Overlay 绘制钩子 `Element::PaintOverlay`**（M5.75 新增）：画在**元素内容之上、裁剪之外**（父级上下文），坐标与 `Bounds()` 同空间。用途是"贴元素边缘、又不能被内容裁剪切掉"的东西 —— 如 `TextBox` / `TextArea` 的滚动条（要贴边框内侧、盖住 padding 区）。与 `OnPaint` 的分工：`OnPaint` 在内容裁剪内、在子元素之下；`PaintOverlay` 在裁剪外、在子元素之上（与 `Scroller` 画自己滚动条同一层）。
- 焦点唯一，挂在元素上（`UI/Focus.h`）：`FocusedElement()` / `IsFocused()` / `SetFocus()`；`Element::Focus()/Blur()/HasFocus()`。换焦点时旧元素清 `State::Focused`、新元素置位 → 元素状态变体自动生效（03-Style §6.2）。
- Tab 链：树序（深度优先）收集可聚焦元素（`SetFocusable(true)`），按 `tabIndex` 排序 —— `>0` 组（数值升序）→ `0` 组（文档序）→ `<0` 组（数值升序）；`Shift+Tab` 反向，到头循环。Tab 键在焦点元素未消费时由框架默认处理（移动焦点）。
- 点击取得焦点：指针按下命中可聚焦元素（或其可聚焦祖先）时 `SetFocus`。
- **点空白处 = 失焦**：按下时**没命中可聚焦元素**（点窗口空白、点非可聚焦元素）→ `SetFocus(nullptr)`（浏览器语义）。编辑控件随之失焦 → 选区消失、光标停闪；否则选区会留在一个"看起来仍聚焦着"的控件上，而看不见的选区会让后续 Delete/输入替换掉用户看不见的内容。

**光标闪烁（闪烁节拍）**：编辑控件的光标按固定周期持续闪烁，由框架的**统一 ticker**驱动。

- UI 层：`Element::IsBlinkable()`（是否参与节拍）与 `Element::OnBlink()`（切换闪烁状态并标脏，
  返回 false 表示可以停表）；`NeedsBlinkTick()` / `DispatchBlink()`（`UI/Focus.h`）由
  `AnimationClock` 调用（帧动画与闪烁共用一个时间源）。
- App 层：`Window::SyncTickTimer()` 只启停**一个**窗口定时器，周期由 `AnimationClock` 给出
  （只有闪烁 500ms，有帧动画 20ms）；`WM_TIMER` → `NativeWindowHost::OnTimer` →
  `Window::OnTimer` → `AnimationClock::Tick()`。
- 焦点离开可闪烁控件即停表（`NeedsBlinkTick()` 为 false）；焦点元素被销毁时
  `ClearFocusIf()` 清焦点，避免全局焦点悬空。
- 交互（点击定位、输入、移动光标）会重置闪烁相位 —— 光标立即可见，随后继续闪烁。
- **窗口失活 → 焦点离开窗口**：`WM_ACTIVATE(WA_INACTIVE)` → `NativeWindowHost::OnActivated(false)`
  → App 层 `SetFocus(nullptr)`。编辑控件随之失焦：选区消失、光标隐藏、闪烁停表。
  最小化是例外 —— 最小化也发 `WA_INACTIVE`，但保留焦点（还原后可直接继续输入），
  靠延迟一轮判定（下一轮 `WM_SIZE` 已到达，`IsIconic` 为准）区分。

**IME 候选窗口跟随光标**（隐形系统 caret + 组合窗口定位）：

- 输入法定位候选窗口有两条路径：Win32 IMM / 传统输入法读系统 caret（`GetCaretPos`）；
  **TSF 输入法（如微软拼音 Win11）在非 TSF 应用（CUAS 模式）里按「组合窗口位置」锚定
  候选窗**（`ITfContextView::GetTextExt` 的来源）。只设系统 caret 不设组合窗口时，
  组合窗口位置默认为 `(0,0)` → 候选窗固定出现在整个屏幕左上角、不跟随光标。
- 我们自绘光标，故另建一个**隐形**系统 caret：1×N 单色位图（全 0 = 完全透明），
  只用于向 IME 报告插入点，不会出现双光标。平台层：`NativeWindow::EnsureImeCaret/
  UpdateImeCaretPos/RemoveImeCaret`（创建后 `ShowCaret` 使其进入可见/闪烁状态）。
- **caret 必须覆盖整行**：IME 依 caret 的**底边**摆放候选窗口。caret 只有 1px 高
  （零高度插入点）时，输入法会把候选窗**整体下移一整行**（实测：候选窗顶边落到
  下一行行首，离光标很远、压在下方面板上）。故 `Element::InsertionPoint()` 返回的是
  **矩形**（行顶 → 行底），平台层按高度重建 caret 位图（高度变了要 `DestroyCaret`
  + `CreateCaret`，否则 caret 高度不更新）。
- 位置来源：UI 层 `Element::InsertionPoint(Rect& outRect, float* outBaseline)`（返回矩形：
  x=光标 x，y=行顶，h=行高；`outBaseline` = 行内文本基线相对行顶的 DIP 偏移，来自
  `LineInfo::baseline`，0 = 未知；客户区 DIP）→ `QueryInsertionPoint()` → App 层
  `Window::SyncImeCaret()`（DIP × scale → 客户区物理像素；基线未知时按行高 0.8 倍回退）
  → 平台层 `UpdateImeCaretPos(pxX, pxY, pxHeight, pxBaseline)`（同时记下当前插入点
  `caretX_/caretY_/caretHeight_/caretBaseline_` 供 IME 消息应答）。
  在**键盘 / 字符 / 指针事件之后**同步；布局未完成（`SubtreeLayoutDirty`）时跳过，
  由 `RenderFrame` 在布局与收集（`ClampScroll`）之后统一补同步一次。
- **组合窗口定位**（`NativeWindow::WndProc`，`WM_IME_STARTCOMPOSITION`）：按保存的插入点
  调用 `ImmGetContext` → `ImmSetCompositionWindow(CFS_POINT, 拼音行顶)` +
  `ImmSetCandidateWindow(CFS_EXCLUDE, 光标行矩形)` → `ImmReleaseContext`；随后交
  `DefWindowProc`。只在开组合时设置一次并立即 Release。
  - CUAS 下微软拼音把「拼音组合行 + 候选列表」画成**同一个复合窗口**，顶边 = 锚点 y，
    整体随锚点 1:1 移动（`ImmSetCandidateWindow` 的 y 被忽略，改它无效）。实测 125%：
    复合窗口高约 21px（拼音行）+ 1px 边框 + 54px（候选行）；拼音字形墨迹在 +4..+15px
    （字形底 = +12 DIP），下划线 +20px，候选列表顶 +22px。
  - **锚点 y = 文本基线 - 12 DIP（字形底偏移）**：拼音字母的底与输入文本的底（基线）对齐，
    下划线贴行底，候选列表紧接在行底/光标下方。即拼音行与输入文本同行（类似原生
    内联组合串），而不是整体浮在输入行下方。按基线（而非固定行底偏移）定位，才能
    在不同字号 / 行高下都对齐（字号小的行，基线上方偏移小，候选列表会略压过行高
    的底部留白——那是行盒的 descent 空间，视觉上仍紧贴文字下方）。
- **`WM_IME_REQUEST(IMR_QUERYCHARPOSITION)`**：输入法询问字符位置，应用按插入点填
  `IMECHARPOSITION`（`pt` = 屏幕坐标；`cLineHeight` = 行高像素；`rcDocument` = 可编辑
  区域屏幕坐标）并返回 `TRUE`；不响应时 `DefWindowProc` 返回 `FALSE`、结构体全 0。
- 指针形态：命中编辑控件时鼠标指针应为 **I-beam**。系统在每次鼠标移动后发
  `WM_SETCURSOR` 并把光标重置为箭头，故须在该消息里设置：平台层
  `NativeWindowHost::OnSetCursor(clientPtDip)` → App 层命中测试 →
  `Element::WantsTextCursor()`（`TextBox` 为 true）→ `SetCursor(IDC_IBEAM)`。
- **普通元素的光标形态**（样式属性 `cursor`，见 [15-Properties.md](./15-Properties.md) §4.1.2）：
  `WM_SETCURSOR` → 命中测试 → **命中链就近者胜**（元素指定了 `cursor` 就用它的；
  没指定则沿链向上取父级的，同 CSS 的 `cursor` 继承；都没指定再回退
  `WantsTextCursor()` 的 I-beam）。命中链上一旦命中即止 —— 子元素显式设 `Arrow`
  能覆盖父级的 `Hand`。**不需要 hover 变体**：光标只在指针位于元素上时可见，
  而"指针在元素上"与 hover 状态在 DUI 里是同一件事。
- **坑（务必记住）**：`WM_SETCURSOR` 的 **lParam 坐标在本机不可靠**（实测解析出
  负值），必须用 `GetCursorPos()` + `ScreenToClient()` 换算客户区坐标，否则命中
  测试必然失败、I-beam 永远不生效。
- **坑（务必记住）**：**不要在组合进行中的 IME 消息里调用 `ImmGetContext`/
  `ImmReleaseContext`**（如 `WM_IME_COMPOSITION` / `WM_IME_NOTIFY`）—— 那会重建输入
  上下文，打断正在进行的组合，表现为**「中文打不出来、输入框里没有文字」**。只在
  `WM_IME_STARTCOMPOSITION` 里取一次上下文、设置完组合窗口立即释放。也不要吞掉
  `WM_IME_COMPOSITION`/`WM_IME_NOTIFY`（交给 `DefWindowProc` 即可，组合结果走
  `WM_IME_CHAR`）。
- **已知限制**：无组合串内联预览（`GCS_COMPSTR` 被丢弃，文本框内不自己画拼音；
  CUAS 下 IME 会在组合窗口位置（即光标处）自行绘制组合串/候选窗，见 `WM_IME_STARTCOMPOSITION`）。

---

## 4. 绑定 API

### 4.1 三种形态（R2）

```cpp
// 1) 无捕获 lambda / 自由函数
btn->OnClick([](PointerEvent& e){ DoThing(); });

// 2) 成员函数 + 上下文（最常用）
page->AddChild<Button>(L"添加")->OnClick(this, &SettingsPage::OnAddClicked);

// 3) 隧道阶段（父容器预判：根先收到，可拦掉子元素）
list->OnPointerDown(this, &SettingsPage::OnPreview, dui::Phase::Tunnel);
```

### 4.2 处理器签名与存储

- 每个事件一个具名绑定（`OnClick` / `OnPointerDown` / `OnKeyDown`…），签名统一为
  `void(E&)`；两种形态：`std::function<void(E&)>` 或成员函数 + 上下文（内部转成 lambda）。
- 处理器存在元素上的 `Handlers` 里：可路由事件各有冒泡槽与 `tunnel*` 隧道槽，
  按 `Phase` 选槽写入；`Handlers` 惰性分配，未绑定任何事件的元素不占这部分内存。
- 派发期按槽直接调用，不做事件 ID 查表；注册发生在构建期，非热路径（R8）。

### 4.3 事件对象

```cpp
struct EventBase {
    Element* source;      // 处理器宿主：冒泡路由中当前收到事件的元素（M3 起按此实现——
                          // 点击落在子元素上时，source 是绑定处理器并收到事件的祖先）
    bool     handled;     // 处理器可置 true 终止后续路由
    uint64_t timestamp;
};
struct PointerEvent : EventBase {
    Vec2   position;      // 元素本地坐标（已应用 transform 逆变换）
    uint32_t buttons, modifiers;
    float  wheelDelta;
};
```

栈上构造、按引用传递，全程零分配。

### 4.4 指针坐标的空间约定（2026-11-11 修正）

`ev.pos` = **命中元素所在单元空间**的坐标，与该元素的 `Bounds()` 同空间：

- **单元空间** = 布局写入 `Bounds()` 的那个空间（对整棵普通子树就是客户区空间），
  滚动容器内的元素还要**加上该容器及其祖先的滚动偏移** —— 因为滚动偏移是在
  绘制时由 `Painter` 原点减掉的（内容画在 `单元空间 − 偏移`），命中测试则要
  反过来把点加回偏移，才能与内容盒对上。
- 祖先有 `transform` 时，逐层施加逆变换（与命中测试同一套规则）。
- 控件据此把 `ev.pos` 与自己的 `Bounds()`（或内容盒原点）相减即得局部坐标。

```cpp
// 命中测试顺带产出命中点的单元空间坐标
Vec2 local{};
Element* hit = HitTest(root, pt, &local);
// 指针捕获期间：Move/Up 直达捕获者（未必是命中元素），用 ClientToLocal 换算
Vec2 capLocal = ClientToLocal(captured, pt);
```

> **坑（务必记住）**：派发指针事件时**不能**直接把客户区坐标当元素局部坐标用 ——
> 元素在滚动容器内时，两者相差一个滚动偏移量。控件（`TextBox` / `RichEditor`）
> 都是"拿 `ev.pos` 减自己的内容盒原点"求局部位置，坐标空间错了，光标就会落到
> 别处（例如点图片右侧、光标却跳进上方代码块）。2026-11-11 修：见
> [Pitfalls.md](../Pitfalls.md) §2.10。

---

## 5. 路由

```
[捕获/隧道]  根 ──▶ … ──▶ 父 ──▶ 目标     预判/拦截（父容器先看）
[冒泡]       根 ◀── … ◀── 父 ◀── 目标     常规处理
             e.handled = true → 终止其后所有阶段
```

- **可路由事件都有两个阶段**：处理器声明所属阶段，默认冒泡（§5.1）。
- **终止规则**：任一阶段置 `handled` → 跳过其后全部阶段（含目标元素自己的后续处理器）。
- **目标元素**：先派发其隧道处理器（根 → 目标），再派发冒泡处理器（目标 → 根）。
- **直达事件**（`Enter/Leave`、`GotFocus/LostFocus`、`Loaded/Unloaded`）不走路由、无阶段，只送目标元素。
- `Click` 等语义事件合成后同样走双阶段（从目标开始）。
- **指针捕获 ≠ 捕获阶段**：`Element::SetCapture()`（R6）指"抬起前 Move/Up 直达某元素"；"捕获阶段"指路由的隧道阶段。两者独立、常配合使用（拖拽 = 指针捕获 + 冒泡 Move）。
- **命中测试读变换**：`translation` / `scale` / `rotation` 均为非继承属性，命中测试在遍历外通过 `Style::Resolve(element, Prop)` 读取（[15-Properties.md](./15-Properties.md) §5.2），成本可控。

### 5.1 阶段声明 API

```cpp
// 冒泡（默认）
btn->OnPointerDown(fn);

// 隧道（父容器预判：根先收到）
list->OnPointerDown(fn, dui::Phase::Tunnel);
```

具名绑定末尾的可选 `Phase` 参数声明阶段，全部可路由事件都适用；同一元素可在两阶段各绑一个处理器。不引入事件 ID 表，也不需要成对 Preview 事件。

- `Click` 等语义事件由事件系统合成后**从目标元素开始路由**（父列表可统一收点击）。
- 指针捕获（R6）：`element->SetCapture()` 后，`Move/Up` 不再命中测试，直达捕获者直至抬起或释放 —— 拖拽、滑块、菜单外点关闭的基础。
- **内置控件的用法**：`Scroller` 滑块拖拽、`RichEditor` 的拖选、`TextBox`/`TextArea` 的拖选（M5.66）、`user-select` 文本的拖选（M5.63）都在按下时取捕获 —— 指针拖出控件/元素边界仍能继续（跨出时的坐标由 `ClientToLocal` 换算到同一单元空间，命中测试照常）。

---

## 6. 焦点与键盘导航

- 焦点唯一，挂在元素上；`Focus()` / `Blur()`（M5.9 落地，见 §3.3；`ClearFocus()` 未单列，`Blur()` 即清焦点）。
- **窗口失活即失焦**（切到别的应用 → 焦点离开窗口，见 §3.3）；最小化除外（保留焦点）。
- **Tab 链**：按树序（深度优先）+ 元素可设 `focusable`（`SetFocusable(true)`）/ `tabIndex`（`SetTabIndex`）排序；`Shift+Tab` 反向。Tab 链成员 = **可聚焦且可进 Tab 链**（`Element::Tabbable()`，默认 true）—— 可聚焦但不入链的元素（CSS `tabindex=-1` 语义）仍能取得焦点、收键盘事件，但 `Tab` 键不经过它。
- 焦点变化 → 更新元素 `State::Focused` → 元素状态变体自动生效（[03-Style.md](./03-Style.md) §6.2），无需开发者干预。
- 方向键导航（列表/网格内移动焦点）由具体控件实现，事件系统只提供路由与焦点服务。
- 加速键/快捷键：`KeyDown` 冒泡到根，由根上注册的加速键表匹配（P1）。

### 6.1 文本选择（`user-select`；M5.63）

`dui::Text` 支持样式 `user-select: true` 打开文本选择（默认**关闭**，与浏览器一致）：

| 交互 | 行为 |
| --- | --- |
| 拖选 | 按下定位、拖动扩选、抬起结束。拖动期间元素持有**指针捕获**（`SetCapture()`），故拖出文本框仍能继续扩选 |
| 双击 | 选词。CJK 逐字成词（浏览器对中文的行为），ASCII 字母 / 数字连成一个词，其余按同类段成词 |
| 三击 | 选段（按行，引擎 `LineInfos` 给行区间） |
| `Ctrl+C` | 复制选中文本到系统剪贴板（`Clipboard::WriteText`） |
| `Ctrl+A` | 全选 |
| `←` / `→` | 移动光标；`Shift` 扩展选区；`Ctrl+←/→` 按词移动 |
| `Home` / `End` | 行首 / 行尾；`Shift` 扩展选区 |

> **分词规则集是共享的**（M5.73）：`UI/TextUtil.h` 的 `dui::seg` 命名空间（M5.73 新增）是唯一的规则来源 —— CJK 逐字、ASCII 字母 / 数字连成词、代理对算一个码点。`dui::Text`（`user-select`）与 `dui::TextBox` / `dui::TextArea`（M5.73 起支持双击选词 / 三击选行）共用它，保证同一个输入框里静态文本与可编辑文本双击选出的词一致。
>
> **连击判定**（两者同一套）：窗口类没开 `CS_DBLCLKS`，收不到 `WM_LBUTTONDBLCLK` → 按"时间（500 ms）+ 位置（4 DIP）"自行计数。
>
> **密码框的选词按显示文本分词**：`TextBox` 掩码模式下 `display_` 全是掩码符 → 词边界退化成单个掩码符，不会因选区长度泄漏真实内容的词结构。

- **连击判定由元素自行做**：窗口类未开 `CS_DBLCLKS`，收不到 `WM_LBUTTONDBLCLK` → 按"时间（500 ms）+ 位置（4 DIP）"判定连击（`Text` 内部计数）。
- **焦点**：可选中的文本**可聚焦但不入 Tab 链**（CSS `tabindex=-1` 语义）—— 点击取得焦点以接收 `Ctrl+C` 等键盘事件，但 `Tab` 键不经过它；焦点离开时选区清空（浏览器行为）。
- **绘制**：选区底色（`selectionColor`）画在文字**之下**（浏览器同序）；选区矩形与鼠标命中共用 `Text::TextOriginDip()`（含 `textAlign` 的整体平移），两者严格一致。
- **API**：`Selectable()` / `SelectionStart()` / `SelectionEnd()` / `HasSelection()` / `SelectedText()` / `SelectAll()` / `Deselect()`。

---

## 7. 生命周期与分发期修改（R7）

| 场景 | 语义 |
| --- | --- |
| 元素销毁 | 其处理器随元素一并析构，无需手动解绑 |
| 分发中修改元素树 / 标脏 | 允许；布局绘制在分发结束后统一进行 |
| 分发中**销毁**元素（或祖先） | 延迟删除：记入删除队列，本轮分发结束统一执行；删除后剩余事件不派发给它 |
| 分发中增删处理器 | 允许；新增处理器对本事件不生效（快照语义） |
| 处理器持有的上下文指针 | 裸指针，生命周期由开发者负责；跨元素订阅的托管句柄（weak token）列 P2（D5） |

---

## 8. 决策点

### D1 处理器存储（已收敛）

实际实现：具名槽 + `std::function<void(E&)>`，`Handlers` 惰性分配（未绑定事件的元素不占内存），成员函数调用亦由 lambda 包装。派发期只做槽判空 + 直接调用，无事件 ID 查表、无堆分配；注册发生在构建期。若后续要压体积，可在不改绑定 API 的前提下替换存储实现。

### D2 路由阶段：捕获 + 冒泡双阶段（**已拍板**）

原草案为"MVP 仅冒泡、P1 加隧道"。**拍板：两阶段均进 MVP。**

理由：父容器拦截/预判（拖拽预判、工具提示、输入过滤、列表统一收事件）是常见需求，不该让开发者等二期；实现增量主要是路由循环多一个方向，成本小。

配套：全部可路由事件以具名绑定末尾的 `Phase` 参数声明阶段（默认 `Phase::Bubble`，
`Phase::Tunnel` 为隧道）；不引入事件 ID 表与成对 Preview 事件 —— 原 §11-4 悬案一并解决。

### D3 便捷 API 形态：链式返回 `Element&`（建议）

`btn->Text(L"OK").OnClick(fn).Padding(8)` —— 与 ADR-018 挂起的"链式 builder"待定项在此**收敛为：提供**。事件绑定是链式最有价值的场景；样式属性仍以 `Set` / `Style` 为主，避免与样式系统双轨。

### D4 分发期销毁：延迟删除队列（建议）
见 §7。替代方案（禁止分发期销毁、断言报错）会把复杂度转嫁给开发者，不取。

### D5 上下文生命周期托管（weak token）：P2
`page` 销毁后 lambda 里 `this` 悬挂是 C++ UI 的经典坑。MVP 靠"处理器在元素上、页面通常同时销毁"降低概率；若实践反馈频繁，再引入 `Lifetime` 令牌（绑定元素存活性，自动短路）。

---

## 9. 与其它模块的接口

| 模块 | 依赖方向 | 内容 |
| --- | --- | --- |
| `Platform.Input` | 提供 | 归一化事件、IME、光标请求 |
| `UI.Invalidate` | 消费 | 处理器改状态后标脏；指针 hover 引发 `State` 变化 → 样式失效 |
| `UI.Style` | 消费 | 输入类 `State` 位（`Hover` / `Pressed` / `Focused`）由事件维护；`Disabled` 由属性推导；`Selected` / `Invalid` / `Open` 等语义位由业务或控件写入（[03-Style.md](./03-Style.md) §6.2） |
| `UI.Animation` | 双向 | transform 参与命中测试；事件触发动画（`Animate()`） |
| `UI.Widgets` | 消费 | 控件定义语义事件（`OnClick`、`OnTextChanged`…）与焦点行为 |
| `Platform.Threading` | 消费 | 处理器中发起后台任务，完成后回投 UI 线程（见 [07-Threading.md](./07-Threading.md)） |
| `Text` | 无直接依赖 | 文本编辑事件经 UI 转交（11-Text 细化） |

---

## 10. 分期

| 期 | 内容 |
| --- | --- |
| **P0** | 指针事件 + 命中测试（含 transform）、**冒泡 + 捕获双阶段** + `handled`、`Click` 合成、焦点 + Tab（M5.9 已落地）、具名绑定（`OnClick/OnKeyDown/OnWheel`…）、延迟删除 |
| **P1** | 指针捕获（`Element::SetCapture()`）、`PointerEnter/Leave` 差分（M5.8 已落地）、加速键表、语义事件全量、IME 组合串（Composition*） |
| **P2** | weak token 生命周期托管、触摸手势识别（长按/双指）、无障碍事件（与 ADR-017 联动） |

---

## 11. 待确认

1. D1–D5 是否按建议拍板（D3 同时结束 ADR-018 的链式 API 悬案）。
2. 语义事件首批清单（§3 表）是否增减。
3. `Click` 的合成规则：拖出阈值（建议 4 dip）内抬起算点击；双击间隔跟随系统 `GetDoubleClickTime()`。
4. ~~已解决~~：不按阶段分表，具名绑定统一用 `Phase` 参数声明阶段（见 §5.1）。
5. 触摸手势（长按/滑动）是否提前到 P1。
6. ~~已定~~：程序化设状态位用 `element->SetState(State::Selected, v)`；写入契约（相同值幂等、标脏帧末合并）与状态全集见 [03-Style.md](./03-Style.md) §6.2。
7. ~~已解决~~：`Element::Lifetime()` 返回 `dui::Lifetime`，配合 [07-Threading.md](./07-Threading.md) §4.3 的 `dui::PostUi(life, fn)` 使用（已落地）；协程里在 `co_await Foreground()` 之后自行 `if (!life)` 判断。
