// ============================================================================
//  DUI/Graphics/Graphics.h — 绘制指令收集与 CPU 侧资源（公共头，进 DUI.h）
//
//  M3：矩形 / 圆角矩形（SDF 片元裁形，10-Rendering §6.2）。
//  对齐已定决策：ADR-001（D3D11 + DXGI）、ADR-013（BGRA8、预乘 Alpha、VSync）、
//  10-Rendering D2（按需全量光栅）。
//  B2 有序显示列表：Painter 记录指令 + 状态槽，Device::Render 按指令顺序
//  流式发射顶点并按段提交（10-Rendering §6.1），单元内严格 painter's algorithm。
//
//  公共面：Painter（自绘控件的绘制接口）+ 顶点/指令结构 + TextureStore。
//  D3D 设备（Device）依赖 d3d11.h，而该头经 rpcndr.h 引入 `#define small char`
//  这类污染业务的宏 → Device 留在内部头 Graphics/Device.h，本头保持纯 C++。
// ============================================================================
#pragma once

#include <cstdint>
#include <memory>
#include <unordered_set>
#include <vector>

#include "Core/Core.h"

namespace dui::graphics {

class Device;   // Graphics/Device.h：App 层内部使用（D3D11 设备，公共头不暴露）

struct ImageTexture;   // 图像纹理句柄（定义在文件末尾）：Painter 只持有 shared_ptr

// 顶点：物理像素空间；矩形参数供片元 SDF 求值（1 像素过渡带 AA，§9-3）
struct Vertex {
    float    x, y;      // 物理像素
    float    lx, ly;    // 相对矩形中心的偏移（像素）
    float    hw, hh;    // 半宽 / 半高（像素）
    float    r0, r1, r2, r3;  // 四角圆角半径：左上 / 右上 / 右下 / 左下（像素）
    uint32_t color;     // R8G8B8A8 内存序（straight alpha；预乘在 PS 完成）
};  // 44B

// 字形顶点（10-Rendering §6.1：pos + uv + rgba8 ≈ 20B）；图集采样批与矩形批分离
struct GlyphVertex {
    float    x, y;      // 物理像素
    float    u, v;      // 图集页 UV
    uint32_t color;     // straight alpha；PS 内乘图集覆盖率后预乘
};

// ---- 有序绘制指令（10-Rendering §6.1）--------------------------------------
// 收集期只记录指令 + 状态槽，顶点在 Device::Render 里按指令顺序流式发射。
// 相邻同批/同资源的指令合并成段提交 → 单元内严格 painter's algorithm。
enum class PaintOp : uint8_t { Rect = 0, Glyph = 1, Shape = 2, Image = 3, Gradient = 4, Mosaic = 5, Poly = 6 };

struct PaintState {
    Transform2D xform{};                 // DIP 空间组合变换（发射期 .Scaled(scale)）
    float originDipX = 0.f, originDipY = 0.f;
};

// 定宽指令（按最坏情形 Shape 的参数定宽，80B）。p[] 布局：
//   Rect  : dipRect.x/y/w/h, r0/r1/r2/r3（四角圆角半径 DIP）
//   Glyph : x/y/w/h（布局空间物理像素）, u0/v0/u1/v1
//   Shape : cx/cy/hw/hh, p0x/p0y, p1x/p1y, extra, halfStroke, kind,
//           r0/r1/r2/r3（四角圆角半径，物理像素）
//   Image : dipRect.x/y/w/h, srcUv u0/v0/du/dv, 胶囊遮罩 ax/ay/bx/by/r
//   Mosaic: dipRect.x/y/w/h, srcUv u0/v0/du/dv, 块尺寸 ku/kv,
//           胶囊遮罩 ax/ay/bx/by/r
//   Poly  : count(顶点数), halfStroke(描边半宽，物理像素),
//           bbox x0/y0/x1/y1（物理像素，含描边外扩）, cx/cy（中心，物理像素）。
//           resource = 多边形顶点池里的起始下标。
//   Gradient: dipRect.x/y/w/h, r0/r1/r2/r3, dx/dy(渐变方向单位向量),
//             t0/t1(渐变轴在盒上的投影范围, DIP)。resource 高 8 位 = spread，
//             低 24 位 = LUT 纹理 id。
struct PaintCommand {
    uint32_t op = 0;
    uint32_t state = 0;
    uint32_t resource = 0;      // Glyph: 图集页 / Image: 纹理 id / 其余 0
    uint32_t color = 0;         // 已打包 R8G8B8A8（含 opacity）
    float    p[16]{};
};

// 发射期段描述符（按绘制顺序线性排布于 VB；跨帧复用，不作常驻指令）
struct EmittedSegment {
    uint32_t byteStart = 0;
    uint32_t quadCount = 0;
    uint32_t op = 0;
    uint32_t resource = 0;
};

// ---------------------------------------------------------------------------
// 运行时绘制程序（业务扩展图元）
//
// 业务用 PaintProgramDesc 描述顶点格式 + HLSL + 发射回调，DUI 负责编译/缓存
// shader、发 DrawCall、绑纹理；业务永远不接触 d3d11.h。描述里的 HLSL 字符串
// 与 name 必须在进程生命期内有效（一般用 constexpr/静态数组）。
// ---------------------------------------------------------------------------

enum class AttribFormat : uint8_t { Float, Float2, Float3, Float4, UByte4Norm };

struct VertexAttrib {
    const char* semantic = "POSITION";   // "POSITION" / "TEXCOORD" / "COLOR"
    uint8_t  index = 0;                  // 语义索引（TEXCOORD0/1…、COLOR0）
    AttribFormat format = AttribFormat::Float2;
    uint16_t offset = 0;                 // 顶点内字节偏移
};

enum class ProgramBlend : uint8_t { Premultiplied, DualSource, Opaque };
enum class ProgramSampler : uint8_t { None, LinearClamp, LinearRepeat, LinearMirror };

// 发射期上下文：业务只往 out 写 4 个顶点（stride 字节/顶点），不碰 D3D11。
// xform 已是完整像素空间变换（含 scale + origin）；X() 等价于 xform.Apply。
struct EmitContext {
    const PaintCommand& cmd;
    const PaintState&   state;
    float               scale;
    Vec2                originPx;   // 当前状态原点（物理像素）
    Transform2D         xform;
    uint8_t*            out;
    uint32_t            stride;
    const std::vector<Vec2>* polyVerts = nullptr;   // Poly 程序读顶点池

