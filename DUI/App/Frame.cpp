// ============================================================================
//  DUI/App/Frame.cpp — 帧路径组装（App 层组合 UI + Text + Graphics，01-Layering §2）
// ============================================================================

#include "App/App.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <string_view>
#include <vector>

#include "Graphics/Graphics.h"
#include "Graphics/Device.h"
#include "App/NativeWindow.h"
#include "Graphics/TextEngine.h"
#include "UI/Scroller.h"

namespace dui {

namespace {

// ---------------------------------------------------------------------------
// 线性渐变 LUT（CSS linear-gradient 语义）：把色标烘焙成 256×1 BGRA8 色带，
// 登记到进程级 TextureStore 并按内容缓存（渐变是静态声明，不逐帧重烘焙）。
// shader 只按投影 u 采样，spread 由 sampler 地址模式处理（见 Graphics.cpp）。
// ---------------------------------------------------------------------------
constexpr uint32_t kLutSize = 256;

constexpr size_t kMaxLutKeyStops = 32;   // 栈上 key 容量上限，超限走堆分配慢路径
constexpr size_t kLutCacheLimit = 64;    // 缓存条目上限，超出淘汰最久未用

struct LutKeyLess {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a < b; }
};

// 命中路径：直接写栈缓冲，零分配；色标过多时返回 false 退到堆 key。
bool BuildLutKey(const LinearGradient& g, char* buf, size_t& len) noexcept {
    if (g.stops.size() > kMaxLutKeyStops) return false;
    len = 1;
    buf[0] = static_cast<char>(static_cast<uint8_t>(g.spread));
    for (const GradientStop& s : g.stops) {
        std::memcpy(buf + len, &s.offset, 4);
        std::memcpy(buf + len + 4, &s.color, 4);
        len += 8;
    }
    return true;
}

std::string GradientLutKey(const LinearGradient& g) {
    std::string key;
    key.reserve(1 + g.stops.size() * 8 + 1);
    const uint8_t sp = static_cast<uint8_t>(g.spread);
    key.push_back(static_cast<char>(sp));
    for (const GradientStop& s : g.stops) {
        uint8_t buf[8];
        std::memcpy(buf, &s.offset, 4);
        std::memcpy(buf + 4, &s.color, 4);
        key.append(reinterpret_cast<const char*>(buf), 8);
    }
    return key;
}

struct LutEntry {
    std::shared_ptr<graphics::ImageTexture> tex;
    float period = 1.f;   // 一个 LUT 周期占整条渐变线的比例（Pad=1）
    uint64_t used = 0;    // LRU 时间戳
};

// LRU 淘汰项延后一帧释放：本帧绘制命令只记 texture id，若纹理在 Render 前被
// Sync 回收会引用失效。帧开头 ClearRetiredLuts 后，下一帧 Sync 才安全回收。
std::vector<LutEntry>& RetiredLuts() {
    static std::vector<LutEntry> v;
    return v;
}
void ClearRetiredLuts() noexcept { RetiredLuts().clear(); }

// 返回 LUT 纹理 id 与 period；shared_ptr 由静态缓存持有，保证 Sync 不回收。
// Pad：LUT 按色标原始 offset 覆盖整条渐变线，period=1（盒内一次，端点色延伸）。
// Repeat/Reflect：LUT 只存色标自身跨度 [first,last] 的一个周期，period=跨度；
//   发射期把盒内 u 除以 period → 跨多个周期，由 sampler WRAP/MIRROR 展开。
LutEntry GradientLut(const LinearGradient& g) {
    static std::map<std::string, LutEntry, LutKeyLess> cache;
    static uint64_t clock = 0;

    char stackKey[1 + kMaxLutKeyStops * 8];
    size_t stackLen = 0;
    const bool onStack = BuildLutKey(g, stackKey, stackLen);

    auto hit = onStack ? cache.find(std::string_view(stackKey, stackLen))
                       : cache.find(GradientLutKey(g));
    if (hit != cache.end()) {
        hit->second.used = ++clock;
        return hit->second;
    }

    const size_t n = g.stops.size();
    const bool repeat = g.spread != GradientSpread::Pad && n >= 2;
    const float first = g.stops.front().offset;
    const float last = g.stops.back().offset;
    const float span = (repeat && last > first) ? (last - first) : 1.f;

    std::vector<uint8_t> px(static_cast<size_t>(kLutSize) * 4);
    for (uint32_t i = 0; i < kLutSize; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kLutSize - 1);
        // 烘焙采样点：Pad 用 t∈[0,1]；Repeat/Reflect 映射到色标自身一个周期
        const float s = repeat ? (first + t * span) : t;
        uint32_t color = g.stops.front().color;
        if (n >= 2 && s > g.stops.front().offset) {
            // 找最大的 lo 使 stops[lo].offset <= s
            size_t lo = 0;
            for (size_t k = 1; k < n; ++k) {
                if (g.stops[k].offset <= s) lo = k;
                else break;
            }
            if (lo >= n - 1) {
                color = g.stops[n - 1].color;
            } else {
                const GradientStop& a = g.stops[lo];
                const GradientStop& b = g.stops[lo + 1];
                const float segSpan = b.offset - a.offset;
                // 同 offset 两色 = 硬边：直接用后者（CSS 规则）
                const float f = segSpan > 0.f ? (s - a.offset) / segSpan : 1.f;
                const auto ch = [](uint32_t c, int sh) -> float {
                    return static_cast<float>((c >> sh) & 0xFF);
                };
                const auto lerp = [&](int sh) -> uint8_t {
                    const float v = ch(a.color, sh) * (1.f - f) + ch(b.color, sh) * f;
                    return static_cast<uint8_t>(v < 0.f ? 0.f : v > 255.f ? 255.f : v);
                };
                // 0xAARRGGBB → BGRA8 内存序
                px[i * 4 + 0] = lerp(0);  // B
                px[i * 4 + 1] = lerp(8);  // G
                px[i * 4 + 2] = lerp(16); // R
                px[i * 4 + 3] = lerp(24); // A
                continue;
            }
        }
        // 端点色（straight BGRA8）
        px[i * 4 + 0] = (color >> 0) & 0xFF;
        px[i * 4 + 1] = (color >> 8) & 0xFF;
        px[i * 4 + 2] = (color >> 16) & 0xFF;
        px[i * 4 + 3] = (color >> 24) & 0xFF;
    }
    auto tex = graphics::TextureStore::Instance().Register(kLutSize, 1, std::move(px));
    LutEntry entry{tex, span, ++clock}; // 缓存持一份 shared_ptr
    const std::string key = onStack ? std::string(stackKey, stackLen) : GradientLutKey(g);
    cache.emplace(key, entry);

