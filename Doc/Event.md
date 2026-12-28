# DUI 事件系统使用指南（Event 开发者文档）

## 1. 事件总览

### 1.1 元素级绑定清单

所有绑定都是 `Element` 的成员方法，任何控件（`Panel` / `Text` / `TextBox` / `RichEditor` / `Image` …）都有：

| 绑定             | 事件对象       | 阶段        | 说明                                       |
| ---------------- | -------------- | ----------- | ------------------------------------------ |
| `OnClick`        | `PointerEvent` | 隧道 / 冒泡 | **合成**出来的语义事件（按下抬起同一元素） |
| `OnPointerEnter` | `PointerEvent` | 直达        | 悬停链差分驱动，不冒泡                     |
| `OnPointerLeave` | `PointerEvent` | 直达        | 同上                                       |
| `OnPointerMove`  | `PointerEvent` | 隧道 / 冒泡 |                                            |
| `OnPointerDown`  | `PointerEvent` | 隧道 / 冒泡 | **左/右/中键**都派发；按键看 `ev.button`   |
| `OnPointerUp`    | `PointerEvent` | 隧道 / 冒泡 | 同上                                       |
| `OnWheel`        | `WheelEvent`   | 隧道 / 冒泡 | 置 `handled` 可阻止滚动容器消费            |
| `OnDropFiles`    | `DropFilesEvent` | 隧道 / 冒泡 | 拖入文件；置 `handled` 表示接受            |
| `OnDragOverFiles`| `DragOverFilesEvent` | 隧道 / 冒泡 | 拖拽悬停；置 `handled` 表示可放            |
| `OnKeyDown`      | `KeyEvent`     | 隧道 / 冒泡 | 从**焦点元素**出发                         |
| `OnKeyUp`        | `KeyEvent`     | 隧道 / 冒泡 | 同上                                       |
| `OnChar`         | `KeyEvent`     | 隧道 / 冒泡 | 字符输入（IME 提交也走这里）               |
| `OnFocus`        | 无             | 直达        | 取得焦点，由 `SetFocus` 同步派发           |
| `OnBlur`         | 无             | 直达        | 失去焦点，同上                             |

**除 `OnPointerEnter` / `OnPointerLeave` / `OnFocus` / `OnBlur` 外，其余绑定都接受可选的 `Phase` 参数**（默认 `Phase::Bubble`）。

> **按下 / 抬起覆盖左键、右键与中键**。`PointerEvent::button` 标明是哪个键（`Left` / `Right` / `Middle`）。
>
> **只有左键会改框架状态**：右键与中键的按下**只派事件**，不会设置 `State::Pressed`、不会改焦点、不会取指针捕获 —— 按钮不会因右键 / 中键按下而亮起，右键也不会抢走输入焦点（焦点与按压态是左键语义）。

### 1.2 三种绑定形态

```cpp
// 1) lambda / std::function
btn->OnClick([](dui::PointerEvent& ev) { DoSomething(); });

// 2) 成员函数 + 上下文（最常用）
btn->OnClick(this, &MyPage::OnButtonClicked);

// 3) 自由函数（函数指针）
btn->OnClick(&OnButtonC);
```

要点：

- **签名统一为 `void (E&)`**；成员函数形态要求**精确匹配**（不能带 `const`、不能有额外参数）。
- 成员函数形态、lambda 形态与自由函数形态**写到同一个槽**：同一事件同一阶段重复绑定时**后绑覆盖先绑**（隧道槽与冒泡槽彼此独立）。
- 需要多个处理器时，自己在一个 lambda 里依次调用，或改用 §9.1 的全局事件总线。
- **所有绑定返回 `void`** —— 不能写成 `btn->OnClick(fn).Padding(8)` 那样链式。
- 派发时**只经过有绑定的元素**（无绑定直接跳过）。
- **不做防抖 / 节流**，高频事件（`OnPointerMove`）请自行限流。

### 1.3 事件对象

五个**扁平的**内建事件结构体（没有公共基类，也没有 `timestamp`）；另有独立的 `CustomEvent`（§9.1）：

