// ============================================================================
//  DUI/UI/Element.h — 元素树节点：树结构、状态位、本地覆盖、点击绑定
//  （实现拆在 UI/Element.cpp；布局/解析/事件实现分别在
//   Layout.cpp / StyleResolve.cpp / Event.cpp，经 friend 访问私有状态）
// ============================================================================

#pragma once

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "Core/Threading.h"
#include "Core/EventBus.h"
#include "UI/Animation.h"
#include "UI/Style.h"

namespace dui {

namespace graphics {
// Graphics 层前向声明（公共头不含 windows.h / d3d11.h）
class Painter;
}

class Window;   // App 层；Element 只存裸指针，不反向 include

// 元素类别（收集时区分文本/容器/滚动容器/图像；/GR- 下不用 RTTI，用虚函数判定）
enum class Kind : uint8_t { Node, Text, Scroller, Image };

// ---------------------------------------------------------------------------
// 事件（06-Events §3）：可路由事件走隧道（根 → 命中）+ 冒泡（命中 → 根）。
// Phase 只用于可路由事件；Enter/Leave 是直达事件，没有阶段。
// ---------------------------------------------------------------------------
enum class Phase : uint8_t { Bubble, Tunnel };

// 指针事件：移入/移出/移动/按下/弹起，以及合成的点击（坐标为客户区绝对 DIP）
// Click 与指针事件共用同一事件对象（06-Events §4.3）：Click 时 button = Left、
// pos = 抬起处坐标；控件内部 Handle* 钩子不参与 Click 派发。
struct PointerEvent {
    Element* source = nullptr;   // 处理器宿主元素（冒泡中当前收到事件的元素）
    Vec2     pos{};               // 客户区绝对坐标（DIP）
    // 触发事件的按键（按下/弹起有效；移动/移入/移出为 None）
    PointerButton button = PointerButton::None;
    bool     handled = false;     // 置 true 终止冒泡（移入/移出不冒泡，该字段无意义）
};

// 滚轮事件（delta 为格数：+ 向上 / − 向下，Windows 约定；Shift + 滚轮 → horizontal）
struct WheelEvent {
    Element* source = nullptr;
    Vec2     pos{};
    float    delta = 0.f;
    bool     horizontal = false;
    bool     handled = false;     // 置 true 终止冒泡并阻止滚动容器消费
};

// 键盘事件：key = 虚拟键码（VK_*）；ch 仅 OnChar 有效（可含控制字符）
struct KeyEvent {
    Element* source = nullptr;
    int      key = 0;              // VK_* 虚拟键码
    wchar_t  ch = 0;               // 字符（OnChar）
    bool     ctrl = false;
    bool     shift = false;
    bool     alt = false;
    bool     handled = false;      // 置 true 终止冒泡
};

// 拖放文件事件（M5.84）：把文件从资源管理器拖到窗口上释放时产生。
// pos = 客户区绝对 DIP（释放点）；paths = 文件完整路径列表；handled 终止冒泡。
struct DropFilesEvent {
    Element* source = nullptr;
    Vec2     pos{};
    std::vector<String> paths;
    bool     handled = false;
};

// 拖拽悬停事件（M5.85）：OLE DragOver 阶段产生，鼠标未释放、在窗口上移动时
// 持续派发。控件据此显示"文件将插入何处"的预览（如 RichEditor 插入光标）。
// pos = 命中元素局部 DIP；paths = 拖拽的文件路径；enter = 是否刚进入；
// handled 终止冒泡（置 true 会让外层知道已被消费，用于返回 DROPEFFECT_COPY）。
struct DragOverFilesEvent {
    Element* source = nullptr;
    Vec2     pos{};
    std::vector<String> paths;
    bool     enter = false;
    bool     handled = false;
};

// ---------------------------------------------------------------------------
// 焦点服务（UI/Focus.h；焦点唯一，挂在元素上 —— 06-Events §6）
// ---------------------------------------------------------------------------
class Element;

// 当前焦点元素（无焦点 = nullptr）
Element* FocusedElement() noexcept;
// e 是否为当前焦点元素
bool IsFocused(const Element* e) noexcept;
// 设置焦点：旧元素清 State::Focused，新元素置 State::Focused；e 为 nullptr 则清焦点
void SetFocus(Element* e);

// ---- 指针捕获（06-Events §5）----------------------------------------------
// 窗口级唯一目标，Element::SetCapture() / ReleaseCapture() 的服务入口。
// 捕获期间 Move/Up 直达该元素（仍从其开始冒泡），抬起自动释放。
void SetCaptureElement(Element* e) noexcept;
Element* CapturedElement() noexcept;
void ClearCaptureIf(Element* e) noexcept;

// ---------------------------------------------------------------------------
// Element：树节点 + 状态位 + 本地覆盖
// ---------------------------------------------------------------------------
class Element {
public:
    Element() = default;
    virtual ~Element();