    // 超限淘汰最久未用：释放缓存持有的 shared_ptr，下一帧 Sync 回收 GPU 纹理
    if (cache.size() > kLutCacheLimit) {
        auto victim = cache.begin();
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (it->second.used < victim->second.used) victim = it;
        }
        RetiredLuts().push_back(victim->second);
        cache.erase(victim);
    }
    return entry;                       // 调用方拿另一份，两者都保活纹理
}

// CSS 角度（0° 上 / 90° 右，顺时针）→ DIP 坐标方向向量（y 向下）
Vec2 GradientDirection(float angleDeg) {
    const float rad = angleDeg * 3.14159265f / 180.f;
    return Vec2{std::sin(rad), -std::cos(rad)};
}

// Style 侧枚举 {Pad=0, Reflect=1, Repeat=2} → Graphics sampler 索引
// {CLAMP=0, WRAP=1, MIRROR=2}。两侧顺序不同，必须显式映射，否则
// Reflect / Repeat 用错 sampler，效果互换。
uint8_t GradientSpreadIndex(GradientSpread spread) noexcept {
    switch (spread) {
    case GradientSpread::Reflect: return 2;   // MIRROR
    case GradientSpread::Repeat:  return 1;   // WRAP
    default:                      return 0;   // Pad → CLAMP
    }
}

void DrawTextContent(Element* e, const StyleContext& ctx, graphics::Painter& p, float scale) {
    const Text* t = static_cast<const Text*>(e);
    auto* para = static_cast<text::Paragraph*>(t->ParaHandle());
    if (para == nullptr) return;
    const StyleValue cv = ResolveProperty(e, Prop::Color, ctx);
    // 文本原点 = 内容盒左上 + textAlign 的整体平移（与命中测试共用 Text::TextOriginDip，
    // 保证选区高亮与鼠标命中位置一致）。
    const Vec2 origin = t->TextOriginDip(ctx);
    // 选区底色（user-select；M5.63）—— 压在文字之下（浏览器同序）
    if (t->HasSelection()) {
        std::vector<Rect> rects;
        text::Engine::Get().SelectionRects(para, t->SelectionStart(), t->SelectionEnd(), rects);
        const Color sel = ResolveProperty(e, Prop::SelectionColor, ctx).u;
        for (const Rect& r : rects)
            p.FillRoundedRect(Rect{origin.x + r.x, origin.y + r.y, r.w, r.h}, 0.f, sel, 1.f, scale);
    }
    text::Engine::Get().Draw(para, p, scale, origin, cv.u);
}

// 绘制单元列表：Painter 池（跨帧复用）+ 单元表（顺序即绘制顺序）。
// 滚动容器的内容单独成单元（原点 = -滚动偏移，scissor = 视口）。
class DrawList {
public:
    // 清空单元表（Painter 池保留 → 稳态零分配）
    void Begin() {
        units_.clear();
        used_ = 0;
    }

    graphics::Painter* Acquire() {
        if (used_ == pool_.size())
            pool_.push_back(std::make_unique<graphics::Painter>());
        graphics::Painter* p = pool_[used_++].get();
        p->Reset();   // 新建与复用两条路径都要有默认状态槽
        return p;
    }

    void Commit(graphics::Painter* p, const Rect& clipPx,
                const graphics::ClipShape& clipShape) {
        units_.push_back(graphics::DrawUnit{p, clipPx, clipShape});
    }

    const std::vector<graphics::DrawUnit>& Units() const noexcept { return units_; }

private:
    std::vector<std::unique_ptr<graphics::Painter>> pool_;
    std::vector<graphics::DrawUnit> units_;
    size_t used_ = 0;
};

Rect IntersectRect(const Rect& a, const Rect& b) {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.Right(), b.Right());
    const float y1 = std::min(a.Bottom(), b.Bottom());
    return Rect{x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}

// 圆角裁剪参数（物理像素）。半径规则与 Graphics 的 ClampRadii 一致，
// 发射期与像素着色器看到的边界必须完全重合。
void ClampRadiiPx(float r[4], float w, float h) {
    const float lim = std::min(w, h) * 0.5f;
    for (int i = 0; i < 4; ++i) r[i] = std::clamp(r[i], 0.f, lim);
    float f = 1.f;
    const float top = r[0] + r[1], bottom = r[2] + r[3];
    const float left = r[0] + r[3], right = r[1] + r[2];
    if (top > w && top > 0.f) f = std::min(f, w / top);
    if (bottom > w && bottom > 0.f) f = std::min(f, w / bottom);
    if (left > h && left > 0.f) f = std::min(f, h / left);
    if (right > h && right > 0.f) f = std::min(f, h / right);
    if (f < 1.f) for (int i = 0; i < 4; ++i) r[i] *= f;
}