```cpp
struct PointerEvent {
    dui::Element* source = nullptr;   // 当前收到事件的元素（处理器宿主）
    dui::Vec2     pos{};               // 命中元素所在空间的坐标（DIP）
    dui::PointerButton button = dui::PointerButton::None;   // None/Left/Right/Middle
    bool          handled = false;     // 置 true 终止后续派发
};

struct WheelEvent {
    dui::Element* source = nullptr;
    dui::Vec2     pos{};
    float         delta = 0.f;         // 格数（notch）：正 = 向上
    bool          horizontal = false;  // Shift + 滚轮 → true
    bool          handled = false;     // 置 true 还会阻止滚动容器消费
};

struct KeyEvent {
    dui::Element* source = nullptr;
    int           key = 0;             // VK_* 虚拟键码
    wchar_t       ch = 0;              // 字符（仅 OnChar 有效）
    bool          ctrl = false;
    bool          shift = false;
    bool          alt = false;
    bool          handled = false;
};

struct DropFilesEvent {
    dui::Element* source = nullptr;
    dui::Vec2     pos{};
    std::vector<dui::String> paths;    // 拖入的文件路径
    bool          handled = false;     // 置 true 表示消费
};

struct DragOverFilesEvent {
    dui::Element* source = nullptr;
    dui::Vec2     pos{};
    std::vector<dui::String> paths;
    bool          enter = false;       // true = DragEnter，false = DragOver
    bool          handled = false;     // 置 true → DROPEFFECT_COPY，否则 NONE
};
```

- `source` 是**当前收到事件的元素**，不是原始命中目标 —— 点击落在子元素上时，冒泡到祖先的处理器里 `source` 就是那个祖先。
- 拖放事件的 `paths` 与坐标口径见 [Window.md](./Window.md) §6.2。
- `PointerEvent` **没有** `buttons` / `modifiers` 掩码；`KeyEvent` 的修饰键是三个独立 `bool`。
- `Click` 复用 `PointerEvent`（`button` 恒为 `Left`，`pos` = 抬起处坐标）。

### 1.4 坐标空间

`ev.pos` 与**命中元素的 `Bounds()` 同空间**：

- 常规元素 → **客户区绝对坐标（DIP）**；
- 滚动容器内的元素 → **内容空间**（= 客户区 + 该容器及其祖先的滚动偏移）。

控件内部的取法：`局部坐标 = ev.pos − 自己的内容盒原点`（`ContentRectOf()` 给出的矩形原点）。

> 坑：`ev.pos` **不是**"相对父容器"的坐标 —— 它与该元素的 `Bounds()` 同空间（客户区绝对）；滚动容器内的元素则是内容空间（客户区 + 滚动偏移）。

---

## 2. 点击 `OnClick`

`Click` 不需要自己写"按下 + 抬起"判断，框架会**合成**：

- 按下与抬起**必须是同一个元素**；
- 抬起点相对按下点的 x / y 偏移**各 ≤ 4 DIP**（方形阈值，不是圆形半径）；
- `button` 恒为 `Left`，`pos` = 抬起处坐标；
- `Click` 走**双阶段**路由（可绑隧道也可绑冒泡），**不经过**控件内部的 `Handle*` 钩子。

两种情况**不会**合成 `Click`：

- 指针**捕获期间**抬起（框架认为这是拖拽，不是点击）；
- 按下落在**滚动条**上（走滑块拖拽，既不合成 `Click`，也不派发元素级按下 / 弹起）。

![示例 EV1-1：三种绑定形态](Event/EV1-1.png)

上图三个按钮分别用 lambda、成员函数 + 上下文、自由函数绑定 `OnClick` —— 签名一致，写法不同。注意**每个按钮只绑一种**：同一按钮重复绑会互相覆盖（§1.1）。

```cpp
dui::Panel* btnA = root->AddChild<dui::Panel>(buttonStyle);
btnA->AddChild<dui::Text>(L"A：lambda");
btnA->OnClick([this](dui::PointerEvent& ev) {
    LogLine(L"按钮 A：lambda 绑定收到 Click");
});

dui::Panel* btnB = root->AddChild<dui::Panel>(buttonStyle);
btnB->AddChild<dui::Text>(L"B：成员函数");
btnB->OnClick(this, &MyPage::OnButtonClicked);

dui::Panel* btnC = root->AddChild<dui::Panel>(buttonStyle);
btnC->AddChild<dui::Text>(L"C：自由函数");
btnC->OnClick(&OnButtonC);
```

