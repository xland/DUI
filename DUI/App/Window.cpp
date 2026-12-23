// ============================================================================
//  DUI/App/Window.cpp — dui::Window 实现（UI 门面 → NativeWindow 平台壳）
// ============================================================================

#include "App/Window.h"

#include "App/App.h"      // RenderToBitmap → App::RenderOffscreen（App 持有该窗口的 Device）
#include "App/NativeWindow.h"
#include "UI/UI.h"

namespace dui {

Window::Window(const WindowOptions& options) : options_(options) {
    root_ = std::make_unique<Panel>();
    root_->SetWindowTree(this);   // 根面板及其子树挂上本窗口
}

Window::~Window() {
    // HWND 销毁时系统会自动撤销绑定其上的 timer，但业务闭包捕获的对象可能
    // 先于 HWND 析构，故这里主动停表并释放，避免闭包多活一帧。
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) {
        for (const auto& kv : timers_) native->StopTimer(kv.first);
    }
    timers_.clear();
}

HWND Window::NativeHandle() const noexcept {
    if (native_ == nullptr) return nullptr;
    return static_cast<NativeWindow*>(native_)->Handle();
}

bool Window::OnDragEnterFiles(const std::vector<String>& paths, Vec2 ptDip) {
    Vec2 local{};
    Element* hit = HitTest(root_.get(), ptDip, &local);
    return DispatchDragOverFiles(hit, local, paths, true);
}

bool Window::OnDragOverFiles(const std::vector<String>& paths, Vec2 ptDip) {
    Vec2 local{};
    Element* hit = HitTest(root_.get(), ptDip, &local);
    return DispatchDragOverFiles(hit, local, paths, false);
}

void Window::OnDragLeaveFiles() {
    DispatchDragLeaveFiles(root_.get());
}

void Window::OnDropFiles(const std::vector<String>& paths, Vec2 ptDip) {
    DispatchDragLeaveFiles(root_.get());   // 清掉悬停预览态
    Vec2 local{};
    Element* hit = HitTest(root_.get(), ptDip, &local);
    DispatchDropFiles(hit, local, paths);
}

// 窗口操作（无边框窗口的自绘标题栏按钮）
void Window::Minimize() {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->Minimize();
}

void Window::MaximizeOrRestore() {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->MaximizeOrRestore();
}

void Window::Close() {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->RequestClose();
}

bool Window::IsMaximized() const {
    auto* native = static_cast<NativeWindow*>(native_);
    return native != nullptr && native->IsMaximized();
}

// ---- 可见性与几何（转发到 NativeWindow）----
void Window::Show() {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->Show();
}
void Window::Hide() {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->Hide();
}
bool Window::IsVisible() const noexcept {
    auto* n = static_cast<NativeWindow*>(native_);
    return n != nullptr && n->IsVisible();
}
void Window::Activate() {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->Activate();
}
Rect Window::BoundsPx() const {
    auto* n = static_cast<NativeWindow*>(native_);
    return n != nullptr ? n->BoundsPx() : Rect{};
}
void Window::SetBoundsPx(Rect r) {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->SetBoundsPx(r);
}
void Window::MoveToPx(float xPx, float yPx) {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->MoveToPx(xPx, yPx);
}
void Window::Resize(float wDip, float hDip) {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->Resize(wDip, hDip);
}
void Window::Center() {
    if (auto* n = static_cast<NativeWindow*>(native_)) n->CenterOnScreen();
}

// 离屏渲染：把 collect 搭出的场景渲染到 w×h 的离屏 RT 并读回。
// 实现委托给 App（它持有该窗口的 Device 与资源同步）。
bool Window::RenderToBitmap(uint32_t w, uint32_t h,
                            const std::function<void(graphics::Painter&)>& collect,
                            Bitmap& out) {
    if (app_ == nullptr) return false;
    return app_->RenderOffscreen(*this, w, h, collect, out);
}

bool Window::EnablePaintProgram(graphics::ProgramId id, bool prewarm, String& error) {
    if (app_ == nullptr) return false;
    return app_->EnablePaintProgram(*this, id, prewarm, error);
}

void Window::SetTopmost(bool on) {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->SetTopmost(on);
}

void Window::SetMouseThrough(bool on) {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->SetMouseThrough(on);
}

void Window::SetExcludeFromCapture(bool on) {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->SetExcludeFromCapture(on);
}

// ---- 窗口区域（SetWindowRgn）----------------------------------------------
namespace {

// SetWindowRgn 吃的是物理像素、窗口左上角为原点；几何由调用方以 DIP 给出，
// 重建时统一换算。
int ToPx(float dip, float scale) {
    return static_cast<int>(dip * scale + 0.5f);
}

// SetWindowRgn 成功后区域归系统所有（窗口销毁 / 下次 SetWindowRgn 时回收），
// 失败时系统未接管，必须由创建者删掉。
void ApplyRegion(HWND hwnd, HRGN rgn) {
    if (::SetWindowRgn(hwnd, rgn, TRUE) == FALSE && rgn != nullptr) {
        ::DeleteObject(rgn);
    }
}

}  // namespace

