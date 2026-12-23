#include "UI/Icon.h"

#include <algorithm>

#include "Graphics/Graphics.h"
#include "Graphics/TextEngine.h"
#include "UI/Style.h"

namespace dui {

namespace {

// Segoe MDL2 Assets：Win10 起系统自带，PUA 码位不参与字体回退 → 先探测存在性。
// bool 是平凡类型、初始化器为直接调用（无三元），不受 MSVC static+三元 codegen 坑影响。
constexpr const wchar_t* kMdl2Family = L"Segoe MDL2 Assets";

const wchar_t* GlyphOf(IconName name) {
    switch (name) {
    case IconName::Check:        return L"\uE739";  // Checkbox（空框）
    case IconName::CheckChecked: return L"\uE73A";  // CheckboxComposite（勾选框）
    case IconName::Radio:        return L"\uECCA";  // RadioBtnOff
    case IconName::RadioChecked: return L"\uECCB";  // RadioBtnOn
    case IconName::Minimize:     return L"\uE921";  // ChromeMinimize
    case IconName::Restore:      return L"\uE923";  // ChromeRestore
    case IconName::Maximize:     return L"\uE922";  // ChromeMaximize
    case IconName::Close:        return L"\uE8BB";  // ChromeClose
    case IconName::Search:       return L"\uE721";  // Search
    // ---- MDL2 系统图标 ----
    case IconName::Ringer:       return L"\uEA8F";  // Ringer
    case IconName::Repeat:       return L"\uE8EE";  // Repeat
    case IconName::Sync:         return L"\uE895";  // Sync
    case IconName::Recent:       return L"\uE823";  // Recent
    case IconName::Home:         return L"\uE80F";  // Home
    case IconName::Page:         return L"\uE7C3";  // Page
    case IconName::Power:        return L"\uE7E8";  // Power
    case IconName::Color:        return L"\uE790";  // Color
    case IconName::Calendar:     return L"\uE787";  // Calendar
    case IconName::Paste:        return L"\uE77F";  // Paste
    case IconName::Copy:         return L"\uE8C8";  // Copy
    case IconName::Play:         return L"\uE768";  // Play
    case IconName::Pause:        return L"\uE769";  // Pause
    case IconName::PageLeft:     return L"\uE760";  // PageLeft
    case IconName::PageRight:    return L"\uE761";  // PageRight
    case IconName::Save:         return L"\uE74E";  // Save
    case IconName::Delete:       return L"\uE74D";  // Delete
    case IconName::Up:           return L"\uE74A";  // Up
    case IconName::Down:         return L"\uE74B";  // Down
    case IconName::Add:          return L"\uECC8";  // Add
    case IconName::Remove:       return L"\uECC9";  // Remove
    case IconName::Lock:         return L"\uE72E";  // Lock
    case IconName::Share:        return L"\uE72D";  // Share
    case IconName::Setting:      return L"\uE713";  // Setting
    case IconName::Contact:      return L"\uE77B";  // Contact
    case IconName::Unpin:        return L"\uE77A";  // Unpin
    case IconName::Pinned:       return L"\uE840";  // Pinned
    case IconName::Microphone:       return L"\uE720";  // Microphone
    case IconName::Volume:           return L"\uE767";  // Volume
    case IconName::ChevronLeft:      return L"\uE76B";  // ChevronLeft
    case IconName::ChevronRight:     return L"\uE76C";  // ChevronRight
    case IconName::System:           return L"\uE770";  // System
    case IconName::Globe:            return L"\uE774";  // Globe
    case IconName::Error:            return L"\uE783";  // Error
    case IconName::Unlock:           return L"\uE785";  // Unlock
    case IconName::CircleBlock:      return L"\uF140";  // CircleBlock
    case IconName::Add2:             return L"\uF164";  // Add2
    case IconName::Remove2:          return L"\uF166";  // Remove2
    case IconName::Progress:         return L"\uF16A";  // Progress
    case IconName::FavoriteStar:     return L"\uE734";  // FavoriteStar
    case IconName::FavoriteStarFill: return L"\uE735";  // FavoriteStarFill
    case IconName::HalfStar:         return L"\uF0E7";  // HalfStar
    case IconName::Article:          return L"\uF000";  // Article
    case IconName::QRCode:           return L"\uED14";  // QRCode
    case IconName::CompletedSolid:   return L"\uEC61";  // CompletedSolid
    case IconName::Heart:            return L"\uEB51";  // Heart
    case IconName::HeartFill:        return L"\uEB52";  // HeartFill
    case IconName::Folder:           return L"\uF12B";  // Folder
    case IconName::FolderOpen:       return L"\uE838";  // FolderOpen
    case IconName::Accept:           return L"\uE8FB";  // Accept
    case IconName::CheckboxFill:     return L"\uE73B";  // CheckboxFill
    case IconName::CheckboxFillChecked: return L"\uE73D";  // CheckboxFillChecked
    default:                     return nullptr;
    }
}

// ---- 矢量回退：字体缺失 / DWrite 不可用时仍保留 9 个图样（零资源依赖）------

// 归一化坐标：u/v ∈ [0,1] 相对 dipBox
Vec2 At(const Rect& b, float u, float v) {
    return {b.x + b.w * u, b.y + b.h * v};
}

// 两段折线组成的对号（不依赖字体图元，放大仍是矢量线）
void StrokeCheck(graphics::Painter& p, const Rect& b, Color color, float lw, float scale) {
    const Vec2 a = At(b, 0.20f, 0.52f);
    const Vec2 m = At(b, 0.42f, 0.74f);
    const Vec2 c = At(b, 0.82f, 0.26f);
    p.StrokeLine(a, m, color, lw, scale);
    p.StrokeLine(m, c, color, lw, scale);
}

Rect Inset(const Rect& b, float k) {
    return {b.x + b.w * k, b.y + b.h * k, b.w * (1.f - 2.f * k), b.h * (1.f - 2.f * k)};
}

}  // namespace

Icon::Icon() = default;

Icon::Icon(IconName name) {
    SetIcon(name);
}

Icon::~Icon() {
    text::Engine::Get().Discard(static_cast<text::Paragraph*>(para_));
}

Icon& Icon::SetFontSize(float size) {
    if (fontSize_ == size) return *this;
    fontSize_ = size;
    MarkDirty(kFlagLayout | kFlagPaint);   // 自然尺寸变化 → 需重排
    return *this;
}

Icon& Icon::SetIcon(IconName name) {
    const wchar_t* glyph = GlyphOf(name);
    const wchar_t codepoint = glyph != nullptr ? glyph[0] : 0;
    if (name_ == name && family_ == nullptr && glyph_ == codepoint) return *this;
    name_ = name;
    family_ = nullptr;          // 内置图样一律走 MDL2
    glyph_ = codepoint;
    InvalidatePaint();          // 只重绘，不重排
    return *this;
}

Icon& Icon::SetGlyph(wchar_t codepoint, const wchar_t* family) {
    if (glyph_ == codepoint && family_ == family) return *this;
    glyph_ = codepoint;
    family_ = family;
    name_ = IconName::None;     // 自定义码位不再对应内置图样名
    InvalidatePaint();
    return *this;
}

void Icon::OnPaint(graphics::Painter& p, const StyleContext& ctx, float scale) {
    if (glyph_ == 0) return;
    const Rect b = Bounds();
    if (b.w <= 0.f || b.h <= 0.f) return;
    const Color color = ResolveProperty(this, Prop::Color, ctx).u;

    text::Engine& en = text::Engine::Get();
    const wchar_t* family = family_ != nullptr ? family_ : kMdl2Family;
    // 系统字体族存在性探测（自定义族每次查；MDL2 是平凡 bool 缓存，无三元初始化坑）
    static const bool hasMdl2 = en.HasFamily(kMdl2Family);
    const bool available = family_ != nullptr ? en.HasFamily(family) : hasMdl2;
    if (available) {
        const wchar_t glyphText[2] = {glyph_, 0};
        text::ShapeInput in;
        in.text = glyphText;
        in.fontSize = fontSize_;            // 字号 = 尺寸（元素盒由 MeasureContent 取字号）
        in.lineHeight = 1.f;                // 行盒贴紧 em，避免基线留白
        in.noWrap = true;
        in.maxWidth = 1e6f;
        in.family = family;
        para_ = en.Shape(static_cast<text::Paragraph*>(para_), in);
        auto* para = static_cast<text::Paragraph*>(para_);
        if (para != nullptr) {
            // 段落盒居中于图标盒（PUA 字形等宽等高、左起点一致，直接用排版尺寸居中）
            const Vec2 origin{b.x + (b.w - para->size.x) * 0.5f,
                              b.y + (b.h - para->size.y) * 0.5f};
            en.Draw(para, p, scale, origin, color);
            return;
        }
    }

    // 字体不可用 → 仅前 9 个状态/窗口图样有矢量回退；MDL2 系统图标与自定义码位无对应矢量，跳过
    if (name_ != IconName::None)
        DrawIcon(p, name_, b, color, scale);
}

void DrawIcon(graphics::Painter& p, IconName name, const Rect& b, Color color, float scale) {
    if (name == IconName::None || b.w <= 0.f || b.h <= 0.f) return;
    const float s = std::min(b.w, b.h);
    const float lw = s * 0.10f;              // 描边随尺寸等比缩放
    // 9 个图样的中心线统一落在 [0.10, 0.90]；描边半宽 0.05 → 外沿 [0.05, 0.95]，
    // 同一 Width/Height 下视觉尺寸一致。
    const float radius = s * 0.06f;
    const Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};

