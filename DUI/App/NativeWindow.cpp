// ============================================================================
//  DUI/App/NativeWindow.cpp — RegisterClass + CreateWindowExW + 窗口过程
//
//  M2 范围（Todo）：建窗/销毁/OnClosing；WM_DPICHANGED 记录 scale +
//  应用系统建议矩形，完整七步流程（ResizeBuffers/字形重光栅）M5 落地。
// ============================================================================

#include "App/NativeWindow.h"
#include "App/Window.h"   // WindowOptions 完整定义（Create 需读字段）

#include <cstring>
#include <dwmapi.h>
#include <imm.h>       // IMR_QUERYCHARPOSITION / IMECHARPOSITION
#include <shellapi.h>   // DragAcceptFiles / DragQueryFile / DragQueryPoint / DragFinish

// DWM 是系统库（不在 MSVC 默认链接列表里）→ 随本编译单元携带链接指令，
// 不必改根目录 DUI.props 的公共编译基线。
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "imm32.lib")

namespace dui {

namespace {

constexpr wchar_t kClassName[] = L"DUI_Window_v1";

// frameless = false：系统标题栏 + 边框
constexpr DWORD kStyleSystem = WS_OVERLAPPEDWINDOW;
// frameless = true：无系统边框（标题栏/边框自绘）。
//   · WS_THICKFRAME 保留 → 配合 WM_NCHITTEST 返回 HT* 可由系统接管缩放；
//   · WS_POPUP 无标题栏 → 无系统标题栏可盖，客户区由 WM_NCCALCSIZE 扩到整窗；
//   · 保留 SYSMENU/MINIMIZEBOX/MAXIMIZEBOX → 任务栏按钮与 Alt+F4 正常；
//     其中 WS_MAXIMIZEBOX 还让**双击拖动区最大化**成为原生行为：拖动区命中
//     HTCAPTION → 双击走 WM_NCLBUTTONDBLCLK → DefWindowProc 据此发
//     SC_MAXIMIZE / SC_RESTORE（业务收不到指针事件，也无需自己判双击）。
constexpr DWORD kStyleBorderless = WS_POPUP | WS_THICKFRAME | WS_SYSMENU |
                                    WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
// WS_POPUP 默认不进任务栏 → 补 WS_EX_APPWINDOW
constexpr DWORD kExStyleBorderless = WS_EX_APPWINDOW;

// Win11 窗口圆角偏好（对所有窗口生效，含系统边框窗口）。
// 属性值在 Win10 SDK 无常量，手写；Win10 上系统不认此属性，返回失败直接忽略。
void ApplyWindowCorner(HWND hwnd, WindowCorner corner) {
    const DWORD kCornerPreference = 33;   // DWMWA_WINDOW_CORNER_PREFERENCE
    const int value = static_cast<int>(corner);   // 枚举值即 DWMWCP_*
    DwmSetWindowAttribute(hwnd, kCornerPreference, &value, sizeof(value));
}

// 无边框窗口的 DWM 阴影 / 去系统边框色（圆角由 ApplyWindowCorner 对所有窗口统一处理）
// extendFrame = false（透明窗口）：不扩展 DWM 边框。实测 DwmExtendFrameIntoClientArea(-1)
// 会让透明窗口里交换链 alpha=0 的区域被 DWM 画成不透明白色（桌面透不出来），
// 只有不扩展边框，透明区域才能正常透视桌面；代价是无边框透明窗口没有系统阴影。
void ApplyDwmFrame(HWND hwnd, bool extendFrame) {
    if (extendFrame) {
        // 把"边框"扩展给 DWM：负边距 = 四周各扩展 1px → DWM 在窗口外侧画投影。
        // （WS_POPUP 窗口本身没有系统阴影，靠这个扩展边框拿到。）
        MARGINS margins{-1, -1, -1, -1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
    }

    // Win11：去掉系统 1px 边框色（属性值在 Win10 SDK 无常量，手写）
    const DWORD kBorderColor = 34;        // DWMWA_BORDER_COLOR
    const COLORREF kColorNone = 0xFFFFFFFE;   // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(hwnd, kBorderColor, &kColorNone, sizeof(kColorNone));
}

// 客户区 DIP → 窗口物理矩形
//   系统边框窗口：AdjustWindowRectExForDpi 把系统标题栏/边框补进来，
//   客户区尺寸仍等于用户请求的 DIP 尺寸。
//   无边框窗口：客户区覆盖整窗（WM_NCCALCSIZE 处理），故**不做**边框补偿 ——
//   补了会让整窗比请求尺寸大出一圈（左右各 8px），业务按 DIP 布局就会错位。
RECT OuterRectForDip(float widthDip, float heightDip, UINT dpi, DWORD style, bool borderless) {
    RECT rc{
        0, 0,
        static_cast<LONG>(widthDip * (static_cast<float>(dpi) / 96.0f) + 0.5f),
        static_cast<LONG>(heightDip * (static_cast<float>(dpi) / 96.0f) + 0.5f),
    };
    if (borderless) return rc;
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);   // Win10 1607+，基线 1703（ADR-009）
    return rc;
}

Rect ToDip(const RECT& px, float scale) {
    return Rect{px.left / scale, px.top / scale,
                (px.right - px.left) / scale, (px.bottom - px.top) / scale};
}

}  // namespace

NativeWindow::~NativeWindow() {
    RemoveImeCaret();
    // 先销毁窗口：WM_DESTROY 会 RevokeDragDrop（归还 OLE 那一引用）。
    // 必须在此之后才归还本类引用 —— 顺序反了会让 WM_DESTROY 见到 dropTarget_
    // 已空、跳过 Revoke，OLE 永久保留一个引用和已销毁 HWND 的注册。
    if (hwnd_) DestroyWindow(hwnd_);
    if (dropTarget_ != nullptr) {
        dropTarget_->Release();   // 归还本类引用（new 时那一份）
        dropTarget_ = nullptr;
    }
}

float NativeWindow::ScaleOf(void* ctx) noexcept {
    return static_cast<NativeWindow*>(ctx)->scale_;
}

bool NativeWindow::EnsureClassRegistered(String& error) {
    static bool registered = false;
    if (registered) return true;

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = &NativeWindow::WndProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(0, 0, 0));   // M2 占位：全黑；M3 换 D3D 清屏
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc)) {
        error = L"RegisterClassExW failed (code " + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    registered = true;
    return true;
}