    Element(const Element&) = delete;
    Element& operator=(const Element&) = delete;

    // 静态外观：内容寻址共享持有。相同内容的 Style 在全局表中只存一份，
    // 多个元素共享同一 shared_ptr；最后一个使用者释放后自动回收（18-StyleSharing）。
    // 链式临时 `dui::Style().Gap(20.f)` 直传安全（会被冻结成共享实例）。
    // 派生链基样式由 Derive 经 Intern 共享持有、自动保活；仅字体族指针仍指向外部（03-Style §2）。
    void SetStyle(const Style& s) {
        style_ = SharedStyleInterner().Intern(s);
        MarkDirty(kFlagLayout | kFlagPaint);
    }
    const Style* StylePtr() const noexcept { return style_.get(); }

    // 运行时动态值（当前帧）；静态外观不要走这里（03-Style §6.1）。
    // 标量 / 枚举 / 颜色写 f·u 槽；Thickness 写 f + extra 三边；CornerRadii 写
    // f + extra 三角（四角圆角）；字体族写零拷贝指针。
    // 整体替换同 Prop 的 StyleValue，避免 Thickness / family 的旧槽残留。
    template <class V>
    void Set(Prop p, V v) {
        StyleValue nv;
        nv.prop = p;
        if constexpr (std::is_enum_v<V> || std::is_integral_v<V>) {
            nv.u = static_cast<uint32_t>(v);
        } else if constexpr (std::is_floating_point_v<V>) {
            nv.f = static_cast<float>(v);
            // 四边厚度 / 四角圆角：标量按"全部同值"展开
            if (IsThicknessProp(p) || IsCornerRadiusProp(p))
                nv.extra[0] = nv.extra[1] = nv.extra[2] = nv.f;
        } else if constexpr (std::is_same_v<V, dui::Thickness>) {
            nv.f = v.left;
            nv.extra[0] = v.top;
            nv.extra[1] = v.right;
            nv.extra[2] = v.bottom;
        } else if constexpr (std::is_same_v<V, dui::CornerRadii>) {
            nv.f = v.tl;
            nv.extra[0] = v.tr;
            nv.extra[1] = v.br;
            nv.extra[2] = v.bl;
        } else if constexpr (std::is_convertible_v<V, const wchar_t*>) {
            nv.family = v;   // 零拷贝：指针须存活到覆盖被替换（建议字面量）
        } else {
            static_assert(!sizeof(V), "dui::Element::Set: unsupported value type");
        }
        SetOverride(nv);
    }

    // 清除 Set() 写入的本地覆盖，让静态样式/继承值重新生效（如动态光标）。
    void ClearOverride(Prop p);

    // 命令式属性动画（05-Animation）：启动一条补间，返回可取消的句柄。
    // 起点 = 当前显示值（含正在进行的动画值）；同 (元素, 属性) 新动画替换旧动画。
    // 动画值写入级联第 1 层，不改动 Set() 的本地覆盖。
    // 值类型：float（标量）/ Color（ARGB 四通道）/ Thickness（四边）/ CornerRadii（四角）；
    // 后两者按四通道分别插值，共用同一条时间轴与缓动。
    template <class T>
    AnimationHandle Animate(AnimProp<T> prop, std::type_identity_t<T> target,
                            AnimConfig cfg) {
        static_assert(std::is_same_v<T, float> || std::is_same_v<T, dui::Color> ||
                          std::is_same_v<T, dui::Thickness> || std::is_same_v<T, dui::CornerRadii>,
                      "dui::Element::Animate: only float / Color / Thickness / CornerRadii "
                      "properties are animatable");
        StyleValue to;
        to.prop = prop.prop;
        AnimKind kind = AnimKind::Scalar;
        if constexpr (std::is_same_v<T, dui::Color>) {
            to.u = target;
            kind = AnimKind::Color;
        } else if constexpr (std::is_same_v<T, dui::Thickness>) {
            // Thickness 四边：f = left，extra = top/right/bottom（与 Style::Padding 同口径）
            to.f = target.left;
            to.extra[0] = target.top;
            to.extra[1] = target.right;
            to.extra[2] = target.bottom;
            kind = AnimKind::Quad;
        } else if constexpr (std::is_same_v<T, dui::CornerRadii>) {
            // 四角：f = 左上，extra = 右上/右下/左下（与 Style::CornerRadius 同口径）
            to.f = target.tl;
            to.extra[0] = target.tr;
            to.extra[1] = target.br;
            to.extra[2] = target.bl;
            kind = AnimKind::Quad;
        } else {
            to.f = target;
        }
        return StartAnimation(prop.prop, kind, to, cfg);
    }

