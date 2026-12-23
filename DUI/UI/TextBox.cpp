// ============================================================================
//  DUI/UI/TextBox.cpp — 文本编辑控件的实现
//
//  编辑核心：文本 / 光标 / 选区 / 撤销栈 / 剪贴板；渲染：选区 → 文本 → 光标。
//  排版走 text::Engine（段落缓存 + 命中测试几何）；遮罩用 ●（U+25CF）。
// ============================================================================

#include "UI/UI.h"

#include <algorithm>
#include <cmath>

#include "Core/Clipboard.h"
#include "Graphics/Graphics.h"
#include "Graphics/TextEngine.h"
#include "UI/ScrollBar.h"
#include "UI/TextUtil.h"

namespace dui {

namespace {

constexpr size_t kMaxUndo = 100;
constexpr float kMinBoxWidth = 120.f;      // 单行输入框最小自然宽（DIP）
constexpr float kMinAreaWidth = 200.f;     // 多行输入框最小自然宽（DIP）
constexpr float kMinAreaHeight = 80.f;     // 多行输入框最小自然高（DIP）
// 连击判定（双击选词 / 三击选行）：窗口类没开 CS_DBLCLKS，收不到
// WM_LBUTTONDBLCLK，故按"时间 + 位置"自行判定（与 dui::Text 同一套规则）。
constexpr uint64_t kDoubleClickMs = 500;
constexpr float kClickSlopDip = 4.f;       // 连击的位置容差

text::Paragraph* ParaOf(void* p) { return static_cast<text::Paragraph*>(p); }

bool InRect(const Rect& r, const Vec2& p) {
    return p.x >= r.x && p.x <= r.Right() && p.y >= r.y && p.y <= r.Bottom();
}

// 代理对判定与按码点移动：见 UI/TextUtil.h（seg 命名空间，Text 与 TextBox 共用）
using seg::IsHighSurrogate;
using seg::IsLowSurrogate;
using seg::NextIndex;

// 换行归一：\r\n / \r → \n
String NormalizeNewlines(const String& s) {
    String out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\r') {
            if (i + 1 < s.size() && s[i + 1] == L'\n') ++i;
            out.push_back(L'\n');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

// 光标所在行：行首 <= index 的最后一行
int LineOf(const std::vector<text::LineInfo>& lines, uint32_t index) {
    int result = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].start <= index) result = static_cast<int>(i);
        else break;
    }
    return result;
}

}  // namespace

// ---------------------------------------------------------------------------
// 构造 / 析构
// ---------------------------------------------------------------------------

TextBox::TextBox(bool password) : password_(password) {
    SetFocusable(true);   // Tab 链成员；点击取得焦点（App 层）
}

TextBox::~TextBox() {
    text::Engine::Get().Discard(ParaOf(para_));
}

// ---------------------------------------------------------------------------
// 内容
// ---------------------------------------------------------------------------

void TextBox::SetText(const String& s) {
    text_ = NormalizeNewlines(s);
    RebuildDisplay();
    const uint32_t n = static_cast<uint32_t>(text_.size());
    caret_ = std::min(caret_, n);
    anchor_ = std::min(anchor_, n);
    hasPendingCaretPoint_ = false;
    undo_.clear();
    redo_.clear();
    NotifyChanged();
}

void TextBox::SetText(const wchar_t* s) { SetText(String(s != nullptr ? s : L"")); }

void TextBox::Clear() { SetText(String()); }

void TextBox::SetPassword(bool on) {
    if (on == password_) return;
    password_ = on;
    RebuildDisplay();
    MarkDirty(kFlagLayout | kFlagPaint);
}

void TextBox::SetMaskChar(wchar_t ch) {
    if (ch == maskChar_) return;
    maskChar_ = ch;
    RebuildDisplay();
    MarkDirty(kFlagLayout | kFlagPaint);
}

void TextBox::RebuildDisplay() {
    if (!password_) {
        display_ = text_;
        return;
    }
    display_.assign(text_.size(), maskChar_);
}

// 掩码文本的垂直居中补偿（排版就绪后调用）。
//
// bullet 类掩码字符（'•'/'●'）的字形墨迹紧贴基线（圆心几乎与基线齐平），
// 按基线对齐绘制会明显偏下：圆点不在行高中心，与贯穿整行的光标条错位。
// 做法：量出掩码字形的墨迹中心（相对基线），补偿到**行高中心** —— 与光标条
// （行顶→行底）的中部一致，也与普通输入框里文字的视觉位置一致。
void TextBox::UpdateMaskOffset() const {
    maskDy_ = 0.f;
    if (!password_) return;
    auto* para = ParaOf(para_);
    if (para == nullptr || para->layout == nullptr) return;
    // 缓存：补偿只取决于字体度量与行几何 → 段落 layout / 字号 / 掩码字符不变则跳过
    // （否则每帧都要重跑一次字形测量）
    if (maskLayout_ == para->layout && maskFontSize_ == para->fontSize &&
        maskCharUsed_ == maskChar_) {
        maskDy_ = maskDyCached_;
        return;
    }
    maskDyCached_ = 0.f;
    std::vector<text::LineInfo> lines;
    text::Engine::Get().LineInfos(para, lines);
    if (!lines.empty()) {
        // 目标：行高中心（相对基线，向上为正）
        const float target = lines[0].baseline - lines[0].height * 0.5f;
        float ink = 0.f;
        if (text::Engine::Get().GlyphInkCenterDip(para, maskChar_, ink)) {
            // 圆心相对基线 = ink；整段下移 dy 后 = ink - dy → 令其等于 target
            maskDyCached_ = ink - target;
        }
    }
    maskDy_ = maskDyCached_;
    maskLayout_ = para->layout;
    maskFontSize_ = para->fontSize;
    maskCharUsed_ = maskChar_;
}