> DUI 没有**带皮肤的**按钮控件：`dui::Button` 只是 `dui::Text` 的别名（可点击文本），按钮的内边距与背景要自己用样式写 —— 常见做法是 `Panel` + `OnClick`。需要外观变化时用状态变体：
>
> ```cpp
> dui::Style buttonStyle = dui::Style()
>     .Background(0xFFFFFFFF).CornerRadius(4.f)
>     .When(dui::State::Hover,   dui::Style().Background(0xFFEAF3FF))
>     .When(dui::State::Pressed, dui::Style().Background(0xFFD8E8FF));
> btn->SetStyle(buttonStyle);
> ```
>
> 按钮里的文字**不会自动垂直居中**：`Panel` 默认 `Column` + 顶部对齐，文字贴在内容盒顶部。要居中得显式写 `JustifyContent(dui::Justify::Center)`，并保证内容盒比文字行高够高：
>
> ```cpp
> dui::Style().Width(300.f).Height(48.f).Padding(10.f)
>            .JustifyContent(dui::Justify::Center);
> ```

---

## 3. 指针事件与状态位

### 3.1 五个指针事件绑定

| 事件                                | 路由     | 说明                                                                                                                   |
| ----------------------------------- | -------- | ---------------------------------------------------------------------------------------------------------------------- |
| `OnPointerEnter` / `OnPointerLeave` | **直达** | 按"悬停链"差分触发：旧链里不在新链的元素发 `leave`，新链里不在旧链的元素发 `enter`；**先发全部 leave，再发全部 enter** |
| `OnPointerMove` / `Down` / `Up`     | 双阶段   | 默认冒泡；`Phase::Tunnel` 则根先收到                                                                                   |

- **移到子元素上不算离开父元素**（父元素仍在两条链里）—— 这是 CSS 的直觉。
- 指针移出客户区 → 整条悬停链发 `leave`。

### 3.2 状态位由事件维护

框架在派发指针事件时同步维护状态位，样式只声明"状态成立时长什么样"：

| 状态位           | 何时置位                 | 作用域             |
| ---------------- | ------------------------ | ------------------ |
| `State::Hover`   | 指针在元素（含子元素）上 | **沿祖先链**生效   |
| `State::Pressed` | 按下置位、抬起清除       | **沿祖先链**生效   |
| `State::Focused` | 焦点变化                 | 只落在焦点元素自身 |

![示例 EV2-1：指针事件与状态位](Event/EV2-1.png)

上图：指针移入目标区 → `Hover` 变体生效（浅蓝底 + 蓝框）；按下 / 弹起各产生一条日志。

```cpp
target->OnPointerEnter([](dui::PointerEvent&) { /* 移入 */ });
target->OnPointerLeave([](dui::PointerEvent&) { /* 移出 */ });
target->OnPointerMove ([](dui::PointerEvent& ev) { /* ev.pos 是命中元素所在空间 */ });
target->OnPointerDown ([](dui::PointerEvent& ev) { /* ev.button */ });
target->OnPointerUp   ([](dui::PointerEvent&) { /*  */ });

target->SetStyle(dui::Style()
    .Background(0xFFFFFFFF)
    .When(dui::State::Hover,   dui::Style().Background(0xFFE8F2FF))
    .When(dui::State::Pressed, dui::Style().Background(0xFFC7DEFF)));
```

> 提示：`State::Hover` / `State::Pressed` 沿祖先链生效，所以"列表项 hover 时父容器也变样"是默认行为。

---

## 4. 路由：隧道与冒泡

### 4.1 派发顺序

```
[隧道]  根 ──▶ … ──▶ 命中元素      父容器「预判」：可以拦截
[冒泡]  命中元素 ◀── … ◀── 根      常规处理
         任一阶段置 ev.handled = true → 其后全部阶段都不再派发
```