    // 状态变体定义在 Style 方案上（Style::When），随方案共享；元素只持有状态位。

    // 状态位：相同值幂等（03-Style §6.2）；标脏按该状态变体的属性标志取并集
    // virtual：自绘外观的控件（Scroller 的滑块配色随悬停变）需在状态变化时刷新
    virtual void SetState(State s, bool on);
    bool HasState(State s) const noexcept { return (states_ & static_cast<uint32_t>(s)) != 0; }

    // 生命周期令牌（06-Events D7）：M2 起在延迟删除时置 false
    // 注：返回类型写全限定 —— 方法名 Lifetime 遮蔽同名类型
    dui::Lifetime Lifetime() const noexcept { return lifetime_; }

    // 点击绑定（06-Events §4.1）：默认冒泡；Phase::Tunnel 时在隧道阶段先收到。
    // 事件对象与指针事件统一为 PointerEvent（button 恒为 Left，pos = 抬起处）。
    template <class Ctx>
    void OnClick(Ctx* ctx, void (Ctx::*fn)(PointerEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelClick : h.click, ctx, fn);
    }
    void OnClick(std::function<void(PointerEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelClick : h.click) = std::move(fn);
    }

    // 焦点事件（06-Events §6）：取得焦点 / 失去焦点，由 SetFocus 同步派发。
    // 无事件对象、无阶段；与 OnFocusChanged 虚钩子并存（钩子先于本绑定执行）。
    template <class Ctx>
    void OnFocus(Ctx* ctx, void (Ctx::*fn)()) {
        MutableHandlers().focus = [ctx, fn] { (ctx->*fn)(); };
    }
    void OnFocus(std::function<void()> fn) { MutableHandlers().focus = std::move(fn); }
    template <class Ctx>
    void OnBlur(Ctx* ctx, void (Ctx::*fn)()) {
        MutableHandlers().blur = [ctx, fn] { (ctx->*fn)(); };
    }
    void OnBlur(std::function<void()> fn) { MutableHandlers().blur = std::move(fn); }

    // ------------------------------------------------------------------
    // 指针事件绑定（与 OnClick 同构：成员函数 + 上下文 / std::function）
    //   OnPointerEnter / OnPointerLeave —— 直达事件：命中链差分驱动，无阶段。
    //   OnPointerMove / Down / Up / OnWheel —— 双阶段：Phase::Tunnel 时根先收到，
    //     默认 Phase::Bubble 从命中元素向上；任一阶段置 handled 终止其余派发。
    //   OnWheel 置 ev.handled 还能阻止滚动容器消费该次滚轮。
    // 不做防抖/节流（由开发者自行处理）。
    // ------------------------------------------------------------------
    template <class Ctx>
    void OnPointerEnter(Ctx* ctx, void (Ctx::*fn)(PointerEvent&)) {
        BindMember(MutableHandlers().enter, ctx, fn);
    }
    void OnPointerEnter(std::function<void(PointerEvent&)> fn) { MutableHandlers().enter = std::move(fn); }

    template <class Ctx>
    void OnPointerLeave(Ctx* ctx, void (Ctx::*fn)(PointerEvent&)) {
        BindMember(MutableHandlers().leave, ctx, fn);
    }
    void OnPointerLeave(std::function<void(PointerEvent&)> fn) { MutableHandlers().leave = std::move(fn); }

    template <class Ctx>
    void OnPointerMove(Ctx* ctx, void (Ctx::*fn)(PointerEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelMove : h.move, ctx, fn);
    }
    void OnPointerMove(std::function<void(PointerEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelMove : h.move) = std::move(fn);
    }

    template <class Ctx>
    void OnPointerDown(Ctx* ctx, void (Ctx::*fn)(PointerEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelDown : h.down, ctx, fn);
    }
    void OnPointerDown(std::function<void(PointerEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelDown : h.down) = std::move(fn);
    }

    template <class Ctx>
    void OnPointerUp(Ctx* ctx, void (Ctx::*fn)(PointerEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelUp : h.up, ctx, fn);
    }
    void OnPointerUp(std::function<void(PointerEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelUp : h.up) = std::move(fn);
    }