void TextBox::NotifyChanged() {
    ResetBlinkPhase();     // 输入后光标立即可见
    MarkDirty(kFlagLayout | kFlagPaint);
    if (onTextChanged_) onTextChanged_(text_);
}

// ---------------------------------------------------------------------------
// 光标与选区
// ---------------------------------------------------------------------------

void TextBox::SetCaret(uint32_t index) {
    const uint32_t n = static_cast<uint32_t>(text_.size());
    caret_ = anchor_ = std::min(index, n);
    hasPendingCaretPoint_ = false;
    goalX_ = -1.f;
    ResetBlinkPhase();
    EnsureCaretVisible();
    MarkDirty(kFlagPaint);
}

void TextBox::SetCaretFromPoint(Vec2 ptAbs) {
    if (ParaOf(para_) == nullptr) {
        // 还没排过版（刚创建、首帧布局未跑）→ 记下坐标，OnPaint 排版就绪后落位
        pendingCaretPoint_ = ptAbs;
        hasPendingCaretPoint_ = true;
        return;
    }
    hasPendingCaretPoint_ = false;
    SetCaret(HitTestIndex(ptAbs));
}

String TextBox::SelectedText() const {
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    if (e <= s) return String();
    return text_.substr(s, e - s);
}

void TextBox::SelectAll() {
    anchor_ = 0;
    caret_ = static_cast<uint32_t>(text_.size());
    MarkDirty(kFlagPaint);
}

void TextBox::Deselect() {
    anchor_ = caret_;
    MarkDirty(kFlagPaint);
}

void TextBox::MoveTo(uint32_t index, bool extend) {
    const uint32_t n = static_cast<uint32_t>(text_.size());
    caret_ = std::min(index, n);
    if (!extend) anchor_ = caret_;
    ResetBlinkPhase();     // 移动光标后立即可见
    MarkDirty(kFlagPaint);
    EnsureCaretVisible();
}

void TextBox::MoveCaret(int delta, bool extend) {
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    uint32_t target;
    if (extend) {
        target = NextIndex(text_, caret_, delta);
    } else if (s != e) {
        target = (delta < 0) ? s : e;      // 有选区：先跳到选区端点
    } else {
        target = NextIndex(text_, caret_, delta);
    }
    goalX_ = -1.f;
    MoveTo(target, extend);
}

void TextBox::MoveCaretLine(int delta, bool extend) {
    auto* para = ParaOf(para_);
    if (para == nullptr) return;
    std::vector<text::LineInfo> lines;
    text::Engine::Get().LineInfos(para, lines);
    if (lines.empty()) return;
    const int line = LineOf(lines, caret_);
    const int target = line + delta;
    if (target < 0 || target >= static_cast<int>(lines.size())) {
        MoveTo(delta < 0 ? 0u : static_cast<uint32_t>(text_.size()), extend);
        return;
    }
    // 目标列：沿用记录的目标列，否则取当前光标 x
    float x = goalX_;
    if (x < 0.f) {
        Rect cr;
        x = text::Engine::Get().CaretRect(para, caret_, cr) ? cr.x : 0.f;
    }
    goalX_ = x;
    const text::LineInfo& li = lines[static_cast<size_t>(target)];
    const uint32_t idx = text::Engine::Get().HitTestPoint(para, Vec2{x, li.top + li.height * 0.5f});
    MoveTo(idx, extend);
}

void TextBox::MoveToLineEdge(bool toEnd, bool extend, bool whole) {
    if (whole) {
        MoveTo(toEnd ? static_cast<uint32_t>(text_.size()) : 0u, extend);
        goalX_ = -1.f;
        return;
    }
    auto* para = ParaOf(para_);
    if (para == nullptr) return;
    std::vector<text::LineInfo> lines;
    text::Engine::Get().LineInfos(para, lines);
    if (lines.empty()) return;
    const text::LineInfo& li = lines[static_cast<size_t>(LineOf(lines, caret_))];
    MoveTo(toEnd ? li.end : li.start, extend);
    goalX_ = -1.f;
}

// ---------------------------------------------------------------------------
// 双击选词 / 三击选行（M5.73）
// ---------------------------------------------------------------------------

// 双击：选中 index 所在的词。
// 按**显示文本**分词（display_）而非真实文本：密码模式下显示全是掩码字符 →
// 词边界退化成单个掩码符，不会因选区长度泄漏真实内容的词结构。
void TextBox::SelectWordAt(uint32_t index) {
    const uint32_t n = static_cast<uint32_t>(display_.size());
    if (n == 0) return;
    index = seg::SnapToCodePoint(display_, std::min(index, n - 1));
    uint32_t a = 0, b = 0;
    seg::SameClassSpan(display_, index, a, b);
    anchor_ = a;
    caret_ = b;
}