- 可路由事件都有两个阶段；处理器用**末尾的 `Phase` 参数**声明所属阶段（默认冒泡）。
- 同一元素可以在两个阶段**各绑一个**处理器（槽互不覆盖）。
- 隧道阶段**不执行**控件内部的 `Handle*` 钩子（钩子只在冒泡阶段跑）。
- 冒泡阶段每个元素上**先跑控件钩子、再跑该元素的绑定**；钩子消费（返回 `true`）或 `ev.handled` 为真 → **停止向上冒泡**，但**同一元素上的绑定仍然会收到**（此时 `ev.handled` 已被置位）。
- **滚轮也有控件钩子 `HandleWheel`**（M5.74 新增）：`TextArea` 用它消费滚轮、滚自己的内容（`TextBox` / `TextArea` 内容溢出时）。钩子消费后滚轮**不再**交给祖先 `Scroller`；内容没溢出时不消费 → 滚轮照常滚祖先 `Scroller`。

![示例 EV3-1：隧道 / 冒泡与 handled](Event/EV3-1.png)

上图：先点一次内层按钮 → 顺序是「① 隧道：卡片 → ② 冒泡：内层按钮 → ③ 冒泡：卡片」；打开"父级隧道拦截"再点一次 → 隧道阶段就截断，内层与整个冒泡阶段都收不到。

```cpp
// 父容器：预判 —— 需要时直接拦掉
card->OnPointerDown([](dui::PointerEvent& ev) {
    if (ShouldBlock()) ev.handled = true;   // 内层与冒泡阶段都不再派发
}, dui::Phase::Tunnel);

// 常规处理：命中元素 → 根
card->OnPointerDown([](dui::PointerEvent& ev) { /* 冒泡 */ });
```

### 4.2 直达事件

`OnPointerEnter` / `OnPointerLeave` **不走路由、没有阶段**，只送到目标元素自己。

---

## 5. 焦点与键盘

### 5.1 焦点

```cpp
dui::FocusedElement();        // 当前焦点元素（nullptr = 无焦点）
dui::IsFocused(element);      // 是否为焦点
dui::SetFocus(element);       // 设置焦点（会置 / 清 State::Focused）
element->Focus();              // 同上
element->Blur();               // 主动放弃焦点
element->HasFocus();           // 注意：元素上没有 IsFocused()，只有 HasFocus()
```

- 焦点**唯一**，挂在元素上；换焦点时旧元素清 `State::Focused`、新元素置位 → **状态变体自动生效**。
- **可聚焦**：默认否，需要显式 `SetFocusable(true)`（`TextBox` / `TextArea` / `RichEditor` 构造即置真）。
- **点击取得焦点**：按下时沿命中元素的祖先链找**最近的可聚焦元素**并 `SetFocus`。
- **点空白处 = 失焦**：按下时**没命中可聚焦元素**（点窗口空白、点普通标签/面板）→ **清焦点**（浏览器语义）。编辑框的选区随之消失、光标停闪。
- **Tab 链**：树序（深度优先）收集可聚焦元素，按 `tabIndex` 排序 ——
  `> 0` 组（数值升序）→ `0` 组（文档序）→ `< 0` 组（数值升序）；`Shift+Tab` 反向，到头循环。
- **可聚焦 ≠ 进 Tab 链**：Tab 链成员还要求 `Element::Tabbable()`（默认 true）。可聚焦但不入链的元素（CSS `tabindex=-1` 语义）仍能取得焦点、收键盘事件，但 `Tab` 键不经过它。
- 窗口**失活**（切到别的应用）→ 清焦点；**最小化除外**（保留焦点）；系统对话框弹出期间也不清。

### 5.2 键盘事件

键盘事件从**当前焦点元素**出发，同样是隧道 + 冒泡：

- `ev.key` = **VK\_\* 虚拟键码**（`VK_RETURN` / `VK_LEFT` / `VK_TAB` …）；
- `ev.ch` = UTF-16 字符（**只有 `OnChar` 有值**；IME 提交也走 `OnChar`）；
- `ev.ctrl` / `ev.shift` / `ev.alt` = 三个独立 `bool`。

![示例 EV4-1：焦点与键盘](Event/EV4-1.png)

