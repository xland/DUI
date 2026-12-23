// ============================================================================
//  DUI/UI/Layout.cpp — Flex 单遍约束布局（04-Layout §4.1/§6，MVP 子集）
//
//  MVP 范围（Todo M3）：Row/Column、gap、padding、Width/Height 固定尺寸、
//  FlexGrow/FlexShrink、MinWidth、交叉轴默认 Stretch。
//  两遍遍历：Measure 自底向上求自然尺寸 → Arrange 自顶向下分配矩形。
//  measure 结果缓存（04-Layout §6.1）列后续优化，M3 每帧全量重算。
// ============================================================================

#include "UI/UI.h"

#include <algorithm>

#include "UI/Scroller.h"

namespace dui {

namespace {

// 四边厚度：百分比左右按父内容盒宽、上下按父内容盒高解析（同 WidthPercent 的基准口径）。
Thickness ResolveThicknessDip(const Element* e, const StyleContext& ctx,
                              Prop dipProp, Prop pctProp) {
    const StyleValue v = ResolveSizeValue(e, dipProp, pctProp);
    if (v.prop == pctProp) {
        return {ctx.percentBasis.x * v.f / 100.f,
                ctx.percentBasis.y * v.extra[0] / 100.f,
                ctx.percentBasis.x * v.extra[1] / 100.f,
                ctx.percentBasis.y * v.extra[2] / 100.f};
    }
    return {v.f, v.extra[0], v.extra[1], v.extra[2]};
}

Thickness ElementPadding(const Element* e, const StyleContext& ctx) {
    return ResolveThicknessDip(e, ctx, Prop::Padding, Prop::PaddingPercent);
}

// 外边距：不属于元素盒（Bounds 仍是 border box），但作为"外边距盒"参与父布局占位。
// 不做塌陷（04-Layout §7-1）。
Thickness ElementMargin(const Element* e, const StyleContext& ctx) {
    return ResolveThicknessDip(e, ctx, Prop::Margin, Prop::MarginPercent);
}

// 盒模型固定为 BorderBox-only：边框始终占盒内空间 → 内容可用宽高恒扣边框。
// 边框宽量化到整物理像素（与绘制侧同口径，见 QuantizeBorderWidth）：
// 内容盒起点 = 边框内缘（整物理像素）→ 边框四边等厚，且子项压不到边框。
Thickness ElementBorderBox(const Element* e, const StyleContext& ctx) {
    const StyleValue v = ResolveProperty(e, Prop::BorderWidth, ctx);
    return QuantizeBorderWidth({v.f, v.extra[0], v.extra[1], v.extra[2]}, ctx.scale);
}

// 百分比尺寸 → DIP：basis 是父内容盒；父尺寸未知（<=0）时保留内容下界。
bool ResolveSizeDip(const SizeSpec& s, float basis, float& out) {
    if (s.kind == SizeKind::None) return false;
    if (s.kind == SizeKind::Percent) {
        if (basis <= 0.f) return false;
        out = basis * s.value / 100.f;
    } else {
        out = s.value;
    }
    return true;
}

// min → max 顺序夹紧（max 后写胜），v 是元素盒尺寸（不含 margin）。
void ClampSize(float& v, const SizeSpec& minS, const SizeSpec& maxS, float basis) {
    float d = 0.f;
    if (ResolveSizeDip(minS, basis, d) && v < d) v = d;
    if (ResolveSizeDip(maxS, basis, d) && v > d) v = d;
}

// 多行 / Grid 行在交叉轴的余量分布：起始偏移 + 相邻行在既有 gap 之上的额外间距。
struct CrossDist {
    float offset = 0.f;      // 第一行相对内容盒起点的偏移
    float extraGap = 0.f;    // 叠加在 rowGap 上
};
CrossDist DistributeCross(Justify j, float total, float used, uint32_t count) {
    CrossDist d;
    if (count < 2) return d;
    const float free = total - used;
    if (free <= 0.f) return d;
    switch (j) {
    case Justify::Center:       d.offset = free * 0.5f; break;
    case Justify::End:          d.offset = free; break;
    case Justify::SpaceBetween: d.extraGap = free / (count - 1); break;
    case Justify::SpaceAround:  d.extraGap = free / count; d.offset = free / (2.f * count); break;
    case Justify::SpaceEvenly:  d.extraGap = free / (count + 1); d.offset = d.extraGap; break;
    default: break;   // Start
    }
    return d;
}

// 元素自身比例（宽/高）：目前只有图像有可靠的原始像素比例；0 = 没有。
float IntrinsicAspectRatio(const Element* e) {
    if (e->GetKind() != Kind::Image) return 0.f;
    const Image* img = static_cast<const Image*>(e);
    const uint32_t w = img->PixelWidth();
    const uint32_t h = img->PixelHeight();
    return w != 0u && h != 0u ? static_cast<float>(w) / static_cast<float>(h) : 0.f;
}

// 生效比例：显式值 > 0 直接用；自动模式取元素原始比例；拿不到就不介入。
float AspectRatioOf(const Element* e, const StyleContext& ctx) {
    const StyleValue v = ResolveProperty(e, Prop::AspectRatio, ctx);
    return v.u != 0u ? IntrinsicAspectRatio(e) : (v.f > 0.f ? v.f : 0.f);
}

// 只设一个维度（含 FlexBasis 占主轴）时按 ratio 推导另一个；两个都设则不介入。
// decl* = 样式里有声明；has* = 该维度已解析出 DIP（百分比可能因父尺寸未知而未解析）。
void ApplyAspectRatio(float& w, float& h, float ratio,
                      bool declW, bool declH, bool hasW, bool hasH,
                      bool declFb, bool hasFb, bool row) {
    if (!(ratio > 0.f)) return;
    if (declFb) {
        if (!hasFb) return;
        if (row) { declW = true; hasW = true; }
        else     { declH = true; hasH = true; }
    }
    if (declW && declH) return;
    if (declW && hasW) { h = w / ratio; return; }
    if (declH && hasH) { w = h * ratio; return; }
}

// 交叉轴是否算"显式尺寸"：写了本轴，或比例生效且写了另一轴（含 flex-basis），
// 避免 Stretch 把按比例推导出来的交叉轴尺寸又拉满。
bool CrossFixedByRatio(const Element* e, const StyleContext& ctx, bool row) {
    if (!(AspectRatioOf(e, ctx) > 0.f)) return false;
    const bool declW = ResolveSizeSpec(e, Prop::Width, Prop::WidthPercent).kind != SizeKind::None;
    const bool declH = ResolveSizeSpec(e, Prop::Height, Prop::HeightPercent).kind != SizeKind::None;
    const bool declFb = ResolveSizeSpec(e, Prop::FlexBasis, Prop::FlexBasisPercent).kind != SizeKind::None;
    return row ? (declW || declFb) : (declH || declFb);
}

// 内容决定尺寸的最小高度（CSS min-height: auto 的近似，纵向）：
// 文本类元素的高度由内容决定，收缩时不应被压到内容高度以下 ——
// 否则盒子被压扁、文字仍按整段绘制，文字就画到了自己盒子外面。
// 仅对**未显式指定 Height**（含 HeightPercent）的文本生效（显式高度是用户意图，尊重之）。
// 返回外边距盒口径的主轴下限；0 = 无下限。
float ContentMinHeight(const Element* e, const StyleContext& ctx) {
    if (e->GetKind() != Kind::Text) return 0.f;
    if (ResolveSizeSpec(e, Prop::Height, Prop::HeightPercent).kind != SizeKind::None) return 0.f;
    const float lineH = static_cast<const Text*>(e)->SingleLineHeight();
    if (lineH <= 0.f) return 0.f;
    const Thickness pad = ElementPadding(e, ctx);
    const Thickness bw  = ElementBorderBox(e, ctx);
    const Thickness mg  = ElementMargin(e, ctx);
    return lineH + pad.top + pad.bottom + bw.top + bw.bottom + mg.top + mg.bottom;
}

// Arrange 前把百分比尺寸按父内容盒（视口）解析回外边距盒口径。
// Measure 阶段父尺寸可能未知而只取内容下界；这里尺寸已定，需要重算一次。
// DIP 尺寸也在 Measure 阶段定过，重设等价且让 min/max 顺序统一。
Vec2 ArrangeMeasured(const Element* e, const StyleContext& ctx, const Vec2& basis, bool row) {
    const Thickness mg = ElementMargin(e, ctx);
    const Vec2 m = e->Measured();
    float w = m.x - mg.left - mg.right;
    float h = m.y - mg.top - mg.bottom;
    const SizeSpec ws = ResolveSizeSpec(e, Prop::Width, Prop::WidthPercent);
    const SizeSpec hs = ResolveSizeSpec(e, Prop::Height, Prop::HeightPercent);
    const SizeSpec fb = ResolveSizeSpec(e, Prop::FlexBasis, Prop::FlexBasisPercent);
    float d = 0.f;
    const bool hasW = ResolveSizeDip(ws, basis.x, d);
    if (hasW) w = d;
    const bool hasH = ResolveSizeDip(hs, basis.y, d);
    if (hasH) h = d;
    const bool hasFb = ResolveSizeDip(fb, row ? basis.x : basis.y, d);
    if (hasFb) {
        if (row) w = d;
        else     h = d;
    }
    ApplyAspectRatio(w, h, AspectRatioOf(e, ctx),
                     ws.kind != SizeKind::None, hs.kind != SizeKind::None,
                     hasW, hasH, fb.kind != SizeKind::None, hasFb, row);
    ClampSize(w, ResolveSizeSpec(e, Prop::MinWidth, Prop::MinWidthPercent),
                 ResolveSizeSpec(e, Prop::MaxWidth, Prop::MaxWidthPercent), basis.x);
    ClampSize(h, ResolveSizeSpec(e, Prop::MinHeight, Prop::MinHeightPercent),
                 ResolveSizeSpec(e, Prop::MaxHeight, Prop::MaxHeightPercent), basis.y);
    return {w + mg.left + mg.right, h + mg.top + mg.bottom};
}

// 每层递归独立的可见子项缓冲（跨帧复用；单线程 UI，ADR-012。Arena 化列 M6）。
// 两层陷阱：
//   1. 不能全递归共享一份：子项循环内会递归 ArrangeElement，递归 clear/push_back
//      会重分配同一缓冲（曾致 0xFEEEFEEE 读崩溃）；
//   2. 外层 vector 扩容会搬动内层 vector 对象本身 → 持有 itemsByDepth[depth]
//      引用的外层帧悬空（递归更深层触发 resize 即炸，0xFDFDFDFD 读崩溃）。
//      故内层用 unique_ptr 固定对象地址，引用跨 resize 稳定。
std::vector<Element*>& ItemsAt(unsigned depth) {
    static std::vector<std::unique_ptr<std::vector<Element*>>> itemsByDepth;
    if (itemsByDepth.size() <= depth) itemsByDepth.resize(depth + 1);
    if (!itemsByDepth[depth]) itemsByDepth[depth] = std::make_unique<std::vector<Element*>>();
    return *itemsByDepth[depth];
}

// ---- 定位（04-Layout §4.3）------------------------------------------------
uint32_t PositionOf(const Element* e, const StyleContext& ctx) {
    return ResolveProperty(e, Prop::Position, ctx).u;
}

// 相对定位：只认 Left/Top，Static 下为 0；Right/Bottom 对 relative 忽略
Vec2 RelativeOffset(const Element* e, const StyleContext& ctx) {
    if (PositionOf(e, ctx) != static_cast<uint32_t>(Position::Relative)) return {};
    Vec2 off{};
    const StyleValue l = ResolveSizeValue(e, Prop::Left, Prop::LeftPercent);
    if (l.prop == Prop::LeftPercent)      off.x = ctx.percentBasis.x * l.f / 100.f;
    else if (l.prop == Prop::Left)        off.x = l.f;
    const StyleValue t = ResolveSizeValue(e, Prop::Top, Prop::TopPercent);
    if (t.prop == Prop::TopPercent)       off.y = ctx.percentBasis.y * t.f / 100.f;
    else if (t.prop == Prop::Top)         off.y = t.f;
    return off;
}

// 窗口客户区：沿 Parent 链到根，根 Bounds 即 {0,0,sizeDip}（fixed 的基准）
Rect WindowRectOf(const Element* e) {
    const Element* r = e;
    while (r->Parent() != nullptr) r = r->Parent();
    return r->Bounds();
}

// 四边定位：未设的一边 = Auto（用自然尺寸），同设两边 = 拉伸。
// 百分比基准 = 包含块（base）宽高，左右对宽、上下对高。
Rect OutOfFlowSlot(const Element* e, const Rect& base, const Vec2& basis, Vec2 nat) {
    float l = 0.f, r = 0.f, t = 0.f, b = 0.f;
    auto Off = [&](Prop dip, Prop pct, float baseLen, float& out) {
        const StyleValue v = ResolveSizeValue(e, dip, pct);
        if (v.prop == pct) { out = baseLen * v.f / 100.f; return true; }
        if (v.prop == dip) { out = v.f; return true; }
        return false;
    };
    const bool hasL = Off(Prop::Left, Prop::LeftPercent, basis.x, l);
    const bool hasR = Off(Prop::Right, Prop::RightPercent, basis.x, r);
    const bool hasT = Off(Prop::Top, Prop::TopPercent, basis.y, t);
    const bool hasB = Off(Prop::Bottom, Prop::BottomPercent, basis.y, b);
    float x = base.x, y = base.y, w = nat.x, h = nat.y;
    if (hasL && hasR) { x = base.x + l; w = base.w - l - r; }
    else if (hasR)    { x = base.x + base.w - r - w; }
    else if (hasL)    { x = base.x + l; }
    if (hasT && hasB) { y = base.y + t; h = base.h - t - b; }
    else if (hasB)    { y = base.y + base.h - b - h; }
    else if (hasT)    { y = base.y + t; }
    return {x, y, w, h};
}

// ---- Grid（04-Layout §4.2）-------------------------------------------------
struct GridPlacement {
    Element* child   = nullptr;
    uint32_t col     = 0, row = 0;
    uint32_t colSpan = 1, rowSpan = 1;
    bool     hasCol  = false, hasRow = false;
};

// 轨道解析 + 自动放置：MeasureContent（natural）与 ArrangeElement 共用同一套规则，
// 避免"测量按一套、排布按另一套"导致尺寸不一致（同 FlexWrap 的教训）。
// natural 阶段只返回外接尺寸；排布阶段把每个子项的矩形（相对内容盒原点）交给 place。
template <class Place>
Vec2 ComputeGrid(const Element* e, const StyleContext& ctx, const Vec2& avail,
                 bool natural, float rowGap, float colGap, Place&& place) {
    const std::vector<GridTrack>* colsDecl = GridTracksOf(e, Prop::GridTemplateColumns);
    const std::vector<GridTrack>* rowsDecl = GridTracksOf(e, Prop::GridTemplateRows);
    const uint32_t nc = colsDecl != nullptr ? static_cast<uint32_t>(colsDecl->size()) : 1u;
    if (nc == 0) return {};

    // 可见的流内子项；脱离流子项由 ArrangeElement 统一按四边定位，不占格。
    std::vector<GridPlacement> pl;
    for (Element* c : e->Children()) {
        if (ResolveProperty(c, Prop::Display, ctx).u == static_cast<uint32_t>(Display::None)) continue;
        if (IsOutOfFlow(c)) continue;
        GridPlacement p;
        p.child = c;
        StyleValue v;
        p.hasCol = TryResolve(c, Prop::GridColumn, ctx, v);
        if (p.hasCol) p.col = v.u;
        p.hasRow = TryResolve(c, Prop::GridRow, ctx, v);
        if (p.hasRow) p.row = v.u;
        p.colSpan = ResolveProperty(c, Prop::GridColumnSpan, ctx).u;
        p.rowSpan = ResolveProperty(c, Prop::GridRowSpan, ctx).u;
        if (p.colSpan == 0) p.colSpan = 1;
        if (p.rowSpan == 0) p.rowSpan = 1;
        if (p.colSpan > nc) p.colSpan = nc;
        if (p.hasCol && p.col + p.colSpan > nc) p.col = nc - p.colSpan;
        pl.push_back(p);
    }

    // 占位表；行不足时追加隐式行（未声明 rows 时全部按 Auto）。
    uint32_t nr = rowsDecl != nullptr ? static_cast<uint32_t>(rowsDecl->size()) : 1u;
    if (nr == 0) nr = 1;
    std::vector<uint8_t> occupied;
    occupied.resize(static_cast<size_t>(nc) * nr, 0);
    auto FreeAt = [&](uint32_t c, uint32_t r, uint32_t cs, uint32_t rs) {
        if (c + cs > nc || r + rs > nr) return false;
        for (uint32_t y = r; y < r + rs; ++y)
            for (uint32_t x = c; x < c + cs; ++x)
                if (occupied[y * nc + x] != 0) return false;
        return true;
    };
    auto Mark = [&](uint32_t c, uint32_t r, uint32_t cs, uint32_t rs) {
        for (uint32_t y = r; y < r + rs; ++y)
            for (uint32_t x = c; x < c + cs; ++x)
                occupied[y * nc + x] = 1;
    };
    for (GridPlacement& p : pl) {
        bool done = false;
        bool relaxed = false;   // 显式位置被占 → 放宽为按序自动放置，避免死循环
        while (!done) {
            const bool useRow = p.hasRow && !relaxed;
            const bool useCol = p.hasCol && !relaxed;
            for (uint32_t r = useRow ? p.row : 0; r < nr; ++r) {
                if (useRow && r != p.row) break;   // 显式行：只在该行找
                for (uint32_t c = useCol ? p.col : 0; c < nc; ++c) {
                    if (useCol && c != p.col) break;   // 显式列：只在该列找
                    if (!FreeAt(c, r, p.colSpan, p.rowSpan)) continue;
                    Mark(c, r, p.colSpan, p.rowSpan);
                    p.col = c; p.row = r;
                    done = true;
                    break;
                }
                if (done) break;
            }
            if (!done) {
                if (!relaxed) relaxed = true;
                else {
                    nr += 1;
                    occupied.resize(static_cast<size_t>(nc) * nr, 0);
                }
            }
        }
    }

    // 轨道尺寸：非 Fixed 轨道先取内容下界（跨格按均摊），再覆盖 Fixed / Percent，
    // 最后把剩余空间按 Flex 份数分配。natural 阶段无确定容器尺寸，Percent 与
    // Flex 都保留内容下界；排布阶段才按 avail 解析。
    std::vector<float> colSize, rowSize;
    colSize.resize(nc, 0.f);
    rowSize.resize(nr, 0.f);
    for (const GridPlacement& p : pl) {
        const float perCol = (p.child->Measured().x - colGap * (p.colSpan - 1)) / p.colSpan;
        const float perRow = (p.child->Measured().y - rowGap * (p.rowSpan - 1)) / p.rowSpan;
        if (perCol > 0.f)
            for (uint32_t i = 0; i < p.colSpan; ++i)
                colSize[p.col + i] = std::max(colSize[p.col + i], perCol);
        if (perRow > 0.f)
            for (uint32_t i = 0; i < p.rowSpan; ++i)
                rowSize[p.row + i] = std::max(rowSize[p.row + i], perRow);
    }
    auto TrackAt = [](const std::vector<GridTrack>* decl, uint32_t i) {
        return decl != nullptr && i < decl->size()
             ? (*decl)[i] : GridTrack{GridTrackKind::Auto, 0.f};
    };
    auto ResolveAxis = [&](const std::vector<GridTrack>* decl, std::vector<float>& size, float total, float gap) {
        const uint32_t n = static_cast<uint32_t>(size.size());
        float fixed = 0.f, shares = 0.f;
        for (uint32_t i = 0; i < n; ++i) {
            const GridTrack t = TrackAt(decl, i);
            if (t.kind == GridTrackKind::Fixed) {
                size[i] = t.value;
                fixed += t.value;
            } else if (t.kind == GridTrackKind::Percent && !natural) {
                size[i] = total * t.value / 100.f;
                fixed += size[i];
            } else if (t.kind == GridTrackKind::Flex && !natural) {
                shares += t.value;   // 尺寸由剩余空间决定，不进 fixed
            } else {
                fixed += size[i];    // Auto（及 natural 模式的 Percent/Flex）：内容下界
            }
        }
        const float remain = total - fixed - gap * (n > 1 ? n - 1 : 0);
        if (shares > 0.f && remain > 0.f) {
            for (uint32_t i = 0; i < n; ++i) {
                const GridTrack t = TrackAt(decl, i);
                if (t.kind == GridTrackKind::Flex)
                    size[i] = remain * (t.value / shares);
            }
        }
    };
    ResolveAxis(colsDecl, colSize, avail.x, colGap);
    ResolveAxis(rowsDecl, rowSize, avail.y, rowGap);

    float totalW = colGap * (nc - 1), totalH = rowGap * (nr - 1);
    for (float v : colSize) totalW += v;
    for (float v : rowSize) totalH += v;
    if (natural) return {totalW, totalH};

    const uint32_t align = ResolveProperty(e, Prop::AlignItems, ctx).u;
    const uint32_t alignContent = ResolveProperty(e, Prop::AlignContent, ctx).u;
    const CrossDist rowDist = DistributeCross(static_cast<Justify>(alignContent),
                                               avail.y, totalH, nr);
    for (const GridPlacement& p : pl) {
        float x = 0.f, y = rowDist.offset, w = 0.f, h = 0.f;
        for (uint32_t i = 0; i < p.col; ++i) x += colSize[i] + colGap;
        for (uint32_t i = 0; i < p.row; ++i) y += rowSize[i] + rowGap + rowDist.extraGap;
        for (uint32_t i = 0; i < p.colSpan; ++i) w += colSize[p.col + i];
        for (uint32_t i = 0; i < p.rowSpan; ++i) h += rowSize[p.row + i];
        w += colGap * (p.colSpan - 1);
        h += (rowGap + rowDist.extraGap) * (p.rowSpan - 1);
        // 显式尺寸（含百分比形态）是元素盒，Stretch 时优先于格子尺寸；
        // 比例生效时，推导出来的那条也算显式（否则会被 Stretch 拉掉）
        const bool declW = ResolveSizeSpec(p.child, Prop::Width, Prop::WidthPercent).kind != SizeKind::None;
        const bool declH = ResolveSizeSpec(p.child, Prop::Height, Prop::HeightPercent).kind != SizeKind::None;
        const bool ar = AspectRatioOf(p.child, ctx) > 0.f;
        const bool fixedW = declW || (ar && declH);
        const bool fixedH = declH || (ar && declW);
        // 格子矩形是外边距盒；显式 Width/Height 是元素盒，故取已含 margin 的 Measured()
        const float fw = p.child->Measured().x;
        const float fh = p.child->Measured().y;
        // alignSelf 显式设置则覆盖父的 alignItems（Grid 内不做 Baseline）
        uint32_t a = align;
        StyleValue av;
        if (TryResolve(p.child, Prop::AlignSelf, ctx, av)) a = av.u;
        float cw = fixedW ? fw : w, ch = fixedH ? fh : h;
        if (a != static_cast<uint32_t>(Align::Stretch)) {
            cw = fw;   // Start / Center / End：自然尺寸（含 margin）
            ch = fh;
        }
        float cx = x, cy = y;
        if (a == static_cast<uint32_t>(Align::Center)) {
            cx = x + (w - cw) * 0.5f;
            cy = y + (h - ch) * 0.5f;
        } else if (a == static_cast<uint32_t>(Align::End)) {
            cx = x + (w - cw);
            cy = y + (h - ch);
        }
        place(p.child, Rect{cx, cy, cw > 0.f ? cw : 0.f, ch > 0.f ? ch : 0.f});
    }
    return {totalW, totalH};
}

}  // namespace

// ---------------------------------------------------------------------------
// Measure：传入选定空间，返回自然（外边距盒）尺寸
// ---------------------------------------------------------------------------

Vec2 MeasureElement(Element* e, const Vec2& avail, const StyleContext& parentCtx, bool parentRow) {
    if (ResolveProperty(e, Prop::Display, parentCtx).u == static_cast<uint32_t>(Display::None)) {
        e->measured_ = {};
        return {};
    }

    StyleContext ctx = parentCtx.Child(e);
    // 可见性（继承属性）：隐藏但仍占位。命中测试没有 StyleContext，故布局期落标记。
    e->hidden_ = !ctx.visible;
    const Thickness pad = ElementPadding(e, ctx);
    e->resolvedPadding_ = pad;   // 百分比已解析：绘制 / 文本排版与布局共用
    const Thickness mg = ElementMargin(e, ctx);
    const Thickness bw = ElementBorderBox(e, ctx);   // BorderBox-only：边框恒占盒内空间
    e->resolvedBorder_ = bw;   // 内容盒/PaddingBoxOf 与布局共用同一份量化结果
    const float ax = avail.x - pad.left - pad.right - mg.left - mg.right - bw.left - bw.right;
    const float ay = avail.y - pad.top - pad.bottom - mg.top - mg.bottom - bw.top - bw.bottom;
    // 百分比尺寸对准父内容盒（parentCtx.percentBasis），而非此处 avail：
    // Scroller 主轴用 1e6 测内容，百分比必须对准视口。父尺寸未知时保留内容下界。
    const SizeSpec ws = ResolveSizeSpec(e, Prop::Width, Prop::WidthPercent);
    const SizeSpec hs = ResolveSizeSpec(e, Prop::Height, Prop::HeightPercent);
    const SizeSpec fb = ResolveSizeSpec(e, Prop::FlexBasis, Prop::FlexBasisPercent);
    float wDip = 0.f, hDip = 0.f, fbDip = 0.f;
    const bool hasW = ResolveSizeDip(ws, parentCtx.percentBasis.x, wDip);
    const bool hasH = ResolveSizeDip(hs, parentCtx.percentBasis.y, hDip);
    const bool hasFb = ResolveSizeDip(fb, parentRow ? parentCtx.percentBasis.x
                                                   : parentCtx.percentBasis.y, fbDip);
    // 先把已知维度定下来（含按比例推导出的那条），再拿它收窄内容测量宽度。
    // 比例只在"一个维度已定、另一个未定"时介入；两个都定则不覆盖用户意图。
    float plannedW = 0.f, plannedH = 0.f;
    if (hasW) plannedW = wDip;
    if (hasH) plannedH = hDip;
    // flex-basis（04-Layout §4.1）：主轴基准尺寸，替代主轴上的 Width / 内容自然尺寸。
    // 语义按元素盒（与 Width 一致），非 CSS 的 content-box；百分比对父主轴内容盒。
    if (hasFb) {
        if (parentRow) plannedW = fbDip;
        else           plannedH = fbDip;
    }
    ApplyAspectRatio(plannedW, plannedH, AspectRatioOf(e, ctx),
                     ws.kind != SizeKind::None, hs.kind != SizeKind::None,
                     hasW, hasH, fb.kind != SizeKind::None, hasFb, parentRow);
    const bool fixedW = plannedW > 0.f;
    const bool fixedH = plannedH > 0.f;
    // 宽度已定（含百分比 / 比例推导）时元素盒宽确定 → 内容区宽也确定（= 盒宽 − 内边距 − 边框），
    // 传给 MeasureContent 的可用宽必须按它收窄：否则子内容（文本）会按"父给的宽"排版，
    // 排出来的宽度大于内容区 → 溢出（Measure 阶段与 Arrange 阶段的 content 口径漂移）。
    float contentW = ax > 0.f ? ax : 0.f;
    if (fixedW) {
        const float own = plannedW - pad.left - pad.right - bw.left - bw.right;
        if (own > 0.f && own < contentW) contentW = own;
    }
    const Vec2 innerAvail{contentW, ay > 0.f ? ay : 0.f};
    ctx.percentBasis = innerAvail;   // 子项的百分比基准 = 本元素内容盒（Scroller 主轴是视口）
    const Vec2 content = e->MeasureContent(ctx, innerAvail);

    // size 是元素盒（BorderBox，04-Layout §3）；measured_ 再向外扩出 margin 占位，
    // 父布局的聚合 / grow·shrink / Grid 轨道 / Wrap 装箱统一按外边距盒计算。
    // 盒要装下边框 → 自然尺寸加边框宽度。
    Vec2 size{content.x + pad.left + pad.right + bw.left + bw.right,
              content.y + pad.top + pad.bottom + bw.top + bw.bottom};

    if (fixedW) size.x = plannedW;
    if (fixedH) size.y = plannedH;
    ClampSize(size.x, ResolveSizeSpec(e, Prop::MinWidth, Prop::MinWidthPercent),
                    ResolveSizeSpec(e, Prop::MaxWidth, Prop::MaxWidthPercent),
                    parentCtx.percentBasis.x);
    ClampSize(size.y, ResolveSizeSpec(e, Prop::MinHeight, Prop::MinHeightPercent),
                    ResolveSizeSpec(e, Prop::MaxHeight, Prop::MaxHeightPercent),
                    parentCtx.percentBasis.y);

    e->measured_ = {size.x + mg.left + mg.right, size.y + mg.top + mg.bottom};
    return e->measured_;
}

// Grid 容器的自然尺寸：先测量子项（含脱离流，与 Flex 一致），
// 再按轨道规则聚合（测量与排布共用 ComputeGrid）。
Vec2 MeasureGridContent(const Element* e, const StyleContext& ctx, const Vec2& avail) {
    for (Element* c : e->Children()) {
        if (ResolveProperty(c, Prop::Display, ctx).u == static_cast<uint32_t>(Display::None)) continue;
        MeasureElement(c, avail, ctx, false);   // Grid 里 flex-basis 不适用
    }
    const float gapAll = ResolveProperty(e, Prop::Gap, ctx).f;
    StyleValue gv;
    const float rowGap = TryResolve(e, Prop::RowGap, ctx, gv) ? gv.f : gapAll;
    const float colGap = TryResolve(e, Prop::ColumnGap, ctx, gv) ? gv.f : gapAll;
    return ComputeGrid(e, ctx, avail, true, rowGap, colGap, [](Element*, const Rect&) {});
}

// ---------------------------------------------------------------------------
// Arrange：把确定矩形分给子项，写回 Bounds（相对父）
// ---------------------------------------------------------------------------

void ArrangeElement(Element* e, const Rect& slot, const StyleContext& parentCtx, unsigned depth) {
    if (ResolveProperty(e, Prop::Display, parentCtx).u == static_cast<uint32_t>(Display::None)) {
        e->bounds_ = {};
        return;
    }
    StyleContext ctx = parentCtx.Child(e);
    const Thickness mg = ElementMargin(e, ctx);
    // slot 是父分配的外边距盒；Bounds 只保留元素盒（背景 / 自绘 / 命中都不含 margin）
    const Rect box{slot.x + mg.left, slot.y + mg.top,
                   slot.w - mg.left - mg.right, slot.h - mg.top - mg.bottom};
    e->bounds_ = box;

    const Thickness pad = ElementPadding(e, ctx);
    e->resolvedPadding_ = pad;   // 与 Measure 同一份 DIP 结果，绘制侧直接读
    const Thickness bw = ElementBorderBox(e, ctx);   // BorderBox-only：边框恒占盒内空间
    e->resolvedBorder_ = bw;
    const float contentW = box.w - pad.left - pad.right - bw.left - bw.right;
    const float contentH = box.h - pad.top - pad.bottom - bw.top - bw.bottom;
    Rect content{box.x + pad.left + bw.left, box.y + pad.top + bw.top,
                 contentW > 0.f ? contentW : 0.f,
                 contentH > 0.f ? contentH : 0.f};
    const bool row = ResolveProperty(e, Prop::FlexDirection, ctx).u ==
                     static_cast<uint32_t>(FlexDirection::Row);
    // 百分比基准 = 本元素内容盒（视口），在 Scroller 主轴扩展前取值：
    // 内容 extent 可以远大于视口，百分比不能跟着它变。
    const Vec2 basis{content.w, content.h};
    ctx.percentBasis = basis;
    if (e->GetKind() == Kind::Scroller) {
        // 滚动容器：主轴取"视口尺寸"与"内容自然尺寸"的较大值。
        // 内容不足视口时主轴 = 视口 → freeSpace>0 → FlexGrow 子项铺满整片视口；
        // 内容超出视口时主轴 = 自然尺寸 → 子项按内容排布、extent 超出 → 可滚动。
        // 交叉轴保持视口尺寸（子项比视口宽时溢出 → 横向也可滚）。
        const Vec2 nat = static_cast<Scroller*>(e)->NaturalSize();
        if (row) content.w = std::max(content.w, nat.x);
        else     content.h = std::max(content.h, nat.y);
    }
    // Measure 阶段父尺寸可能未知而只取内容下界；此处尺寸已定，把百分比重解析回 measured_，
    // 供 grow/shrink、主轴排列与交叉轴对齐统一使用。
    for (Element* c : e->children_) {
        if (ResolveProperty(c, Prop::Display, ctx).u == static_cast<uint32_t>(Display::None)) continue;
        c->measured_ = ArrangeMeasured(c, ctx, basis, row);
    }
    // 间距：gap 是通用值；rowGap / columnGap 未设则各自回落 gap（15-Properties §4.4）
    const float gapAll = ResolveProperty(e, Prop::Gap, ctx).f;
    StyleValue gv;
    const float colGap = TryResolve(e, Prop::ColumnGap, ctx, gv) ? gv.f : gapAll;  // 列间距
    const float rowGap = TryResolve(e, Prop::RowGap, ctx, gv) ? gv.f : gapAll;     // 行间距
    const float gap = row ? colGap : rowGap;   // 主轴项间距
    const uint32_t just = ResolveProperty(e, Prop::JustifyContent, ctx).u;
    const uint32_t align = ResolveProperty(e, Prop::AlignItems, ctx).u;

    Vec2 extent{};          // 子项外接范围（相对内容盒原点）→ 滚动容器的内容尺寸
    if (ResolveProperty(e, Prop::Display, ctx).u == static_cast<uint32_t>(Display::Grid)) {
        ComputeGrid(e, ctx, Vec2{content.w, content.h}, false, rowGap, colGap,
            [&](Element* c, const Rect& r) {
                const Vec2 off = RelativeOffset(c, ctx);
                const Rect outer{content.x + r.x + off.x, content.y + r.y + off.y, r.w, r.h};
                ArrangeElement(c, outer, ctx, depth + 1);
                extent.x = std::max(extent.x, outer.Right() - content.x);
                extent.y = std::max(extent.y, outer.Bottom() - content.y);
            });
    } else {
    // 可见子项（缓冲按递归深度分层复用，见 ItemsAt 注释）
    std::vector<Element*>& items = ItemsAt(depth);
    items.clear();
    for (Element* c : e->children_) {
        if (ResolveProperty(c, Prop::Display, ctx).u == static_cast<uint32_t>(Display::None)) continue;
        if (IsOutOfFlow(c)) continue;   // 脱离流子项不参与 flex 统计与排列
        items.push_back(c);
    }

    // 主轴剩余空间分配：grow 拉伸 / shrink 收缩（04-Layout §4.1）；
    // 换行布局按行装箱，不参与 grow/shrink
    const uint32_t wrapMode = ResolveProperty(e, Prop::FlexWrap, ctx).u;
    const bool wrapRow = row && wrapMode != 0;
    const int n = static_cast<int>(items.size());
    float total = 0.f;
    for (Element* c : items) total += row ? c->measured_.x : c->measured_.y;
    total += gap * (n > 1 ? n - 1 : 0);
    const float mainContent = row ? content.w : content.h;
    const float freeSpace = mainContent - total;

    if (n > 0 && freeSpace > 0.f && !wrapRow) {
        float grow = 0.f;
        for (Element* c : items) grow += ResolveProperty(c, Prop::FlexGrow, ctx).f;
        if (grow > 0.f) {
            for (Element* c : items) {
                const float g = ResolveProperty(c, Prop::FlexGrow, ctx).f;
                float& m = row ? c->measured_.x : c->measured_.y;
                m += freeSpace * (g / grow);
            }
        }
    } else if (n > 0 && freeSpace < 0.f && !wrapRow) {
        // 收缩：按 shrink × 当前尺寸加权（CSS 近似；04-Layout §7-7 单遍近似）
        // 图像元素不参与收缩：保持自然尺寸（被压缩会变形）
        float weight = 0.f;
        for (Element* c : items) {
            const float m = row ? c->measured_.x : c->measured_.y;
            if (c->GetKind() == Kind::Image) continue;
            weight += ResolveProperty(c, Prop::FlexShrink, ctx).f * m;
        }
        if (weight > 0.f) {
            for (Element* c : items) {
                if (c->GetKind() == Kind::Image) continue;   // 保持自然尺寸
                const float s = ResolveProperty(c, Prop::FlexShrink, ctx).f;
                const float m0 = row ? c->measured_.x : c->measured_.y;
                const float take = (-freeSpace) * (s * m0 / weight);
                float& m = row ? c->measured_.x : c->measured_.y;
                m = m0 > take ? m0 - take : 0.f;
                if (!row) {
                    // 内容下限（CSS min-height:auto）：纵向不把文本压到单行行高以下，
                    // 否则文字按整段绘制 → 溢出自己的盒子（"文本超出父元素"）
                    const float minContent = ContentMinHeight(c, ctx);
                    if (m < minContent) m = minContent;
                }
                if (row) {
                    // m 是外边距盒主轴；MinWidth 指元素盒，故补上左右 margin
                    float minDip = 0.f;
                    if (ResolveSizeDip(ResolveSizeSpec(c, Prop::MinWidth, Prop::MinWidthPercent),
                                       basis.x, minDip)) {
                        const Thickness childMg = ElementMargin(c, ctx);
                        const float minOuter = minDip + childMg.left + childMg.right;
                        if (m < minOuter) m = minOuter;   // 夹紧在收缩结果上（04-Layout §5）
                    }
                }
            }
        }
    }

    // 依序排列（04-Layout §4.1）：
    //   主轴：Start / Center / End / SpaceBetween / SpaceAround / SpaceEvenly
    //   交叉轴：Stretch（默认，固定尺寸优先否则拉满）/ Start / Center / End / Baseline
    //   alignSelf 显式设置则覆盖父的 alignItems
    const float crossLen = row ? content.h : content.w;
    auto AlignOf = [&](Element* c) -> uint32_t {
        StyleValue av;
        if (TryResolve(c, Prop::AlignSelf, ctx, av)) return av.u;
        return align;
    };
    // Baseline：各子项按首行文本基线对齐。基线相对外边距盒顶；
    // 无文本基线的元素按 CSS 退化为外边距盒底边。
    auto BaselineOf = [&](Element* c) -> float {
        const float b = c->FirstBaseline();
        if (b < 0.f) return c->Measured().y;
        return ElementMargin(c, ctx).top + ElementBorderBox(c, ctx).top
             + ElementPadding(c, ctx).top + b;
    };

    if (wrapRow) {
        // 换行布局（Row + Wrap）：贪心装箱成行（与 MeasureContent 同一规则），
        // 行内顺序排列，行高 = 行内最高子项，行间同 gap；交叉轴对齐沿用 alignItems
        auto PlaceLine = [&](int j0, int j1, float y, float lineH) {
            float x = content.x;
            for (int j = j0; j < j1; ++j) {
                Element* cc = items[j];
                float cross;
                float crossPos = 0.f;
                const bool fixedCrossC =
                    ResolveSizeSpec(cc, Prop::Height, Prop::HeightPercent).kind != SizeKind::None ||
                    CrossFixedByRatio(cc, ctx, true);
                // 显式 Height（含百分比）是元素盒；Measured() 已含 margin，与外边距盒槽位一致
                const uint32_t a = AlignOf(cc);
                if (a == static_cast<uint32_t>(Align::Center)) {
                    cross = cc->Measured().y;
                    crossPos = (lineH - cross) * 0.5f;
                } else if (a == static_cast<uint32_t>(Align::End)) {
                    cross = cc->Measured().y;
                    crossPos = lineH - cross;
                } else if (a == static_cast<uint32_t>(Align::Start) ||
                           a == static_cast<uint32_t>(Align::Baseline)) {
                    // Start：贴起始边不拉伸；Baseline：换行布局暂不支持基线对齐，按自然尺寸
                    cross = cc->Measured().y;
                } else if (fixedCrossC) {
                    cross = cc->Measured().y;
                } else {
                    cross = lineH;             // Stretch（默认）：拉到行高
                }
                const Vec2 off = RelativeOffset(cc, ctx);   // 相对定位：布局盒偏移
                const Rect outer{x + off.x, y + crossPos + off.y, cc->measured_.x, cross};
                ArrangeElement(cc, outer, ctx, depth + 1);
                x += cc->measured_.x + gap;
                extent.x = std::max(extent.x, outer.Right() - content.x);
                extent.y = std::max(extent.y, outer.Bottom() - content.y);
            }
        };

        std::vector<std::pair<int, int>> lines;   // 各行的 [首, 末) 下标
        std::vector<float> heights;
        float lineW = 0.f;
        int start = 0;                          // 当前行首项下标
        for (int i = 0; i < n; ++i) {
            const float w = items[i]->measured_.x;
            const float add = (i > start) ? gap + w : w;
            if (i > start && lineW + add > content.w) {   // 放不下 → 结算当前行
                float lineH = 0.f;
                for (int j = start; j < i; ++j) lineH = std::max(lineH, items[j]->measured_.y);
                lines.push_back({start, i});
                heights.push_back(lineH);
                lineW = w;
                start = i;                        // 当前项成为新行首项
            } else {
                lineW += add;
            }
        }
        if (start < n) {                          // 最后一行
            float lineH = 0.f;
            for (int j = start; j < n; ++j) lineH = std::max(lineH, items[j]->measured_.y);
            lines.push_back({start, n});
            heights.push_back(lineH);
        }
        // 多行在交叉轴的分布（AlignContent）；空间不足时退化为 Start。
        const uint32_t ac = ResolveProperty(e, Prop::AlignContent, ctx).u;
        float used = rowGap * (lines.size() > 1 ? lines.size() - 1 : 0);
        for (float h : heights) used += h;
        const CrossDist cd = DistributeCross(static_cast<Justify>(ac), content.h,
                                             used, static_cast<uint32_t>(lines.size()));
        float lineY = content.y + cd.offset;
        for (size_t li = 0; li < lines.size(); ++li) {
            PlaceLine(lines[li].first, lines[li].second, lineY, heights[li]);
            lineY += heights[li] + rowGap + cd.extraGap;
        }
    } else {
    // 主轴排列（CSS justify-content）：剩余空间怎么分。
    // 剩余空间按**最终主轴尺寸**算（grow/shrink 之后）—— 用收缩前的旧值会把
    // 内容整体推出容器（grow 后再居中，偏移没有对应空间）。
    float pos = row ? content.x : content.y;
    float step = gap;
    if (n > 0) {
        float used = gap * (n > 1 ? n - 1 : 0);
        for (Element* c : items) used += row ? c->measured_.x : c->measured_.y;
        const float rest = mainContent - used;      // 可为负（内容比容器大）
        switch (static_cast<Justify>(just)) {
        case Justify::Center:
            pos += rest * 0.5f;      // 负空间同样居中（CSS：溢出时两侧溢出）
            break;
        case Justify::End:
            pos += rest;             // 负空间 → 末端对齐（溢出到起始侧）
            break;
        case Justify::SpaceBetween:      // 首尾贴边，间距均分剩余空间
            if (n > 1 && rest > 0.f) step = gap + rest / (n - 1);
            break;
        case Justify::SpaceAround:       // 每项两侧各分一半剩余空间
            if (rest > 0.f) { step = gap + rest / n; pos += rest / (2.f * n); }
            break;
        case Justify::SpaceEvenly:       // 每项两侧各分一份（含首尾）
            if (rest > 0.f) { step = gap + rest / (n + 1); pos += rest / (n + 1); }
            break;
        default:                         // Start
            break;
        }
    }
    // Baseline：各子项按首行基线对齐（取本行最大基线，其余上移到同一基线）。
    // 只在 Row 主轴有意义（基线是垂直概念）；Column 主轴退化为 Start。
    float maxBaseline = 0.f;
    for (Element* c : items) {
        if (row && AlignOf(c) == static_cast<uint32_t>(Align::Baseline))
            maxBaseline = std::max(maxBaseline, BaselineOf(c));
    }
    for (Element* c : items) {
        const float main = row ? c->measured_.x : c->measured_.y;
        const float natCross = row ? c->Measured().y : c->Measured().x;   // 含 margin
        float cross;
        float crossPos = 0.f;
        const bool fixedCross =
            ResolveSizeSpec(c, row ? Prop::Height : Prop::Width,
                               row ? Prop::HeightPercent : Prop::WidthPercent).kind != SizeKind::None ||
            CrossFixedByRatio(c, ctx, row);
        const uint32_t a = AlignOf(c);
        if (a == static_cast<uint32_t>(Align::Center)) {
            cross = natCross;
            crossPos = (crossLen - cross) / 2.f;
        } else if (a == static_cast<uint32_t>(Align::End)) {
            cross = natCross;
            crossPos = crossLen - cross;
        } else if (a == static_cast<uint32_t>(Align::Baseline) && row) {
            cross = natCross;
            crossPos = maxBaseline - BaselineOf(c);
        } else if (a == static_cast<uint32_t>(Align::Start) ||
                   a == static_cast<uint32_t>(Align::Baseline)) {
            cross = natCross;               // 贴起始边，不拉伸（Column 主轴的 Baseline 退化到此）
        } else if (fixedCross) {            // Stretch：显式尺寸优先
            cross = natCross;
        } else if (c->GetKind() == Kind::Image) {
            // 图像：未显式指定该轴尺寸 → 用自然尺寸，不被 Stretch 拉满
            // （拉满会把图像拉变形；显式给了 Width/Height 才按用户尺寸铺开）
            cross = natCross;
        } else {
            cross = crossLen;             // Stretch（默认）
        }
        const Vec2 off = RelativeOffset(c, ctx);   // 相对定位：布局盒偏移
        // 视觉居中补偿：行盒居中 ≠ 墨迹居中 —— DWrite 的 PROPORTIONAL 行距把
        // baseline 压在 ascent×factor 处（雅黑 1.27 em），而汉字墨迹只到 0.83 em，
        // 行盒居中时文字视觉偏下 1~2 DIP。主轴（Column + justify:center）或
        // 交叉轴（Row + align-items:center）居中时，按墨迹中心落位。
        float slotY = row ? content.y + crossPos + off.y : pos + off.y;
        if (c->GetKind() == Kind::Text) {
            const bool mainCenter =
                !row && just == static_cast<uint32_t>(Justify::Center);
            const bool crossCenter =
                row && a == static_cast<uint32_t>(Align::Center);
            if (mainCenter || crossCenter) {
                const Text* t = static_cast<const Text*>(c);
                const float inkC = t->InkCenterFromBoxTop();   // 相对排版原点（内容盒顶）
                const Thickness cpad = ElementPadding(c, ctx);
                const Thickness cbw  = ElementBorderBox(c, ctx);
                const Thickness cmg  = ElementMargin(c, ctx);
                // 元素盒高（不含 margin）：Column 取主轴尺寸，Row 取交叉轴尺寸
                const float boxH = (row ? cross : main) - cmg.top - cmg.bottom;
                // 墨迹中心移到**自己的盒中心** → 元素盒顶下移 delta
                // （基准必须是子项自己的盒，不是容器中心：同一容器里的多个文本
                //   各有自己的行盒，按容器中心落位会把它们全部叠到一处）
                const float delta = boxH * 0.5f - (cpad.top + cbw.top + inkC);
                slotY += delta;
            }
        }
        const Rect childSlot = row ? Rect{pos + off.x, slotY, main, cross}
                                   : Rect{content.x + crossPos + off.x, slotY, cross, main};
        ArrangeElement(c, childSlot, ctx, depth + 1);
        pos += main + step;
        extent.x = std::max(extent.x, childSlot.Right() - content.x);
        extent.y = std::max(extent.y, childSlot.Bottom() - content.y);
    }
    }   // else：单行布局
    }   // else：Flex 布局（Grid 走上方分支）

    // 脱离文档流的子项：不参与 flex 统计与 extent，单独按四边定位（04-Layout §4.3）
    for (Element* c : e->children_) {
        if (ResolveProperty(c, Prop::Display, ctx).u == static_cast<uint32_t>(Display::None)) continue;
        const uint32_t p = PositionOf(c, ctx);
        const bool fixed = p == static_cast<uint32_t>(Position::Fixed);
        if (!fixed && p != static_cast<uint32_t>(Position::Absolute)) continue;
        const Element* cb = nullptr;
        if (fixed) {
            NoteFixed();   // 布局期顺手统计，命中侧据此短路预扫
        } else {
            if (ResolveProperty(c, Prop::ZIndex, ctx).u != 0) NoteZIndex();
            cb = ContainingBlockOf(c);
            NoteAbsoluteAnchor(cb, c);
        }
        // Absolute 相对最近定位祖先的 padding box（边框内缘）；Fixed 相对窗口。
        // Bounds 已是绝对布局坐标，跨层无需累加换算；绘制 / 命中在 CB 处统一消费。
        const Rect base = fixed ? WindowRectOf(c) : PaddingBoxOf(cb, ctx.scale);
        const Vec2 nat{c->measured_.x, c->measured_.y};
        ArrangeElement(c, OutOfFlowSlot(c, base, Vec2{base.w, base.h}, nat), ctx, depth + 1);
    }
    if (e->GetKind() == Kind::Scroller) {
        // 强制换行的子项（RichEditor）：交叉轴 extent 永远夹到视口，
        // 避免宽度连续变化时旧排版宽度短暂大于新视口 → 闪出横向滚动条。
        for (Element* c : e->children_) {
            if (!c->ClampScrollCrossAxis()) continue;
            if (row) extent.y = std::min(extent.y, content.h);
            else     extent.x = std::min(extent.x, content.w);
            break;
        }
        static_cast<Scroller*>(e)->SetContentExtent(extent);
    }
}

void RunLayout(Element* root, const Vec2& sizeDip, float scale) {
    if (root == nullptr) return;
    ResetFixedCount();
    ResetZIndexCount();
    ResetAbsoluteAnchors();
    StyleContext ctx;
    ctx.scale = scale > 0.f ? scale : 1.f;   // 图像类控件据此把像素尺寸换算为 DIP
    ctx.percentBasis = sizeDip;              // 根的父内容盒 = 窗口客户区
    MeasureElement(root, sizeDip, ctx, false);
    ArrangeElement(root, Rect{0.f, 0.f, sizeDip.x, sizeDip.y}, ctx, 0);
}

bool SubtreeLayoutDirty(const Element* e) {
    if ((e->dirty_ & kFlagLayout) != 0) return true;
    for (const Element* c : e->Children()) {
        if (SubtreeLayoutDirty(c)) return true;
    }
    return false;
}

}  // namespace dui