    template <class Ctx>
    void OnWheel(Ctx* ctx, void (Ctx::*fn)(WheelEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelWheel : h.wheel, ctx, fn);
    }
    void OnWheel(std::function<void(WheelEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelWheel : h.wheel) = std::move(fn);
    }

    // 拖放文件（M5.84）：从命中元素冒泡；handled 终止。与 OnWheel 同构。
    template <class Ctx>
    void OnDropFiles(Ctx* ctx, void (Ctx::*fn)(DropFilesEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelDropFiles : h.dropFiles, ctx, fn);
    }
    void OnDropFiles(std::function<void(DropFilesEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelDropFiles : h.dropFiles) = std::move(fn);
    }

    // 拖拽悬停（M5.85）：从命中元素冒泡；handled 表示接受（光标变 COPY）。
    template <class Ctx>
    void OnDragOverFiles(Ctx* ctx, void (Ctx::*fn)(DragOverFilesEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelDragOverFiles : h.dragOverFiles, ctx, fn);
    }
    void OnDragOverFiles(std::function<void(DragOverFilesEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelDragOverFiles : h.dragOverFiles) = std::move(fn);
    }

    // ------------------------------------------------------------------
    // 键盘事件绑定（与 OnClick 同构：成员函数 + 上下文 / std::function）
    //   路由：从焦点元素出发，双阶段（隧道 根 → 焦点，冒泡 焦点 → 根）。
    //   OnKeyDown / OnKeyUp / OnChar 均支持 Phase 参数（默认 Phase::Bubble）。
    //   OnKeyDown / OnKeyUp：ev.key = VK_* 虚拟键码，ev.ctrl/shift/alt = 修饰键；
    //   OnChar：ev.ch = 字符（UTF-16，IME 提交亦走此路）。
    //   处理器置 ev.handled 可终止后续阶段。
    // ------------------------------------------------------------------
    template <class Ctx>
    void OnKeyDown(Ctx* ctx, void (Ctx::*fn)(KeyEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelKeyDown : h.keyDown, ctx, fn);
    }
    void OnKeyDown(std::function<void(KeyEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelKeyDown : h.keyDown) = std::move(fn);
    }

    template <class Ctx>
    void OnKeyUp(Ctx* ctx, void (Ctx::*fn)(KeyEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelKeyUp : h.keyUp, ctx, fn);
    }
    void OnKeyUp(std::function<void(KeyEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelKeyUp : h.keyUp) = std::move(fn);
    }

    template <class Ctx>
    void OnChar(Ctx* ctx, void (Ctx::*fn)(KeyEvent&), Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        BindMember(phase == Phase::Tunnel ? h.tunnelChar : h.ch, ctx, fn);
    }
    void OnChar(std::function<void(KeyEvent&)> fn, Phase phase = Phase::Bubble) {
        Handlers& h = MutableHandlers();
        (phase == Phase::Tunnel ? h.tunnelChar : h.ch) = std::move(fn);
    }

    // ------------------------------------------------------------------
    // 全局自定义事件（Core/EventBus.h）：元素注册会自动绑定自身 Lifetime，
    // 销毁后监听器失效；任意逻辑用 dui::Emit(type, value) 发射（任意线程）。
    //   On<T>(type, fn)                fn 签名 void(const T&)
    //   On<T>(type, ctx, &Ctx::fn)     成员函数形式
    // 返回监听 id，可用 dui::OffCustomListener(id) 提前解绑（通常不必）。
    // ------------------------------------------------------------------
    template <class T, class Fn>
    uint64_t On(const String& type, Fn&& fn) {
        return dui::On<T>(type, std::forward<Fn>(fn), lifetime_);
    }
    template <class T, class Ctx>
    uint64_t On(const String& type, Ctx* ctx, void (Ctx::*fn)(const T&)) {
        return dui::On<T>(type, ctx, fn, lifetime_);
    }