graphics::ClipShape MakeClipShapePx(const Rect& rPx, const CornerRadii& radiiDip, float scale) {
    graphics::ClipShape s;
    if (rPx.w <= 0.f || rPx.h <= 0.f) return s;
    float rr[4] = {radiiDip.tl * scale, radiiDip.tr * scale,
                   radiiDip.br * scale, radiiDip.bl * scale};
    ClampRadiiPx(rr, rPx.w, rPx.h);
    bool rounded = false;
    for (float v : rr) if (v > 0.5f) { rounded = true; break; }
    if (!rounded) return s;   // 无圆角：scissor 已足够，避免无谓 PS 分支
    s.centerX = rPx.x + rPx.w * 0.5f;
    s.centerY = rPx.y + rPx.h * 0.5f;
    s.halfW = rPx.w * 0.5f;
    s.halfH = rPx.h * 0.5f;
    s.r0 = rr[0]; s.r1 = rr[1]; s.r2 = rr[2]; s.r3 = rr[3];
    s.enabled = true;
    return s;
}

float SdRoundBoxPx(float px, float py, const graphics::ClipShape& s) {
    const float x = px - s.centerX, y = py - s.centerY;
    float r0 = s.r0, r1 = s.r1, r2 = s.r2, r3 = s.r3;
    float rx = x > 0.f ? r1 : r0;
    float ry = x > 0.f ? r2 : r3;
    const float rr = y > 0.f ? ry : rx;
    const float qx = std::fabs(x) - s.halfW + rr;
    const float qy = std::fabs(y) - s.halfH + rr;
    return std::min(std::max(qx, qy), 0.f)
         + std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) - rr;
}

// 子裁剪 AABB 完全落在父圆角形状内时才用子形状（内层圆角更精确）；
// 否则保留父形状，scissor 已把范围收到子的 AABB。
graphics::ClipShape CombineClipShape(const graphics::ClipShape& parent,
                                     const graphics::ClipShape& child) {
    if (!parent.enabled) return child;
    if (!child.enabled) return parent;
    const float xs[2] = {child.centerX - child.halfW, child.centerX + child.halfW};
    const float ys[2] = {child.centerY - child.halfH, child.centerY + child.halfH};
    for (float x : xs) for (float y : ys)
        if (SdRoundBoxPx(x, y, parent) > 0.5f) return parent;
    return child;
}

// 收集器：遍历可见树 → 绘制单元。
// 普通元素进当前单元；滚动容器把内容切到独立单元（原点 = -滚动偏移，
// 裁剪 = 视口 ∩ 当前裁剪），滚动条画在内容之上的父级单元。
// 窗口级 Fixed 层的一项：元素 + 记录时的祖先裁剪快照 + 继承态 + 祖先累计不透明度
struct FixedItem {
    Element* e;
    Rect clipPx;
    StyleContext ctx;
    float alpha;
};

class Collector {
public:
    Collector(DrawList& list, float scale, const Rect& windowPx)
        : list_(list), scale_(scale) {
        origin_ = {0.f, 0.f};
        clipPx_ = windowPx;
        painter_ = AcquirePainter(origin_, 1.f);
    }

    void Collect(Element* e, const StyleContext& parentCtx) { Collect(e, parentCtx, clipPx_, 0, 1.f); }

    // alpha = 祖先链累计不透明度（不含元素自身）
    void Collect(Element* e, const StyleContext& parentCtx, const Rect& clipForFixed,
                 uint32_t depth, float alpha) {
        if (ResolveProperty(e, Prop::Display, parentCtx).u == static_cast<uint32_t>(Display::None)) return;
        // 布局期计数为 0 时整段短路：未使用 Fixed 的应用连 IsFixed 都不解析。
        const bool lift = !inFixedLayer_ && FixedCount() != 0;
        // Fixed 整棵子树延后到窗口级 Fixed 层：不受祖先 transform / 滚动原点影响，
        // 但仍沿用记录时的祖先裁剪快照（04-Layout §4.3）。
        if (lift && IsFixed(e)) {
            FixedLayer().push_back(FixedItem{e, clipForFixed, parentCtx, alpha});
            return;
        }

        const StyleContext ctx = parentCtx.Child(e);

        // 累计不透明度（CSS opacity 语义）：祖先链乘积 × 元素自身 Opacity。
        // 元素自身的背景 / 边框 / 阴影 / 文字与整棵子树共用这一因子 —— 父元素
        // 淡出时文字与子元素一起淡出（不再只淡背景与边框）。
        const float elemAlpha = alpha * OwnOpacity(e);
        painter_->SetOpacity(elemAlpha);

        // 元素自身变换压栈：影响本元素的绘制与整棵子树（先子后父组合）。
        // 恒等变换不压栈 → 未使用 transform 的元素每帧零额外开销。
        const Transform2D saved = xform_;
        const Transform2D local = ElementTransform(e);
        const bool transformed = !local.IsIdentity();
        if (transformed) {
            xform_ = saved * local;
            painter_->SetTransform(xform_);
        }
        TransformScope scope{*this, saved, transformed};

        if (e->GetKind() == Kind::Scroller) {
            CollectScroller(static_cast<Scroller*>(e), ctx, depth, elemAlpha);
            return;
        }

        // 内容裁剪（TextBox/TextArea 的文本溢出）：背景仍画在父级单元，
        // 元素自身内容切到新单元（裁剪 = 内容矩形 ∩ 当前裁剪）。
        Rect clipRect{};
        CornerRadii clipRadii{};
        bool clipped = e->ContentClipRect(clipRect);
        // overflow: hidden / scroll → 子内容裁剪到 padding box（边框内缘），
        // 有圆角时按内缘圆角裁剪。Scroll 与 Hidden 同义，滚动条由 Scroller 负责。
        if (!clipped) {
            const uint32_t ov = ResolveProperty(e, Prop::Overflow, ctx).u;
            if (ov != static_cast<uint32_t>(Overflow::Visible)) {
                clipRect = PaddingBoxOf(e, scale_);
                clipRadii = InnerClipRadiiOf(e);
                clipped = true;
            }
        }
        // visible: false → 占位但不画（子树里显式设可见的元素仍画）
        const bool hidden = e->Hidden();

        if (!hidden) {
            DrawBackground(e, ctx);
            // 边框紧跟背景绘制（阴影 → 背景 → 边框 → 自身内容 → 子元素 → 脱离流子项，
            // 见 Doc/CustomCtrl.md §2.3 / ADR-030）：后画的子元素（含向上溢出边框盒的
            // 浮层，如提示标签）可以正常盖住父边框。
            painter_->SetOpacity(elemAlpha);
            DrawBorder(e, ctx);
        }

        ClipState st;
        if (clipped) st = BeginClip(clipRect, clipRadii, elemAlpha);
        if (!hidden) {
            if (e->GetKind() == Kind::Text) DrawTextContent(e, ctx, *painter_, scale_);
            e->OnPaint(*painter_, ctx, scale_);   // 自定义绘制钩子（背景之后、子元素之前）
        }

        // 定位层叠（04-Layout §4.3）：流内子项先画，脱离流的 Absolute 后画（盖在上面）。
        // Fixed 在树序原位记录到窗口级 Fixed 层（不进当前单元），顺序与
        // Event.cpp::CollectFixedLayer 的两趟遍历一致 → 倒序命中即"后画者先命中"。
        for (Element* c : e->Children())
            if (!IsOutOfFlow(c) || (lift && IsFixed(c))) Collect(c, ctx, clipPx_, depth + 1, elemAlpha);
        // 脱离流趟：Absolute 提升到所属 CB 处，按 zIndex 升序绘制（同值按树序）。
        // 未使用 Absolute / zIndex 时保持原两趟，零额外遍历。
        if (UseOrderedOutOfFlow()) {
            for (Element* c : ZOrderedOutOfFlow(e, depth))
                if (!(lift && IsFixed(c)))
                    Collect(c, ContextOf(c, e, ctx), clipPx_, depth + 1, AlphaOf(c, e, elemAlpha));
        } else {
            for (Element* c : e->Children())
                if (IsOutOfFlow(c) && !(lift && IsFixed(c))) Collect(c, ctx, clipPx_, depth + 1, elemAlpha);
        }

        if (clipped) EndClip(st);

        // Overlay：画在元素内容之上、裁剪之外（父级上下文）——贴边缘的滚动条等。
        // 与 CollectScroller 画 Scroller 滚动条同一层：坐标是父单元空间。
        if (!hidden) e->PaintOverlay(*painter_, scale_);
    }

