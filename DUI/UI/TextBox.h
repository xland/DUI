// ============================================================================
//  DUI/UI/TextBox.h — 文本编辑控件（TextBox 单行 / TextArea 多行 / 密码掩码）
//
//  能力：文本编辑、光标与选区、剪贴板（Ctrl+C/X/V/A）、撤销/重做（Ctrl+Z/Y）、
//        鼠标点击定位光标与拖选、密码掩码（●）、多行自动换行与上下移动光标、
//        内容滚动（光标跟随可见）。
//
//  焦点：可聚焦（IsFocusable() = true）。键盘事件经焦点元素冒泡送达本控件，
//        控件消费后不再向上冒泡（Element 的 Handle* 钩子；Element.h 契约）。
//
//  外观：选区底色 = Style::SelectionColor，光标色 = Style::CaretColor
//        （未设时取文本色），文本色 = Style::Color。
// ============================================================================
#pragma once

#include <functional>
#include <vector>

#include "UI/Element.h"

namespace dui {

class TextBox : public Element {
public:
    explicit TextBox(bool password = false);
    ~TextBox() override;

    // ---- 内容 ----
    const String& GetText() const noexcept { return text_; }
    void SetText(const String& s);
    void SetText(const wchar_t* s);
    void Clear();

    // ---- 光标与选区 ----
    uint32_t Caret() const noexcept { return caret_; }
    void SetCaret(uint32_t index);
    // 按客户区 DIP 坐标定位光标（与鼠标单击落点同一口径）：例如「点击已有文本
    // 重新进入编辑」时编辑器是点击之后才创建的（点击事件没派发到它身上），
    // 调用方把点击坐标传给本函数即可让光标落在点击处。
    // 排版尚未就绪（新建控件首帧布局之前）时先记下坐标，首次排版完成后落位。
    void SetCaretFromPoint(Vec2 ptAbs);
    uint32_t SelectionStart() const noexcept { return caret_ < anchor_ ? caret_ : anchor_; }
    uint32_t SelectionEnd() const noexcept { return caret_ < anchor_ ? anchor_ : caret_; }
    bool HasSelection() const noexcept { return caret_ != anchor_; }
    String SelectedText() const;
    void SelectAll();
    void Deselect();

    // ---- 语义事件（与元素级 OnKeyDown 等绑定并存，互不覆盖）----
    // 文本变化：参数为新文本（掩码不影响真实文本）
    void OnTextChanged(std::function<void(const String&)> fn) { onTextChanged_ = std::move(fn); }
    // 回车提交（单行 TextBox；多行 TextArea 的回车插入换行）
    void OnSubmit(std::function<void()> fn) { onSubmit_ = std::move(fn); }

    bool IsPassword() const noexcept { return password_; }
    // 切换密码模式（掩码字符）；真实文本不变
    void SetPassword(bool on);
    // 密码掩码字符（默认 '•' U+2022）。比 '●'(U+25CF) 更细小 —— 大实心圆与
    // 1px 光标条同色紧邻时会看成一条粗竖线。
    void SetMaskChar(wchar_t ch);
    wchar_t MaskChar() const noexcept { return maskChar_; }
    bool IsMultiline() const noexcept { return multiline_; }

protected:
    // 排版测量（缓存段落；排版对象 = 掩码后的显示文本）
    Vec2 MeasureContent(const StyleContext& ctx, const Vec2& contentAvail) const override;
    // 自绘：选区 → 文本 → 光标
    void OnPaint(graphics::Painter& painter, const StyleContext& ctx, float scale) override;
    // 滚动条画在内容之上、裁剪之外（贴元素右缘，可盖住 padding 区）
    void PaintOverlay(graphics::Painter& p, float scale) override;
    // 内容裁剪（文本溢出裁到内容盒）
    bool ContentClipRect(Rect& out) const override;
    // 首行基线（相对内容盒顶部，DIP）：供 align-items: baseline 对齐用
    float FirstBaseline() const override { return baseline_; }
    // 焦点变化：取得焦点时把光标放到文本末尾；失焦时清除选区（选区底色随之消失）
    void OnFocusChanged(bool focused) override;
    // 闪烁节拍：光标持续闪烁（框架定时器驱动，500ms 一次）
    bool IsBlinkable() const override { return true; }
    bool OnBlink() override;
    // 插入点矩形（光标行：行顶→行底）+ 行内基线：IME 候选窗口定位用
    bool InsertionPoint(Rect& outRect, float* outBaseline) const override;
    // 命中时鼠标指针用文本插入光标（I-beam）
    bool WantsTextCursor() const override { return true; }

    // 控件内部事件钩子
    bool HandleKeyDown(KeyEvent& ev) override;
    bool HandleChar(KeyEvent& ev) override;
    bool HandlePointerDown(PointerEvent& ev) override;
    bool HandlePointerMove(PointerEvent& ev) override;
    bool HandlePointerUp(PointerEvent& ev) override;
    // 滚轮：内容溢出时滚自己的内容（多行纵向 / 单行横向），不再冒泡给祖先 Scroller
    bool HandleWheel(WheelEvent& ev) override;