上图：点输入框取得焦点 → 输入 `DUI`（三条 `Char`）→ 按左箭头（`KeyDown key=37`，**控件消费** → `handled = 1`）→ 按 `Tab`（`KeyDown key=9`，**控件不消费** → `handled = 0`，框架把焦点移到下一个可聚焦元素）。

```cpp
dui::TextBox* box = ...;
box->OnKeyDown([](dui::KeyEvent& ev) {
    if (ev.key == VK_ESCAPE) ev.handled = true;   // 终止后续派发
});
box->OnChar([](dui::KeyEvent& ev) {
    // ev.ch 是字符；控件已消费（ev.handled = true），但同元素的绑定仍会收到
});
```

要点：

- **控件行为与外部绑定并存**：`TextBox` 的编辑逻辑走 `HandleKeyDown/HandleChar` 钩子，钩子**先于**同元素的绑定执行；钩子消费后事件不再向上冒泡，但**绑定仍会收到**。
- **没有焦点元素时，键盘事件被丢弃**；但 `Tab` 是例外 —— 框架的默认处理在"未被消费"时生效，即使当前没有焦点，`Tab` 也会把焦点移到第一个可聚焦元素。
- `Tab` 键输入框**不消费** → 框架移动焦点（不会往文本里插制表符）。

### 5.3 文本选择（`user-select`）

`dui::Text` 默认**不允许选择文本**（与浏览器一致）。样式打开后才可选择：

```cpp
auto* label = new dui::Text(L"按住鼠标拖过这段文字即可选中");
label->SetStyle(dui::Style().UserSelect(true));
```

打开后：

| 操作         | 行为                                                       |
| ------------ | ---------------------------------------------------------- |
| 按住拖动     | 选区随鼠标扩展；拖出文本框仍能继续扩选（元素持有指针捕获） |
| 双击         | 选词（中文逐字、英文按单词）                               |
| 三击         | 选段（整行）                                               |
| `Ctrl+C`     | 复制选中文本到系统剪贴板                                   |
| `Ctrl+A`     | 全选                                                       |
| `←` `→`      | 移动光标；`Shift` 扩展选区；`Ctrl+←/→` 按词移动            |
| `Home` `End` | 行首 / 行尾（`Shift` 扩展选区）                            |

要点：

- **选中的文本会取得焦点**（才能收 `Ctrl+C` 等键盘事件），但**不进 Tab 链**。
- 焦点离开（点别处 / 切到别的控件）时选区清空，与浏览器一致。
- 选区底色取样式 `selectionColor`（默认半透明蓝），画在文字之下。
- 查询与控制：`Selectable()` / `SelectionStart()` / `SelectionEnd()` / `HasSelection()` / `SelectedText()` / `SelectAll()` / `Deselect()`。

---

## 6. 滚轮与滚动容器

滚轮的顺序：**先派发元素级 `Wheel`；没有人 `handled` 时，才由滚动容器消费**。

- `ev.delta` 单位是**格（notch）**，正 = 向上；`ev.horizontal` 由 **Shift** 判定。
- 消费规则：沿命中元素的祖先链找**最近的、该轴还能滚**的 `Scroller`；每格滚动 **48 DIP**。
- 内层滚不动时滚轮会冒泡给外层。
- 元素级 `Wheel` 置 `ev.handled = true` → **滚动容器不再消费**（适合做"横向滚轮映射""滚轮缩放"等自定义行为）。

![示例 EV5-1：滚轮与滚动容器](Event/EV5-1.png)

上图：左侧的元素收到滚轮但**不** `handled` → 事件继续冒泡 → `Scroller` 消费 → 列表滚动了；右侧的元素 `handled = true` → `Scroller` 不再消费 → 列表没动。

```cpp
scroller->OnWheel([](dui::WheelEvent& ev) {
    if (ev.horizontal) { /* 自定义横向行为 */ ev.handled = true; }
    // 不设置 handled → 事件继续冒泡，最后由 Scroller 消费
});
```

> 滚动条**滑块拖拽**由框架接管（按下 → 拖动 → 抬起），这条路径**不派发**元素级按下 / 弹起，也不合成 `Click`。

---

## 7. 指针捕获与拖拽

框架**不会自动**为按下的元素设置捕获 —— 需要拖拽就自己调：