// 三击：选中 index 所在的**显示行**（软换行后的视觉行，与排版结果一致）。
// 行尾不含换行符（text::LineInfo::end 的定义），故不会把 '\n' 选进去。
void TextBox::SelectLineAt(uint32_t index) {
    auto* para = ParaOf(para_);
    if (para == nullptr) return;
    std::vector<text::LineInfo> lines;
    text::Engine::Get().LineInfos(para, lines);
    for (const text::LineInfo& li : lines) {
        if (index >= li.start && index <= li.end) {
            anchor_ = li.start;
            caret_ = li.end;
            return;
        }
    }
    // 没落到任何行（度量异常）→ 退回全选
    anchor_ = 0;
    caret_ = static_cast<uint32_t>(text_.size());
}

// ---------------------------------------------------------------------------
// 滚动条（M5.74）
//
// 内容超出可视区时出现滚动条：多行纵向（TextArea），单行横向（长文本）。
// 几何 / 配色与 Scroller 共用 UI/ScrollBar.h；滚动条**浮在内容之上**（overlay），
// 不占布局宽度 —— 免得"条出现 → 文字重排 → 条消失"的布局抖动。
// ---------------------------------------------------------------------------

float TextBox::MaxScrollX() const {
    if (multiline_) return 0.f;   // 多行自动换行 → 不会横向溢出
    auto* para = ParaOf(para_);
    if (para == nullptr) return 0.f;
    const Rect c = ContentBox();
    return std::max(0.f, para->size.x - c.w);
}

float TextBox::MaxScrollY() const {
    if (!multiline_) return 0.f;
    auto* para = ParaOf(para_);
    if (para == nullptr) return 0.f;
    const Rect c = ContentBox();
    // 亚像素容差：autoSize 多行框的内容盒高度是"自然内容高 + padding + border"
    // 反算回来的，浮点舍入可能留下极小正差；不兜住会误判溢出而常驻滚动条。
    const float overflow = para->size.y - c.h;
    return overflow > 0.5f ? overflow : 0.f;
}

bool TextBox::VerticalBarVisible() const {
    return MaxScrollY() > 0.f;
}

float TextBox::BarThickness(bool vertical, bool thumb) const {
    const Prop p = vertical ? (thumb ? Prop::ScrollbarThumbWidth : Prop::ScrollbarTrackWidth)
                            : (thumb ? Prop::ScrollbarThumbHeight : Prop::ScrollbarTrackHeight);
    return std::max(0.f, ResolveProperty(this, p).f);
}

Rect TextBox::VerticalTrackRect() const {
    // 贴**元素右缘**（浏览器语义：滚动条在 padding box 外缘）。
    // BorderBox-only → 轨道 = 元素盒内缩边框宽，
    // 滚动条贴在边框内侧、不压边框，也不像"贴内容盒右缘"那样隔着一段 padding。
    const Thickness bw = ValueAsThickness(ResolveProperty(this, Prop::BorderWidth));
    const Rect b = Bounds();
    const Rect inner{b.x + bw.left, b.y + bw.top,
                     std::max(0.f, b.w - bw.left - bw.right),
                     std::max(0.f, b.h - bw.top - bw.bottom)};
    return sb::VerticalTrackRect(inner, BarThickness(true, false));
}

Rect TextBox::VerticalThumbRect() const {
    const Rect c = ContentBox();
    const auto* para = ParaOf(para_);
    return sb::VerticalThumbRect(VerticalTrackRect(), BarThickness(true, true),
                                 para != nullptr ? para->size.y : 0.f, c.h, scrollY_);
}

// 指针是否在滑块上：Hover 态 = 指针在本控件内（离开时状态被清），
// 再用记录的指针位置判是否落在滑块矩形内
bool TextBox::ThumbHovered() const {
    if (!HasState(State::Hover)) return false;
    return InRect(VerticalThumbRect(), barPointer_);
}

// 滑块悬停态变化 → 标脏重绘（滑块为自绘，无状态变体，靠这里触发刷新）
void TextBox::RefreshThumbHover() {
    const bool hovered = ThumbHovered();
    if (hovered == thumbHover_) return;
    thumbHover_ = hovered;
    MarkDirty(kFlagPaint);
}

// 按样式画一段轨道或滑块：背景填充 + 可选边框（与 Scroller 同款）
void TextBox::PaintBar(graphics::Painter& p, const Rect& r, bool thumb, float scale) {
    if (r.w <= 0.f || r.h <= 0.f) return;
    const Prop bg  = thumb ? Prop::ScrollbarThumbBackgroundColor : Prop::ScrollbarTrackBackgroundColor;
    const Prop rad = thumb ? Prop::ScrollbarThumbCornerRadius : Prop::ScrollbarTrackCornerRadius;
    const Prop bc  = thumb ? Prop::ScrollbarThumbBorderColor : Prop::ScrollbarTrackBorderColor;
    const Prop bw  = thumb ? Prop::ScrollbarThumbBorderWidth : Prop::ScrollbarTrackBorderWidth;

    const float radius = ResolveProperty(this, rad).f;
    Color color = ResolveProperty(this, bg).u;
    // 滑块悬停 → 加深（只提 alpha）；轨道不变
    if (thumb && ThumbHovered()) color = sb::BoostAlpha(color, sb::kThumbHoverBoost);
    if (color != 0) p.FillRoundedRect(r, radius, color, 1.f, scale);

    const float border = ResolveProperty(this, bw).f;
    if (border > 0.f) {
        const Color borderColor = ResolveProperty(this, bc).u;
        if (borderColor != 0) p.StrokeRoundRect(r, radius, border, borderColor, scale);
    }
}