    Vec2 X(float x, float y) const noexcept { return xform.Apply(Vec2{x, y}); }
};
using EmitQuadFn = void (*)(const EmitContext&);

struct PaintProgramDesc {
    const char* name = "";             // 诊断用，如 "sc.mosaic"
    std::vector<VertexAttrib> attribs;
    uint32_t stride = 0;               // 必须与 attribs 对齐，且为 4 的倍数
    const char* vs = nullptr;          // HLSL 源码（VS），入口 VSMain
    const char* ps = nullptr;          // HLSL 源码（PS），入口 PSMain
    bool injectUnitClip = true;        // DUI 自动前置 b1 圆角裁剪公共代码
    ProgramBlend blend = ProgramBlend::Premultiplied;
    ProgramSampler sampler = ProgramSampler::None;
    bool usesTexture = false;          // true → cmd.resource 当纹理 id 绑到 t0
    EmitQuadFn emit = nullptr;
};

using ProgramId = uint32_t;
constexpr ProgramId kFirstPaintProgram = 8;   // 0..6 内建，7 保留
constexpr ProgramId kMaxPaintPrograms  = 64;
constexpr ProgramId kInvalidProgram    = 0xFFFFFFFFu;

// 全局注册（任意窗口绘制前调用一次）；返回 kInvalidProgram 表示失败。
ProgramId RegisterPaintProgram(const PaintProgramDesc& desc, String& error);
const PaintProgramDesc* GetPaintProgram(ProgramId id) noexcept;

// 把内建 op（当前仅 Image/Mosaic/Poly）交给已注册的程序绘制：UI 层内的
// dui::Image 等元素仍在发内建指令，这样无需改 UI 层就能用业务 shader。
bool MapPaintOpToProgram(PaintOp op, ProgramId id, String& error);

// 形状顶点（形状批：SDF 图元，48B）。一个图元 = 一个四边形，
// 片元按 kind 在局部坐标里求有符号距离（像素空间的真实距离场）再做 1 像素过渡带 AA。
//   kind 0 胶囊（线段）：params = 端点 A/B（相对中心），extra = 半径
//   kind 1 椭圆        ：params = 半轴 (rx, ry)
//   kind 2 圆角矩形    ：params = 半 ext，radii = 四角圆角半径
//   kind 3 阴影圆角矩形：params = 半 ext，radii = 四角圆角半径，halfStroke = blur
// halfStroke = 0 表示填充，> 0 表示描边（沿等距线偏移）。
// 注意字段顺序与 Graphics.cpp 的输入布局逐字节对应
// （POSITION x,y | TEXCOORD0 lx,ly | TEXCOORD1 params | TEXCOORD2 radii
//   | TEXCOORD3 extra,kind | TEXCOORD4 halfStroke | COLOR）。
struct ShapeVertex {
    float    x, y;        // 物理像素：图元中心
    float    lx, ly;      // 局部坐标（相对中心，物理像素）
    float    p0x, p0y;    // 形状参数 0
    float    p1x, p1y;    // 形状参数 1
    float    r0, r1, r2, r3;  // 四角圆角半径：左上 / 右上 / 右下 / 左下（物理像素）
    float    extra;       // 胶囊半径（物理像素）
    float    kind;        // 0 胶囊 / 1 椭圆 / 2 圆角矩形 / 3 阴影圆角矩形
    float    halfStroke;  // 0 = 填充；> 0 = 描边半宽 / 模糊半径（物理像素）
    uint32_t color;       // R8G8B8A8 内存序（straight alpha；预乘在 PS 完成）
};

// 图像顶点（图像批；独立格式，不与字形批共用）：位置 + 源 uv + 局部坐标
//   + 胶囊遮罩（线段 + 半径）+ 颜色。
//   lx/ly  : 相对 quad 中心的偏移（物理像素），供遮罩求 SDF
//   ax/ay、bx/by : 胶囊线段两端（相对中心，物理像素）
//   mr     : 胶囊半径（物理像素）；<= 0 表示无遮罩
struct ImageVertex {
    float    x, y;        // 物理像素
    float    u, v;        // 纹理 uv（源矩形映射后）
    float    lx, ly;      // 相对中心偏移（物理像素）
    float    ax, ay;      // 胶囊线段端点 A（相对中心，物理像素）
    float    bx, by;      // 胶囊线段端点 B
    float    mr;          // 胶囊半径（物理像素）；<= 0 无遮罩
    uint32_t color;       // R8G8B8A8 内存序（straight alpha）
};  // 48B

// 马赛克顶点（马赛克批）：位置 + 目标矩形内归一化位置 + 局部坐标 + 源 uv 矩形
//   + 块尺寸（uv 单位）+ 胶囊遮罩 + 颜色。
// 块网格**全局对齐**：块的边界落在源纹理的固定网格上（块尺寸 = ku/kv 个 uv），
// 因此同一笔画的各段（每段一个 quad）之间不会错位出缝。
struct MosaicVertex {
    float    x, y;            // 物理像素
    float    u, v;            // 目标矩形内归一化位置（0..1）
    float    lx, ly;          // 相对中心偏移（物理像素）
    float    s0, s1, s2, s3;  // 源区域 uv 矩形 (u0, v0, u1, v1)
    float    ku, kv;          // 块尺寸（uv 单位）
    float    ax, ay;          // 胶囊线段端点 A（相对中心，物理像素）
    float    bx, by;          // 胶囊线段端点 B
    float    mr;              // 胶囊半径（物理像素）；<= 0 无遮罩
    uint32_t color;           // R8G8B8A8 内存序（straight alpha）
};  // 72B

// 胶囊遮罩：把绘制限制在"线段 a→b + 半径 r"的范围内（圆头粗线）。
// 截图工具的橡皮擦 / 马赛克涂抹笔画就是它：一根沿路径的圆头粗线。
// a/b 为绝对 DIP（客户端坐标），r 为半径（DIP）；r <= 0 表示无遮罩。
struct CapsuleMask {
    Vec2 a{};
    Vec2 b{};
    float r = 0.f;
};

// 渐变顶点（渐变批：LUT 采样 + 圆角矩形 SDF 裁形）。
// u = LUT 采样坐标：CPU 按 CSS 角度把角点投影到渐变轴、再按周期归一；可 <0 或 >1，
//     由 sampler 地址模式（CLAMP/WRAP/MIRROR = Pad/Repeat/Reflect）处理 spread；
// local/ext/radii 供 PS 求 SDF 覆盖率，与 Rect 批同规则；
// color 只承载累计不透明度（R=G=B=A=opacity，PS 里乘进 LUT alpha）。
struct GradientVertex {
    float    x, y;        // 物理像素
    float    u;           // LUT 采样 u（可 <0/>1，由 sampler 地址模式处理 spread）
    float    lx, ly;      // 相对矩形中心的偏移（物理像素）
    float    hw, hh;      // 半宽 / 半高（物理像素）
    float    r0, r1, r2, r3;  // 四角圆角半径（物理像素）
    uint32_t color;       // 累计不透明度（alpha 有效）
};  // 48B

// 多边形顶点（多边形批）：位置 + 局部坐标 + 最多 8 个顶点（相对中心）+ 描边半宽 + 颜色。
// 通用多边形（SDF = 各边线段距离取最小 + 奇偶规则定内外），支持**非凸**多边形 ——
// 截图工具的箭头就是这种：D2D 路径几何的六边形（箭杆 + 箭头一体），
// 三角形批与圆角矩形批都表达不了；拆成多个三角形又会在共享边上留下 AA 接缝。
// halfStroke = 0 表示填充，> 0 表示描边（沿边界向两侧各偏移 halfStroke）。
constexpr int kMaxPolyVerts = 8;

struct PolyVertex {
    float    x, y;        // 顶点屏幕位置（物理像素；quad 的四个角）
    float    lx, ly;      // 局部坐标（相对多边形中心，物理像素）
    float    v0x, v0y, v0z, v0w;   // 顶点 0 / 1（相对中心，物理像素）
    float    v1x, v1y, v1z, v1w;   // 顶点 2 / 3
    float    v2x, v2y, v2z, v2w;   // 顶点 4 / 5
    float    v3x, v3y, v3z, v3w;   // 顶点 6 / 7
    float    halfStroke;  // 0 = 填充；> 0 = 描边半宽（物理像素）
    float    count;       // 顶点数（3..kMaxPolyVerts）
    uint32_t color;       // R8G8B8A8 内存序（straight alpha）
};  // 92B

// CPU 端有序指令收集：不生成顶点，坐标换算与状态应用推迟到 Device::Render。
// 顶点格式（Vertex / GlyphVertex / ShapeVertex）仍是 GPU 侧契约，由发射器生成。
// 跨帧复用 vector（容量稳定后零分配）。
class Painter {
public:
    void Reset();