    switch (name) {
    case IconName::Check:
        p.StrokeRoundRect(Inset(b, 0.10f), radius, lw, color, scale);
        break;
    case IconName::CheckChecked:
        p.StrokeRoundRect(Inset(b, 0.10f), radius, lw, color, scale);
        StrokeCheck(p, Inset(b, 0.10f), color, lw, scale);
        break;
    case IconName::Radio:
        p.StrokeEllipse(center, s * 0.40f, s * 0.40f, color, lw, scale);
        break;
    case IconName::RadioChecked:
        p.StrokeEllipse(center, s * 0.40f, s * 0.40f, color, lw, scale);
        p.FillEllipse(center, s * 0.20f, s * 0.20f, color, scale);
        break;
    case IconName::Minimize:
        p.StrokeLine(At(b, 0.10f, 0.50f), At(b, 0.90f, 0.50f), color, lw, scale);
        break;
    case IconName::Maximize:
        p.StrokeRoundRect(Inset(b, 0.10f), 0.f, lw, color, scale);
        break;
    case IconName::Restore: {
        // 后景右上方框被前景遮住，只画露出的上 / 右 / 左上段 / 下右段；
        // 分段线的圆头端点正好落在前景描边宽度内，接缝不露馅。
        p.StrokeLine(At(b, 0.32f, 0.10f), At(b, 0.90f, 0.10f), color, lw, scale);
        p.StrokeLine(At(b, 0.90f, 0.10f), At(b, 0.90f, 0.68f), color, lw, scale);
        p.StrokeLine(At(b, 0.32f, 0.10f), At(b, 0.32f, 0.32f), color, lw, scale);
        p.StrokeLine(At(b, 0.68f, 0.68f), At(b, 0.90f, 0.68f), color, lw, scale);
        // 前景完整直角方框（左下）
        p.StrokeRoundRect(Rect{b.x + b.w * 0.10f, b.y + b.h * 0.32f,
                               b.w * 0.58f, b.h * 0.58f},
                          0.f, lw, color, scale);
        break;
    }
    case IconName::Close:
        p.StrokeLine(At(b, 0.10f, 0.10f), At(b, 0.90f, 0.90f), color, lw, scale);
        p.StrokeLine(At(b, 0.90f, 0.10f), At(b, 0.10f, 0.90f), color, lw, scale);
        break;
    case IconName::Search:
        p.StrokeEllipse(At(b, 0.40f, 0.40f), s * 0.30f, s * 0.30f, color, lw, scale);
        p.StrokeLine(At(b, 0.61f, 0.61f), At(b, 0.90f, 0.90f), color, lw, scale);
        break;
    default:
        break;
    }
}

}  // namespace dui