    bool multiline_ = false;   // 多行（TextArea）

private:
    // ---- 编辑核心 ----
    void InsertChar(wchar_t ch);
    void DeleteBackward();
    void DeleteForward();
    void MoveCaret(int delta, bool extend);       // 水平移动（±1 字符）
    void MoveCaretLine(int delta, bool extend);   // 上下移动（多行）
    void MoveToLineEdge(bool toEnd, bool extend, bool whole);
    void MoveTo(uint32_t index, bool extend);
    void Copy() const;
    void Cut();
    void Paste();
    void Undo();
    void Redo();
    void PushUndo();
    void NotifyChanged();
    void RebuildDisplay();
    void ResetBlinkPhase();   // 交互后光标立即可见（重置闪烁相位）
    void UpdateMaskOffset() const;  // 掩码文本的垂直居中补偿（排版就绪后调用）
    // 双击：选中 index 所在的词；三击：选中 index 所在的显示行
    void SelectWordAt(uint32_t index);
    void SelectLineAt(uint32_t index);
    // 条厚：纵向取 *Width、横向取 *Height（与 Scroller 同款样式属性）
    float BarThickness(bool vertical, bool thumb) const;
    // 按样式画一段轨道或滑块
    void PaintBar(graphics::Painter& p, const Rect& r, bool thumb, float scale);
    bool ThumbHovered() const;
    void RefreshThumbHover();

    // ---- 几何 ----
    Rect  ContentBox() const;                  // 内容盒（绝对 DIP）
    Vec2  TextOrigin() const;                  // 文本原点（含滚动偏移）
    uint32_t HitTestIndex(const Vec2& ptAbs) const;
    void EnsureCaretVisible();
    void ClampScroll();

    // ---- 滚动条（M5.74：多行 TextArea 纵向）----
    // 只做纵向：多行自动换行 → 内容不会横向溢出；单行的横向滚动仍由
    // "光标跟随可见"驱动（scrollX_），但不画条 —— 条会盖住垂直居中的文字。
    float MaxScrollX() const;
    float MaxScrollY() const;
    bool VerticalBarVisible() const;
    Rect VerticalTrackRect() const;
    Rect VerticalThumbRect() const;
    void PaintScrollBars(graphics::Painter& p, float scale);
    // 点是否落在纵向滚动条上；非 const（记录指针位置供悬停判定）
    bool HitScrollBar(const Vec2& ptDip);
    void BeginBarDrag(Vec2 ptDip);
    void UpdateBarDrag(Vec2 ptDip);
    void EndBarDrag();

    String   text_;          // 真实文本
    String   display_;       // 显示文本（密码模式为掩码）
    uint32_t caret_ = 0;     // 光标（选区活动端）
    uint32_t anchor_ = 0;    // 选区另一端（== caret_ 表示无选区）
    uint32_t dragAnchor_ = 0;
    bool     dragging_ = false;
    bool     hasPendingCaretPoint_ = false;   // SetCaretFromPoint 记下的待落位坐标
    Vec2     pendingCaretPoint_{};
    Vec2     pressPos_{};     // 本次按下位置（判定"是否真拖动"，用于补合成 Click）
    // 连击计数（双击选词 / 三击选行）：窗口类没开 CS_DBLCLKS，收不到
    // WM_LBUTTONDBLCLK，故按"时间 + 位置"自行判定（与 dui::Text 同一套规则）。
    uint32_t clickCount_ = 0;
    uint64_t lastClickMs_ = 0;
    Vec2     lastClickPos_{};
    // 滚动条交互状态（滑块拖拽 + 悬停判定）
    bool     barDragActive_ = false;
    float    barDragStartPt_ = 0.f;
    float    barDragStartOffset_ = 0.f;
    Vec2     barPointer_{};      // 最近指针位置（滑块悬停判定）
    bool     thumbHover_ = false;
    bool     password_ = false;
    wchar_t  maskChar_ = L'\u2022';  // 密码掩码字符（'•'）
    bool     caretVisible_ = true;   // 光标闪烁相位（false = 隐藏相位）
    Color    caretColor_ = 0;        // OnPaint 解析好的光标色（PaintOverlay 复用）
    float    scrollX_ = 0.f;  // 内容滚动偏移（DIP）
    float    scrollY_ = 0.f;
    float    goalX_ = -1.f;   // 上下移动的目标列（-1 = 未记录）
    mutable void* para_ = nullptr;   // text::Paragraph（pimpl：公共头不引入 dwrite）
    mutable float baseline_ = -1.f;  // 首行基线（-1 = 尚无排版结果）
    // 掩码文本的垂直补偿（DIP，负 = 上移）：bullet 类掩码的字形墨迹贴近基线，
    // 直接绘制会明显偏下；补偿后圆点落在行高中心（与光标条中部对齐）。
    mutable float maskDy_ = 0.f;
    mutable float    maskDyCached_ = 0.f;   // 上次算出的补偿（缓存命中时直接复用）
    // 补偿的缓存键（段落 layout 指针 + 字号 + 掩码字符）：避免每帧重做字形测量
    mutable void*    maskLayout_ = nullptr;
    mutable float    maskFontSize_ = 0.f;
    mutable wchar_t  maskCharUsed_ = 0;

    struct Snapshot {
        String   text;
        uint32_t caret = 0;
        uint32_t anchor = 0;
    };
    std::vector<Snapshot> undo_;
    std::vector<Snapshot> redo_;

    std::function<void(const String&)> onTextChanged_;
    std::function<void()> onSubmit_;
};

// 多行文本编辑（自动换行；回车插入换行；上下方向键移动光标）
class TextArea : public TextBox {
public:
    TextArea();
};

}  // namespace dui