```cpp
void Element::SetCapture();     // 设为捕获目标（窗口级唯一）
void Element::ReleaseCapture();
bool  Element::HasCapture() const;
```

捕获期间：

- `Move` / `Up` **不再做命中测试**，直接送到捕获者（仍从它开始冒泡）；
- 坐标换算到捕获者所在空间；
- **抬起后框架自动释放**；元素销毁、窗口失活也会释放。

典型拖拽：

```cpp
slider->OnPointerDown([this, slider](dui::PointerEvent& ev) {
    dragging_ = true;
    grabDx_ = ev.pos.x - slider->Bounds().x;   // 指针相对滑块左边的偏移
    slider->SetCapture();                       // 之后 Move / Up 直达滑块
});

slider->OnPointerMove([this, slider](dui::PointerEvent& ev) {
    if (!dragging_) return;
    slider->Set(dui::Prop::Left, ev.pos.x - grabDx_);   // 相对定位只认 Left / Top
});

slider->OnPointerUp([this, slider](dui::PointerEvent&) {
    dragging_ = false;
    slider->ReleaseCapture();                  // 框架也会在抬起后自动释放
});
```

![示例 EV6-1：指针捕获与拖拽](Event/EV6-1.png)

上图：滑块按下后捕获指针，即使指针移出滑块（乃至移出轨道），`Move` 依然送达滑块，位置一路跟到 `Left = 530 DIP`。

> 滑块的位移用 `Set(dui::Prop::Left, v)` —— 这是**运行时覆盖**（`Element::Set`），静态外观仍写在 `Style` 里。相对定位（`Position::Relative`）**只认 `Left` / `Top`**。

---

## 8. 控件语义事件与窗口钩子

元素级绑定之外，还有各自的"语义事件"：

| 对象                   | API                                                                          | 说明                                                                                     |
| ---------------------- | ---------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| `TextBox` / `TextArea` | `OnTextChanged(std::function<void(const String&)>)`                          | 文本变化（输入 / 退格 / 删除 / 剪切 / 粘贴 / 撤销 / 重做都会触发；密码模式也传**明文**） |
| `TextBox` / `TextArea` | `OnSubmit(std::function<void()>)`                                            | 单行回车提交（多行回车是插入换行）                                                       |
| `dui::Menu`            | `Add(text, cb)` / `AddCheck(text, checked, cb)` / `AddSubMenu` / `Separator` | 菜单项回调；**框架不自动挂钩右键**，何时弹由业务决定                                     |
| `dui::Window`          | `OnCreate` / `OnDpiChanged` / `OnClosing` / `OnNcHitTest` / `OnStateChanged` | 窗口级虚钩子（非元素级绑定）                                                             |
| 动画                   | `AnimationHandle::OnFinished(std::function<void()>)`                         | 动画结束回调                                                                             |

```cpp
// 菜单：右键抬起时自己弹
panel->OnPointerUp([this](dui::PointerEvent& ev) {
    if (ev.button != dui::PointerButton::Right) return;
    dui::Menu menu;
    menu.Add(L"复制", [this] { Copy(); });
    menu.AddCheck(L"只读", false, [this](bool on) { SetReadOnly(on); });
    this->ShowMenu(menu, ev.pos);
});
```

> `RichEditor` **没有**内容变更事件（只能靠继承来的元素级绑定自行桥接，或在业务侧轮询文档）。

---

## 9. 组件间通信与自定义事件

两个自定义组件之间通信有两类做法：**全局事件总线**（`dui::On<T>` / `dui::Emit`，见 §9.1）适合"广播 / 通知 / 跨窗口跨组件解耦"；**直接通信**（持有指针或回调注入）适合固定关系的点对点调用，见 §9.2 起。

### 9.1 全局自定义事件 ★

框架自带进程级事件总线：`dui::Emit(type, value)` 任意逻辑 / 任意线程发射，`Element::On<T>` 或 `dui::On<T>` 按事件名监听，负载用 `std::any` 承载。没有元素树路由（无 `target` / 冒泡 / 阶段），任意监听器都能收到。