    // 指针/点击/滚轮/键盘处理器集合：按需分配 —— 未绑定任何事件的元素不占这部分内存。
    // tunnel* 为隧道阶段专用槽，与冒泡槽互不覆盖（同一元素可两阶段各绑一个）。
    struct Handlers {
        std::function<void(PointerEvent&)> enter, leave, move, down, up, click;
        std::function<void(WheelEvent&)>   wheel;
        std::function<void(KeyEvent&)>     keyDown, keyUp, ch;
        std::function<void(DropFilesEvent&)> dropFiles;
        std::function<void(DragOverFilesEvent&)> dragOverFiles;
        std::function<void(PointerEvent&)> tunnelMove, tunnelDown, tunnelUp, tunnelClick;
        std::function<void(WheelEvent&)>   tunnelWheel;
        std::function<void(KeyEvent&)>     tunnelKeyDown, tunnelKeyUp, tunnelChar;
        std::function<void(DropFilesEvent&)> tunnelDropFiles;
        std::function<void(DragOverFilesEvent&)> tunnelDragOverFiles;
        std::function<void()> focus, blur;   // 焦点事件（无事件对象，直达本元素）
    };
    // 事件派发只读访问（Event.cpp）
    const Handlers* HandlersPtr() const noexcept { return handlers_.get(); }

    // ------------------------------------------------------------------
    // 焦点与 Tab 链（06-Events §6）
    //   可聚焦：默认 false；编辑控件（TextBox/TextArea）置 true。
    //   tabIndex：>0 排在 Tab 链前面（数值小者先）；0 = 文档序（默认）；
    //             <0 排在最后（数值小者先）。
    // ------------------------------------------------------------------
    void SetFocusable(bool on) noexcept { focusable_ = on; }
    // 可聚焦：默认 false；编辑控件（TextBox/TextArea）置 true。
    // virtual：user-select 的文本按样式动态决定可否聚焦（Text 覆写）。
    virtual bool IsFocusable() const noexcept { return focusable_; }
    void SetTabIndex(int index) noexcept { tabIndex_ = index; }
    int  TabIndex() const noexcept { return tabIndex_; }

    // 是否进入 Tab 链：默认 true（可聚焦即入链）。
    // 可聚焦但**不入 Tab 链**的元素覆写为 false —— CSS 的 tabindex=-1 语义：
    // 能被点击取得焦点、能收键盘事件，但 Tab 键不经过它。
    // （如 user-select 的文本：选中后要收 Ctrl+C，但不该抢 Tab 位。）
    virtual bool Tabbable() const noexcept { return true; }

    // 取得焦点（旧焦点自动清 State::Focused）；Blur 主动放弃焦点
    void Focus();
    void Blur();
    bool HasFocus() const noexcept;

    // 指针捕获（06-Events §5）：捕获期间 Move/Up 不再命中测试，直达本元素，
    // 仍从其开始冒泡；抬起时框架自动释放，元素销毁时自动失效。
    void SetCapture();
    void ReleaseCapture();
    bool HasCapture() const noexcept;

    // 树结构
    Element* Parent() const noexcept { return parent_; }
    const std::vector<Element*>& Children() const noexcept { return children_; }
    // 所属窗口（根面板由 Window 构造时挂上；脱离窗口树后为 nullptr）。
    // 未加入任何窗口树的游离元素返回 nullptr。
    Window* GetWindow() const noexcept { return window_; }
    // 布局结果（相对父元素，DIP；RunLayout 写入）
    const Rect& Bounds() const noexcept { return bounds_; }
    // Measure 结果（外边距盒 = 元素盒 + margin）：Grid / 自定义布局读子项占位用
    Vec2 Measured() const noexcept { return measured_; }
    // 布局期解析出的内边距 DIP（含百分比形态）：绘制 / 文本排版与布局共用同一份结果
    const Thickness& ResolvedPadding() const noexcept { return resolvedPadding_; }
    // 布局期按窗口 scale 量化后的边框宽 DIP：内容盒/滚动条/命中与布局共用同一份结果
    // （未量化直接按 1.f 换算是非 100% DPI 下内容盒与布局不一致的来源）
    const Thickness& ResolvedBorder() const noexcept { return resolvedBorder_; }

    // 可见性（visible: false）：占位但不画、不命中。布局期按继承算好后写入
    // （命中测试没有 StyleContext，故用布局期结果，避免每次命中都上溯父链）。
    bool Hidden() const noexcept { return hidden_; }

    // 首行文本基线（相对内容盒顶部，DIP）：供 align-items: baseline 对齐用。
    // 默认无基线（-1）；Text 覆盖为 DWrite 排版出来的首行基线。
    virtual float FirstBaseline() const { return -1.f; }

    // 失效查询 / 粗粒度入口（窗口尺寸、DPI 变化等）
    bool SubtreeDirty() const noexcept { return subtreeDirty_; }
    void InvalidateLayout() noexcept { MarkDirty(kFlagLayout); }
    void InvalidatePaint() noexcept { MarkDirty(kFlagPaint); }   // 只重绘不重排（12-Windowing §4-5）