    // 状态槽：变换 / 原点变化才追加新槽，指令按索引引用（10-Rendering §6.2）。
    // scale 参数保留以兼容既有调用；缩放统一在发射期施加。
    void SetOrigin(float dipX, float dipY, float scale);
    void SetTransform(const Transform2D& dipXform);

    // 累计不透明度（祖先链乘积）：设置后本 Painter 发射的所有带色指令都乘上它。
    // 父元素的 Opacity 经由它自动作用于自身背景 / 边框 / 文字 / 阴影与整棵子树
    // （CSS opacity 语义；绘制层按元素逐个预乘，不走离屏合成层）。
    void SetOpacity(float opacity);
    float Opacity() const noexcept { return opacity_; }

    // 帧内临时纹理保活：绘制指令只记纹理 id，而纹理仓库会回收"只剩仓库持有"的
    // 纹理 —— 收集期新建的纹理若没人持有，会在渲染前被回收（画面缺内容）。
    // 挂到本 Painter 上：下一次 Reset()（下一帧收集前）才释放。
    void KeepTexture(std::shared_ptr<ImageTexture> tex) {
        keptTextures_.push_back(std::move(tex));
    }

    // 圆角矩形填充。四角半径独立（CornerRadii）；统一圆角用便捷重载。
    void FillRoundedRect(const Rect& dipRect, const CornerRadii& radii, Color color, float opacity, float scale);
    void FillRoundedRect(const Rect& dipRect, float radiusDip, Color color, float opacity, float scale);
    void AddGlyphQuad(uint32_t page, float x, float y, float w, float h,
                      float u0, float v0, float u1, float v1, Color color);
    // 图像四边形：把纹理的 srcUvRect 区域铺满 dipRect（DIP 坐标 + scale，与
    // FillRoundedRect 同语义）。srcUvRect 为空 → 整幅纹理（uv 0..1）。
    // mask 非空 → 胶囊遮罩：只画"线段 a→b + 半径 r"的范围（圆头粗线），
    // 用于橡皮擦 / 马赛克的自由涂抹笔画。
    void AddImageQuad(uint32_t texture, const Rect& dipRect, Color color, float scale,
                      const Rect& srcUvRect = {}, const CapsuleMask& mask = {});
    // 马赛克四边形：把纹理 srcUvRect 区域按 ku×kv（uv 单位）的块网格分块，
    // 每块取块内 4×4 采样的平均色，铺满 dipRect。块网格全局对齐（源的固定
    // 网格）→ 同一笔画的各段之间不错位。mask 同 AddImageQuad。
    void AddMosaicQuad(uint32_t texture, const Rect& dipRect, const Rect& srcUvRect,
                        float blockU, float blockV, Color color, float scale,
                        const CapsuleMask& mask = {});
    // 渐变四边形：LUT 纹理（1D 色带）铺满 dipRect 并按圆角裁形。
    // dir = 渐变方向单位向量（DIP 坐标，已按 CSS 角度换算）；spread = 0 Pad / 1 Repeat /
    // 2 Reflect，编码进 resource 高 8 位，发射期选 sampler 地址模式。
    // period = LUT 一个周期占整条渐变线的比例（Pad 恒为 1；Repeat/Reflect 为色标跨度），
    // 发射期据此把盒内 u 缩放到跨若干周期。opacity 走累计态。
    void AddGradientQuad(uint32_t lutTexture, const Rect& dipRect, const CornerRadii& radii,
                         Vec2 dirDip, uint8_t spread, float period, float scale);

