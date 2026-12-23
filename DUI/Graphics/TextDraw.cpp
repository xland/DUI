// ============================================================================
//  DUI/Graphics/TextDraw.cpp — 文本薄壳（公共入口的内部实现）
//
//  为什么需要它：字形引擎（text::Engine）是内部头，业务侧拿不到；但"在任意
//  位置画一段文字"是绘制层的基本能力（截图工具的文本 / 标号数字就靠它）。
//  故在公共头 Graphics/Graphics.h 开两个函数，内部转调 text::Engine。
//
//  坐标约定（与 DrawTextRun 的声明一致）：
//  · fontSizePx —— 字号，**物理像素**；换算成排版用的 DIP：fontSizePx / scale。
//    字形最终按 round(fontSizeDip × scale) = fontSizePx 光栅（TextEngine 的
//    PixelSizeOf 规则，< 9px 向上夹紧）。
//  · originPx —— 文本盒**左上角**，物理像素；排版原点 = originPx / scale（DIP）。
//    与 dui::Text 元素同口径（排版原点即文本盒左上，见 Text::TextOriginDip）。
// ============================================================================

#include "Graphics/Graphics.h"
#include "Graphics/TextEngine.h"

namespace dui::graphics {

namespace {

// 段落缓存槽：Engine::Shape 的 ensure 语义（键全等即复用同一 layout）→
// Measure 与 Draw 各排一次版，第二次是缓存命中，代价只有一次键比较。
struct ParaCache {
    text::Paragraph* para = nullptr;
    ~ParaCache() {
        if (para != nullptr) {
            text::Engine::Get().Discard(para);
            para = nullptr;
        }
    }
};

text::Paragraph*& CacheSlot() {
    static ParaCache cache;
    return cache.para;
}

// 排版一段文本（单行）；返回段落（失败时 layout 为空）。
text::Paragraph* ShapeRun(const wchar_t* text, float fontSizePx, float scale, bool bold) {
    if (text == nullptr || *text == L'\0') return nullptr;
    if (scale <= 0.f) scale = 1.f;
    text::ShapeInput in;
    in.text = text;
    in.fontSize = fontSizePx / scale;          // DIP
    in.weight = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    in.lineHeight = 1.f;
    in.noWrap = true;                          // 单行（与 CPU 版 DT_SINGLELINE 同口径）
    in.family = nullptr;                       // 引擎默认（微软雅黑）
    return text::Engine::Get().Shape(CacheSlot(), in);
}

}  // namespace

Vec2 MeasureTextRun(const wchar_t* text, float fontSizePx, float scale, bool bold) {
    text::Paragraph* p = ShapeRun(text, fontSizePx, scale, bold);
    if (p == nullptr || p->layout == nullptr) return Vec2{0.f, 0.f};
    return Vec2{p->size.x * scale, p->size.y * scale};   // DIP → 物理像素
}

void DrawTextRun(Painter& p, const wchar_t* text, float fontSizePx, float scale,
                 Vec2 originPx, Color color, bool bold) {
    text::Paragraph* para = ShapeRun(text, fontSizePx, scale, bold);
    if (para == nullptr || para->layout == nullptr) return;
    if (scale <= 0.f) scale = 1.f;
    // 排版原点 = 文本盒左上角（DIP）；字形位置由引擎按 scale 换算成物理像素。
    text::Engine::Get().Draw(para, p, scale,
                              Vec2{originPx.x / scale, originPx.y / scale}, color);
}

}  // namespace dui::graphics