    // 收尾：提交主树最后一个单元，再统一画窗口级 Fixed 层（盖过所有普通内容，
    // 含滚动条）。每项一个单元：原点 = 窗口、变换 = 恒等、裁剪 = 记录时的
    // 祖先裁剪快照（Scroller 视口不在此列，见 CollectScroller）。
    void Finish() {
        Commit();
        if (FixedLayer().empty()) return;
        inFixedLayer_ = true;
        for (const FixedItem& f : FixedLayer()) {
            origin_ = {0.f, 0.f};
            clipPx_ = f.clipPx;
            xform_ = {};
            painter_ = AcquirePainter(origin_, f.alpha);
            Collect(f.e, f.ctx, f.clipPx, 0, f.alpha);
            Commit();
        }
        inFixedLayer_ = false;
        FixedLayer().clear();
    }

private:
    // 窗口级 Fixed 层：跨帧复用（单线程 UI，ADR-012），稳态零分配
    static std::vector<FixedItem>& FixedLayer() {
        static std::vector<FixedItem> v;
        return v;
    }

    void Commit() { list_.Commit(painter_, clipPx_, clipShape_); }

    // 每取一个新 Painter 都要带上当前组合变换（变换烘进顶点，按单元独立）
    // 与累计不透明度（跨越裁剪 / 滚动单元时不能丢）
    graphics::Painter* AcquirePainter(const Vec2& origin, float opacity) {
        graphics::Painter* p = list_.Acquire();
        p->SetOrigin(origin.x, origin.y, scale_);
        p->SetTransform(xform_);
        p->SetOpacity(opacity);
        return p;
    }