void TextBox::PaintScrollBars(graphics::Painter& p, float scale) {
    if (!VerticalBarVisible()) return;
    PaintBar(p, VerticalTrackRect(), false, scale);
    PaintBar(p, VerticalThumbRect(), true, scale);
}

bool TextBox::HitScrollBar(const Vec2& pt) {
    // 记录指针位置（与内容盒 / 滑块矩形同空间）供滑块悬停判定
    if (InRect(ContentBox(), pt)) {
        barPointer_ = pt;
        RefreshThumbHover();
    }
    return VerticalBarVisible() && InRect(VerticalTrackRect(), pt);
}

void TextBox::BeginBarDrag(Vec2 pt) {
    barDragActive_ = true;
    barDragStartPt_ = pt.y;
    barDragStartOffset_ = scrollY_;

    // 点在轨道空白处 → 直接跳页（Web 常见行为）
    const Rect track = VerticalTrackRect();
    const Rect thumb = VerticalThumbRect();
    if (pt.y < thumb.y || pt.y > thumb.Bottom()) {
        const float max = MaxScrollY();
        const float travel = std::max(1.f, track.h - thumb.h);
        const float frac = ((pt.y - track.y) - thumb.h * 0.5f) / travel;
        const float target = barDragStartOffset_ + std::clamp(frac, 0.f, 1.f) * max;
        scrollY_ = std::clamp(target, 0.f, max);
        barDragStartOffset_ = target;   // 跳页后以新位置为拖拽起点
        MarkDirty(kFlagPaint);
    }
}

void TextBox::UpdateBarDrag(Vec2 pt) {
    if (!barDragActive_) return;
    const Rect track = VerticalTrackRect();
    const Rect thumb = VerticalThumbRect();
    const float max = MaxScrollY();
    if (max <= 0.f) return;
    const float travel = std::max(1.f, track.h - thumb.h);
    const float target = barDragStartOffset_ + (pt.y - barDragStartPt_) / travel * max;
    scrollY_ = std::clamp(target, 0.f, max);
    MarkDirty(kFlagPaint);
}

void TextBox::EndBarDrag() {
    barDragActive_ = false;
}

// ---------------------------------------------------------------------------
// 编辑操作
// ---------------------------------------------------------------------------

void TextBox::PushUndo() {
    Snapshot s;
    s.text = text_;
    s.caret = caret_;
    s.anchor = anchor_;
    undo_.push_back(std::move(s));
    if (undo_.size() > kMaxUndo) undo_.erase(undo_.begin());
    redo_.clear();
}

void TextBox::InsertChar(wchar_t ch) {
    PushUndo();
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    if (e > s) text_.erase(s, e - s);
    text_.insert(s, 1, ch);
    caret_ = anchor_ = s + 1;
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
    EnsureCaretVisible();
}

void TextBox::DeleteBackward() {
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    if (e > s) {
        PushUndo();
        text_.erase(s, e - s);
        caret_ = anchor_ = s;
    } else {
        if (s == 0) return;
        PushUndo();
        uint32_t del = 1;
        if (s >= 2 && IsLowSurrogate(text_[s - 1]) && IsHighSurrogate(text_[s - 2])) del = 2;
        text_.erase(s - del, del);
        caret_ = anchor_ = s - del;
    }
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
    EnsureCaretVisible();
}

void TextBox::DeleteForward() {
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    const uint32_t n = static_cast<uint32_t>(text_.size());
    if (e > s) {
        PushUndo();
        text_.erase(s, e - s);
        caret_ = anchor_ = s;
    } else {
        if (s >= n) return;
        PushUndo();
        uint32_t del = 1;
        if (s + 1 < n && IsHighSurrogate(text_[s]) && IsLowSurrogate(text_[s + 1])) del = 2;
        text_.erase(s, del);
        caret_ = anchor_ = s;
    }
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
}

void TextBox::Copy() const {
    if (!HasSelection()) return;
    const String s = SelectedText();
    if (s.empty()) return;
    Clipboard::WriteText(s);
}

void TextBox::Cut() {
    if (!HasSelection()) return;
    PushUndo();
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    const String sel = text_.substr(s, e - s);
    Clipboard::WriteText(sel);
    text_.erase(s, e - s);
    caret_ = anchor_ = s;
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
    EnsureCaretVisible();
}

void TextBox::Paste() {
    String clip;
    if (!Clipboard::ReadText(clip) || clip.empty()) return;
    if (multiline_) {
        clip = NormalizeNewlines(clip);
    } else {
        for (wchar_t& c : clip) {   // 单行控件：换行折成空格
            if (c == L'\n' || c == L'\r') c = L' ';
        }
    }
    PushUndo();
    const uint32_t s = SelectionStart();
    const uint32_t e = SelectionEnd();
    if (e > s) text_.erase(s, e - s);
    text_.insert(s, clip);
    caret_ = anchor_ = s + static_cast<uint32_t>(clip.size());
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
    EnsureCaretVisible();
}

void TextBox::Undo() {
    if (undo_.empty()) return;
    Snapshot cur;
    cur.text = text_;
    cur.caret = caret_;
    cur.anchor = anchor_;
    redo_.push_back(std::move(cur));
    const Snapshot s = undo_.back();
    undo_.pop_back();
    text_ = s.text;
    const uint32_t n = static_cast<uint32_t>(text_.size());
    caret_ = std::min(s.caret, n);
    anchor_ = std::min(s.anchor, n);
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
    EnsureCaretVisible();
}