    // 追加一条已注册程序的自定义图元指令；返回引用直接写 p[]（零额外拷贝）。
    // p[0..3] 约定为 DIP 矩形 x/y/w/h（指令剔除按它做 AABB）；其余参数自由。
    PaintCommand& AddProgram(ProgramId id, uint32_t resource, Color color);

    // 形状指令（DIP 坐标 + scale，与 FillRoundedRect 同语义；2D 绘图控件用）
    void StrokeLine(Vec2 p0, Vec2 p1, Color color, float widthDip, float scale);
    void FillEllipse(Vec2 center, float rxDip, float ryDip, Color color, float scale);
    void StrokeEllipse(Vec2 center, float rxDip, float ryDip, Color color, float widthDip, float scale);
    // 圆角矩形描边：沿等距线偏移 halfStroke（路径居中于描边带）
    void StrokeRoundRect(const Rect& dipRect, const CornerRadii& radii, float widthDip, Color color, float scale);
    void StrokeRoundRect(const Rect& dipRect, float radiusDip, float widthDip, Color color, float scale);

    // 三角形填充 / 描边（箭头头部）：三点（DIP 坐标 + scale）。
    // 描边沿三角形边界向两侧各偏移 widthDip/2（与椭圆描边同一口径）。
    void FillTriangle(Vec2 p0, Vec2 p1, Vec2 p2, Color color, float scale);
    void StrokeTriangle(Vec2 p0, Vec2 p1, Vec2 p2, Color color, float widthDip, float scale);