    // 跨中间容器提升到 CB 处绘制的 Absolute，样式继承仍须沿其真实父链重建；
    // 直接子项沿用当前继承态，避免热路径额外遍历。
    StyleContext ContextOf(Element* element, Element* host, const StyleContext& hostCtx) {
        if (element->Parent() == host) return hostCtx;
        static std::vector<Element*> chain;
        chain.clear();
        for (Element* a = element->Parent(); a != nullptr; a = a->Parent()) chain.push_back(a);
        StyleContext c;
        c.scale = scale_;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) c = c.Child(*it);
        return c;
    }

    // 元素自身 Opacity（非继承属性，默认 1）
    static float OwnOpacity(Element* e) {
        float v = ResolveProperty(e, Prop::Opacity).f;
        if (v < 0.f) v = 0.f;
        if (v > 1.f) v = 1.f;
        return v;
    }

    // Absolute / zIndex 提升到 CB 处绘制：样式继承沿真实父链重建（ContextOf），
    // 累计不透明度同样沿真实父链累乘 —— 否则中间祖先的 Opacity 会被跳过。
    float AlphaOf(Element* element, Element* host, float baseAlpha) {
        if (element->Parent() == host) return baseAlpha;
        float a = baseAlpha;
        for (Element* p = element->Parent(); p != nullptr && p != host; p = p->Parent())
            a *= OwnOpacity(p);
        return a;
    }

    // Collect() 有 Scroller / Image 等提前 return，用作用域守卫统一弹栈。
    // 弹栈时只改当前 Painter 的状态，已发射的顶点不受影响。
    struct TransformScope {
        Collector& c;
        Transform2D saved;
        bool active;
        ~TransformScope() {
            if (!active) return;
            c.xform_ = saved;
            c.painter_->SetTransform(c.xform_);
        }
    };

    // 内容裁剪：切到新绘制单元（原点不变，裁剪 = 内容矩形 ∩ 当前裁剪）。
    // 内容矩形是布局空间绝对 DIP，须叠加父级原点平移到窗口空间（与
    // CollectScroller 的视口同理），否则嵌套时裁剪带留在原位。
    struct ClipState {
        Vec2 origin{};
        Rect clip{};
        graphics::ClipShape shape{};
        float alpha = 1.f;
    };

    ClipState BeginClip(const Rect& dipRect, const CornerRadii& radii, float alpha) {
        ClipState st{origin_, clipPx_, clipShape_, alpha};
        Commit();
        painter_ = AcquirePainter(st.origin, alpha);
        // scissor 只能轴对齐，故取变换后四个角点的 AABB：旋转的裁剪盒不会
        // 留在原位。恒等变换时结果与原矩形完全一致（零回归）。
        const Transform2D eff = painter_->EffectiveTransform(scale_);
        const float x0 = (dipRect.x + st.origin.x) * scale_;
        const float y0 = (dipRect.y + st.origin.y) * scale_;
        const float x1 = (dipRect.Right() + st.origin.x) * scale_;
        const float y1 = (dipRect.Bottom() + st.origin.y) * scale_;
        const Vec2 p0 = eff.Apply({x0, y0});
        const Vec2 p1 = eff.Apply({x1, y0});
        const Vec2 p2 = eff.Apply({x1, y1});
        const Vec2 p3 = eff.Apply({x0, y1});
        const float l = std::min(std::min(p0.x, p1.x), std::min(p2.x, p3.x));
        const float t = std::min(std::min(p0.y, p1.y), std::min(p2.y, p3.y));
        const float r = std::max(std::max(p0.x, p1.x), std::max(p2.x, p3.x));
        const float b = std::max(std::max(p0.y, p1.y), std::max(p2.y, p3.y));
        const Rect winPx{l, t, r - l, b - t};
        clipPx_ = IntersectRect(winPx, st.clip);

        // 圆角 SDF 用未变换的整像素边界，与背景 SDF 的 round 口径一致。
        // 有 transform 时圆角也随之旋转，当前 per-unit 常量无法表达 → 退回矩形 scissor。
        graphics::ClipShape child;
        if (eff.IsIdentity()) {
            const Rect exact{std::round(x0), std::round(y0),
                             std::round(x1) - std::round(x0),
                             std::round(y1) - std::round(y0)};
            child = MakeClipShapePx(exact, radii, scale_);
        }
        clipShape_ = CombineClipShape(st.shape, child);
        return st;
    }

    ClipState BeginClip(const Rect& dipRect, float alpha) {
        return BeginClip(dipRect, CornerRadii{}, alpha);
    }

    void EndClip(const ClipState& st) {
        Commit();
        painter_ = AcquirePainter(st.origin, st.alpha);
        origin_ = st.origin;
        clipPx_ = st.clip;
        clipShape_ = st.shape;
    }

    // 阴影（box-shadow 子集）：画在元素背景之下，且先于背景的透明早退 ——
    // 背景透明的元素同样可以有投影。只投元素边框盒，不影响命中测试。
    void DrawShadow(Element* e, const StyleContext& ctx) {
        const StyleValue sh = ResolveProperty(e, Prop::Shadow, ctx);
        if (sh.u == 0) return;                    // 颜色透明 = 无阴影
        const Rect b = e->Bounds();
        if (b.w <= 0.f || b.h <= 0.f) return;
        const Rect r{b.x + sh.extra[0], b.y + sh.extra[1], b.w, b.h};
        const CornerRadii radii = ValueAsCornerRadii(ResolveProperty(e, Prop::CornerRadius, ctx));
        if (sh.f <= 0.f) {
            painter_->FillRoundedRect(r, radii, sh.u, 1.f, scale_);   // 纯偏移硬阴影
        } else {
            painter_->ShadowRoundRect(r, radii, sh.f, sh.u, scale_);
        }
    }

    // 边框（CSS border 子集）：实线/虚线、等宽或分边；占盒内空间，描边带落在边框盒内。
    // 等宽：路径 = 盒内缩 边框宽/2 的圆角矩形，描边带正好落在 [盒内缘, 盒外缘] 之间；
    //       内缘圆角 = 元素圆角 − 边框宽/2（描边带中心线上的半径）。
    // 分边：四条边各自成带（中心线在盒内缘向内 半宽），角部按直角对接（不做 CSS 斜接）；
    //       分边时圆角不生效（角部按直角处理）。
    void DrawBorder(Element* e, const StyleContext& ctx) {
        const StyleValue bc = ResolveProperty(e, Prop::BorderColor, ctx);
        if (bc.u == 0) return;                    // 透明 = 无边框
        // 边框宽量化到整物理像素：与布局侧（ElementBorderBox）同一口径 →
        // 四边等厚，且带的内缘恰好是内容盒起点（正常流内子项不越界压到边框）。
        const Thickness bw = QuantizeBorderWidth(
            ValueAsThickness(ResolveProperty(e, Prop::BorderWidth, ctx)), scale_);
        if (bw.left <= 0.f && bw.top <= 0.f && bw.right <= 0.f && bw.bottom <= 0.f) return;
        const Rect b = e->Bounds();
        if (b.w <= 0.f || b.h <= 0.f) return;
        const uint32_t style = ResolveProperty(e, Prop::BorderStyle, ctx).u;
        const CornerRadii r = ValueAsCornerRadii(ResolveProperty(e, Prop::CornerRadius, ctx));
        // 描边接口不带 opacity：元素与祖先的不透明度已折进 Painter 的累计因子
        const uint32_t col = bc.u;
        const bool uniform = bw.left == bw.top && bw.top == bw.right && bw.right == bw.bottom;
        if (uniform) {
            const float w = bw.left;
            if (style == 0) {
                // 实线边框走像素对齐的边框带（圆角与方角同一条路径）：
                //   外缘 = round(盒边 * scale) → 与背景填充同一条边界，接缝不露底色；
                //   带宽 = 四边里最窄的物理内缩 = 整物理像素 → 四边一样厚；
                //   内缘 ≤ 内容盒起点 → 正常流内子项不越界压到边框。
                painter_->StrokeBorderBand(b, r, w, col, scale_);
                return;
            }
            // 虚线：沿中心线切段（与填充路径无关，保持原实现）
            const float half = w * 0.5f;
            CornerRadii inner{
                std::max(0.f, r.tl - half), std::max(0.f, r.tr - half),
                std::max(0.f, r.br - half), std::max(0.f, r.bl - half),
            };
            const Rect inset{b.x + half, b.y + half, b.w - w, b.h - w};
            if (inset.w <= 0.f || inset.h <= 0.f) return;
            AppendDashRoundRect(inset, inner, w, col, style, scale_);
            return;
        }
        // 分边：四条边各自的带（中心线在盒内缘向内 半宽），角部直角对接
        const float xl = b.x + bw.left * 0.5f, xr = b.Right() - bw.right * 0.5f;
        const float yt = b.y + bw.top * 0.5f, yb = b.Bottom() - bw.bottom * 0.5f;
        struct Side { Vec2 a, e; float w; };
        const Side sides[4] = {
            {{xl, yt}, {xr, yt}, bw.top},      // 上
            {{xr, yt}, {xr, yb}, bw.right},    // 右
            {{xl, yb}, {xr, yb}, bw.bottom},   // 下
            {{xl, yt}, {xl, yb}, bw.left},     // 左
        };
        for (size_t i = 0; i < 4; ++i) {
            const Side& s = sides[i];
            if (s.w <= 0.f) continue;
            if (style == 0) {
                // 实线分边同样用填充带（Rect 图元在发射期把边界取整到整物理像素）：
                // 带的内缘 = round((盒边 + 该边边框宽) * scale)，与布局的内容盒起点
                // 同一口径 → 正常流内子项不越界压到边框；四条带互不重叠，角部由上/下带覆盖。
                const CornerRadii none{};
                const float midH = b.h - bw.top - bw.bottom;
                switch (i) {
                case 0:
                    painter_->FillRoundedRect({ b.x, b.y, b.w, bw.top }, none, col, 1.f, scale_);
                    break;
                case 1:
                    if (midH > 0.f)
                        painter_->FillRoundedRect({ b.Right() - bw.right, b.y + bw.top, bw.right, midH },
                                                  none, col, 1.f, scale_);
                    break;
                case 2:
                    painter_->FillRoundedRect({ b.x, b.Bottom() - bw.bottom, b.w, bw.bottom }, none, col, 1.f, scale_);
                    break;
                default:
                    if (midH > 0.f)
                        painter_->FillRoundedRect({ b.x, b.y + bw.top, bw.left, midH }, none, col, 1.f, scale_);
                    break;
                }
            } else {
                const Vec2 pts[2] = {s.a, s.e};
                AppendDashPolyline(pts, 2, style, s.w, col, scale_);
            }
        }
    }

    // 沿折线按 dash 图案切段描边：转发到 Graphics 公共工具，与 Canvas 虚线共用。
    // Dashed = 实 3w / 空 3w；Dotted = 实 1 DIP / 空 2w（见 Dash 工厂）。
    void AppendDashPolyline(const Vec2* pts, size_t n, uint32_t style, float widthDip,
                             uint32_t col, float scale) {
        const Dash dash = style == 1 ? Dash::Dashed(widthDip) : Dash::Dotted(widthDip);
        graphics::StrokeDashedPolyline(*painter_, pts, n, col, widthDip, dash, scale);
    }

    // 圆角矩形轮廓离散为折线（每角 8 段），供虚线沿中心线切段。
    // 屏幕坐标 y 向下：角圆心在框内，弧角从"一条边"转到"相邻边"
    // （左上 180°→270°：左边→顶边；右上 270°→360°：顶边→右边；
    //   右下 0°→90°：右边→底边；左下 90°→180°：底边→左边）。
    // 路径首尾相接，四条直边由相邻弧的端点连线构成（顶/右/底），
    // 左边由末尾补回首点闭合 —— 缺这一步左边整条不画。
    // 角度按 11.25° 离散，cos/sin 用编译期基准表 + 象限对称，避免每帧 36 次三角调用。
    static constexpr float kArcCos[9] = {
        1.f, 0.98078528f, 0.92387953f, 0.83146961f, 0.70710678f,
        0.55557023f, 0.38268343f, 0.19509032f, 0.f,
    };
    static constexpr float kArcSin[9] = {
        0.f, 0.19509032f, 0.38268343f, 0.55557023f, 0.70710678f,
        0.83146961f, 0.92387953f, 0.98078528f, 1.f,
    };
    void AppendDashRoundRect(const Rect& r, const CornerRadii& rad, float widthDip,
                             uint32_t col, uint32_t style, float scale) {
        const float lim = std::min(r.w, r.h) * 0.5f;
        const float tl = std::min(rad.tl, lim), tr = std::min(rad.tr, lim);
        const float br = std::min(rad.br, lim), bl = std::min(rad.bl, lim);
        const float x0 = r.x, y0 = r.y, x1 = r.Right(), y1 = r.Bottom();
        Vec2 path[4 * 9 + 1];
        size_t n = 0;
        for (int i = 0; i <= 8; ++i) {
            const float c = kArcCos[i], s = kArcSin[i];
            path[n++] = {x0 + tl - tl * c, y0 + tl - tl * s};   // 左上 π+θ
        }
        for (int i = 0; i <= 8; ++i) {
            const float c = kArcCos[i], s = kArcSin[i];
            path[n++] = {x1 - tr + tr * s, y0 + tr - tr * c};   // 右上 3π/2+θ
        }
        for (int i = 0; i <= 8; ++i) {
            const float c = kArcCos[i], s = kArcSin[i];
            path[n++] = {x1 - br + br * c, y1 - br + br * s};   // 右下 θ
        }
        for (int i = 0; i <= 8; ++i) {
            const float c = kArcCos[i], s = kArcSin[i];
            path[n++] = {x0 + bl - bl * s, y1 - bl + bl * c};   // 左下 π/2+θ
        }
        path[n++] = path[0];   // 闭合：补左边
        AppendDashPolyline(path, n, style, widthDip, col, scale);
    }

    void DrawBackground(Element* e, const StyleContext& ctx) {
        DrawShadow(e, ctx);
        const CornerRadii radii = ValueAsCornerRadii(ResolveProperty(e, Prop::CornerRadius, ctx));
        // 元素自身 Opacity 已折进 Painter 的累计不透明度（Collect 里设置），
        // 这里不再单独乘 —— 文字与子树用的是同一个因子。
        const LinearGradient* grad = ResolveGradient(e);
        if (grad != nullptr && !grad->stops.empty()) {
            const Rect b = e->Bounds();
            const LutEntry lut = GradientLut(*grad);
            const Vec2 dir = GradientDirection(grad->angleDeg);
            painter_->AddGradientQuad(lut.tex->id, b, radii, dir,
                                      GradientSpreadIndex(grad->spread), lut.period, scale_);
        } else {
            const StyleValue bg = ResolveProperty(e, Prop::BackgroundColor, ctx);
            if (bg.u != 0) {
                painter_->FillRoundedRect(e->Bounds(), radii, bg.u, 1.f, scale_);
            }
        }
        // 边框在背景之后、子元素之前画（见 DrawBackground 尾注）：溢出到边框带上的
        // 子项（浮层提示等）能盖住边框；布局是 BorderBox-only，常规内容仍不越界。
    }

    void CollectScroller(Scroller* sc, const StyleContext& ctx, uint32_t depth, float alpha) {
        // 容器自身背景（不随内容滚动）；边框紧跟背景、在内容之前画，
        // 与 Collect 同一顺序（背景 → 边框 → 内容/子元素）。
        if (!sc->Hidden()) {
            DrawBackground(sc, ctx);
            painter_->SetOpacity(alpha);
            DrawBorder(sc, ctx);
        }

        // 封存当前单元：父级已画部分到此为止
        Commit();

        sc->ClampScroll();
        const Vec2 off = sc->ScrollOffset();
        const Rect vp = sc->Viewport();

        const Vec2 savedOrigin = origin_;
        const Rect savedClip = clipPx_;
        const graphics::ClipShape savedShape = clipShape_;

        // 内容单元：原点 = 父级原点 − 滚动偏移；裁剪 = 视口（加父级原点平移到
        // 窗口空间，嵌套时随外层滚动一起移动）∩ 当前裁剪。
        // SetOrigin 与 scissor 都是"绝对"量：嵌套时必须叠加父级偏移，
        // 否则外层滚动对内层内容无效、内层裁剪带留在原位（背景被裁没）。
        const Vec2 contentOrigin{savedOrigin.x - off.x, savedOrigin.y - off.y};
        painter_ = AcquirePainter(contentOrigin, alpha);
        origin_ = contentOrigin;
        // 视口是窗口空间的轴对齐 scissor：不随容器 transform 旋转，也不随
        // 内容滚动（用父级 savedOrigin 平移，见上方"绝对量"说明）。
        const Rect vpWinPx{(vp.x + savedOrigin.x) * scale_, (vp.y + savedOrigin.y) * scale_,
                           vp.w * scale_, vp.h * scale_};
        clipPx_ = IntersectRect(vpWinPx, savedClip);
        graphics::ClipShape vpShape;
        if (xform_.IsIdentity()) {
            const Rect exact{std::round(vpWinPx.x), std::round(vpWinPx.y),
                             std::round(vpWinPx.Right()) - std::round(vpWinPx.x),
                             std::round(vpWinPx.Bottom()) - std::round(vpWinPx.y)};
            vpShape = MakeClipShapePx(exact, InnerClipRadiiOf(sc), scale_);
        }
        clipShape_ = CombineClipShape(savedShape, vpShape);

        // 与 Collect() 同规则；Fixed 记录 savedClip（视口求交之前），绕过本层视口 scissor。
        const bool lift = !inFixedLayer_ && FixedCount() != 0;
        for (Element* c : sc->Children())
            if (!IsOutOfFlow(c) || (lift && IsFixed(c))) Collect(c, ctx, savedClip, depth + 1, alpha);
        if (UseOrderedOutOfFlow()) {
            for (Element* c : ZOrderedOutOfFlow(sc, depth))
                if (!(lift && IsFixed(c)))
                    Collect(c, ContextOf(c, sc, ctx), savedClip, depth + 1, AlphaOf(c, sc, alpha));
        } else {
            for (Element* c : sc->Children())
                if (IsOutOfFlow(c) && !(lift && IsFixed(c))) Collect(c, ctx, savedClip, depth + 1, alpha);
        }

        Commit();   // 封存内容单元

        // 回到父级上下文：父级后续兄弟继续画在新单元里
        painter_ = AcquirePainter(savedOrigin, alpha);
        origin_ = savedOrigin;
        clipPx_ = savedClip;
        clipShape_ = savedShape;

        // 滚动条：压在内容之上
        if (!sc->Hidden()) sc->PaintScrollBars(*painter_, scale_);
    }

    DrawList& list_;
    float scale_;
    graphics::Painter* painter_ = nullptr;
    Vec2 origin_{};
    Rect clipPx_{};
    graphics::ClipShape clipShape_{};   // 当前单元的圆角裁剪形状
    Transform2D xform_{};   // 当前组合变换（布局 DIP 空间；下传时按 scale 共轭）
    bool inFixedLayer_ = false;   // 绘制 Fixed 层时不再二次收集
};

}  // namespace