void Window::RefreshRegion() {
    const HWND hwnd = NativeHandle();
    if (hwnd == nullptr || regionKind_ == RegionKind::Manual) return;
    if (regionKind_ == RegionKind::None) {
        ::SetWindowRgn(hwnd, nullptr, TRUE);   // 恢复矩形窗口
        return;
    }

    const float scale = scale_;
    HRGN rgn = nullptr;
    switch (regionKind_) {
    case RegionKind::Rect:
    case RegionKind::RoundRect:
    case RegionKind::Ellipse: {
        const int x = ToPx(regionRect_.x, scale);
        const int y = ToPx(regionRect_.y, scale);
        const int w = ToPx(regionRect_.w, scale);
        const int h = ToPx(regionRect_.h, scale);
        if (w <= 0 || h <= 0) return;   // 空区域：保留当前形状
        if (regionKind_ == RegionKind::Rect) {
            rgn = ::CreateRectRgn(x, y, x + w, y + h);
        } else if (regionKind_ == RegionKind::Ellipse) {
            rgn = ::CreateEllipticRgn(x, y, x + w, y + h);
        } else {
            int radius = ToPx(regionRadiusDip_, scale);
            if (radius < 1) radius = 1;   // GDI 不接受 0 圆角
            if (radius > w) radius = w;   // 夹紧，避免圆角椭圆超过矩形
            if (radius > h) radius = h;
            rgn = ::CreateRoundRectRgn(x, y, x + w, y + h, radius, radius);
        }
        break;
    }
    case RegionKind::Polygon: {
        std::vector<POINT> pts;
        pts.reserve(regionPoints_.size());
        for (const Vec2& p : regionPoints_) {
            pts.push_back({ToPx(p.x, scale), ToPx(p.y, scale)});
        }
        rgn = ::CreatePolygonRgn(pts.data(), static_cast<int>(pts.size()), ALTERNATE);
        break;
    }
    default:
        break;
    }
    if (rgn == nullptr) return;   // 创建失败：保留当前区域
    ApplyRegion(hwnd, rgn);
}

void Window::SetRectRegion(Rect r) {
    regionKind_ = RegionKind::Rect;
    regionRect_ = r;
    RefreshRegion();
}

void Window::SetRoundRectRegion(Rect r, float radiusDip) {
    regionKind_ = RegionKind::RoundRect;
    regionRect_ = r;
    regionRadiusDip_ = radiusDip;
    RefreshRegion();
}

void Window::SetEllipseRegion(Rect r) {
    regionKind_ = RegionKind::Ellipse;
    regionRect_ = r;
    RefreshRegion();
}

void Window::SetPolygonRegion(const std::vector<Vec2>& ptsDip) {
    if (ptsDip.empty()) return;
    regionPoints_ = ptsDip;
    regionKind_ = RegionKind::Polygon;
    RefreshRegion();
}

void Window::SetHoleRegion(Rect holeDip) {
    // 与 SetPolygonRegion 同一套 DIP/原点约定：外圈按顺时针绕整窗，
    // 内圈用零宽切口接到外圈、再反向绕洞，ALTERNATE 奇偶填充把内圈变洞。
    // 外圈尺寸取窗口当前客户区——框架会按窗口实际大小换算物理像素。
    const Vec2 cs = ClientSizeDip();
    const float w = cs.x, h = cs.y;
    const float l = holeDip.x, t = holeDip.y;
    const float r = holeDip.Right(), b = holeDip.Bottom();
    SetPolygonRegion({ { 0.f, t }, { 0.f, 0.f }, { w, 0.f }, { w, h }, { 0.f, h },
                       { 0.f, t }, { l, t }, { l, b }, { r, b }, { r, t }, { l, t } });
}

void Window::ClearRegion() {
    regionKind_ = RegionKind::None;
    RefreshRegion();
}

void Window::SetRegion(HRGN rgn) {
    regionKind_ = RegionKind::Manual;
    const HWND hwnd = NativeHandle();
    if (hwnd == nullptr) {
        if (rgn != nullptr) ::DeleteObject(rgn);   // 系统不会接管，自己回收
        return;
    }
    ApplyRegion(hwnd, rgn);
}

void Window::FlashFrame(bool on, unsigned count, unsigned intervalMs) {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->FlashFrame(on, count, intervalMs);
}

Vec2 Window::ClientSizeDip() const {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native == nullptr) return {};
    return native->ClientSizeDip();
}

// ---------------------------------------------------------------------------
// UI 统一节拍（光标闪烁 + GIF 帧动画 + 命令式属性动画）：
//   App 层只保留一个窗口定时器；是否需要节拍、周期多少由 AnimationClock 决定，
//   tick 经它分发给帧动画、光标闪烁与属性补间。空闲 / 最小化时停表。
// ---------------------------------------------------------------------------