    // 通用多边形填充 / 描边（DIP 坐标 + scale，与形状类同语义）。
    // 顶点按顺序给出（3..kMaxPolyVerts 个），自动闭合。支持非凸多边形。
    // 描边沿多边形边界向两侧各偏移 widthDip/2（与三角形描边同一口径）。
    void FillPolygon(const Vec2* pts, int count, Color color, float scale);
    void StrokePolygon(const Vec2* pts, int count, Color color, float widthDip, float scale);

    // 像素对齐的边框带（CSS border 的"内描边"语义）：
    // 外盒对齐到整数物理像素（与背景填充同一条 d=0 边界 → 接缝不露底色），
    // 带宽取整为整数物理像素并从外缘向内铺，描边中心线落在像素中心上
    // → 整条边框是实心的一条像素；普通等距描边在 1.25x/1.5x 缩放下 1 DIP
    // 边框会摊到两行各半，底色透出来就像边框"虚"了一截。
    void StrokeBorderBand(const Rect& dipRect, const CornerRadii& radii, float widthDip,
                          Color color, float scale);

    // 阴影（box-shadow 子集）：把元素边框盒按 blur 软化成投影（Shape 批 kind=3）。
    // quad 外扩 blur，SDF 仍以 dipRect 为边界；blur<=0 时由调用方退化成普通矩形。
    void ShadowRoundRect(const Rect& dipRect, const CornerRadii& radii, float blurDip, Color color, float scale);
    void ShadowRoundRect(const Rect& dipRect, float radiusDip, float blurDip, Color color, float scale);