```cpp
// 发射方：任意逻辑、任意线程，一行
dui::Emit(L"user-login", UserInfo{L"张三", 3});
dui::Emit(L"score", 100);

// 使用方：元素注册（自动绑定 Lifetime，销毁即失效）
class UserPanel : public dui::Panel {
protected:
    void OnCreate() override {
        label_ = Root()->AddChild<dui::Text>(/* ... */);
        On<UserInfo>(L"user-login", [this](const UserInfo& u) {
            label_->SetText(u.name);
        });
    }
private:
    dui::Text* label_ = nullptr;
};

// 非元素逻辑注册：返回 id，必要时 dui::OffCustomListener(id) 解绑
uint64_t id = dui::On<int>(L"score", [](int n) { /* ... */ });
```

**事件对象 `CustomEvent`**（`Core/EventBus.h`）：只有 `type`（事件名）与 `detail`（`std::any` 负载），`Get<T>()` 取强类型负载（类型不符返回 `nullptr`，监听器静默跳过，不抛异常）。

**API 约定**：

| API | 说明 |
| --- | --- |
| `element->On<T>(type, fn)` | 元素注册，`fn` 签名 `void(const T&)`；自动绑 Lifetime，元素销毁失效，通常无需解绑 |
| `element->On<T>(type, ctx, &Ctx::fn)` | 成员函数形式 |
| `dui::On<T>(type, fn)` | 非元素注册，返回 `uint64_t` id |
| `dui::OffCustomListener(id)` | 按 id 解绑（仅非元素注册需要） |
| `dui::Emit(type, value)` | 任意线程发射；监听器在下轮 UI 消息循环按注册顺序执行 |

- **异步派发**：`Emit` 把事件回投 UI 线程（`Dispatcher::Ui()->Post`），下一轮 `Drain` 执行；无窗口阶段的后台发射同样有效。
- **负载类型**：发射的值类型须与监听的 `T` 一致；不一致时该监听器跳过。负载按值拷贝进事件，发射后修改原对象不影响已排队事件。
- **事件名约定**：建议 `L"域:动作"`（如 `L"user:login"`）避免模块间撞名。

下面的直接通信手段在**点对点、关系固定**时依然更简单，按需选用：

### 9.2 直接持有指针（最常用）

建组件时把对方指针存成成员，在事件处理器里直接调用。`Samples/Event` 的日志面板就是这么做的：

```cpp
class MyPage : public dui::Window {
    dui::Text* log_ = nullptr;
    void OnCreate() override {
        log_ = Root()->AddChild<dui::Text>(/* ... */);
        auto* btn = Root()->AddChild<dui::Panel>(/* ... */);
        btn->OnClick([this](dui::PointerEvent&) {
            log_->SetText(L"按钮被点了");   // 组件 A → 组件 B
        });
    }
};
```

适合父子 / 同窗内的固定关系；指针生命周期自负（存成窗口成员最简单）。

### 9.3 `std::function` 回调注入（可复用控件推荐）

控件暴露一个回调槽，外部决定接到谁身上 —— 框架自己的 `TextBox::OnTextChanged` / `OnSubmit`、`AnimationHandle::OnFinished` 就是这个形态。`Samples/CustomCtrl` 的滑块：

```cpp
class Slider : public dui::Panel {
public:
    void OnChanged(std::function<void(float)> f) { onChanged_ = std::move(f); }
    // 内部值变化时：onChanged_(value_);
private:
    std::function<void(float)> onChanged_;
};

slider->OnChanged([label](float v) { label->SetText(std::to_wstring(v)); });
```

**单槽赋值语义**：同一事件后绑覆盖先绑；没有多订阅者，也没有解绑 API（元素销毁时处理器一并析构）。与 `Element::OnXxx` 的规则一致。

### 9.4 冒泡 + `handled`（祖先监听子孙）

祖先能在隧道 / 冒泡阶段收到子孙的内建事件并拦截（见 §4），适合"父容器统一管理子项交互"：

```cpp
card->OnPointerDown([](dui::PointerEvent& ev) {
    ev.handled = true;   // 子孙后续的冒泡阶段不再收到
}, dui::Phase::Tunnel);
```

注意 `ev.source` 是**当前收到事件的元素**（冒泡到祖先时就是祖先），不是原始命中项。要区分具体哪个子项，用 §9.2 / §9.3 显式传。