    virtual Kind GetKind() const noexcept { return Kind::Node; }

    // 作为 Scroller 子项时，把交叉轴 extent 夹到视口宽/高（强制换行的文本类控件用，
    // 避免宽度连续变化时旧排版宽度短暂大于新视口而闪出横向滚动条）。
    virtual bool ClampScrollCrossAxis() const noexcept { return false; }

    // 自定义绘制钩子（ADR-018 定制点 2 / 03-Style §6.3）：收集期在背景之后、
    // 子元素之前调用；Painter 的形状/矩形指令收 DIP 坐标 + scale。
    // 默认空实现——普通元素不参与。
    virtual void OnPaint(graphics::Painter&, const StyleContext&, float) {}

    // 内容裁剪矩形（绝对 DIP）：返回 true 时，元素自身的绘制内容（OnPaint）
    // 被裁剪到该矩形内（TextBox/TextArea 的文本溢出裁剪）。
    // 裁剪在窗口空间求交（嵌套滚动容器时由收集器叠加父级原点）。
    virtual bool ContentClipRect(Rect&) const { return false; }

    // 焦点变化钩子（SetFocus 时调用；focused = true 表示取得焦点）
    virtual void OnFocusChanged(bool focused) { (void)focused; }

    // 闪烁节拍（框架定时器驱动）：参与节拍的元素（如编辑控件的光标）在此
    // 切换可见性并标脏；返回 true 表示需要继续节拍，false 表示可以停表。
    virtual bool IsBlinkable() const { return false; }
    virtual bool OnBlink() { return false; }

    // 插入点（光标）矩形：客户区 DIP 绝对坐标。返回 true 表示该元素提供插入点
    // （编辑控件）；IME 候选窗口据此定位。
    //
    // 矩形须**覆盖光标所在行的行首到基线**（而不是一个孤立的点）：IME 依系统
    // caret 的**底边**摆放候选窗口，若 caret 高只有 1px，输入法会认为插入点
    // "零高度"，把候选窗口下移一整行（观感：候选窗离光标很远）。
    //
    // outBaseline（可空）：插入点所在行的文本基线，相对 outRect 顶部的 DIP 偏移；
    // <=0 表示未知（平台层按行高比例回退）。平台层用「基线 - 拼音字形底偏移」
    // 摆放组合窗口，使拼音行与输入文本底对齐。
    virtual bool InsertionPoint(Rect& outRect, float* outBaseline = nullptr) const {
        (void)outRect;
        (void)outBaseline;
        return false;
    }

    // 是否使用文本插入光标（IBEAM）：命中编辑控件时鼠标指针应变为 I-beam。
    virtual bool WantsTextCursor() const { return false; }

    // ------------------------------------------------------------------
    // 控件内部事件钩子（子类重写）：返回 true = 已消费，事件不再向上冒泡。
    // 与 OnXxx 绑定并存 —— 绑定是外部回调，钩子是控件自身行为；
    // 同一元素上钩子先于绑定执行，绑定仍会收到该事件（可见 ev.handled）。
    // ------------------------------------------------------------------
    virtual bool HandleKeyDown(KeyEvent&) { return false; }
    virtual bool HandleKeyUp(KeyEvent&) { return false; }
    virtual bool HandleChar(KeyEvent&) { return false; }
    virtual bool HandlePointerDown(PointerEvent&) { return false; }
    virtual bool HandlePointerMove(PointerEvent&) { return false; }
    virtual bool HandlePointerUp(PointerEvent&) { return false; }
    // 滚轮钩子（子类重写）：控件自身要消费滚轮时返回 true（如 TextArea 滚自己的
    // 内容）。置 ev.handled 同样会阻止滚动容器消费 —— 与绑定共用同一语义。
    virtual bool HandleWheel(WheelEvent&) { return false; }
    // 拖放文件钩子：控件自身要消费时返回 true（如 RichEditor 插图）。
    virtual bool HandleDropFiles(DropFilesEvent&) { return false; }
    // 拖拽悬停钩子：控件返回 true 表示接受（如 RichEditor 显示插入光标预览）。
    virtual bool HandleDragOverFiles(DragOverFilesEvent&) { return false; }
    // 拖拽离开/释放后清除预览态（默认空；递归下发到整棵树）。
    virtual void ClearDropPreview() {}
    // Overlay 绘制钩子（M5.75）：画在**元素内容之上、裁剪之外**（父级上下文）——
    // 典型用途是贴元素边缘的滚动条（要盖住 padding 区、又不被内容裁剪切掉）。
    // 与 OnPaint 的区别：OnPaint 在内容裁剪内、且在子元素之下；本钩子在
    // 子元素之上、裁剪之外。坐标与 Bounds() 同空间（父单元空间）。
    virtual void PaintOverlay(graphics::Painter&, float) {}