void TextBox::Redo() {
    if (redo_.empty()) return;
    Snapshot cur;
    cur.text = text_;
    cur.caret = caret_;
    cur.anchor = anchor_;
    undo_.push_back(std::move(cur));
    const Snapshot s = redo_.back();
    redo_.pop_back();
    text_ = s.text;
    const uint32_t n = static_cast<uint32_t>(text_.size());
    caret_ = std::min(s.caret, n);
    anchor_ = std::min(s.anchor, n);
    goalX_ = -1.f;
    RebuildDisplay();
    NotifyChanged();
    EnsureCaretVisible();
}

// ---------------------------------------------------------------------------
// 几何
// ---------------------------------------------------------------------------

Rect TextBox::ContentBox() const {
    return ContentRectOf(this);
}

Vec2 TextBox::TextOrigin() const {
    const Rect c = ContentBox();
    // 文本原点（绘制 / 命中 / 光标 / IME 共用同一原点）
    float dy = 0.f;
    auto* para = ParaOf(para_);
    if (para != nullptr) {
        if (multiline_) {
            // 多行：文本顶对齐（文档语义）；仅掩码字符需要垂直补偿
            dy = maskDy_;
        } else {
            // 单行：文本**行盒**在内容盒内垂直居中（输入框语义）。
            // 刻意不按墨迹中心补偿（那是静态 Text 标签的口径）：选区高亮画的是整行矩形，
            // 若按墨迹居中（雅黑墨迹在行盒内偏下 1~2 DIP），高亮块会相对输入框偏上，
            // 选中态看起来就像文字没垂直居中。行盒居中则高亮与框上下留白均等。
            const float lineH = para->size.y;
            dy = (c.h - lineH) * 0.5f + maskDy_;  // maskDy_ 仅密码模式非零（对齐掩码圆点到行盒中心）
        }
    }
    // 水平对齐（TextAlign）：与 Text::TextOriginWith 同一口径 —— 段落按自然宽左排，
    // 绘制期在内容盒剩余宽度内整体平移。绘制/命中/光标/IME 共用一个原点，故一起偏移。
    // 文本比内容盒宽时剩余为 0（退化为左对齐），横向滚动行为不受影响。
    float dx = 0.f;
    if (!multiline_ && para != nullptr) {
        const uint32_t align = ResolveProperty(this, Prop::TextAlign).u;
        const float extra = std::max(0.f, c.w - para->size.x);
        if (align == static_cast<uint32_t>(TextAlign::Center)) dx = extra * 0.5f;
        else if (align == static_cast<uint32_t>(TextAlign::End)) dx = extra;
    }
    return Vec2{c.x + dx - scrollX_, c.y - scrollY_ + dy};
}

uint32_t TextBox::HitTestIndex(const Vec2& ptAbs) const {
    auto* para = ParaOf(para_);
    if (para == nullptr) return 0;
    const Vec2 o = TextOrigin();
    return text::Engine::Get().HitTestPoint(para, Vec2{ptAbs.x - o.x, ptAbs.y - o.y});
}

void TextBox::ClampScroll() {
    if (ParaOf(para_) == nullptr) {
        scrollX_ = 0.f;
        scrollY_ = 0.f;
        return;
    }
    if (multiline_) {
        scrollX_ = 0.f;
        scrollY_ = std::clamp(scrollY_, 0.f, MaxScrollY());
    } else {
        scrollY_ = 0.f;
        scrollX_ = std::clamp(scrollX_, 0.f, MaxScrollX());
    }
}

void TextBox::EnsureCaretVisible() {
    auto* para = ParaOf(para_);
    if (para == nullptr) return;
    Rect cr;
    if (!text::Engine::Get().CaretRect(para, caret_, cr)) return;
    const Rect c = ContentBox();
    const float caretX = c.x + cr.x - scrollX_;
    if (caretX < c.x) {
        scrollX_ -= (c.x - caretX);
    } else if (caretX + cr.w > c.Right()) {
        scrollX_ += (caretX + cr.w - c.Right());
    }
    if (multiline_) {
        const float caretY = c.y + cr.y - scrollY_ + maskDy_;
        if (caretY < c.y) {
            scrollY_ -= (c.y - caretY);
        } else if (caretY + cr.h > c.Bottom()) {
            scrollY_ += (caretY + cr.h - c.Bottom());
        }
    }
    ClampScroll();
}

// ---------------------------------------------------------------------------
// 测量与绘制
// ---------------------------------------------------------------------------