// 帧路径（10-Rendering §2，按需全量光栅）：
// 尺寸同步 → 失效检查（布局脏才重排；只重绘的帧跳过 Measure/Arrange）
// → 图集页同步 → 收集顶点 → 光栅 → Present。
void App::RenderFrame(Window& window, const NativeWindow& native,
                              graphics::Device& device) {
    const Vec2 px = native.ClientSizePx();
    if (px.x <= 0.f || px.y <= 0.f) return;   // 最小化：不进帧

    Element::FlushDeferredDeleted();   // 上一帧派发期摘除的子元素，此刻已脱离事件栈
    ClearRetiredLuts();                 // 上一帧 LRU 淘汰的渐变纹理此刻释放，本帧 Render 已结束

    device.Resize(px);

    Element* root = window.Root();
    if (root->SubtreeDirty()) {
        if (SubtreeLayoutDirty(root)) RunLayout(root, native.ClientSizeDip(), native.Scale());
        ClearDirtyTree(root);
    }

    // 字形图集：整页释放先行，收集（可能触发新字形光栅）后上传脏页。
    // 先让本 Device 自查清理"全局已回收但本设备仍持有"的纹理（多窗口场景：
    // 别的窗口触发的页淘汰 / 纹理回收不会通知到本设备，靠每帧自查兜底）。
    device.PruneStaleResources();
    text::Engine& en = text::Engine::Get();
    text::GlyphAtlas& atlas = en.Atlas();
    for (const uint32_t id : atlas.FreedPages()) device.ReleaseGlyphPage(id);
    atlas.ClearFreed();

    // 收集：可见树 → 绘制单元（滚动容器的内容单独成单元，scissor 裁到视口）
    static DrawList list;   // Painter 池跨帧复用（热路径零分配）
    list.Begin();
    Collector collector(list, native.Scale(), Rect{0.f, 0.f, px.x, px.y});
    StyleContext rootCtx;
    rootCtx.scale = native.Scale();   // 遍历期 DPI 缩放（图像类控件用）
    collector.Collect(root, rootCtx);
    collector.Finish();

    // IME 插入点：布局与收集（OnPaint 里 ClampScroll）之后几何才最终稳定，
    // 在此统一把隐形系统 caret 同步到焦点控件光标处 —— 输入中文时候选窗口
    // 才能在每次提交/换行/改字号后紧跟光标（事件回调里那几次同步可能早于布局）。
    window.SyncImeCaret();

    // 字形图集页 → Device（收集期可能触发新字形光栅，页被标脏 → 这里补传）。
    SyncGlyphPages(device);

    // 图像纹理同步：收集期（Svg 按显示尺寸 / DPI 重光栅）可能产生新纹理或脏像素，
    // 与字形页一样在收集之后、Render 之前上传；控件已释放的纹理在此回收。
    SyncTextures(device);

    device.Render(list.Units().data(), static_cast<uint32_t>(list.Units().size()), native.Scale());
    device.Present();
}