    /// 从父元素摘除子元素；不立即 delete，延迟到下一帧渲染前统一析构，
    /// 避免在事件回调栈上持有正在被派发的对象指针而悬空。
    void RemoveChild(Element* child);
    /// 冲刷延迟删除队列（每帧渲染前由 App 调用；一般无需手动调用）。
    static void FlushDeferredDeleted();
    /// 注册"元素即将被延迟删除"通知（delete 前调用，供 App 层清理指向它的
    /// 悬空指针：hover_/pressed_/dragging_）。全局唯一，后注册覆盖先注册；
    /// 传空 function 注销。由 App 在 Run() 内注册/注销，业务无需调用。
    static void SetBeforeDeletedHook(std::function<void(Element*)> hook);

protected:
    void AttachChild(Element* child);
    void SetOverride(const StyleValue& v);
    void MarkDirty(uint32_t flags);

    // 内容自然尺寸（盒模型内容盒，不含 padding）。默认 = 容器子项聚合；
    // Text 覆盖为排版占位（M3 估算，M5 换 DWrite）。
    virtual Vec2 MeasureContent(const StyleContext& ctx, const Vec2& contentAvail) const;

    std::shared_ptr<const Style> style_;       // 共享样式方案（内容寻址，hash-cons）
    std::vector<StyleValue>    overrides_;    // 本地覆盖（级联第 3 层，稀疏）
    std::vector<StyleValue>    animated_;     // 动画值（级联第 1 层，稀疏）
    uint32_t                   states_ = 0;
    dui::Lifetime              lifetime_;

protected:
    Handlers& MutableHandlers() {
        if (!handlers_) handlers_ = std::make_unique<Handlers>();
        return *handlers_;
    }
    bool focusable_ = false;   // 可聚焦（子类覆写 IsFocusable 时要读它）

private:
    // 命令式动画（实现在 UI/Animation.cpp）
    AnimationHandle StartAnimation(Prop p, AnimKind kind, const StyleValue& to,
                                   const AnimConfig& cfg);
    void TickAnimations(uint64_t nowMs);
    void SetAnimatedValue(const StyleValue& v);   // 写动画值（级联第 1 层）并标脏

    // 成员函数 + 上下文 → std::function 的通用绑定（与 OnClick 同构）
    template <class E, class Ctx>
    static void BindMember(std::function<void(E&)>& slot, Ctx* ctx, void (Ctx::*fn)(E&)) {
        slot = [ctx, fn](E& e) { (ctx->*fn)(e); };
    }

    std::unique_ptr<Handlers> handlers_;

    int  tabIndex_ = 0;        // Tab 链次序（见 SetTabIndex 注释）
    bool hidden_ = false;      // visible: false（布局期写；命中 / 绘制读）

private:
    friend class Window;   // 构造根面板时调用 SetWindowTree

    // 布局 / 解析 / 事件实现（Layout.cpp、StyleResolve.cpp、Event.cpp）
    friend bool TryResolveElement(const Element* e, Prop p, StyleValue& out);
    friend StyleValue ResolveSizeValue(const Element* e, Prop dipProp, Prop percentProp);
    friend bool SubtreeLayoutDirty(const Element* e);
    friend Vec2 MeasureElement(Element* e, const Vec2& avail, const StyleContext& parentCtx, bool parentRow);
    friend void ArrangeElement(Element* e, const Rect& slot, const StyleContext& parentCtx, unsigned depth);
    friend void ClearDirtyTree(Element* root);
    friend void detail::TickAnimations(uint64_t nowMs);
    friend void detail::CancelAnimation(
        const std::shared_ptr<detail::AnimShared>& shared) noexcept;
    friend void detail::ControlAnimation(
        const std::shared_ptr<detail::AnimShared>& shared,
        detail::AnimCommand cmd,
        uint32_t times) noexcept;

    Element*                   parent_ = nullptr;
    Window*                    window_ = nullptr;   // 所属窗口，AttachChild 继承 / RemoveChild 清空
    std::vector<Element*>      children_;     // 父持有子，析构递归删除