Vec2 TextBox::MeasureContent(const StyleContext& ctx, const Vec2& contentAvail) const {
    text::Engine& en = text::Engine::Get();
    const uint32_t weight = dui::DWriteWeight(ResolveProperty(this, Prop::FontWeight, ctx).u);
    // 换行宽：多行按内容宽（显式 Width 优先），单行不限宽
    float wrapW = 1e6f;
    if (multiline_) {
        StyleValue wv;
        if (TryResolve(this, Prop::Width, ctx, wv)) {
            const Thickness pad = ResolvedPadding();
            const Thickness bw = ValueAsThickness(ResolveProperty(this, Prop::BorderWidth, ctx));
            wrapW = wv.f - pad.left - pad.right - bw.left - bw.right;
        } else {
            // NoWrap = 禁软折行（显式 \n 照常分行）：行不被可用宽折断，编辑框
            // 随最长行长宽 —— 与"不写 Width 的 autoSize 多行编辑框"配套。
            const bool noWrap = ResolveProperty(this, Prop::NoWrap, ctx).u != 0;
            wrapW = noWrap ? 1e6f : contentAvail.x;
        }
        if (wrapW <= 0.f) wrapW = 1.f;
    }
    text::ShapeInput in;
    in.text = display_.c_str();
    in.fontSize = ctx.fontSize;
    in.weight = weight;
    in.lineHeight = ctx.lineHeight;
    in.maxWidth = wrapW;
    in.family = ctx.family;
    in.letterSpacing = ctx.letterSpacing;   // 字距（继承属性）
    in.wordSpacing = ctx.wordSpacing;       // 词距（继承属性）
    // 斜体（继承属性）/ 文本装饰（不继承）：整段默认，run 级由富文本路径覆盖
    in.italic = ResolveProperty(this, Prop::Italic, ctx).u != 0;
    const uint32_t deco = ResolveProperty(this, Prop::TextDecoration, ctx).u;
    in.underline = dui::HasDecoration(deco, dui::TextDecoration::Underline);
    in.strike = dui::HasDecoration(deco, dui::TextDecoration::LineThrough);
    para_ = en.Shape(ParaOf(para_), in);
    baseline_ = ParaOf(para_) != nullptr ? ParaOf(para_)->baseline : -1.f;
    UpdateMaskOffset();
    Vec2 size = ParaOf(para_) != nullptr ? ParaOf(para_)->size : Vec2{};
    if (!multiline_) {
        size.x = std::max(size.x, kMinBoxWidth);
        size.y = std::max(size.y, ctx.fontSize * ctx.lineHeight);
    } else {
        // 多行最小自然尺寸：样式 MinWidth/MinHeight 优先（覆盖默认下限）——
        // "起始小框、随输入生长"的 autoSize 编辑框（截图文本工具）用小值起步；
        // 未设置时保持 200×80 的默认下限，行为不变。
        float minW = kMinAreaWidth, minH = kMinAreaHeight;
        StyleValue mv;
        if (TryResolve(this, Prop::MinWidth, ctx, mv))  minW = mv.f;
        if (TryResolve(this, Prop::MinHeight, ctx, mv)) minH = mv.f;
        size.x = std::max(size.x, minW);
        size.y = std::max(size.y, minH);
    }
    return size;
}

bool TextBox::ContentClipRect(Rect& out) const {
    out = ContentBox();
    return out.w > 0.f && out.h > 0.f;
}

void TextBox::OnFocusChanged(bool focused) {
    // 取得焦点（Tab 进入）：光标置于文本末尾（点击进入时随后由指针事件定位）
    if (focused) {
        // 已由 SetCaretFromPoint 记下待落位坐标时不要先改到文末（会清掉待落位标记）
        if (!HasSelection() && !hasPendingCaretPoint_)
            SetCaret(static_cast<uint32_t>(text_.size()));
    } else {
        // 失焦 → 清除选区（否则选区底色留在失焦控件上；且不可见的选区会让
        // 再次聚焦后的 Delete/输入替换掉用户看不见的内容）
        Deselect();
    }
    caretVisible_ = true;
    MarkDirty(kFlagPaint);   // 光标的显示/隐藏随焦点变化
}

// 闪烁节拍（框架定时器驱动，500ms 一次）：光标持续闪烁
bool TextBox::OnBlink() {
    if (!HasFocus()) {
        caretVisible_ = true;
        return false;         // 已失焦 → 不再需要节拍
    }
    caretVisible_ = !caretVisible_;
    MarkDirty(kFlagPaint);
    return true;
}

void TextBox::ResetBlinkPhase() {
    caretVisible_ = true;
}

// 插入点矩形（客户区 DIP）：IME 候选窗口跟随光标。
// 矩形覆盖光标所在行的**整行**（行顶 → 行底）：IME 依系统 caret 的**底边**摆放
// 候选窗口，若 caret 只有 1px 高（零高度插入点），输入法会把候选窗整体下移一整行
// （观感：候选窗离光标很远、压在下方面板上）；底边落在行底则候选窗顶边紧贴
// 本行下沿，不会盖住刚输入的文字。
bool TextBox::InsertionPoint(Rect& outRect, float* outBaseline) const {
    auto* para = ParaOf(para_);
    if (para == nullptr) return false;
    Rect cr;
    if (!text::Engine::Get().CaretRect(para, caret_, cr)) return false;
    const Vec2 o = TextOrigin();

    float top = cr.y;             // 行顶（兜底：取 caret 自身的 y）
    float height = cr.h * 0.8f;   // 兜底：行高的经验比例
    float baseline = 0.f;         // 相对行顶（DIP）；0 = 未知
    std::vector<text::LineInfo> lines;
    text::Engine::Get().LineInfos(para, lines);
    if (!lines.empty()) {
        const uint32_t idx = std::min(caret_, static_cast<uint32_t>(text_.size()));
        size_t line = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].start <= idx) line = i; else break;
        }
        top = lines[line].top;
        height = lines[line].height;   // 覆盖整行 → caret 底边 = 行底
        baseline = lines[line].baseline;
    }
    if (!(height > 0.f)) height = cr.h * 0.8f;
    outRect = Rect{o.x + cr.x, o.y + top, 1.f, height};
    if (outBaseline != nullptr) *outBaseline = baseline;
    return true;
}