    const std::vector<PaintCommand>& Commands() const noexcept { return commands_; }
    const std::vector<PaintState>& States() const noexcept { return states_; }
    // 多边形顶点池：发射期按指令 resource（起始下标）取用。
    const std::vector<Vec2>& PolyVerts() const noexcept { return polyVerts_; }

    // 像素空间有效矩阵 E = Translate(originPx) · xform(px) · Translate(−originPx)。
    // 发射期与 BeginClip 的裁剪 AABB 共用同一套推导，避免两处漂移。
    Transform2D StateTransform(uint32_t stateIdx, float scale) const noexcept {
        const PaintState& st = states_[stateIdx];
        const float opx = st.originDipX * scale, opy = st.originDipY * scale;
        return Transform2D::Translation(opx, opy) * st.xform.Scaled(scale)
             * Transform2D::Translation(-opx, -opy);
    }
    Transform2D EffectiveTransform(float scale) const noexcept {
        return StateTransform(curState_, scale);
    }

private:
    PaintCommand& NewCommand(PaintOp op, uint32_t resource, uint32_t packed);
    void UseState(const PaintState& next);
    void PushShapeQuad(float cx, float cy, float hw, float hh,
                       float p0x, float p0y, float p1x, float p1y,
                       float extra, float halfStroke, Color color, uint32_t kind,
                       const CornerRadii& radii = CornerRadii{});