namespace {
constexpr uintptr_t kTickTimerId = 1;   // 内部动画节拍独占；业务 id 从 2 起
}

unsigned Window::SetTimer(unsigned ms, std::function<void()> fn) {
    if (ms == 0) ms = 1;
    auto* native = static_cast<NativeWindow*>(native_);
    if (native == nullptr || !fn) return 0;   // OnCreate 之前 / 空回调：不挂空转

    // 分配 id：跳过 0/1（保留）与已占用项；溢出绕回时继续找空位
    unsigned id = nextTimerId_;
    for (;;) {
        if (id < 2) id = 2;
        if (timers_.find(id) == timers_.end()) break;
        ++id;
    }
    nextTimerId_ = id + 1;

    native->StartTimer(id, ms);
    timers_.emplace(id, std::move(fn));
    return id;
}

void Window::KillTimer(unsigned id) noexcept {
    auto it = timers_.find(id);
    if (it == timers_.end()) return;
    auto* native = static_cast<NativeWindow*>(native_);
    if (native != nullptr) native->StopTimer(id);
    timers_.erase(it);
}

void Window::SyncTickTimer() {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native == nullptr) return;
    auto& clock = AnimationClock::Instance();
    const bool need = clock.NeedsTick() && !native->IsMinimized();
    if (need) {
        const unsigned ms = clock.TickPeriodMs();
        if (tickTimer_ == 0 || tickPeriodMs_ != ms) {
            native->StartTimer(kTickTimerId, ms);   // 同 id 重设即换周期
            tickTimer_ = kTickTimerId;
            tickPeriodMs_ = ms;
        }
    } else if (tickTimer_ != 0) {
        native->StopTimer(tickTimer_);
        tickTimer_ = 0;
        tickPeriodMs_ = 0;
        clock.Reset();        // 下次启动重新计闪烁相位
    }
}

void Window::OnTimer(uintptr_t id) {
    if (id == kTickTimerId && tickTimer_ != 0) {
        AnimationClock::Instance().Tick(::GetTickCount64());
        SyncTickTimer();      // 闪烁结束 / 动画移除 → 及时停表；周期变化 → 及时换挡
        return;
    }
    const auto it = timers_.find(static_cast<unsigned>(id));
    if (it == timers_.end()) return;
    // 先拷贝再执行：回调里常会 KillTimer(自身 id) 实现一次性定时器，
    // 那会 erase 容器中的闭包 —— 直接 it->second() 等于执行中被析构（UB）。
    auto fn = it->second;
    fn();
}

// IME 插入点：UI 层给插入点矩形（光标所在行：行顶→基线）→ 平台层把隐形系统
// caret 移过去。IME 依 GetCaretPos() 定位候选窗口；系统 caret 不可见，故与自绘
// 光标不冲突。caret 高度必须覆盖到基线，否则输入法会把候选窗下移一整行。
// 注意：这里不碰任何 IMM API —— 在 IME 消息处理期间调用 ImmGetContext 会重建
// 输入上下文、打断正在进行的组合（中文打不出来）。
void Window::SyncImeCaret() {
    auto* native = static_cast<NativeWindow*>(native_);
    if (native == nullptr) return;
    Element* focus = FocusedElement();
    if (focus == nullptr) {
        native->RemoveImeCaret();
        return;
    }
    // 系统 caret 是线程级的：焦点在别的窗口（同线程多窗口）时不要动它，
    // 否则会把别的窗口的 IME 插入点改到本窗口坐标上。
    bool mine = false;
    for (Element* p = focus; p != nullptr; p = p->Parent()) {
        if (p == root_.get()) { mine = true; break; }
    }
    if (!mine) return;
    // 文本编辑框的段落排版 / 自动尺寸在布局（MeasureContent）里刷新：
    // 刚改过文本还没走帧时 InsertionPoint 读到的是上一轮排版（行数、光标 x 滞后，
    // 甚至段落尚未生成）→ 写入错误 caret 会让 IME 候选窗错位/不跟随。
    // 先跳过，等 RenderFrame 布局收集结束后统一同步（见 Frame.cpp）。
    if (SubtreeLayoutDirty(root_.get())) return;
    Rect dip{};
    float baselineDip = 0.f;      // 插入点行内基线（相对行顶，DIP）；<=0 = 未知
    if (!QueryInsertionPoint(dip, &baselineDip)) {
        native->RemoveImeCaret();
        return;
    }
    const int px = static_cast<int>(dip.x * scale_ + 0.5f);
    const int py = static_cast<int>(dip.y * scale_ + 0.5f);
    const int ph = static_cast<int>(dip.h * scale_ + 0.5f);
    // 基线未知（图片行 / 未实现的控件）→ 按行高 0.8 倍回退（常见字体 ascent 比例）
    const float baseDip = baselineDip > 0.f ? baselineDip : dip.h * 0.8f;
    const int pb = static_cast<int>(baseDip * scale_ + 0.5f);
    native->UpdateImeCaretPos(px, py, ph, pb);
}

}  // namespace dui