void TextBox::OnPaint(graphics::Painter& p, const StyleContext& ctx, float scale) {
    auto* para = ParaOf(para_);
    if (para == nullptr) return;
    // 夹紧滚动偏移：内容变短 / 控件变矮后旧偏移可能越界（滑块位置会算错）。
    // EnsureCaretVisible 里也夹一次，但那只在光标相关路径上触发。
    ClampScroll();
    // 结算 SetCaretFromPoint 记下的落点（放在画选区/文本/光标之前 → 首帧即正确）。
    if (hasPendingCaretPoint_) {
        hasPendingCaretPoint_ = false;
        caret_ = anchor_ = std::min(HitTestIndex(pendingCaretPoint_),
                                    static_cast<uint32_t>(text_.size()));
        goalX_ = -1.f;
        caretVisible_ = true;
        EnsureCaretVisible();
    }
    const Vec2 origin = TextOrigin();
    const Color textColor = ResolveProperty(this, Prop::Color, ctx).u;

    // 选区
    if (HasSelection()) {
        std::vector<Rect> rects;
        text::Engine::Get().SelectionRects(para, SelectionStart(), SelectionEnd(), rects);
        const Color sel = ResolveProperty(this, Prop::SelectionColor, ctx).u;
        for (const Rect& r : rects) {
            p.FillRoundedRect(Rect{origin.x + r.x, origin.y + r.y, r.w, r.h}, 0.f, sel, 1.f, scale);
        }
    }

    // 文本
    text::Engine::Get().Draw(para, p, scale, origin, textColor);

    // 光标色缓存给 PaintOverlay 画光标用（overlay 没有 StyleContext）。
    caretColor_ = textColor;
    StyleValue cv;
    if (TryResolveElement(this, Prop::CaretColor, cv)) caretColor_ = cv.u;
}

// 滚动条：画在**内容之上、裁剪之外**（父级上下文）—— 才能贴到元素右缘、
// 盖住 padding 区而不被内容裁剪切掉。
// 光标同理画在 overlay：autoSize 编辑框的内容盒右缘恰好等于文本自然宽，
// 行尾光标宽 1 DIP 会整条落在内容盒之外，被 OnPaint 的内容裁剪吃掉。
void TextBox::PaintOverlay(graphics::Painter& p, float scale) {
    PaintScrollBars(p, scale);

    // 光标（有焦点且处于可见相位时显示；闪烁由框架节拍驱动）
    auto* para = ParaOf(para_);
    if (para == nullptr || !HasFocus() || !caretVisible_) return;
    Rect cr;
    if (!text::Engine::Get().CaretRect(para, caret_, cr)) return;
    const Vec2 origin = TextOrigin();
    p.FillRoundedRect(Rect{origin.x + cr.x, origin.y + cr.y, cr.w, cr.h}, 0.f, caretColor_, 1.f,
                      scale);
}

// ---------------------------------------------------------------------------
// 事件：控件内部行为（Element 的 Handle* 钩子）
// ---------------------------------------------------------------------------

bool TextBox::HandleKeyDown(KeyEvent& ev) {
    const bool ctrl = ev.ctrl;
    const bool shift = ev.shift;
    switch (ev.key) {
    case VK_LEFT:
        MoveCaret(-1, shift);
        break;
    case VK_RIGHT:
        MoveCaret(+1, shift);
        break;
    case VK_UP:
        if (!multiline_) return false;
        MoveCaretLine(-1, shift);
        break;
    case VK_DOWN:
        if (!multiline_) return false;
        MoveCaretLine(+1, shift);
        break;
    case VK_HOME:
        MoveToLineEdge(false, shift, ctrl);
        break;
    case VK_END:
        MoveToLineEdge(true, shift, ctrl);
        break;
    case VK_BACK:
        DeleteBackward();
        break;
    case VK_DELETE:
        DeleteForward();
        break;
    case VK_RETURN:
        if (multiline_) {
            InsertChar(L'\n');
        } else if (onSubmit_) {
            onSubmit_();
        }
        break;
    case 'A':
        if (!ctrl) return false;
        SelectAll();
        break;
    case 'C':
        if (!ctrl) return false;
        Copy();
        break;
    case 'X':
        if (!ctrl) return false;
        Cut();
        break;
    case 'V':
        if (!ctrl) return false;
        Paste();
        break;
    case 'Z':
        if (!ctrl) return false;
        Undo();
        break;
    case 'Y':
        if (!ctrl) return false;
        Redo();
        break;
    default:
        return false;   // 未消费 → 继续冒泡（Tab 等由框架处理）
    }
    ev.handled = true;
    return true;
}

bool TextBox::HandleChar(KeyEvent& ev) {
    const wchar_t ch = ev.ch;
    if (ch == 0) return false;
    if (ev.ctrl || ev.alt) return false;   // 组合键由 KeyDown 处理
    if (ch == L'\t') return false;         // Tab 留给焦点切换
    if (ch < 0x20) return false;           // 控制字符（回车等由 KeyDown 处理）
    InsertChar(ch);
    ev.handled = true;
    return true;
}

