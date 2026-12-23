// ============================================================================
//  DUI/UI/StyleResolve.cpp — 级联解析与失效（03-Style §5/§7，15-Properties §5）
//
//  级联顺序（首次命中即返回）：
//    1 动画值（命令式 Element::Animate 写入 Element::animated_）
//    2 状态变体（元素持有；固定优先级 disabled > pressed > selected > focused > hover）
//    3 元素本地覆盖（Set）
//    4 元素引用的 Style 派生链（由近及远）
//    5 父计算值（仅继承属性，经 StyleContext 遍历期下传）
//    6/7 主题默认 / 属性表内建默认（M3 合并为 BuiltinDefault）
// ============================================================================

#include "UI/UI.h"

#include <algorithm>
#include <memory>

namespace dui {

namespace {

// 多状态合并优先级（03-Style §6.2 已定），从高到低
constexpr State kStatePriority[5] = {
    State::Disabled, State::Pressed, State::Selected, State::Focused, State::Hover,
};

bool IsInherited(Prop p) {
    switch (p) {
    case Prop::Color:
    case Prop::FontSize:
    case Prop::FontWeight:
    case Prop::Italic:
    case Prop::FontFamily:
    case Prop::LineHeight:
    case Prop::LetterSpacing:
    case Prop::WordSpacing:
    case Prop::TextAlign:
    case Prop::TextOverflow:
    case Prop::Visible:   // 可见性：父设隐藏则子树隐藏（子可显式设可见反转）
    case Prop::Cursor:   // 光标：父元素设了，子元素未设则沿用（同 CSS 的 cursor 继承）
    case Prop::AppRegion:   // 窗口拖动区：父设 drag 则子树继承（子设 no-drag 挖洞）
        return true;
    default:
        return false;
    }
}

StyleValue MakeU(Prop p, uint32_t u) {
    StyleValue v;
    v.prop = p;
    v.u = u;
    return v;
}

StyleValue MakeF(Prop p, float f) {
    StyleValue v;
    v.prop = p;
    v.f = f;
    return v;
}

}  // namespace

const std::vector<GridTrack>* GridTracksOf(const Element* e, Prop p) {
    const Style* s = e->StylePtr();
    return s != nullptr ? s->FindTracks(p) : nullptr;
}

const LinearGradient* ResolveGradient(const Element* e) {
    // 层 2：状态变体（When(Hover, Background(gradient)) 等）。逐状态按优先级，
    // 首个定义了渐变者胜；变体自身仍可派生（FindGradient 沿 parent_ 回溯）。
    const Style* scheme = e->StylePtr();
    if (scheme == nullptr) return nullptr;
    for (State st : kStatePriority) {
        if (!e->HasState(st)) continue;
        const Style* variant = scheme->StateVariant(st);
        if (variant == nullptr) continue;
        if (const LinearGradient* g = variant->FindGradient()) return g;
    }
    // 层 4：Style 派生链。本地覆盖（层 3）是定长 StyleValue，存不下变长渐变，跳过。
    return scheme->FindGradient();
}

// ---- 层 2/3/4：元素自身链（状态变体 → 本地覆盖 → Style 派生链）------------

bool TryResolveElement(const Element* e, Prop p, StyleValue& out) {
    // 层 1：动画值。遍历内（StyleContext）与遍历外（Style::Resolve）都经过此处，
    // 保证两条读路径同帧一致（05-Animation §3）。
    for (const StyleValue& v : e->animated_) {
        if (v.prop == p) { out = v; return true; }
    }
    const Style* scheme = e->StylePtr();
    // 层 2：状态变体（Style::When 定义在共享方案上）。逐属性独立仲裁：
    // 按优先级从高到低，首个设置该属性者胜；变体自身仍可派生（Find 沿其 parent_ 回溯）。
    if (scheme != nullptr) {
        for (State st : kStatePriority) {
            if (!e->HasState(st)) continue;
            const Style* variant = scheme->StateVariant(st);
            if (variant == nullptr) continue;
            if (const StyleValue* found = variant->Find(p)) {
                out = *found;
                return true;
            }
        }
    }
    // 层 3：本地覆盖
    for (const StyleValue& v : e->overrides_) {
        if (v.prop == p) {
            out = v;
            return true;
        }
    }
    // 层 4：Style 派生链（由近及远，Style::Find 已实现）
    if (scheme != nullptr) {
        if (const StyleValue* found = scheme->Find(p)) {
            out = *found;
            return true;
        }
    }
    return false;
}

// 互斥属性对（DIP / 百分比）：层序与 TryResolveElement 一致。
// 同一层内由 Style setter 保证只留其一；这里仍以声明顺序后者兜底。
// 返回完整 StyleValue（含 Thickness 的 extra），prop = Unknown 表示没设置。
StyleValue ResolveSizeValue(const Element* e, Prop dipProp, Prop percentProp) {
    auto IsPair = [&](Prop p) { return p == dipProp || p == percentProp; };
    // 层 1：动画值（倒序：同对属性多次写入时后设者胜）
    for (auto it = e->animated_.rbegin(); it != e->animated_.rend(); ++it)
        if (IsPair(it->prop)) return *it;
    const Style* scheme = e->StylePtr();
    // 层 2：状态变体
    if (scheme != nullptr) {
        for (State st : kStatePriority) {
            if (!e->HasState(st)) continue;
            const Style* variant = scheme->StateVariant(st);
            if (variant == nullptr) continue;
            if (const StyleValue* v = variant->FindEither(dipProp, percentProp)) return *v;
        }
    }
    // 层 3：本地覆盖（倒序：Set 动态覆盖同对属性时后设者胜）
    for (auto it = e->overrides_.rbegin(); it != e->overrides_.rend(); ++it)
        if (IsPair(it->prop)) return *it;
    // 层 4：Style 派生链
    if (scheme != nullptr) {
        if (const StyleValue* v = scheme->FindEither(dipProp, percentProp)) return *v;
    }
    return StyleValue{};
}

SizeSpec ResolveSizeSpec(const Element* e, Prop dipProp, Prop percentProp) {
    const StyleValue v = ResolveSizeValue(e, dipProp, percentProp);
    if (v.prop == percentProp) return {SizeKind::Percent, v.f};
    if (v.prop == dipProp)     return {SizeKind::Dip, v.f};
    return {};
}

// ---- 层 5/6/7：继承回退 + 内建默认 ----------------------------------------

bool TryResolve(const Element* e, Prop p, const StyleContext& ctx, StyleValue& out) {
    if (TryResolveElement(e, p, out)) return true;
    switch (p) {   // 层 5：父计算值（仅继承属性；ctx 始终携带）
    case Prop::Color:      out = MakeU(p, ctx.color);      return true;
    case Prop::FontSize:   out = MakeF(p, ctx.fontSize);   return true;
    case Prop::LineHeight: out = MakeF(p, ctx.lineHeight); return true;
    case Prop::LetterSpacing: out = MakeF(p, ctx.letterSpacing); return true;
    case Prop::WordSpacing: out = MakeF(p, ctx.wordSpacing); return true;
    case Prop::FontWeight: out = MakeU(p, ctx.fontWeight); return true;
    case Prop::Italic:  out = MakeU(p, ctx.italic ? 1u : 0u);  return true;
    case Prop::FontFamily: out.family = ctx.family;        return true;   // nullptr = 引擎默认
    case Prop::TextAlign:  out = MakeU(p, ctx.textAlign);  return true;
    case Prop::TextOverflow: out = MakeU(p, ctx.textOverflow); return true;
    case Prop::Visible: out = MakeU(p, ctx.visible ? 1u : 0u); return true;
    default:
        return false;   // 非继承属性：交给内建默认（层 7）
    }
}

// 层 7：属性表内建默认（主题层 6 在 M3 未启用，值即默认主题）
StyleValue BuiltinDefault(Prop p) {
    switch (p) {
    case Prop::Color:        return MakeU(p, 0xFF000000);
    case Prop::FontSize:     return MakeF(p, 14.f);
    case Prop::LineHeight:   return MakeF(p, 1.2f);
    case Prop::Opacity:      return MakeF(p, 1.f);
    case Prop::Scale:        return MakeF(p, 1.f);   // transform：1 = 原始大小（不能走 default 的 0）
    // TranslationX / TranslationY / Rotation 默认 0，由 default 分支给出
    // 文本编辑：选区默认半透明蓝；光标色默认取文本色（控件内特判）
    case Prop::SelectionColor: return MakeU(p, 0x803399FF);
    case Prop::FlexShrink:   return MakeF(p, 1.f);   // 15-Properties §4.4
    case Prop::FlexDirection: return MakeU(p, static_cast<uint32_t>(FlexDirection::Column));
    case Prop::GridRowSpan:
    case Prop::GridColumnSpan:  return MakeU(p, 1u);
    // 滚动条：厚 8 DIP，轨道/滑块半透明黑；直角、无边框（圆角/边框走 0 兜底）
    // 滑块默认更浅（约 19% 黑）；指针悬停在滑块上时由 Scroller 自绘加深（alpha ×1.6）
    case Prop::ScrollbarTrackWidth:
    case Prop::ScrollbarTrackHeight:
    case Prop::ScrollbarThumbWidth:
    case Prop::ScrollbarThumbHeight:        return MakeF(p, 8.f);
    case Prop::ScrollbarTrackBackgroundColor: return MakeU(p, 0x14000000);
    case Prop::ScrollbarThumbBackgroundColor: return MakeU(p, 0x30000000);
    // 可见性：u = 1 表示可见（默认可见）；default 分支的 0 在这里是"隐藏"，必须显式给
    case Prop::Visible:        return MakeU(p, 1u);
    // 两态布尔（u = 1 开启 / 0 关闭）：default 分支的 0 恰是"关闭"，语义正确，显式写出以固化约定
    case Prop::Italic:         return MakeU(p, 0u);   // 0 = 常规（不斜体）
    case Prop::FlexWrap:       return MakeU(p, 0u);   // 0 = 不换行
    case Prop::NoWrap:         return MakeU(p, 0u);   // 0 = 按可用宽软折行
    default:
        return MakeU(p, 0);   // Flex / 透明 / 0 尺寸
    }
}

StyleValue ResolveProperty(const Element* e, Prop p, const StyleContext& ctx) {
    StyleValue v;
    if (!TryResolve(e, p, ctx, v)) v = BuiltinDefault(p);
    return v;
}

StyleValue ResolveProperty(const Element* e, Prop p) {
    StyleValue v;
    if (TryResolveElement(e, p, v)) return v;
    if (IsInherited(p)) {   // 遍历外读继承属性：向上找最近设置者（15-Properties §5.2）
        for (const Element* a = e->Parent(); a != nullptr; a = a->Parent()) {
            if (TryResolveElement(a, p, v)) return v;
        }
    }
    return BuiltinDefault(p);
}

StyleContext StyleContext::Child(const Element* e) const {
    StyleContext c = *this;
    StyleValue v;
    if (TryResolveElement(e, Prop::Color, v))      c.color = v.u;
    if (TryResolveElement(e, Prop::FontSize, v))   c.fontSize = v.f;
    if (TryResolveElement(e, Prop::LineHeight, v)) c.lineHeight = v.f;
    if (TryResolveElement(e, Prop::LetterSpacing, v)) c.letterSpacing = v.f;
    if (TryResolveElement(e, Prop::WordSpacing, v)) c.wordSpacing = v.f;
    if (TryResolveElement(e, Prop::FontWeight, v)) c.fontWeight = v.u;
    if (TryResolveElement(e, Prop::Italic, v))  c.italic = (v.u != 0);
    if (TryResolveElement(e, Prop::FontFamily, v)) c.family = v.family;   // nullptr 透传引擎默认
    if (TryResolveElement(e, Prop::TextAlign, v))  c.textAlign = v.u;
    if (TryResolveElement(e, Prop::TextOverflow, v)) c.textOverflow = v.u;
    if (TryResolveElement(e, Prop::Visible, v)) c.visible = (v.u != 0);
    return c;
}

// 遍历外读路径（公共 API，签名冻结）
Color Style::Resolve(const Element* element, Prop p) {
    if (element == nullptr) return 0;
    return ResolveProperty(element, p).u;
}

// ---- 定位（04-Layout §4.3）------------------------------------------------
// 脱离文档流：Absolute / Fixed 不参与父的 flex 测量与排列，单独按四边定位。
bool IsOutOfFlow(const Element* e) {
    const uint32_t p = ResolveProperty(e, Prop::Position).u;
    return p == static_cast<uint32_t>(Position::Absolute) ||
           p == static_cast<uint32_t>(Position::Fixed);
}

bool IsFixed(const Element* e) {
    return ResolveProperty(e, Prop::Position).u == static_cast<uint32_t>(Position::Fixed);
}

static uint32_t g_fixedCount = 0;
void ResetFixedCount() noexcept { g_fixedCount = 0; }
void NoteFixed() noexcept { ++g_fixedCount; }
uint32_t FixedCount() noexcept { return g_fixedCount; }

// ---- 最近定位祖先 / 锚点表（04-Layout §4.3）---------------------------------
// Absolute 的定位基准与层叠归属都是"最近 position != Static 的祖先"：布局期按
// 该祖先分组登记，绘制 / 命中在该祖先处统一消费，故可跨中间容器提升（不受中间
// Scroller 的滚动原点与视口 scissor 影响）。Fixed 仍走窗口级层，不进锚点表。
const Element* ContainingBlockOf(const Element* e) {
    const Element* root = e;
    for (const Element* a = e->Parent(); a != nullptr; a = a->Parent()) {
        root = a;
        if (ResolveProperty(a, Prop::Position).u != static_cast<uint32_t>(Position::Static))
            return a;
    }
    return root;   // 无定位祖先 → 初始包含块（根 Bounds = 窗口客户区）
}

namespace {
struct AnchorGroup {
    const Element* cb = nullptr;
    std::vector<Element*> items;
};
uint32_t g_absoluteCount = 0;
uint32_t g_anchorUsed = 0;

std::vector<AnchorGroup>& AnchorGroups() {
    static std::vector<AnchorGroup> v;   // 跨帧复用：clear 保留容量，稳态零分配
    return v;
}
const std::vector<Element*>* AnchorsOf(const Element* cb) {
    const std::vector<AnchorGroup>& groups = AnchorGroups();
    for (uint32_t i = 0; i < g_anchorUsed; ++i)
        if (groups[i].cb == cb) return &groups[i].items;
    return nullptr;
}
}  // namespace

void ResetAbsoluteAnchors() noexcept {
    g_absoluteCount = 0;
    g_anchorUsed = 0;
    for (AnchorGroup& g : AnchorGroups()) g.items.clear();
}

void NoteAbsoluteAnchor(const Element* cb, Element* e) {
    ++g_absoluteCount;
    std::vector<AnchorGroup>& groups = AnchorGroups();
    for (uint32_t i = 0; i < g_anchorUsed; ++i) {
        if (groups[i].cb == cb) { groups[i].items.push_back(e); return; }
    }
    if (g_anchorUsed == groups.size()) groups.emplace_back();
    AnchorGroup& g = groups[g_anchorUsed++];
    g.cb = cb;
    g.items.push_back(e);
}

uint32_t AbsoluteCount() noexcept { return g_absoluteCount; }

// ---- zIndex（04-Layout §4.3）------------------------------------------------
static uint32_t g_zIndexCount = 0;
void ResetZIndexCount() noexcept { g_zIndexCount = 0; }
void NoteZIndex() noexcept { ++g_zIndexCount; }
uint32_t ZIndexCount() noexcept { return g_zIndexCount; }
bool UseOrderedOutOfFlow() noexcept { return ZIndexCount() != 0 || AbsoluteCount() != 0; }

int32_t ZIndexOf(const Element* e) {
    if (IsFixed(e)) return 0;   // Fixed 走窗口级层，不参与容器内排序
    return static_cast<int32_t>(ResolveProperty(e, Prop::ZIndex).u);
}

// 按递归深度分层的跨帧复用缓冲（同 Layout.cpp ItemsAt：内层用 unique_ptr 固定
// 地址，避免外层 resize 搬动 vector 对象导致上层引用悬空）。
const std::vector<Element*>& ZOrderedOutOfFlow(const Element* e, uint32_t depth) {
    static std::vector<std::unique_ptr<std::vector<Element*>>> pool;
    if (pool.size() <= depth) pool.resize(depth + 1);
    if (!pool[depth]) pool[depth] = std::make_unique<std::vector<Element*>>();
    std::vector<Element*>& out = *pool[depth];
    out.clear();
    if (AbsoluteCount() != 0) {
        // Absolute 按包含块提升；Fixed 仍按直接子项就地处理（窗口级层 / inFixedLayer）。
        if (const std::vector<Element*>* a = AnchorsOf(e))
            for (Element* c : *a) out.push_back(c);
        for (Element* c : e->Children()) if (IsFixed(c)) out.push_back(c);
    } else {
        for (Element* c : e->Children()) if (IsOutOfFlow(c)) out.push_back(c);
    }
    bool varied = false;
    for (const Element* c : out) if (ZIndexOf(c) != 0) { varied = true; break; }
    if (varied) {
        std::stable_sort(out.begin(), out.end(), [](const Element* a, const Element* b) {
            return ZIndexOf(a) < ZIndexOf(b);
        });
    }
    return out;
}

// ---- 失效标志（15-Properties §3；M3 将 Text 并入 Layout）-------------------

uint32_t PropFlagsOf(Prop p) {
    switch (p) {
    // Paint：仅重绘
    case Prop::Color:
    case Prop::BackgroundColor:
    case Prop::BackgroundGradient:
    case Prop::CornerRadius:
    case Prop::Opacity:
    case Prop::Shadow:
    // 边框颜色 / 线型：只重绘；BorderWidth 占盒内空间，另见 Layout 组
    case Prop::BorderColor:
    case Prop::BorderStyle:
    // Paint 级 transform：只重收集顶点，不触发 Measure/Arrange
    case Prop::TranslationX:
    case Prop::TranslationY:
    case Prop::Rotation:
    case Prop::Scale:
    case Prop::TextAlign:
    // 文本编辑外观
    case Prop::SelectionColor:
    case Prop::CaretColor:
    // 溢出裁剪只影响绘制（不改布局盒）
    case Prop::Overflow:
    // 滚动条外观（不改布局，几何每帧按属性重算）
    case Prop::ScrollbarTrackWidth:
    case Prop::ScrollbarTrackHeight:
    case Prop::ScrollbarTrackBackgroundColor:
    case Prop::ScrollbarTrackCornerRadius:
    case Prop::ScrollbarTrackBorderColor:
    case Prop::ScrollbarTrackBorderWidth:
    case Prop::ScrollbarThumbWidth:
    case Prop::ScrollbarThumbHeight:
    case Prop::ScrollbarThumbBackgroundColor:
    case Prop::ScrollbarThumbCornerRadius:
    case Prop::ScrollbarThumbBorderColor:
    case Prop::ScrollbarThumbBorderWidth:
        return kFlagPaint;
    // BorderWidth 既改内容盒也改边框绘制 → Layout + Paint
    case Prop::BorderWidth:
        return kFlagLayout | kFlagPaint;
    // Layout：需重新布局（含文本类排版属性，M5 拆出 Text 层）
    case Prop::FontSize:
    case Prop::FontWeight:
    case Prop::FontFamily:
    case Prop::LineHeight:
    // 斜体 / 文本装饰：段落要重新排版（斜体改字形宽度；装饰线进引擎的形状缓存键）
    case Prop::Italic:
    case Prop::TextDecoration:
    case Prop::TextOverflow:   // 省略号截断要重排（截断点随宽度变）
    case Prop::Padding:
    case Prop::Margin:
    case Prop::Width:
    case Prop::Height:
    case Prop::MinWidth:
    case Prop::MaxWidth:
    case Prop::Display:
    case Prop::FlexDirection:
    case Prop::FlexGrow:
    case Prop::FlexShrink:
    case Prop::Gap:
    case Prop::JustifyContent:
    case Prop::AlignItems:
    case Prop::FlexWrap:
    // 布局补充（M5.52）：字距改排版宽度；alignSelf 改单项交叉轴；min/max 高；
    // 行列间距；flexBasis 改主轴基准尺寸；visible 改可见性（布局期写命中标记）
    case Prop::LetterSpacing:
    case Prop::WordSpacing:
    case Prop::AlignSelf:
    case Prop::MinHeight:
    case Prop::MaxHeight:
    case Prop::RowGap:
    case Prop::ColumnGap:
    case Prop::FlexBasis:
    case Prop::WidthPercent:
    case Prop::HeightPercent:
    case Prop::MinWidthPercent:
    case Prop::MaxWidthPercent:
    case Prop::MinHeightPercent:
    case Prop::MaxHeightPercent:
    case Prop::FlexBasisPercent:
    case Prop::AspectRatio:   // 改元素盒另一维尺寸，需重新 Measure/Arrange
    case Prop::AlignContent:  // 多行/多行轨道的交叉轴分布
    case Prop::PaddingPercent:
    case Prop::MarginPercent:
    case Prop::Visible:
    case Prop::NoWrap:         // 改多行排版的换行宽 → 重新 Measure
    // 定位：改布局盒，需重新 Measure/Arrange
    case Prop::Position:
    case Prop::Left:
    case Prop::Top:
    case Prop::Right:
    case Prop::Bottom:
    case Prop::LeftPercent:
    case Prop::TopPercent:
    case Prop::RightPercent:
    case Prop::BottomPercent:
    // zIndex 不改几何，但要靠重排刷新布局期的使用计数（绘制/命中据此短路）
    case Prop::ZIndex:
    // Grid（04-Layout §4.2）：轨道与放置都改布局盒
    case Prop::GridTemplateColumns:
    case Prop::GridTemplateRows:
    case Prop::GridRow:
    case Prop::GridColumn:
    case Prop::GridRowSpan:
    case Prop::GridColumnSpan:
        return kFlagLayout;
    case Prop::Cursor:
        return kFlagNone;   // 光标形态不影响布局也不影响绘制
    case Prop::AppRegion:
        return kFlagNone;   // 只影响窗口非客户区命中，不影响布局 / 绘制 / 文本
    case Prop::UserSelect:
        return kFlagNone;   // 只影响交互（可选中 / 可聚焦），不影响布局与绘制
    default:
        return kFlagLayout;   // 未知属性按最坏情况处理
    }
}

// ---- Paint 级变换（10-Rendering §6.3）------------------------------------
// T(p) = c + t + M(p − c)：c = 元素盒中心（布局 DIP），t = 平移 DIP，
// M = R(θ) · Scale(s)。变换定义在布局空间、与滚动原点无关；像素空间版本
// 经 Transform2D::Scaled(scale) 得到。ResolveProperty 的遍历外路径含级联
// 层 1 动画值，故绘制与命中测试读到的是同一帧的变换。
Transform2D ElementTransform(const Element* e) noexcept {
    const Rect b = e->Bounds();
    const Vec2 c{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
    const StyleValue tx = ResolveProperty(e, Prop::TranslationX);
    const StyleValue ty = ResolveProperty(e, Prop::TranslationY);
    const StyleValue rot = ResolveProperty(e, Prop::Rotation);
    const StyleValue sc = ResolveProperty(e, Prop::Scale);
    return Transform2D::Translation(c.x + tx.f, c.y + ty.f)
         * Transform2D::Rotation(rot.f)
         * Transform2D::Scaling(sc.f)
         * Transform2D::Translation(-c.x, -c.y);
}

void ClearDirtyTree(Element* root) {
    if (root == nullptr) return;
    root->dirty_ = 0;
    root->subtreeDirty_ = false;
    for (Element* c : root->children_) ClearDirtyTree(c);
}

}  // namespace dui