    std::vector<PaintCommand> commands_;
    std::vector<PaintState> states_;
    std::vector<Vec2> polyVerts_;   // 多边形顶点池（物理像素，跨指令连续存放）
    std::vector<std::shared_ptr<ImageTexture>> keptTextures_;   // 帧内保活（见 KeepTexture）
    float originDipX_ = 0.f, originDipY_ = 0.f;   // 形状 API 记录期换算用
    float opacity_ = 1.f;   // 累计不透明度（祖先链乘积）
    uint32_t curState_ = 0;
};

// 虚线折线：沿折线按 Dash 图案在 CPU 端切段，逐段 StrokeLine（零 GPU 改动）。
// dash.on <= 0 时退化为逐段实线。供 Canvas 自绘与元素边框虚线共用。
void StrokeDashedPolyline(Painter& p, const Vec2* points, size_t count,
                          Color color, float widthDip, const Dash& dash, float scale);

// 一个绘制单元 = 一个 Painter + scissor 矩形 + 可选圆角裁剪形状（物理像素）。
// 滚动容器的内容单独成单元，用 scissor 裁到视口内；单元顺序即绘制顺序。
// clipShape 只用于 Overflow 圆角裁剪：enabled=true 时像素着色器再乘一次圆角 SDF
// 覆盖率；scissor 仍是轴对齐边界，二者互补。
struct ClipShape {
    float centerX = 0.f, centerY = 0.f;   // 物理像素
    float halfW = 0.f, halfH = 0.f;
    float r0 = 0.f, r1 = 0.f, r2 = 0.f, r3 = 0.f;   // 左上 / 右上 / 右下 / 左下
    bool  enabled = false;
};

struct DrawUnit {
    const Painter* painter = nullptr;
    Rect clipPx{};              // 物理像素裁剪矩形；w/h <= 0 表示整单元不绘制
    ClipShape clipShape{};      // 圆角裁剪（仅 enabled 时生效）
};

// ---------------------------------------------------------------------------
// 图像纹理仓库（进程级单例）
//
//  控件（UI 层 dui::Image）解码图像后登记纹理并持有句柄；App 层每帧调用
//  Sync()：把脏纹理上传到 GPU，并回收控件已释放的纹理（GPU 资源）。
//  与字形图集同构：CPU 侧数据在 UI 层，GPU 侧资源在 Graphics 层。
// ---------------------------------------------------------------------------
struct ImageTexture {
    uint32_t id = 0;              // GPU 纹理 id
    uint32_t width = 0;
    uint32_t height = 0;
    // BGRA8（straight alpha），行序自上而下。共享持有：外部（如截图底图的 Raster）
    // 可与纹理共用同一份像素缓冲，避免整屏图像在 CPU 侧存两份。
    std::shared_ptr<std::vector<uint8_t>> pixels;
    bool dirty = true;            // 待上传
};

class TextureStore {
public:
    static TextureStore& Instance();

    // 登记纹理（CPU 像素已就绪）→ 返回控件持有的句柄
    std::shared_ptr<ImageTexture> Register(uint32_t w, uint32_t h, std::vector<uint8_t>&& pixels);
    // 登记纹理，像素缓冲与外部共享（不复制）：调用方持有同一 shared_ptr。
    std::shared_ptr<ImageTexture> RegisterShared(uint32_t w, uint32_t h,
                                                 std::shared_ptr<std::vector<uint8_t>> pixels);

    // 每帧同步：上传脏纹理 + 回收控件已释放的纹理
    void Sync(Device& dev);
    // 纹理 id 是否仍在仓库中（供各 Device 清理自己持有的已回收纹理）
    bool Has(uint32_t id) const noexcept;

private:
    std::vector<std::shared_ptr<ImageTexture>> textures_;
    std::unordered_set<uint32_t> ids_;   // Has() 的 O(1) 索引，与 textures_ 同步增删
    uint32_t nextId_ = 1;
};

// ---------------------------------------------------------------------------
// 文本薄壳（实现见 Graphics/TextDraw.cpp）
//
//  把一段文本排版成字形批次发进 Painter。字形引擎（text::Engine）是内部头，
//  业务侧无法直接发字形指令 → 这里开一个公共入口。
//
//  约定：fontSizePx 与 originPx 都是**物理像素**；scale 是 DIP→物理像素的比例
//  （字形按 round(fontSizeDip × scale) 光栅，故字号 = fontSizePx 时
//  fontSizeDip = fontSizePx / scale）。originPx 是文本盒左上角。
// ---------------------------------------------------------------------------

// 测量文本的像素尺寸（供标号等需要居中的场合先量后画）。
Vec2 MeasureTextRun(const wchar_t* text, float fontSizePx, float scale, bool bold = false);

// 画一段文本（字形批）。
void DrawTextRun(Painter& p, const wchar_t* text, float fontSizePx, float scale,
                 Vec2 originPx, Color color, bool bold = false);

}  // namespace dui::graphics