### 9.5 手工遍历元素树

框架**没有** `FindByName` / `FindById` / `GetElementById`，`Element` 也没有 `Name` / `Id` 字段。只有 `Root()`、`Element::Parent()` / `Children()`；跨组件定位要自己按业务标记递归找。组件之间大量互找时，更简单的做法是在建窗时把指针存成成员（§9.2）。

### 9.6 跨线程回投（`PostUi`）

后台线程不能直接碰 UI。取目标元素的 `Lifetime` 令牌（**必须在 UI 线程取**），用 `PostUi` 回投；令牌失效后回调自动丢弃：

```cpp
auto life = target->Lifetime();          // UI 线程
dui::PostUi(life, [target] { target->SetText(L"后台任务完成"); });
```

无令牌的裸投是 `dui::Dispatcher::Ui()->Post(fn)`，自行保证执行时元素仍存活。详见 [Async.md](./Async.md)。

### 9.7 跨线程派发

`dui::Emit` **任意线程可直接调用**——它内部回投 UI 线程，监听器在下轮 `Drain` 执行，无需自己 `PostUi` 或带 `Lifetime` 令牌：

```cpp
// 后台线程
dui::Emit(L"job-done", result);
```

元素销毁后其监听器自动失效（注册时绑定了 Lifetime），不会悬空。详见 [Async.md](./Async.md)。

---

## 10. 已知限制与不支持项

1. **无双击事件**：只有 `OnClick`；`Text` 的双击选词 / 三击选段与 `TextBox` 的双击选词 / 三击选行都是控件**内部**行为，不对外派发双击事件。右键有独立的按下 / 抬起事件（按 `ev.button` 区分）。
2. **无 `PointerCancel`、无触摸 / 触控笔**：平台层转发左键 / 右键 / 中键的按下与抬起。
3. **无 IME 组合串事件**与组合串内联预览；IME 提交经 `WM_IME_CHAR` 走 `OnChar`。
4. **无加速键 / 快捷键表**：键盘事件只冒泡到根，框架不做匹配。
5. **焦点事件绑定**：`OnFocus` / `OnBlur` 可绑（无事件对象、无阶段、直达本元素，由 `SetFocus` 同步派发），与 `protected` 虚钩子 `OnFocusChanged(bool)` 并存（钩子先执行）；也可用 `State::Focused` 状态变体感知。
6. **无 `Loaded` / `Unloaded` 生命周期事件**。
7. **分发中销毁元素不安全**：没有延迟删除队列；处理器里不要销毁自己或祖先（要删就延后到下一轮）。
8. **处理器上下文是裸指针**，生命周期自负 —— 没有 weak token / `Lifetime` 托管。
9. **绑定不能链式**（返回 `void`）；同一元素同一阶段的同一事件重复绑定 → 后者覆盖前者。
10. **无防抖 / 节流**：`OnPointerMove` 之类高频事件需自行限流。
11. **内建事件对象不可扩展**：五个扁平结构体（`PointerEvent` / `WheelEvent` / `KeyEvent` / `DropFilesEvent` / `DragOverFilesEvent`），没有基类、没有 `timestamp`、没有 `buttons` / `modifiers` 掩码；要自定义负载用 `CustomEvent`（§9.1）。
12. **`Enter` / `Leave` 的 `pos` 是新命中元素的坐标**（`leave` 也用新坐标）。
13. **`Scroller` 提供偏移变化回调 `OnScrollChanged`**：`std::function<void(Scroller* sender, Vec2 oldOffset, Vec2 newOffset)>`，仅在 `SetScrollOffset` 实际改变并 clamp 后触发（滚轮、滚动条拖拽都走同一入口），重复绑定覆盖前者；没有“滚动结束”事件。`RichEditor` 也没有内容变更事件。
14. **指针形态（`cursor`）不是事件**：由命中链就近者胜决定，不走事件系统。
15. **全局事件是异步广播**：`Emit` 在下轮 UI 消息循环执行，不提供同步返回 / 结果回收；需要点对点同步调用请用直接通信（§9.2 起）。负载类型须与监听 `T` 一致，不一致静默跳过。