    void SetWindowTree(Window* w) noexcept;  // 自身+整棵子树统一挂/摘窗口
    std::vector<detail::AnimSlot> anims_;    // 活动补间（完成即移除，终值留在 animated_）
    Rect                       bounds_;       // Arrange 结果（相对父，DIP）
    Vec2                       measured_{};   // Measure 结果（外边距盒，含 margin）
    Thickness                  resolvedPadding_{};   // 百分比内边距解析后的 DIP
    Thickness                  resolvedBorder_{};    // 按窗口 scale 量化后的边框宽 DIP
    uint32_t                   dirty_ = 0;    // 自身待重算标志（PropFlags）
    bool                       subtreeDirty_ = false;   // 子树有待处理（上溯快速判定）
};

// 边框宽量化到整物理像素（布局与绘制共用同一口径）：
//   npx = round(w * scale)（物理像素），返回 npx / scale 的 DIP 值。
//   round 对整数平移不变 → "盒边 + 量化宽" 的物理位置 = round(盒边 * scale) + npx：
//   ① 边框四边等厚（否则每条边各自取整，会出现一条 1px 一条 2px）；
//   ② 内容盒起点恰好落在边框内缘 → 子项（按钮 hover 背景）压不到边框。
inline Thickness QuantizeBorderWidth(const Thickness& bw, float scale) {
    if (scale <= 0.f) return bw;
    const auto q = [scale](float w) {
        if (w <= 0.f) return 0.f;
        return std::round(w * scale) / scale;
    };
    return Thickness{q(bw.left), q(bw.top), q(bw.right), q(bw.bottom)};
}

// 盒模型固定为 BorderBox-only：元素盒 = border + padding + content。
// padding box = 元素盒内缩四边边框；overflow 裁剪与滚动条都贴这条边界。
// scale 用于把边框宽量化到整物理像素（与绘制侧同口径）。
// scale <= 0 时直接用布局期按窗口 scale 算好的 ResolvedBorder()，保证与布局
// 扣掉的边框宽完全一致（非 100% DPI 下按 1.f 重量化会多/少亚像素，导致内容盒
// 比自然内容略矮/略高，autoSize 多行编辑框因此误判溢出而常驻滚动条）。
inline Rect PaddingBoxOf(const Element* e, float scale = 0.f) {
    const Thickness bw = scale > 0.f
        ? QuantizeBorderWidth(ValueAsThickness(ResolveProperty(e, Prop::BorderWidth)), scale)
        : e->ResolvedBorder();
    const Rect b = e->Bounds();
    const float w = b.w - bw.left - bw.right;
    const float h = b.h - bw.top - bw.bottom;
    return Rect{b.x + bw.left, b.y + bw.top,
                w > 0.f ? w : 0.f, h > 0.f ? h : 0.f};
}

// padding box 对应的圆角：外圆角减去相邻两边边框宽度（取较小者，避免过裁内容）。
inline CornerRadii InnerClipRadiiOf(const Element* e) {
    const CornerRadii r = ValueAsCornerRadii(ResolveProperty(e, Prop::CornerRadius));
    const Thickness bw = ValueAsThickness(ResolveProperty(e, Prop::BorderWidth));
    auto shrink = [](float radius, float a, float b) {
        const float m = a < b ? a : b;
        const float v = radius - m;
        return v > 0.f ? v : 0.f;
    };
    return CornerRadii{shrink(r.tl, bw.top, bw.left),
                       shrink(r.tr, bw.top, bw.right),
                       shrink(r.br, bw.bottom, bw.right),
                       shrink(r.bl, bw.bottom, bw.left)};
}

// 内容盒 = padding box 再去掉内边距。
inline Rect ContentRectOf(const Element* e) {
    const Rect pb = PaddingBoxOf(e);
    const Thickness pad = e->ResolvedPadding();
    const float w = pb.w - pad.left - pad.right;
    const float h = pb.h - pad.top - pad.bottom;
    return Rect{pb.x + pad.left, pb.y + pad.top,
                w > 0.f ? w : 0.f, h > 0.f ? h : 0.f};
}

// 布局实现入口（UI/Layout.cpp；Element::MeasureContent 聚合子项时调用）
// parentRow：父容器主轴是否为 Row（决定 flex-basis 落在宽还是高）
Vec2 MeasureElement(Element* e, const Vec2& avail, const StyleContext& parentCtx, bool parentRow);
// Grid 容器的自然尺寸（04-Layout §4.2）；MeasureContent 在 Display::Grid 分支调用
Vec2 MeasureGridContent(const Element* e, const StyleContext& ctx, const Vec2& avail);

}  // namespace dui