bool NativeWindow::Create(const WindowOptions& o,
                          NativeWindowHost& host, String& error) {
    if (!EnsureClassRegistered(error)) return false;

    host_ = &host;
    borderless_ = o.frameless;
    maxTrackSize_ = o.maxTrackSize > 0 ? o.maxTrackSize : 0;
    dblClickMaximize_ = o.doubleClickMaximize;

    const DWORD style = borderless_ ? kStyleBorderless : kStyleSystem;
    // 所有窗口统一不建系统重定向表面，内容由 DirectComposition 视觉树交给
    // DWM 合成（ADR-010）。WS_EX_APPWINDOW 仅用于让无边框窗口进任务栏，
    // 与 WS_EX_TOOLWINDOW 互斥：同设时窗口仍会出现在任务栏，故二选一。
    DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP;
    if (o.toolWindow) {
        exStyle |= WS_EX_TOOLWINDOW;
    } else if (borderless_) {
        exStyle |= kExStyleBorderless;   // WS_EX_APPWINDOW
    }
    if (o.noActivate)   exStyle |= WS_EX_NOACTIVATE;
    // 鼠标穿透必须同时带 WS_EX_LAYERED：仅 WS_EX_TRANSPARENT 对普通（非分层）
    // 顶层窗口不参与系统命中测试，事件仍会落到本窗口上。
    if (o.mouseThrough) exStyle |= WS_EX_TRANSPARENT | WS_EX_LAYERED;

    // 先按 96dpi 占位尺寸创建（隐藏），拿到真实显示器 DPI 后再定最终尺寸，
    // 中间过程不可见（App.h OnCreate 契约：构建期间窗口不可见）。
    const RECT initial = OuterRectForDip(o.width, o.height, 96, style, borderless_);
    hwnd_ = CreateWindowExW(exStyle, kClassName, o.title, style,
                            CW_USEDEFAULT, CW_USEDEFAULT,
                            initial.right - initial.left, initial.bottom - initial.top,
                            nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!hwnd_) {
        error = L"CreateWindowExW failed (code " + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    if (o.mouseThrough) SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);

    // OLE 拖放目标（M5.85）：RegisterDragDrop 提供 Enter/Over/Leave 悬停阶段，
    // 用于 RichEditor 显示插入光标预览。宿主线程已在 EnsureUiCom 建立 STA。
    dropTarget_ = new DropTarget(hwnd_, host_, &NativeWindow::ScaleOf, this);
    if (FAILED(::RegisterDragDrop(hwnd_, dropTarget_))) {
        dropTarget_->Release();   // 注册失败：归还本类引用（OLE 未持有）
        dropTarget_ = nullptr;
    }

    // PMv2 下即窗口所在显示器的 DPI（窗口级，12-Windowing §6）
    const UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = static_cast<float>(dpi) / 96.0f;

    const RECT rc = OuterRectForDip(o.width, o.height, dpi, style, borderless_);
    SetWindowPos(hwnd_, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    // 圆角偏好对所有窗口生效：系统边框窗口原本走 Win11 默认圆角，
    // 现在同样可由 WindowOptions::corner 控制（如 NoRound 去掉圆角）。
    ApplyWindowCorner(hwnd_, o.corner);

    // 无边框：阴影由 DWM 提供（WS_POPUP 没有系统阴影）
    if (borderless_) ApplyDwmFrame(hwnd_, !o.transparent);

    // 依赖 HWND 的两项：在固定尺寸 / DWM 之后应用，显示之前生效。
    if (o.topmost)            SetTopmost(true);
    if (o.excludeFromCapture) SetExcludeFromCapture(true);

    host.OnNativeCreated(hwnd_, scale_);
    return true;
}

// ---- 运行期窗口形态切换 ----------------------------------------------------

void NativeWindow::SetTopmost(bool on) {
    if (hwnd_ == nullptr) return;
    // SWP_NOACTIVATE：置顶切换不改变焦点；NOMOVE/NOSIZE 保持几何不变。
    // HWND_TOPMOST / HWND_NOTOPMOST 是 SetWindowPos 的特殊 z-order 插入点。
    SetWindowPos(hwnd_, on ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void NativeWindow::SetMouseThrough(bool on) {
    if (hwnd_ == nullptr) return;
    // 鼠标穿透必须同时带 WS_EX_LAYERED：仅 WS_EX_TRANSPARENT 对普通（非分层）
    // 顶层窗口不参与系统命中测试，事件仍会落到本窗口上。分层窗口保持整窗
    // 不透明（LWA_ALPHA=255），视觉仍由 DirectComposition 交换链决定。
    const LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    const LONG_PTR mask = static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_LAYERED);
    const LONG_PTR next = on ? (ex | mask) : (ex & ~mask);
    if (on) {
        if (GetCapture() == hwnd_) ReleaseCapture();
    }
    if (next != ex) SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, next);
    if (on) SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    // 改 exStyle 后必须带 SWP_FRAMECHANGED 才生效；其余位保持几何 / z-order / 焦点不变。
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void NativeWindow::SetExcludeFromCapture(bool on) {
    if (hwnd_ == nullptr) return;
    // WDA_EXCLUDEFROMCAPTURE = 0x00000011，Win10 2004（19041）新增；
    // SetWindowDisplayAffinity 本身从 Win7 就有，旧系统对该值返回 FALSE → 静默降级。
    constexpr DWORD kWdaExcludeFromCapture = 0x00000011;
    SetWindowDisplayAffinity(hwnd_, on ? kWdaExcludeFromCapture : WDA_NONE);
}

void NativeWindow::FlashFrame(bool on, unsigned count, unsigned intervalMs) {
    if (hwnd_ == nullptr) return;
    FLASHWINFO fwi{};
    fwi.cbSize = sizeof(fwi);
    fwi.hwnd = hwnd_;
    if (on) {
        // ALL = 标题栏 + 任务栏；TIMERNOFG = 窗口获焦点自动停止（Electron flashFrame 同款）。
        // count=0 配合 TIMERNOFG 即持续闪烁；count>0 则闪 N 次。
        fwi.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;
        fwi.uCount = count;
        fwi.dwTimeout = intervalMs;
    } else {
        fwi.dwFlags = FLASHW_STOP;
    }
    ::FlashWindowEx(&fwi);
}

void NativeWindow::Show() {
    if (hwnd_) ShowWindow(hwnd_, SW_SHOW);
}

void NativeWindow::Hide() {
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

bool NativeWindow::IsVisible() const noexcept {
    return hwnd_ != nullptr && ::IsWindowVisible(hwnd_) != FALSE;
}

void NativeWindow::Activate() {
    if (hwnd_ == nullptr) return;
    // SetForegroundWindow 受 Windows 前台锁限制：无用户交互的进程可能失败，
    // 失败时静默忽略（业务不该因此崩）。
    ::SetForegroundWindow(hwnd_);
}

Rect NativeWindow::BoundsPx() const {
    RECT rc{};
    if (hwnd_ != nullptr) ::GetWindowRect(hwnd_, &rc);
    return Rect{static_cast<float>(rc.left), static_cast<float>(rc.top),
                static_cast<float>(rc.right - rc.left),
                static_cast<float>(rc.bottom - rc.top)};
}

void NativeWindow::SetBoundsPx(const Rect& r) {
    if (hwnd_ == nullptr) return;
    ::SetWindowPos(hwnd_, nullptr,
                   static_cast<int>(r.x), static_cast<int>(r.y),
                   static_cast<int>(r.w), static_cast<int>(r.h),
                   SWP_NOZORDER | SWP_NOACTIVATE);
}

void NativeWindow::MoveToPx(float x, float y) {
    if (hwnd_ == nullptr) return;
    ::SetWindowPos(hwnd_, nullptr, static_cast<int>(x), static_cast<int>(y),
                   0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void NativeWindow::Resize(float wDip, float hDip) {
    if (hwnd_ == nullptr) return;
    // 尺寸用 DIP（与 Style 一致），内部按本窗口 scale 换算成物理像素。
    // 整窗尺寸：无边框时客户区=整窗；有边框时按当前 rect 的边框补偿换算，
    // 这里用 AdjustWindowRectEx 得到对应整窗外框。
    LONG w = static_cast<LONG>(wDip * scale_ + 0.5f);
    LONG h = static_cast<LONG>(hDip * scale_ + 0.5f);
    if (!borderless_) {
        RECT adjusted{0, 0, w, h};
        const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_STYLE));
        const DWORD ex = static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
        ::AdjustWindowRectEx(&adjusted, style, FALSE, ex);
        w = adjusted.right - adjusted.left;
        h = adjusted.bottom - adjusted.top;
    }
    ::SetWindowPos(hwnd_, nullptr, 0, 0, w, h,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void NativeWindow::CenterOnScreen() {
    if (hwnd_ == nullptr) return;
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return;
    const HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;
    const LONG w = wr.right - wr.left;
    const LONG h = wr.bottom - wr.top;
    const LONG x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
    const LONG y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
    SetWindowPos(hwnd_, nullptr, x, y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void NativeWindow::Minimize() {
    if (hwnd_) ::ShowWindow(hwnd_, SW_MINIMIZE);
}

void NativeWindow::MaximizeOrRestore() {
    if (hwnd_) ::ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
}

void NativeWindow::RequestClose() {
    if (hwnd_) ::PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

bool NativeWindow::IsMaximized() const {
    return hwnd_ != nullptr && ::IsZoomed(hwnd_) != FALSE;
}

Vec2 NativeWindow::ClientSizePx() const {
    RECT rc{};
    if (hwnd_ != nullptr) GetClientRect(hwnd_, &rc);
    return {static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top)};
}

Vec2 NativeWindow::ClientSizeDip() const {
    const Vec2 px = ClientSizePx();
    return {px.x / scale_, px.y / scale_};
}

bool NativeWindow::IsMinimized() const noexcept {
    return hwnd_ != nullptr && ::IsIconic(hwnd_) != FALSE;
}

Vec2 NativeWindow::DipFromLParam(LPARAM lp) const noexcept {
    const float x = static_cast<short>(LOWORD(lp));
    const float y = static_cast<short>(HIWORD(lp));
    return {x / scale_, y / scale_};
}

void NativeWindow::StartTimer(uintptr_t id, unsigned ms) {
    if (hwnd_ == nullptr) return;
    ::SetTimer(hwnd_, static_cast<UINT_PTR>(id), ms, nullptr);
}

void NativeWindow::StopTimer(uintptr_t id) {
    if (hwnd_ == nullptr) return;
    ::KillTimer(hwnd_, static_cast<UINT_PTR>(id));
}

// ---------------------------------------------------------------------------
// IME 插入点（系统 caret）
//
// IME 依 `GetCaretPos()`（系统 caret 位置）确定候选窗口该出现在哪 —— 这是
// Win32 的标准机制，且对现代 TSF 输入法同样有效（无 TSF 上下文时走 IMM
// 兼容路径，仍读 caret）。
//
// 我们自绘光标，故另建一个**隐形**系统 caret：1×N 单色位图（全 0 = 完全
// 透明），只用于向 IME 报告插入点，不会出现双光标。
//
// 高度 = 光标所在行「行顶 → 基线」：IME 依 caret 的**底边**摆放候选窗口；
// caret 只有 1px 高（零高度插入点）时，输入法会把候选窗整体下移一整行，
// 表现为候选窗口离光标很远、压在下方面板上。
//
// 注意：不要在 IME 消息处理期间调用 ImmGetContext/ImmReleaseContext —— 那会
// 重建输入上下文，打断正在进行的组合（表现为"中文打不出来"）。
// ---------------------------------------------------------------------------

void NativeWindow::EnsureImeCaret() {
    if (caretBmp_ != nullptr) return;
    const int h = caretHeight_ > 0 ? caretHeight_ : 1;
    // 1×h 单色位图：像素 0 = 透明（画背景色），非 0 = 前景色 → 全 0 即不可见
    HDC mem = CreateCompatibleDC(nullptr);
    if (mem == nullptr) return;
    caretBmp_ = CreateBitmap(1, h, 1, 1, nullptr);
    if (caretBmp_ != nullptr) {
        HGDIOBJ old = SelectObject(mem, caretBmp_);
        SetPixel(mem, 0, 0, RGB(0, 0, 0));   // 索引 0 = 透明
        GdiFlush();
        SelectObject(mem, old);
    }
    DeleteDC(mem);
    if (caretBmp_ == nullptr) return;
    ::CreateCaret(hwnd_, caretBmp_, 1, h);
}

void NativeWindow::UpdateImeCaretPos(int pxX, int pxY, int pxHeight, int pxBaseline) {
    if (pxHeight < 1) pxHeight = 1;
    if (caretBmp_ != nullptr && pxHeight != caretHeight_) {
        // 高度变了 → 位图与 caret 都要重建（位图尺寸决定 caret 高度）
        ::DestroyCaret();
        DeleteObject(caretBmp_);
        caretBmp_ = nullptr;
        caretHeight_ = 0;
    }
    caretHeight_ = pxHeight;
    caretX_ = pxX;
    caretY_ = pxY;
    caretBaseline_ = pxBaseline;
    caretActive_ = true;
    EnsureImeCaret();
    ::SetCaretPos(pxX, pxY);   // 客户区物理像素；无输入焦点时失败（下次事件会补）
    ::ShowCaret(hwnd_);        // 让系统 caret 进入可见/闪烁状态（位图全透明，不会真显示）
}

void NativeWindow::RemoveImeCaret() {
    caretActive_ = false;
    caretBaseline_ = 0;
    if (caretBmp_ == nullptr) return;
    ::DestroyCaret();
    DeleteObject(caretBmp_);
    caretBmp_ = nullptr;
    caretHeight_ = 0;
}

void NativeWindow::SetCursorShape(LPCWSTR idc) const {
    ::SetCursor(::LoadCursorW(nullptr, idc));
}

LRESULT CALLBACK NativeWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // GWLP_USERDATA 存 NativeWindow*（而非 dui::Window*：Platform 不依赖 App/UI）
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    } else if (auto* self = reinterpret_cast<NativeWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) {
        // 宿主已摘除（App 退出：WindowRecord 析构先 DetachHost，之后 ~NativeWindow
        // 才 DestroyWindow）。这段窗口期系统仍可能发 WM_ACTIVATE(WA_INACTIVE)、
        // WM_SIZE、WM_MOUSEMOVE 等——所有 host_ 回调都不再安全。
        // 只放行不依赖 host_ 的销毁收尾消息，其余交系统默认处理。
        if (self->host_ == nullptr && msg != WM_DESTROY && msg != WM_NCDESTROY) {
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        switch (msg) {
        case WM_CLOSE:
            if (!self->host_->OnCloseRequest()) return 0;
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            // 撤销 OLE 拖放注册（OLE 归还它持有的引用）；必须在 hwnd 仍有效时。
            // 只 Revoke、不动类引用：本类引用由 ~NativeWindow 在 DestroyWindow
            // 返回后归还。若在这里 Release 并置空，从析构路径触发的销毁会
            // 让类引用无人归还（OLE 注册残留）。
            if (self->dropTarget_ != nullptr) {
                ::RevokeDragDrop(hwnd);
            }
            // 窗口已进入销毁：立刻把 self 的句柄副本置空。否则 ~NativeWindow 会拿
            // 这个悬空值二次 DestroyWindow；而 HWND 值会被随后新建的窗口复用，
            // 二次销毁会误伤新窗口（关窗后重开时新窗口 device 被连带析构 → 渲染
            // 访问悬空 dev_ 崩溃）。宿主回调不读本窗口 hwnd_，先置空安全。
            self->hwnd_ = nullptr;
            // 多窗口：最后一个窗口销毁才退出（由宿主决定）。
            // host_ 为空 = 应用正在退出、宿主已摘除 → 不回调也不投递退出消息
            if (self->host_ != nullptr && self->host_->OnWindowDestroyed()) PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
            // 最后一条消息：清掉 USERDATA，之后任何残留/复用都不会命中已析构 self
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
        case WM_PAINT:
            ValidateRect(hwnd, nullptr);   // 绘制由渲染循环按需全量完成（10-Rendering D2）
            return 0;
        case WM_ERASEBKGND:
            return 1;                       // 抑制闪烁：每帧全窗重绘
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) self->host_->OnResized();
            return 0;
        case WM_ACTIVATE:
            // 窗口激活状态：失活（切到别的应用）→ 上层让编辑控件失焦，光标停闪
            self->host_->OnActivated(LOWORD(wp) != WA_INACTIVE);
            return 0;
        case WM_NCCALCSIZE: {
            // 无边框窗口：客户区覆盖整个窗口矩形（不做系统边框扣减）。
            //   WM_NCCALCSIZE(wParam=TRUE) 的 rgrc[0] **入参是系统建议的新窗口
            //   矩形**，出参才是客户区矩形；rgrc[1] 是**上一次**的窗口矩形。
            //   因此"无边框"只需原样保留 rgrc[0] 并返回 0（不调用 DefWindowProc
            //   去扣边框）—— 绝不能写 rgrc[0] = rgrc[1]：那会把客户区设成旧尺寸，
            //   最小化后还原时 rgrc[1] 正是离屏的图标矩形（-32000,…，199×34），
            //   客户区被压成 199×34 → 内容画不进去，窗口一片空白。
            if (wp && self->borderless_) {
                return 0;   // 原样保留 rgrc[0] → 客户区 = 整个窗口矩形
            }
            break;
        }
        case WM_GETMINMAXINFO: {
            // 无边框窗口最大化：系统默认把窗口放到比工作区还大（边框外扩），
            // 底边/右边被屏幕切掉 → 手动约束到工作区（最大化后内容正好铺满）。
            if (self->borderless_) {
                const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(mon, &mi)) {
                    auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
                    // ptMaxPosition 相对显示器原点；ptMaxSize = 工作区尺寸
                    mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                    mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                    mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                    mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
                    // 业务放宽了最大跟踪尺寸：允许 SetWindowPos 把窗口设得比屏幕大
                    // （例如需要整体超出工作区的可缩放浮窗），否则系统会静默截断。
                    if (self->maxTrackSize_ > 0) {
                        mmi->ptMaxTrackSize.x = self->maxTrackSize_;
                        mmi->ptMaxTrackSize.y = self->maxTrackSize_;
                    }
                }
                return 0;
            }
            break;
        }
        case WM_NCRBUTTONUP: {
            // 无边框窗口：右键标题栏 → 弹系统菜单（还原 / 移动 / 大小 / 最小化 /
            // 最大化 / 关闭）。WS_POPUP 没有系统标题栏，DefWindowProc 不知道该
            // 在哪弹菜单，必须自己来。wParam 就是 WM_NCHITTEST 报的命中码。
            if (wp == HTCAPTION && self->borderless_) {
                const int sx = static_cast<int>(static_cast<short>(LOWORD(lp)));
                const int sy = static_cast<int>(static_cast<short>(HIWORD(lp)));
                if (HMENU menu = GetSystemMenu(hwnd, FALSE)) {
                    // TPM_RETURNCMD：拿菜单项 ID 自己转发成 WM_SYSCOMMAND，
                    // 不依赖系统菜单的自动派发；SC_* 由 DefWindowProc 执行
                    // （移动 / 缩放是系统模态循环，最小化 / 关闭走 WM_CLOSE 等）。
                    const int cmd = static_cast<int>(TrackPopupMenuEx(
                        menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
                        sx, sy, hwnd, nullptr));
                    if (cmd != 0) SendMessageW(hwnd, WM_SYSCOMMAND, static_cast<WPARAM>(cmd), 0);
                }
                return 0;
            }
            break;   // 系统边框窗口交回 DefWindowProc（它本来就会弹系统菜单）
        }
        case WM_NCLBUTTONDBLCLK: {
            // 无边框窗口：双击拖动区（标题栏）→ 最大化 / 还原。
            // 默认落回系统：DefWindowProc 见 HTCAPTION + WS_MAXIMIZEBOX 会发
            // SC_MAXIMIZE / SC_RESTORE（原生标题栏双击行为）。
            // 关掉时**吃掉这条消息**，不让它落回系统 → 双击无反应。
            // 只吃 DBLCLK：单击拖动、右键系统菜单、第一击激活窗口都不受影响。
            if (wp == HTCAPTION && self->borderless_ && !self->dblClickMaximize_) {
                return 0;
            }
            break;
        }
        case WM_NCHITTEST: {
            // 非客户区命中：上层把"标题栏 / 边框热区"报给系统，由系统接管
            // 拖标题栏移动窗口、拖边框缩放 —— 业务不必自己处理鼠标与移动逻辑。
            // lParam 是屏幕坐标 → 客户区 DIP。
            const int sx = static_cast<int>(static_cast<short>(LOWORD(lp)));
            const int sy = static_cast<int>(static_cast<short>(HIWORD(lp)));
            POINT sp{sx, sy};
            ScreenToClient(hwnd, &sp);
            const float s = self->scale_;
            int hit = HTCLIENT;
            if (self->host_->OnNcHitTest(Vec2{sp.x / s, sp.y / s}, hit)) return hit;
            break;   // 未命中热区 → 默认命中测试
        }
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            self->host_->OnPointerMove(self->DipFromLParam(lp));
            return 0;
        }
        case WM_SETCURSOR: {
            // 命中码（LOWORD(lp)）为缩放热区（HTLEFT..HTBOTTOMRIGHT）时交回系统：
            // DefWindowProc 据此显示 IDC_SIZEWE / IDC_SIZENS / 对角光标。
            // 若继续走客户区命中链，铺满到窗口边缘的元素（如编辑器 I-beam）会
            // 抢先设光标并返回 TRUE，导致边框缩放光标失效。
            const int hit = LOWORD(lp);
            if (hit >= HTLEFT && hit <= HTBOTTOMRIGHT) break;

            // 指针形态：系统每次鼠标移动后都会发 WM_SETCURSOR 并把光标重置为
            // 箭头 —— 要显示 I-beam 必须在消息里设置。
            // 注意：lParam 里的坐标不可靠（实测取到的是负值 → 命中测试失败），
            // 一律用 GetCursorPos 取屏幕坐标再换算到客户区。
            POINT sp{};
            ::GetCursorPos(&sp);
            ::ScreenToClient(hwnd, &sp);
            const float s = self->scale_;
            if (self->host_->OnSetCursor(Vec2{sp.x / s, sp.y / s})) return TRUE;
            break;
        }
        case WM_MOUSELEAVE:
            self->host_->OnPointerLeave();
            return 0;
        case WM_MOUSEWHEEL: {
            // 滚轮坐标是屏幕坐标 → 客户区 DIP
            POINT pt{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
            ScreenToClient(hwnd, &pt);
            const float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
            const bool horizontal = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            self->host_->OnMouseWheel(Vec2{pt.x / self->scale_, pt.y / self->scale_}, delta, horizontal);
            return 0;
        }
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);               // 窗口外抬起也能收到（06-Events R6 的最小形态）
            self->host_->OnPointerButton(self->DipFromLParam(lp), PointerButton::Left, true);
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            self->host_->OnPointerButton(self->DipFromLParam(lp), PointerButton::Left, false);
            return 0;
        case WM_RBUTTONDOWN:
            // 右键按下：派发元素级 PointerDown（App.cpp 只派事件，不动 pressed / 焦点 / 捕获）
            self->host_->OnPointerButton(self->DipFromLParam(lp), PointerButton::Right, true);
            return 0;
        case WM_RBUTTONUP:
            // 右键抬起交给业务决定是否弹菜单（框架不自动挂钩 WM_CONTEXTMENU）
            self->host_->OnPointerButton(self->DipFromLParam(lp), PointerButton::Right, false);
            return 0;
        case WM_MBUTTONDOWN:
            // 中键按下：同右键，只派元素级 PointerDown
            self->host_->OnPointerButton(self->DipFromLParam(lp), PointerButton::Middle, true);
            return 0;
        case WM_MBUTTONUP:
            // 中键抬起：只派元素级 PointerUp
            self->host_->OnPointerButton(self->DipFromLParam(lp), PointerButton::Middle, false);
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            // 修饰键状态取自键盘（VK_* 高位 = 按下）
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            self->host_->OnKeyDown(static_cast<int>(wp), ctrl, shift, alt);
            if (msg == WM_SYSKEYDOWN) return DefWindowProcW(hwnd, msg, wp, lp);
            return 0;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            self->host_->OnKeyUp(static_cast<int>(wp), ctrl, shift, alt);
            if (msg == WM_SYSKEYUP) return DefWindowProcW(hwnd, msg, wp, lp);
            return 0;
        }
        case WM_CHAR:
        case WM_SYSCHAR:
        case WM_IME_CHAR: {
            const wchar_t ch = static_cast<wchar_t>(wp);
            if (ch != 0) self->host_->OnChar(ch);
            // WM_IME_CHAR 必须吃掉：否则 DefWindowProc 会再生成一个 WM_CHAR，
            // 同一个字符被插入两次（IME 提交）。
            return 0;
        }
        case WM_IME_STARTCOMPOSITION: {
            // 候选窗口定位：TSF 输入法（微软拼音 Win11 等）在非 TSF 应用（CUAS）
            // 里并不只看系统 caret —— 它按「组合窗口位置」锚定候选窗（CUAS 下组合
            // 串/候选窗由输入法自己在锚点处绘制，且二者是同一个复合窗口：拼音行
            // 在上、候选列表紧贴其下（+1px 边框 + 候选高），整体随锚点 1:1 移动）。
            // 应用不设置组合窗口时该位置默认为 (0,0)，表现为候选窗固定跑到整个
            // 屏幕左上角。
            //
            // 锚点 = 复合窗口顶边（= 拼音行顶）。要让拼音字母与已输入文本的
            // **底（基线）对齐**、候选列表落在光标行下方：
            //   · 输入法自绘的拼音行字形底距其顶约 12 DIP（行高约 17 DIP），
            //     把锚点放在「文本基线 - 12 DIP」→ 拼音字形底压在基线上，
            //     整行与输入文本同行（下划线贴行底）；
            //   · 候选列表紧随拼音行之下（拼音行顶 + 约 22 DIP），自然落在
            //     光标下方、不盖住正在输入的文字。
            // 实测（125%）：复合窗口顶=锚点 y；字形墨迹 +4..+15px；下划线 +20px；
            // 候选列表顶 +22px。
            if (self->caretActive_) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    const int lineH = self->caretHeight_ > 0 ? self->caretHeight_ : 1;
                    const int baseline = self->caretBaseline_ > 0 ? self->caretBaseline_
                                                                   : lineH * 4 / 5;
                    const int glyphBottom = static_cast<int>(12.f * self->scale_ + 0.5f);
                    const int anchorY = self->caretY_ + baseline - glyphBottom;
                    const POINT cfPt{self->caretX_, anchorY};
                    COMPOSITIONFORM cf{};
                    cf.dwStyle = CFS_POINT;
                    cf.ptCurrentPos = cfPt;
                    ImmSetCompositionWindow(himc, &cf);

                    // 候选窗（传统 IMM 输入法会独立定位；CUAS 复合窗忽略 x/y，
                    // 仍传同一锚点并排除光标行矩形）。
                    CANDIDATEFORM cand{};
                    cand.dwIndex = 0;
                    cand.dwStyle = CFS_EXCLUDE;
                    cand.ptCurrentPos = cfPt;
                    cand.rcArea = RECT{
                        self->caretX_, self->caretY_,
                        self->caretX_ + 1, self->caretY_ + lineH,
                    };
                    ImmSetCandidateWindow(himc, &cand);
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;   // 其余交 DefWindowProc
        }
        case WM_IME_REQUEST: {
            // 组合期间输入法会发 IMR_QUERYCHARPOSITION 询问「字符位置」
            // （手写 / 其他 IMM 输入法也用它定位候选与插入点）。不响应时
            // DefWindowProc 返回 FALSE，结构体保持全 0。按当前插入点作答：
            //   pt          = 插入点左上角（屏幕坐标）
            //   cLineHeight = 光标行高（像素）
            //   rcDocument  = 可编辑区域（客户区，屏幕坐标）
            if (wp == IMR_QUERYCHARPOSITION && lp != 0) {
                auto* pos = reinterpret_cast<IMECHARPOSITION*>(lp);
                if (!self->caretActive_ || pos->dwSize < sizeof(IMECHARPOSITION)) return FALSE;
                POINT pt{self->caretX_, self->caretY_};
                ClientToScreen(hwnd, &pt);
                pos->pt = pt;
                pos->cLineHeight = static_cast<UINT>(self->caretHeight_ > 0 ? self->caretHeight_ : 1);
                RECT rc{};
                GetClientRect(hwnd, &rc);
                MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&rc), 2);
                pos->rcDocument = rc;
                return TRUE;
            }
            break;
        }
        case WM_APP:
            return 0;   // Dispatcher 唤醒消息：只需唤醒泵，排空在主循环 [调度] 步
        case WM_TIMER:
            self->host_->OnTimer(static_cast<uintptr_t>(wp));
            return 0;
        case WM_DPICHANGED: {
            const float newScale = static_cast<float>(HIWORD(wp)) / 96.0f;
            if (newScale == self->scale_) return 0;      // 幂等（12-Windowing §7.2-2）
            const Vec2 dipBefore = self->ClientSizeDip();   // 旧缩放 + 旧物理尺寸
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            // **先换缩放系数，再调 SetWindowPos** —— SetWindowPos 会**同步**发出
            // WM_SIZE，那时若缩放仍是旧值，WM_SIZE 会用旧缩放算出错误的客户区
            // DIP（例：320 物理 ÷ 1.5 = 213），布局盒缩小一圈、文字挤到一角，
            // 随后 dipBefore/dipAfter 相等又判定"尺寸没变"而不重排 → 错位定格。
            // 先换缩放后，WM_SIZE 拿到的是正确 DIP 尺寸（12-Windowing §7.2）。
            self->scale_ = newScale;
            self->host_->OnDpiScaleChanging(newScale);
            // 系统建议矩形直接采用，不自算尺寸，否则窗口会跳变（§4-2）
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            const Vec2 dipAfter = self->ClientSizeDip();    // 新缩放 + 新物理尺寸
            const bool dipChanged = dipBefore.x != dipAfter.x || dipBefore.y != dipAfter.y;
            self->host_->OnDpiChanged(newScale, ToDip(*suggested, newScale), dipChanged);
            return 0;
        }
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace dui