// 滚轮：内容溢出时滚自己的内容，不再冒泡给祖先 Scroller。
// 纵向（多行 TextArea）用普通滚轮；横向（单行长文本）用 Shift+滚轮 —— 与
// Scroller 的轴向约定一致（Shift+滚轮 = 横向）。
bool TextBox::HandleWheel(WheelEvent& ev) {
    if (ev.delta == 0.f) return false;
    constexpr float kWheelStep = 48.f;   // 每格滚动量（DIP），与 Scroller 一致
    const bool wantVertical = !ev.horizontal;
    const float max = wantVertical ? MaxScrollY() : MaxScrollX();
    if (max <= 0.f) return false;   // 该轴不可滚 → 不消费，冒泡给祖先 Scroller
    const float cur = wantVertical ? scrollY_ : scrollX_;
    const float next = std::clamp(cur - ev.delta * kWheelStep, 0.f, max);
    if (next == cur) return false;   // 已在边界 → 不消费（让祖先也能滚）
    if (wantVertical) scrollY_ = next;
    else              scrollX_ = next;
    MarkDirty(kFlagPaint);
    ev.handled = true;
    return true;
}

bool TextBox::HandlePointerDown(PointerEvent& ev) {
    // 只有左键参与编辑（右键 / 中键按下自 M5.72 起也会派发到这里，但不应挪动插入点）
    if (ev.button != PointerButton::Left) return false;
    hasPendingCaretPoint_ = false;   // 真实点击优先于尚未落位的记点

    // 滚动条命中 → 进滑块拖拽（不挪光标、不进文本拖选）
    if (HitScrollBar(ev.pos)) {
        BeginBarDrag(ev.pos);
        SetCapture();   // 拖出控件仍能继续拖滑块
        ResetBlinkPhase();
        return false;
    }

    const uint32_t idx = HitTestIndex(ev.pos);

    // 连击计数（双击选词 / 三击选行）：窗口类没开 CS_DBLCLKS → 收不到
    // WM_LBUTTONDBLCLK，故按"时间 + 位置"自行判定（与 dui::Text 同一套规则）。
    const uint64_t now = GetTickCount64();
    const bool isRepeat = lastClickMs_ != 0 && (now - lastClickMs_) <= kDoubleClickMs &&
                          std::abs(ev.pos.x - lastClickPos_.x) <= kClickSlopDip &&
                          std::abs(ev.pos.y - lastClickPos_.y) <= kClickSlopDip;
    clickCount_ = isRepeat ? clickCount_ + 1 : 1;
    lastClickMs_ = now;
    lastClickPos_ = ev.pos;

    if (clickCount_ >= 3) {
        SelectLineAt(idx);          // 三击：选整行
    } else if (clickCount_ == 2) {
        SelectWordAt(idx);          // 双击：选词
    } else {
        caret_ = anchor_ = idx;     // 单击：落光标，清选区
    }
    dragAnchor_ = anchor_;   // 拖选锚点 = 选区固定端（双击后拖动 = 从词首扩选）
    dragging_ = true;
    goalX_ = -1.f;
    pressPos_ = ev.pos;
    // 指针捕获：拖出控件仍能继续扩选（与 RichEditor、user-select 的 dui::Text 同款）。
    // 捕获期间框架的 Move/Up 直达本控件（坐标换算到同一单元空间，命中测试照常）。
    SetCapture();
    ResetBlinkPhase();     // 点击后光标立即可见
    EnsureCaretVisible();  // 选中的词 / 行可能在可视区之外 → 滚进视野
    MarkDirty(kFlagPaint);
    return false;   // 不消费：事件继续冒泡给祖先
}

bool TextBox::HandlePointerMove(PointerEvent& ev) {
    // 滑块悬停判定用的指针位置（拖拽中不需要更新 —— 位置由拖拽逻辑自己算）
    if (!barDragActive_) {
        barPointer_ = ev.pos;
        RefreshThumbHover();
    }
    if (barDragActive_) {
        UpdateBarDrag(ev.pos);
        return false;
    }
    if (!dragging_) return false;
    if (!HasState(State::Pressed)) {   // 按钮已抬起（未落在本控件上时收不到 Up）
        dragging_ = false;
        return false;
    }
    const uint32_t idx = HitTestIndex(ev.pos);
    anchor_ = dragAnchor_;
    caret_ = idx;
    EnsureCaretVisible();   // 拖出边界时把光标滚进视野（多行纵向滚动 / 单行横向滚动）
    ResetBlinkPhase();
    MarkDirty(kFlagPaint);
    return false;
}

bool TextBox::HandlePointerUp(PointerEvent& ev) {
    // 滑块拖拽结束：不合成 Click（点滚动条不是点文本）
    if (barDragActive_) {
        EndBarDrag();
        ReleaseCapture();
        return false;
    }
    dragging_ = false;
    ReleaseCapture();
    // 捕获期间框架不合成 Click（App/App.cpp：抬起即释放捕获时跳过 Click 合成）→
    // 没真正拖动（位移在 4 DIP 内）且仍在框内时补一次，保持"点输入框 = 点元素"的原语义。
    constexpr float kDragThreshold = 4.f;
    const Rect box = Bounds();
    const bool inside = ev.pos.x >= box.x && ev.pos.x < box.Right() &&
                        ev.pos.y >= box.y && ev.pos.y < box.Bottom();
    if (inside && std::abs(ev.pos.x - pressPos_.x) <= kDragThreshold &&
        std::abs(ev.pos.y - pressPos_.y) <= kDragThreshold) {
        DispatchClick(this, ev.pos, PointerButton::Left);
    }
    return false;
}

// ---------------------------------------------------------------------------
// TextArea：多行编辑
// ---------------------------------------------------------------------------

TextArea::TextArea() : TextBox(false) {
    multiline_ = true;
}

}  // namespace dui
