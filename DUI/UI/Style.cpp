// ============================================================================
//  DUI/UI/Style.cpp — Style 的实现（链式构造 + 声明集查询）
//  级联解析在 StyleResolve.cpp；元素实现在 Element.cpp。
// ============================================================================

#include "UI/Style.h"

#include <cstring>

namespace dui {

// ---------------------------------------------------------------------------
// 派生
// ---------------------------------------------------------------------------

Style Style::Derive(const Style& base) {
    Style s;
    // 经全局表 Intern：基样式被冻结成共享实例，派生样式以 shared_ptr 持有，
    // 不再要求基样式静态期存活；相同内容的基命中同一实例，派生样式继续合并。
    s.parent_ = SharedStyleInterner().Intern(base);
    return s;
}

// ---------------------------------------------------------------------------
// 声明集查询
// ---------------------------------------------------------------------------

const StyleValue* Style::Find(Prop p) const {
    for (const Style* s = this; s != nullptr; s = s->parent_.get()) {
        for (const StyleValue& v : s->decls_) {
            if (v.prop == p) return &v;
        }
    }
    return nullptr;
}

const StyleValue* Style::FindEither(Prop a, Prop b) const {
    for (const Style* s = this; s != nullptr; s = s->parent_.get()) {
        const StyleValue* found = nullptr;
        for (const StyleValue& v : s->decls_) {
            if (v.prop == a || v.prop == b) found = &v;   // 同层后者胜
        }
        if (found != nullptr) return found;
    }
    return nullptr;
}

const std::vector<GridTrack>* Style::FindTracks(Prop p) const noexcept {
    const bool cols = p == Prop::GridTemplateColumns;
    for (const Style* s = this; s != nullptr; s = s->parent_.get()) {
        const std::vector<GridTrack>& t = cols ? s->gridCols_ : s->gridRows_;
        if (!t.empty()) return &t;
    }
    return nullptr;
}

const LinearGradient* Style::FindGradient() const noexcept {
    for (const Style* s = this; s != nullptr; s = s->parent_.get()) {
        if (s->hasGradient_) return &s->gradient_;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// 链式构造
// ---------------------------------------------------------------------------

StyleValue& Style::Ensure(Prop p) {
    for (StyleValue& v : decls_) {
        if (v.prop == p) return v;
    }
    StyleValue nv;
    nv.prop = p;
    decls_.push_back(nv);
    return decls_.back();
}

Style& Style::SetU(Prop p, uint32_t u) {
    Ensure(p).u = u;
    return *this;
}

Style& Style::SetF(Prop p, float f) {
    Ensure(p).f = f;
    return *this;
}

void Style::Drop(Prop p) {
    for (auto it = decls_.begin(); it != decls_.end();) {
        if (it->prop == p) it = decls_.erase(it);
        else ++it;
    }
}

Style& Style::Display(dui::Display v)              { return SetU(Prop::Display, static_cast<uint32_t>(v)); }
Style& Style::FlexDirection(dui::FlexDirection v)  { return SetU(Prop::FlexDirection, static_cast<uint32_t>(v)); }
// 尺寸 DIP / 百分比互斥：设其一即撤掉本层的另一条，保证"后设者胜"
Style& Style::Width(float dip)                     { Drop(Prop::WidthPercent);    return SetF(Prop::Width, dip); }
Style& Style::Height(float dip)                    { Drop(Prop::HeightPercent);   return SetF(Prop::Height, dip); }
Style& Style::WidthPercent(float percent)          { Drop(Prop::Width);           return SetF(Prop::WidthPercent, percent); }
Style& Style::HeightPercent(float percent)         { Drop(Prop::Height);          return SetF(Prop::HeightPercent, percent); }
Style& Style::TranslationX(float dip)              { return SetF(Prop::TranslationX, dip); }
Style& Style::TranslationY(float dip)              { return SetF(Prop::TranslationY, dip); }
Style& Style::Rotation(float deg)                  { return SetF(Prop::Rotation, deg); }
Style& Style::Scale(float v)                       { return SetF(Prop::Scale, v); }
Style& Style::MinWidth(float dip)                  { Drop(Prop::MinWidthPercent);  return SetF(Prop::MinWidth, dip); }
Style& Style::MaxWidth(float dip)                  { Drop(Prop::MaxWidthPercent);  return SetF(Prop::MaxWidth, dip); }
Style& Style::MinWidthPercent(float percent)       { Drop(Prop::MinWidth);         return SetF(Prop::MinWidthPercent, percent); }
Style& Style::MaxWidthPercent(float percent)       { Drop(Prop::MaxWidth);         return SetF(Prop::MaxWidthPercent, percent); }
Style& Style::MinHeight(float dip)                 { Drop(Prop::MinHeightPercent); return SetF(Prop::MinHeight, dip); }
Style& Style::MaxHeight(float dip)                 { Drop(Prop::MaxHeightPercent); return SetF(Prop::MaxHeight, dip); }
Style& Style::MinHeightPercent(float percent)      { Drop(Prop::MinHeight);        return SetF(Prop::MinHeightPercent, percent); }
Style& Style::MaxHeightPercent(float percent)      { Drop(Prop::MaxHeight);        return SetF(Prop::MaxHeightPercent, percent); }
Style& Style::FlexGrow(float v)                    { return SetF(Prop::FlexGrow, v); }
Style& Style::FlexShrink(float v)                  { return SetF(Prop::FlexShrink, v); }
Style& Style::FlexBasis(float dip)                 { Drop(Prop::FlexBasisPercent); return SetF(Prop::FlexBasis, dip); }
Style& Style::FlexBasisPercent(float percent)      { Drop(Prop::FlexBasis);        return SetF(Prop::FlexBasisPercent, percent); }
Style& Style::AspectRatio(float wOverH) {
    StyleValue& v = Ensure(Prop::AspectRatio);
    v.f = wOverH;
    v.u = 0;   // 显式
    return *this;
}
Style& Style::AspectRatio() {
    StyleValue& v = Ensure(Prop::AspectRatio);
    v.f = 0.f;
    v.u = 1;   // 自动：取元素自身比例
    return *this;
}
Style& Style::JustifyContent(dui::Justify v)       { return SetU(Prop::JustifyContent, static_cast<uint32_t>(v)); }
Style& Style::AlignItems(dui::Align v)             { return SetU(Prop::AlignItems, static_cast<uint32_t>(v)); }
Style& Style::AlignSelf(dui::Align v)              { return SetU(Prop::AlignSelf, static_cast<uint32_t>(v)); }
Style& Style::FlexWrap(bool on)                    { return SetU(Prop::FlexWrap, on ? 1u : 0u); }
Style& Style::AlignContent(dui::Justify v)         { return SetU(Prop::AlignContent, static_cast<uint32_t>(v)); }
// Grid：占位声明让 Prop 在级联里可见，变长轨道实体存 vector（push_back 避免异常展开实例化）
Style& Style::GridTemplateColumns(std::initializer_list<GridTrack> tracks) {
    gridCols_.clear();
    for (const GridTrack& t : tracks) gridCols_.push_back(t);
    return SetU(Prop::GridTemplateColumns, 1);
}
Style& Style::GridTemplateRows(std::initializer_list<GridTrack> tracks) {
    gridRows_.clear();
    for (const GridTrack& t : tracks) gridRows_.push_back(t);
    return SetU(Prop::GridTemplateRows, 1);
}
// 定位（04-Layout §4.3）：Left/Top/Right/Bottom 只对定位元素生效，Static 下忽略
Style& Style::Position(dui::Position v)            { return SetU(Prop::Position, static_cast<uint32_t>(v)); }
Style& Style::Left(float dip)                      { Drop(Prop::LeftPercent);   return SetF(Prop::Left, dip); }
Style& Style::Top(float dip)                       { Drop(Prop::TopPercent);    return SetF(Prop::Top, dip); }
Style& Style::Right(float dip)                     { Drop(Prop::RightPercent);  return SetF(Prop::Right, dip); }
Style& Style::Bottom(float dip)                    { Drop(Prop::BottomPercent); return SetF(Prop::Bottom, dip); }
Style& Style::LeftPercent(float percent)           { Drop(Prop::Left);          return SetF(Prop::LeftPercent, percent); }
Style& Style::TopPercent(float percent)            { Drop(Prop::Top);           return SetF(Prop::TopPercent, percent); }
Style& Style::RightPercent(float percent)          { Drop(Prop::Right);         return SetF(Prop::RightPercent, percent); }
Style& Style::BottomPercent(float percent)         { Drop(Prop::Bottom);        return SetF(Prop::BottomPercent, percent); }
// zIndex（04-Layout §4.3）：仅 Absolute 生效；负值可用，u 槽按 int32 位型存取
Style& Style::ZIndex(int32_t v)                    { return SetU(Prop::ZIndex, static_cast<uint32_t>(v)); }
Style& Style::Background(dui::Color c) {
    // 纯色与渐变互斥：设纯色时撤掉本层的渐变声明（派生基的渐变仍可能被 FindGradient
    // 找到，除非本层以纯色覆盖 —— 绘制侧以 ResolveGradient 是否命中为准，见 StyleResolve）
    hasGradient_ = false;
    return SetU(Prop::BackgroundColor, c);
}
Style& Style::Background(const dui::LinearGradient& g) {
    // 设渐变时撤掉本层纯色声明，使二者互斥、后设者胜
    for (auto it = decls_.begin(); it != decls_.end();) {
        if (it->prop == Prop::BackgroundColor) it = decls_.erase(it);
        else ++it;
    }
    gradient_ = g;
    hasGradient_ = true;
    Ensure(Prop::BackgroundGradient);   // 名义声明：让级联层能识别"本层设了渐变"
    return *this;
}
Style& Style::Color(dui::Color c)                  { return SetU(Prop::Color, c); }
Style& Style::FontSize(float dip)                  { return SetF(Prop::FontSize, dip); }
Style& Style::FontWeight(dui::FontWeight v)        { return SetU(Prop::FontWeight, static_cast<uint32_t>(v)); }
Style& Style::Italic(bool on)                   { return SetU(Prop::Italic, on ? 1u : 0u); }
Style& Style::TextDecoration(dui::TextDecoration v) { return SetU(Prop::TextDecoration, static_cast<uint32_t>(v)); }
Style& Style::FontFamily(const wchar_t* name) { Ensure(Prop::FontFamily).family = name; return *this; }
Style& Style::LineHeight(float multiple)      { return SetF(Prop::LineHeight, multiple); }
Style& Style::LetterSpacing(float dip)        { return SetF(Prop::LetterSpacing, dip); }
Style& Style::WordSpacing(float dip)          { return SetF(Prop::WordSpacing, dip); }
Style& Style::TextAlign(dui::TextAlign v)     { return SetU(Prop::TextAlign, static_cast<uint32_t>(v)); }
Style& Style::TextOverflow(dui::TextOverflow v) { return SetU(Prop::TextOverflow, static_cast<uint32_t>(v)); }
Style& Style::Opacity(float v)                { return SetF(Prop::Opacity, v); }
Style& Style::Visible(bool on)                  { return SetU(Prop::Visible, on ? 1u : 0u); }
Style& Style::Overflow(dui::Overflow v)       { return SetU(Prop::Overflow, static_cast<uint32_t>(v)); }
Style& Style::SelectionColor(dui::Color c)   { return SetU(Prop::SelectionColor, c); }
Style& Style::CaretColor(dui::Color c)       { return SetU(Prop::CaretColor, c); }
Style& Style::UserSelect(bool on)            { return SetU(Prop::UserSelect, on ? 1u : 0u); }
Style& Style::NoWrap(bool on)                { return SetU(Prop::NoWrap, on ? 1u : 0u); }
Style& Style::Cursor(dui::Cursor v)          { return SetU(Prop::Cursor, static_cast<uint32_t>(v)); }
Style& Style::Gap(float dip)                  { return SetF(Prop::Gap, dip); }
Style& Style::RowGap(float dip)               { return SetF(Prop::RowGap, dip); }
Style& Style::ColumnGap(float dip)            { return SetF(Prop::ColumnGap, dip); }

Style& Style::TrackWidth(float dip)            { return SetF(Prop::ScrollbarTrackWidth, dip); }
Style& Style::TrackHeight(float dip)           { return SetF(Prop::ScrollbarTrackHeight, dip); }
Style& Style::TrackBackground(dui::Color c)    { return SetU(Prop::ScrollbarTrackBackgroundColor, c); }
Style& Style::TrackCornerRadius(float dip)     { return SetF(Prop::ScrollbarTrackCornerRadius, dip); }
Style& Style::TrackBorderColor(dui::Color c)   { return SetU(Prop::ScrollbarTrackBorderColor, c); }
Style& Style::TrackBorderWidth(float dip)      { return SetF(Prop::ScrollbarTrackBorderWidth, dip); }
Style& Style::ThumbWidth(float dip)            { return SetF(Prop::ScrollbarThumbWidth, dip); }
Style& Style::ThumbHeight(float dip)           { return SetF(Prop::ScrollbarThumbHeight, dip); }
Style& Style::ThumbBackground(dui::Color c)    { return SetU(Prop::ScrollbarThumbBackgroundColor, c); }
Style& Style::ThumbCornerRadius(float dip)     { return SetF(Prop::ScrollbarThumbCornerRadius, dip); }
Style& Style::ThumbBorderColor(dui::Color c)   { return SetU(Prop::ScrollbarThumbBorderColor, c); }
Style& Style::ThumbBorderWidth(float dip)      { return SetF(Prop::ScrollbarThumbBorderWidth, dip); }

Style& Style::Padding(float all) {
    return Padding(Thickness(all));
}

Style& Style::Padding(const Thickness& t) {
    // Thickness 四边内嵌 StyleValue（f = left，extra = top/right/bottom）
    Drop(Prop::PaddingPercent);
    StyleValue& v = Ensure(Prop::Padding);
    v.f = t.left;
    v.extra[0] = t.top;
    v.extra[1] = t.right;
    v.extra[2] = t.bottom;
    return *this;
}

Style& Style::Margin(float all) {
    return Margin(Thickness(all));
}

Style& Style::Margin(const Thickness& t) {
    Drop(Prop::MarginPercent);
    StyleValue& v = Ensure(Prop::Margin);
    v.f = t.left;
    v.extra[0] = t.top;
    v.extra[1] = t.right;
    v.extra[2] = t.bottom;
    return *this;
}

Style& Style::PaddingPercent(float all) {
    return PaddingPercent(Thickness(all));
}

Style& Style::PaddingPercent(const Thickness& t) {
    Drop(Prop::Padding);
    StyleValue& v = Ensure(Prop::PaddingPercent);
    v.f = t.left;
    v.extra[0] = t.top;
    v.extra[1] = t.right;
    v.extra[2] = t.bottom;
    return *this;
}

Style& Style::MarginPercent(float all) {
    return MarginPercent(Thickness(all));
}

Style& Style::MarginPercent(const Thickness& t) {
    Drop(Prop::Margin);
    StyleValue& v = Ensure(Prop::MarginPercent);
    v.f = t.left;
    v.extra[0] = t.top;
    v.extra[1] = t.right;
    v.extra[2] = t.bottom;
    return *this;
}

Style& Style::CornerRadius(float dip) {
    StyleValue& v = Ensure(Prop::CornerRadius);
    v.f = dip;
    v.extra[0] = dip;
    v.extra[1] = dip;
    v.extra[2] = dip;
    return *this;
}

// 四角圆角（CSS 顺序：左上 / 右上 / 右下 / 左下）
Style& Style::CornerRadius(const CornerRadii& r) {
    StyleValue& v = Ensure(Prop::CornerRadius);
    v.f = r.tl;
    v.extra[0] = r.tr;
    v.extra[1] = r.br;
    v.extra[2] = r.bl;
    return *this;
}

// 边框（实线/虚线、等宽或分边；占盒内空间，边框内缘之后才是 padding/content）
Style& Style::BorderWidth(float dip) {
    // 标量 → 四边同值（与 Style::Padding(float) / Margin(float) 同一口径）
    StyleValue& v = Ensure(Prop::BorderWidth);
    v.f = dip;
    v.extra[0] = v.extra[1] = v.extra[2] = dip;
    return *this;
}

Style& Style::BorderWidth(const Thickness& t) {
    StyleValue& v = Ensure(Prop::BorderWidth);
    v.f = t.left;
    v.extra[0] = t.top;
    v.extra[1] = t.right;
    v.extra[2] = t.bottom;
    return *this;
}

Style& Style::BorderColor(dui::Color c) {
    return SetU(Prop::BorderColor, c);
}

Style& Style::BorderStyle(dui::BorderStyle v) {
    return SetU(Prop::BorderStyle, static_cast<uint32_t>(v));
}

// 窗口拖动区（app-region；继承属性）
Style& Style::AppRegion(dui::AppRegion v) {
    return SetU(Prop::AppRegion, static_cast<uint32_t>(v));
}

// 阴影（10-Rendering）：f = blur，extra[0/1] = offsetX/Y，u = 颜色（含 alpha）
Style& Style::Shadow(float blurDip, dui::Color color, float offsetXDip, float offsetYDip) {
    StyleValue& v = Ensure(Prop::Shadow);
    v.f = blurDip;
    v.u = color;
    v.extra[0] = offsetXDip;
    v.extra[1] = offsetYDip;
    return *this;
}

// ---------------------------------------------------------------------------
// 状态变体（差异集挂在样式方案上，随方案一起被 hash-cons 共享）
// ---------------------------------------------------------------------------

Style& Style::When(State s, const Style& variant) {
    for (auto& [state, v] : variants_) {
        if (state == s) { v = variant; return *this; }   // 同状态后设覆盖先设
    }
    variants_.emplace_back(s, variant);
    return *this;
}

const Style* Style::StateVariant(State s) const noexcept {
    for (const auto& [state, v] : variants_) {
        if (state == s) return &v;
    }
    return nullptr;
}

uint32_t Style::VariantFlags(State s) const noexcept {
    const Style* variant = StateVariant(s);
    if (variant == nullptr) return 0;
    uint32_t flags = 0;
    for (const Style* cur = variant; cur != nullptr; cur = cur->parent_.get()) {
        for (const StyleValue& d : cur->decls_) flags |= PropFlagsOf(d.prop);
    }
    return flags;
}

// ---------------------------------------------------------------------------
// 内容寻址（hash-cons）——浮点按位比较/哈希，避免 -0 与 NaN 的歧义
// ---------------------------------------------------------------------------

namespace {

uint32_t Bits(float f) noexcept {
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}

void HashCombine(size_t& seed, size_t v) noexcept {
    // boost::hash_combine 同款：seed ^= v + 0x9e3779b9 + (seed<<6) + (seed>>2)
    seed ^= v + 0x9e3779b9u + (seed << 6) + (seed >> 2);
}

void HashValue(size_t& seed, const StyleValue& v) noexcept {
    HashCombine(seed, static_cast<size_t>(v.prop));
    HashCombine(seed, Bits(v.f));
    HashCombine(seed, v.u);
    for (float e : v.extra) HashCombine(seed, Bits(e));
    // family 是指针语义：只哈希指针值，两个不同串即使内容同也不合并（安全侧）
    HashCombine(seed, reinterpret_cast<size_t>(v.family));
}

bool EqualValue(const StyleValue& a, const StyleValue& b) noexcept {
    if (a.prop != b.prop || Bits(a.f) != Bits(b.f) || a.u != b.u) return false;
    for (int i = 0; i < 3; ++i) if (Bits(a.extra[i]) != Bits(b.extra[i])) return false;
    return a.family == b.family;
}

}  // namespace

size_t Style::ContentHash() const noexcept {
    size_t h = 0;
    for (const StyleValue& v : decls_) HashValue(h, v);
    for (const GridTrack& t : gridCols_) { HashCombine(h, static_cast<size_t>(t.kind)); HashCombine(h, Bits(t.value)); }
    HashCombine(h, gridCols_.size());
    for (const GridTrack& t : gridRows_) { HashCombine(h, static_cast<size_t>(t.kind)); HashCombine(h, Bits(t.value)); }
    HashCombine(h, gridRows_.size());
    if (hasGradient_) {
        HashCombine(h, Bits(gradient_.angleDeg));
        HashCombine(h, static_cast<size_t>(gradient_.spread));
        for (const GradientStop& s : gradient_.stops) {
            HashCombine(h, Bits(s.offset));
            HashCombine(h, s.color);
        }
        HashCombine(h, gradient_.stops.size());
    }
    HashCombine(h, hasGradient_ ? 1u : 0u);
    for (const auto& [state, v] : variants_) {
        HashCombine(h, static_cast<size_t>(state));
        HashCombine(h, v.ContentHash());
    }
    HashCombine(h, variants_.size());
    HashCombine(h, reinterpret_cast<size_t>(parent_.get()));
    HashCombine(h, reinterpret_cast<size_t>(name_));
    return h;
}

bool Style::ContentEquals(const Style& o) const noexcept {
    if (decls_.size() != o.decls_.size()) return false;
    for (size_t i = 0; i < decls_.size(); ++i) {
        if (!EqualValue(decls_[i], o.decls_[i])) return false;
    }
    if (gridCols_.size() != o.gridCols_.size() || gridRows_.size() != o.gridRows_.size()) return false;
    for (size_t i = 0; i < gridCols_.size(); ++i) {
        if (gridCols_[i].kind != o.gridCols_[i].kind || Bits(gridCols_[i].value) != Bits(o.gridCols_[i].value)) return false;
    }
    for (size_t i = 0; i < gridRows_.size(); ++i) {
        if (gridRows_[i].kind != o.gridRows_[i].kind || Bits(gridRows_[i].value) != Bits(o.gridRows_[i].value)) return false;
    }
    if (hasGradient_ != o.hasGradient_) return false;
    if (hasGradient_) {
        if (Bits(gradient_.angleDeg) != Bits(o.gradient_.angleDeg) ||
            gradient_.spread != o.gradient_.spread ||
            gradient_.stops.size() != o.gradient_.stops.size()) return false;
        for (size_t i = 0; i < gradient_.stops.size(); ++i) {
            if (Bits(gradient_.stops[i].offset) != Bits(o.gradient_.stops[i].offset) ||
                gradient_.stops[i].color != o.gradient_.stops[i].color) return false;
        }
    }
    if (variants_.size() != o.variants_.size()) return false;
    for (size_t i = 0; i < variants_.size(); ++i) {
        if (variants_[i].first != o.variants_[i].first) return false;
        if (!variants_[i].second.ContentEquals(o.variants_[i].second)) return false;
    }
    return parent_ == o.parent_ && name_ == o.name_;
}

std::shared_ptr<const Style> StyleInterner::Intern(const Style& s) {
    const size_t h = s.ContentHash();
    for (auto it = entries_.begin(); it != entries_.end(); ) {
        if (it->style.expired()) { it = entries_.erase(it); continue; }  // 顺带回收过期项
        if (it->hash == h) {
            if (auto sp = it->style.lock(); sp && sp->ContentEquals(s)) return sp;
        }
        ++it;
    }
    auto sp = std::make_shared<const Style>(s);
    entries_.push_back({h, sp});
    return sp;
}

StyleInterner& SharedStyleInterner() noexcept {
    static StyleInterner inst;
    return inst;
}

}  // namespace dui
