// ============================================================================
//  DUI/UI/RichEditor.h — 富文本控件（RichEditor.md §3.1 D1；P2 只读 + P3 编辑）
//
//  数据是 richtext::RichDoc（纯模型），本控件只做「块级堆叠 + 行内 run 排版」：
//    · MeasureContent 返回文档总高 —— 外层 Scroller 据此出滚动条
//    · OnPaint 逐块绘制：块背景 / 引用左边框 / 文字（含 run 高亮盒）/
//      列表标记 / 代码块（等宽 + 行号）/ 图片占位 / 分割线，最后画选区与光标
//  不生成块级子元素，也不画滚动条（D1：视口与滚动条归外层 Scroller）。
//
//  P3 编辑（与 TextBox 同构的做法）：
//    · 光标/选区 = 两个 {可编辑文本块序号, 段内 UTF-16 偏移}
//    · 可编辑块 = 段落 / 标题 / 引用 / 列表项 / 代码块；分割线只读；
//      代码块的内容在 block.code，可进入编辑（回车 = 块内换行，不拆块）；
//      图片不是可编辑文本，但可作为光标定位点：图前（offset 0）/ 图后（offset 1），
//      点图像右侧落在图后，此时 Backspace 删除该图
//    · 回车分裂块（D6）；段首退格与上一块合并；列表内回车新增同级项，
//      空列表项上再回车退出列表
//    · Ctrl+A/C/X/V/Z/Y；撤销为整文档快照（连续输入合并成一步）
//    · IME 走系统隐形 caret（InsertionPoint），不含内联 preedit
// ============================================================================

#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "UI/RichDoc.h"
#include "UI/RichDocEditor.h"
#include "UI/Panel.h"

namespace dui {

namespace richtext {
// 解码 data:image/...;base64,... 为原始图片字节；非 data URI 返回 false。
bool DecodeImageDataUri(const String& src, std::vector<uint8_t>& bytes);
// 本地绝对路径 → file:// URI；失败返回空串（Windows 路径，支持 UNC）。
String MakeFileUri(const String& localPath);
}

class RichEditor : public Panel {
public:
    RichEditor();
    ~RichEditor() override;

    // ---- 文档 ----
    void SetDoc(const richtext::RichDoc& doc);   // 值语义持有；清空撤销栈
    const richtext::RichDoc& Doc() const noexcept;

    // 在当前光标处插入图片块（保留撤销栈与光标，不走 SetDoc）。imagePath 是
    // 本地图像路径或 data:image/...;base64,；裸路径会自动写成 file:// URI，
    // 文档格式不接受裸绝对路径。尺寸由框架按图像自然尺寸决定
    // （W×H 留 0 → 排版时按纹理比例自动定盒）。插入后光标落在图后。
    // 返回 false：路径为空 / 文档无可用文本块。撤销可用 Ctrl+Z。
    bool InsertImage(const String& imagePath);

    // 图片持久化钩子：所有图片插入（工具栏/粘贴/拖放）在写入文档前都先过这里。
    // 入参是原始 src（本地路径或 data URI），返回最终 src；返回空串取消该图片。
    // 典型用法：把图片字节保存到应用数据目录后返回 file:// URI。
    using ImageSrcMapper = std::function<String(const String& src)>;
    void SetImageSrcMapper(ImageSrcMapper fn);

    // 对当前选区切换行内样式（保留撤销栈与光标，不走 SetDoc）。
    // 选区样式全部已开启 → 关闭；否则 → 开启。无选区 / 不可编辑时返回 false。
    // 支持 Ctrl+B / Ctrl+I / Ctrl+U 快捷键。
    bool ToggleBold();
    bool ToggleItalic();
    bool ToggleUnderline();
    bool ToggleStrike();

    // 把选区覆盖的连续段落整块转成列表项；跨代码块 / 图片 / 嵌套列表时不处理。
    // 转换后选区保留在这些列表项上，可一次撤销。
    bool MakeList(richtext::ListType type = richtext::ListType::Unordered);

    // 当前光标处 / 当前选区的生效行内样式。无选区时取光标所在 run；
    // 有选区时跨 run 合并：全开 = On、全关 = Off、不一致 = Mixed。
    richtext::InlineStyleState ActiveInlineStyles() const;
    bool IsInlineStyleActive(richtext::InlineStyle style) const;  // 仅 On 为 true

    // 光标移动、选区变化、输入/删除、ToggleX、撤销重做、SetDoc 后触发；
    // UI 线程同步回调。绑定后需要立刻同步时可自行调一次 ActiveInlineStyles()。
    void OnActiveStylesChanged(std::function<void(richtext::InlineStyleState)> fn);

    // 排版后的文档总高（DIP，不含 padding）
    float ContentHeight() const noexcept;

    // ---- 编辑开关 ----
    void SetEditable(bool on);                   // 默认 true（P3）
    bool IsEditable() const noexcept { return editable_; }
    bool HasSelection() const noexcept;

protected:
    Vec2 MeasureContent(const StyleContext& ctx, const Vec2& contentAvail) const override;
    void OnPaint(graphics::Painter& p, const StyleContext& ctx, float scale) override;
    void PaintOverlay(graphics::Painter& p, float scale) override;
    bool ContentClipRect(Rect& out) const override;
    bool ClampScrollCrossAxis() const noexcept override { return true; }

    // ---- 编辑相关钩子（Element 契约）----
    void OnFocusChanged(bool focused) override;
    bool IsBlinkable() const override { return editable_; }
    bool OnBlink() override;
    bool InsertionPoint(Rect& outRect, float* outBaseline) const override;
    bool WantsTextCursor() const override { return true; }

    bool HandlePointerDown(PointerEvent& ev) override;
    bool HandlePointerMove(PointerEvent& ev) override;
    bool HandlePointerUp(PointerEvent& ev) override;
    bool HandleKeyDown(KeyEvent& ev) override;
    bool HandleChar(KeyEvent& ev) override;
    bool HandleDropFiles(DropFilesEvent& ev) override;
    bool HandleDragOverFiles(DragOverFilesEvent& ev) override;
    void ClearDropPreview() override;

private:
    struct Impl;
    mutable std::unique_ptr<Impl> impl_;   // MeasureContent 内要写排版缓存

    Vec2 ContentOrigin() const;            // 内容盒左上（绝对 DIP）
    void RevealCaret();                    // 光标跟随：让外层 Scroller 滚到可见
    void NotifyActiveStylesChanged();
    void UpdateResizeCursor(int corner);   // -1 = 不在手柄上，恢复 I-beam

    std::function<void(richtext::InlineStyleState)> onActiveStylesChanged_;
    richtext::InlineStyleState lastActiveStyles_{};
    bool notifyingActiveStyles_ = false;

    bool editable_ = true;
};

}  // namespace dui