// 整树离屏渲染（自动化 UI 测试 / 视觉回归钩子）：与屏幕帧同一条
// 失效检查 → 布局 → 收集管线，把整棵元素树渲染到 w×h 离屏 RT 并读回像素。
// 窗口无需 Show / 消息循环；与 App::RenderOffscreen（手动 collect 命令）相对，
// 本函数渲染真实元素树，布局 / 显隐 / 裁剪 / 层叠全走真实路径。
// 放在 Frame.cpp：Collector / DrawList 是本文件的文件内类型。
// scaleOverride > 0 时以它替代窗口 DPI 缩放（测试模拟高 DPI 屏）。
bool App::CollectAndRenderTree(Window& window, graphics::Device& device,
                               uint32_t w, uint32_t h, Bitmap& out,
                               float scaleOverride) {
    if (w == 0 || h == 0) return false;
    Element* root = window.Root();
    if (root == nullptr) return false;
    const float scale = scaleOverride > 0.f ? scaleOverride : window.Scale();

    // 与 RenderFrame 相同的失效语义：布局脏才重排；只重绘的帧跳过 Measure/Arrange
    if (root->SubtreeDirty()) {
        if (SubtreeLayoutDirty(root)) RunLayout(root, window.ClientSizeDip(), scale);
        ClearDirtyTree(root);
    }

    static DrawList list;   // Painter 池跨帧复用（与帧路径同一约定）
    list.Begin();
    Collector collector(list, scale, Rect{0.f, 0.f, float(w), float(h)});
    StyleContext rootCtx;
    rootCtx.scale = scale;
    collector.Collect(root, rootCtx);
    collector.Finish();

    // 收集期（可能触发新字形光栅 / 新纹理）之后的资源同步，同帧路径
    SyncGlyphPages(device);
    SyncTextures(device);

    std::vector<uint8_t> pixels;
    if (!device.RenderToTexture(list.Units().data(),
                                static_cast<uint32_t>(list.Units().size()),
                                scale, w, h, pixels)) {
        return false;
    }
    out.width = w;
    out.height = h;
    out.pixels = std::move(pixels);
    return true;
}

// 字形图集页 → Device。dirty 是进程级图集标志，对所有 Device 共享：新窗口 /
// 重建的 Device 首次渲染时页已非 dirty（字形命中缓存未重新光栅），但本设备
// 尚无纹理 → 必传。帧路径与离屏路径共用（离屏渲染发生在帧之外，得自己补）。
void App::SyncGlyphPages(graphics::Device& device) {
    text::Engine& en = text::Engine::Get();
    text::GlyphAtlas& atlas = en.Atlas();
    for (text::AtlasPage& page : atlas.Pages()) {
        if (page.dirty || !device.HasGlyphPage(page.id)) {
            device.UploadGlyphPage(page.id, page.w, page.h, page.bits.data());
            page.dirty = false;
        }
    }
}

// 图像纹理仓库 → Device（脏纹理上传 + 已释放纹理的 GPU 资源回收）。
void App::SyncTextures(graphics::Device& device) {
    graphics::TextureStore::Instance().Sync(device);
}

}  // namespace dui
