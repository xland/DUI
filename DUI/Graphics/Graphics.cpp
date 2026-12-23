// ============================================================================
//  DUI/Graphics/Graphics.cpp — D3D11 设备/交换链/着色器/批提交（M3）
// ============================================================================

#include "Graphics/Graphics.h"
#include "Graphics/Device.h"
#include "Graphics/GlyphAtlas.h"
#include "Graphics/TextEngine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>

#include <d3d11.h>
#include <d3dcompiler.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dcomp.lib")

namespace dui::graphics {

namespace {

// 索引缓冲按此容量一次性分配；超出（>16k quads）在 M5 图集分批时重新设计
constexpr uint32_t kMaxQuads = 16384;

// b1：每个绘制单元一份圆角裁剪参数（48B，HLSL float4 ×3）
struct UnitClipCb {
    float rect[4];      // centerX, centerY, halfW, halfH
    float radii[4];     // tl, tr, br, bl
    float enabled[4];   // x = 0/1
};

// 四角圆角半径夹紧（CSS border-radius 溢出规则的简化版）：
//  ① 每角不超过 min(w,h)/2 —— 超过则圆弧中心跑到盒外，SDF 不再是真实距离
//     （四角同值时与旧的"统一半径夹到 min(w/2,h/2)"完全一致）；
//  ② 相邻两角半径之和不超过该边长度 —— 超出则按同一比例缩小全部半径，
//     避免相邻角互相"吃掉"一条边。
// r 顺序：左上 / 右上 / 右下 / 左下。
void ClampRadii(float r[4], float w, float h) {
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

// DIP → 整物理像素：在 double 下求和、缩放后再四舍五入。
// float32 在 ×scale 后会把 939.49994 舍成 939.5（半像素平局），std::round 进位到 940，
// 与相邻元素（边框内缘 / 子项底边）的 939 差 1 物理像素：半像素对齐时边框带与子项
// 背景互相重叠 1 行，子项后画会盖掉边框。统一用 double 可保证同一 DIP 边界在边框带、
// 背景填充、图像等所有图元里落到同一个物理像素。
inline float SnapPx(double dip, float scale) {
    return static_cast<float>(std::round(dip * static_cast<double>(scale)));
}

// per-unit 圆角裁剪：scissor 只能矩形，这里在像素着色器按父级 padding box
// 的 SDF 再乘一次覆盖率。b1 由 Device::Render 逐单元更新；enabled=0 时零成本。
// MSVC 不接受"宏展开的 raw string literal + raw string literal"相邻拼接，
// 故改为运行时 std::string 拼接；这只在设备初始化时执行一次。
constexpr char kClipCommon[] = R"(
cbuffer UnitClip : register(b1) {
    float4 g_clipRect;      // xy = center, zw = half ext（物理像素）
    float4 g_clipRadii;     // 左上 / 右上 / 右下 / 左下（物理像素）
    float4 g_clipEnabled;   // x = 0/1
};
float UnitClipCoverage(float2 pos) {
    if (g_clipEnabled.x < 0.5) return 1.0;
    float2 p = pos - g_clipRect.xy;
    float4 r = g_clipRadii;
    r.xy = (p.x > 0.0) ? r.yz : r.xw;
    r.x  = (p.y > 0.0) ? r.y : r.x;
    float2 q = abs(p) - g_clipRect.zw + r.x;
    float d = min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
    return 1.0 - smoothstep(-0.5, 0.5, d);
}
)";

std::string WithUnitClip(const char* body) {
    std::string src;
    src.reserve(sizeof(kClipCommon) + std::strlen(body));
    src.append(kClipCommon);
    src.append(body);
    return src;
}

constexpr char kVS[] = R"(
struct VSIn {
    float2 pos    : POSITION;
    float2 local  : TEXCOORD0;
    float2 ext    : TEXCOORD1;
    float4 radii  : TEXCOORD2;   // 四角圆角半径：左上 / 右上 / 右下 / 左下
    float4 color  : COLOR;
};
struct VSOut {
    float4 svpos  : SV_Position;
    float2 local  : TEXCOORD0;
    float2 ext    : TEXCOORD1;
    float4 radii  : TEXCOORD2;
    float4 color  : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
};
VSOut VSMain(VSIn i) {
    VSOut o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.local = i.local;
    o.ext = i.ext;
    o.radii = i.radii;
    o.color = i.color;
    return o;
}
)";

// 圆角矩形 SDF + 1 像素过渡带抗锯齿（10-Rendering §6.2 / §9-3）
const std::string kPS = WithUnitClip(R"(
struct PSIn {
    float4 svpos  : SV_Position;
    float2 local  : TEXCOORD0;
    float2 ext    : TEXCOORD1;
    float4 radii  : TEXCOORD2;   // 四角圆角半径：左上 / 右上 / 右下 / 左下
    float4 color  : COLOR;
};
// 四角圆角矩形距离场（r = 左上/右上/右下/左下）。按象限取半径：先按 x 侧
// （右半 = 右上/右下，左半 = 左上/左下），再按 y 侧取上/下。
// 四角同值时等价于统一半径的 sdRoundBox（结果逐位一致）。
float sdRoundBox4(float2 p, float2 b, float4 r) {
    r.xy = (p.x > 0.0) ? r.yz : r.xw;
    r.x  = (p.y > 0.0) ? r.y : r.x;
    float2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}
float4 PSMain(PSIn i) : SV_Target {
    float  d = sdRoundBox4(i.local, i.ext, i.radii);
    // 过渡带固定 1 像素：d 是像素空间的真实距离（梯度模长=1）。
    // 不能用 fwidth —— 它等于 |ddx|+|ddy|，斜向梯度会算出 1.41 倍宽度，
    // 导致同一形状的不同方向粗细不一（斜边粗、直边细）。
    float  cov = (1.0 - smoothstep(-0.5, 0.5, d)) * UnitClipCoverage(i.svpos.xy);
    float4 c = i.color;
    c.rgb *= c.a;                       // straight → 预乘（ADR-013）
    return float4(c.rgb * cov, c.a * cov);
}
)" );

// 字形批（图集采样）：R8 覆盖率 × 文字色；straight → 预乘（ADR-013）
constexpr char kVSG[] = R"(
struct VSInG {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR;
};
struct VSOutG {
    float4 svpos : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
}
VSOutG VSMain(VSInG i) {
    VSOutG o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.uv = i.uv;
    o.color = i.color;
    return o;
}
)";

const std::string kPSG = WithUnitClip(R"(
Texture2D g_atlas : register(t0);
SamplerState g_sampler : register(s0);
struct PSInG {
    float4 svpos : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR;
};
struct PSOutG {
    float4 color : SV_Target0;   // 预乘文字色（逐子像素覆盖）
    float4 cov   : SV_Target1;   // 覆盖率：混合的 dst 因子取 1 - cov（dual-source）
};
PSOutG PSMain(PSInG i) {
    const float4 t = g_atlas.Sample(g_sampler, i.uv);   // 灰度覆盖率（R=G=B=A，见 TextEngine RasterCb）
    const float clipCov = UnitClipCoverage(i.svpos.xy);
    PSOutG o;
    o.color = float4(i.color.rgb * i.color.a * t.rgb * clipCov,
                     i.color.a * t.a * clipCov);
    o.cov   = float4(t.rgb * clipCov, t.a * clipCov);
    return o;
}
)" );

// 渐变批（LUT 采样 + 圆角矩形 SDF 裁形）：顶点携带 LUT 采样 u（可越界，由
// sampler 地址模式处理 Pad/Repeat/Reflect）+ SDF 参数。LUT 是 N×1 的 BGRA8 色带，
// 已按 CSS 色标插值烘焙，A 通道为 straight；采样后乘累计 opacity 并预乘、乘 cov。
constexpr char kVSGrad[] = R"(
struct VSIn {
    float2 pos    : POSITION;
    float  u      : TEXCOORD0;
    float2 local  : TEXCOORD1;
    float2 ext    : TEXCOORD2;
    float4 radii  : TEXCOORD3;
    float4 color  : COLOR;
};
struct VSOut {
    float4 svpos  : SV_Position;
    float  u      : TEXCOORD0;
    float2 local  : TEXCOORD1;
    float2 ext    : TEXCOORD2;
    float4 radii  : TEXCOORD3;
    float4 color  : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
}
VSOut VSMain(VSIn i) {
    VSOut o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.u = i.u; o.local = i.local; o.ext = i.ext; o.radii = i.radii; o.color = i.color;
    return o;
}
)";

const std::string kPSGrad = WithUnitClip(R"(
Texture2D g_lut : register(t0);
SamplerState g_sampler : register(s0);   // 地址模式：CLAMP/WRAP/MIRROR
struct PSIn {
    float4 svpos  : SV_Position;
    float  u      : TEXCOORD0;
    float2 local  : TEXCOORD1;
    float2 ext    : TEXCOORD2;
    float4 radii  : TEXCOORD3;
    float4 color  : COLOR;
};
float sdRoundBox4(float2 p, float2 b, float4 r) {
    r.xy = (p.x > 0.0) ? r.yz : r.xw;
    r.x  = (p.y > 0.0) ? r.y : r.x;
    float2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}
float4 PSMain(PSIn i) : SV_Target {
    float4 t = g_lut.Sample(g_sampler, float2(i.u, 0.5));   // straight BGRA8
    float  d = sdRoundBox4(i.local, i.ext, i.radii);
    float  cov = (1.0 - smoothstep(-0.5, 0.5, d)) * UnitClipCoverage(i.svpos.xy);
    float  a = t.a * i.color.a;
    return float4(t.rgb * a * cov, a * cov);               // straight → 预乘（ADR-013）
}
)" );

// 形状批（SDF 图元）：一个四边形 + 局部空间有符号距离 + 1 像素过渡带 AA。
// kind：0 胶囊（线段）/ 1 椭圆 / 2 圆角矩形；halfStroke = 0 填充，> 0 描边。
constexpr char kVSS[] = R"(
struct VSInS {
    float2 pos       : POSITION;
    float2 local     : TEXCOORD0;
    float4 params    : TEXCOORD1;
    float4 radii     : TEXCOORD2;   // 四角圆角半径：左上 / 右上 / 右下 / 左下
    float2 extraKind : TEXCOORD3;
    float  halfStroke: TEXCOORD4;
    float4 color     : COLOR;
};
struct VSOutS {
    float4 svpos     : SV_Position;
    float2 local     : TEXCOORD0;
    float4 params    : TEXCOORD1;
    float4 radii     : TEXCOORD2;
    float2 extraKind : TEXCOORD3;
    float  halfStroke: TEXCOORD4;
    float4 color     : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
};
VSOutS VSMain(VSInS i) {
    VSOutS o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.local = i.local;
    o.params = i.params;
    o.radii = i.radii;
    o.extraKind = i.extraKind;
    o.halfStroke = i.halfStroke;
    o.color = i.color;
    return o;
}
)";

const std::string kPSS = WithUnitClip(R"(
struct PSInS {
    float4 svpos     : SV_Position;
    float2 local     : TEXCOORD0;
    float4 params    : TEXCOORD1;
    float4 radii     : TEXCOORD2;
    float2 extraKind : TEXCOORD3;
    float  halfStroke: TEXCOORD4;
    float4 color     : COLOR;
};
// 线段距离（胶囊本体）
float sdSegment(float2 p, float2 a, float2 b) {
    float2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}
// 三角形：凸多边形的精确 SDF —— 到三条边的最小距离（无符号），
// 内外由三个半平面共同判定。顶点相对 quad 中心（物理像素）。
// 先按有向面积把绕向归一为 CCW（左法线指向内部），两种绕向都给出正确符号。
float edgeSignedDist(float2 p, float2 a, float2 b) {
    float2 ba = b - a;
    float len = length(ba);
    float2 n = float2(-ba.y, ba.x) / max(len, 1e-5);   // 左法线
    return dot(n, p - a);                              // >0 在边内侧
}
float sdTriangle(float2 p, float2 a, float2 b, float2 c) {
    float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (area < 0.0) { float2 t = b; b = c; c = t; }   // 顺时针 → 交换两个顶点
    float d = min(min(sdSegment(p, a, b), sdSegment(p, b, c)), sdSegment(p, c, a));
    float e = max(max(edgeSignedDist(p, a, b), edgeSignedDist(p, b, c)),
                  edgeSignedDist(p, c, a));
    return (e > 0.0) ? -d : d;
}
// 椭圆：沿径向的近似真实距离（等值线是椭圆，且梯度模长≈1 → 描边宽度均匀、
// 过渡带宽度正确；中心无奇点）
float sdEllipse(float2 p, float2 r) {
    float2 rr = max(r, float2(1e-4, 1e-4));
    float2 q = p / rr;
    float k = length(q);
    float2 dir = (k > 1e-5) ? q / k : float2(1.0, 0.0);
    return (k - 1.0) * length(rr * dir);
}
// 四角圆角矩形（r = 左上/右上/右下/左下）：按象限取半径，四角同值时等价于统一半径
float sdRoundBox4(float2 p, float2 b, float4 r) {
    r.xy = (p.x > 0.0) ? r.yz : r.xw;
    r.x  = (p.y > 0.0) ? r.y : r.x;
    float2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}
float4 PSMain(PSInS i) : SV_Target {
    float d;
    if (i.extraKind.y < 0.5) {            // 胶囊（线段）
        d = sdSegment(i.local, i.params.xy, i.params.zw) - i.extraKind.x;
    } else if (i.extraKind.y < 1.5) {     // 椭圆
        d = sdEllipse(i.local, i.params.xy);
    } else if (i.extraKind.y < 3.5) {     // 圆角矩形 / 阴影圆角矩形
        d = sdRoundBox4(i.local, i.params.xy, i.radii);
    } else {                              // 三角形（kind 4）
        d = sdTriangle(i.local, i.params.xy, i.params.zw, i.radii.xy);
    }
    float cov;
    if (i.extraKind.y > 2.5 && i.extraKind.y < 3.5) {   // kind 3 阴影
        // kind 3 阴影：halfStroke 复用为 blur（像素）。以元素边界为中心的 S 形
        // 衰减带（d=0 处 cov=0.5，与高斯模糊在边界处的半强度一致）；盒外部分
        // 即投影，盒内部分由元素背景覆盖。
        cov = 1.0 - smoothstep(-i.halfStroke, i.halfStroke, d);
    } else {
        if (i.halfStroke > 0.0) d = abs(d) - i.halfStroke;
        // 过渡带固定 1 像素：三种 SDF 均为像素空间的真实距离（梯度模长≈1）。
        // 不能用 fwidth —— 它等于 |ddx|+|ddy|，斜向梯度会算出 1.41 倍宽度，
        // 导致同一多边形各边粗细不一（斜边粗、水平/垂直边细）。
        cov = 1.0 - smoothstep(-0.5, 0.5, d);
    }
    float4 c = i.color;
    const float clipCov = UnitClipCoverage(i.svpos.xy);
    c.rgb *= c.a;                        // straight → 预乘（ADR-013）
    return float4(c.rgb * cov * clipCov, c.a * cov * clipCov);
}
)" );

bool CompileShader(const char* src, const char* entry, const char* target, ID3DBlob** blob, String& error) {
    ID3DBlob* err = nullptr;
    const HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr,
                                  entry, target, 0, 0, blob, &err);
    if (FAILED(hr)) {
        error = L"shader compile failed";
        if (err != nullptr) {
            const char* msg = static_cast<const char*>(err->GetBufferPointer());
            error.assign(msg, msg + err->GetBufferSize());   // ASCII 日志可直接读
            err->Release();
        }
        return false;
    }
    if (err != nullptr) err->Release();
    return true;
}

// ---- 运行时绘制程序注册表 ---------------------------------------------------
// ProgramId 直接当数组下标：内建 0..6 + 动态 8..63。描述结构的字符串由注册表
// 自己持有副本，业务用栈上 std::string 拼 HLSL 也安全。
struct RegisteredProgram {
    PaintProgramDesc desc;
    std::string nameStorage;
    std::string vsStorage;
    std::string psStorage;
};

std::unique_ptr<RegisteredProgram> g_programs[kMaxPaintPrograms];
ProgramId g_opProgram[7] = {kInvalidProgram, kInvalidProgram, kInvalidProgram,
                            kInvalidProgram, kInvalidProgram, kInvalidProgram,
                            kInvalidProgram};
uint32_t g_quadBytes[kMaxPaintPrograms] = {
    4 * sizeof(Vertex), 4 * sizeof(GlyphVertex), 4 * sizeof(ShapeVertex),
    4 * sizeof(ImageVertex), 4 * sizeof(GradientVertex), 4 * sizeof(MosaicVertex),
    4 * sizeof(PolyVertex),
};
UINT g_stride[kMaxPaintPrograms] = {
    static_cast<UINT>(sizeof(Vertex)), static_cast<UINT>(sizeof(GlyphVertex)),
    static_cast<UINT>(sizeof(ShapeVertex)), static_cast<UINT>(sizeof(ImageVertex)),
    static_cast<UINT>(sizeof(GradientVertex)), static_cast<UINT>(sizeof(MosaicVertex)),
    static_cast<UINT>(sizeof(PolyVertex)),
};

size_t AttribBytes(AttribFormat f) noexcept {
    switch (f) {
    case AttribFormat::Float:      return 4;
    case AttribFormat::Float2:     return 8;
    case AttribFormat::Float3:     return 12;
    case AttribFormat::Float4:     return 16;
    case AttribFormat::UByte4Norm: return 4;
    }
    return 0;
}

DXGI_FORMAT AttribDxgi(AttribFormat f) noexcept {
    switch (f) {
    case AttribFormat::Float:      return DXGI_FORMAT_R32_FLOAT;
    case AttribFormat::Float2:     return DXGI_FORMAT_R32G32_FLOAT;
    case AttribFormat::Float3:     return DXGI_FORMAT_R32G32B32_FLOAT;
    case AttribFormat::Float4:     return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case AttribFormat::UByte4Norm: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    return DXGI_FORMAT_UNKNOWN;
}

bool KnownSemantic(const char* s) noexcept {
    return s != nullptr && (std::strcmp(s, "POSITION") == 0 ||
                            std::strcmp(s, "TEXCOORD") == 0 ||
                            std::strcmp(s, "COLOR") == 0);
}

const PaintProgramDesc* FindProgram(ProgramId id) noexcept {
    if (id >= kFirstPaintProgram && id < kMaxPaintPrograms && g_programs[id] != nullptr)
        return &g_programs[id]->desc;
    return nullptr;
}

// 指令 op → 实际使用的 program（动态 op 直接用 op，内建 3/5/6 走映射）
ProgramId ProgramOfOp(uint32_t op) noexcept {
    if (op >= kFirstPaintProgram) return FindProgram(op) != nullptr ? op : kInvalidProgram;
    if (op < 7) return g_opProgram[op];
    return kInvalidProgram;
}

// 指令在物理像素空间的 AABB，用于视口剔除。四类 op 的坐标语义不同
// （Rect / Image 存 DIP、Glyph 存布局空间物理像素、Shape 存含 origin 的物理像素），
// 先各自还原矩形，再施加状态槽的有效矩阵取四角包围盒。
Rect CommandBounds(const PaintCommand& c, const PaintState& st,
                   const Transform2D& eff, float scale) {
    float x0, y0, x1, y1;
    if (c.op == static_cast<uint32_t>(PaintOp::Rect) ||
        c.op == static_cast<uint32_t>(PaintOp::Image) ||
        c.op == static_cast<uint32_t>(PaintOp::Mosaic) ||
        c.op == static_cast<uint32_t>(PaintOp::Gradient)) {
        x0 = (c.p[0] + st.originDipX) * scale;
        y0 = (c.p[1] + st.originDipY) * scale;
        x1 = x0 + c.p[2] * scale;
        y1 = y0 + c.p[3] * scale;
    } else if (c.op == static_cast<uint32_t>(PaintOp::Glyph)) {
        x0 = c.p[0] + st.originDipX * scale;
        y0 = c.p[1] + st.originDipY * scale;
        x1 = x0 + c.p[2];
        y1 = y0 + c.p[3];
    } else if (c.op == static_cast<uint32_t>(PaintOp::Poly)) {
        // 多边形：p[2..5] 已是物理像素的包围盒（含描边外扩）。
        x0 = c.p[2]; y0 = c.p[3]; x1 = c.p[4]; y1 = c.p[5];
    } else if (c.op >= kFirstPaintProgram) {
        // 自定义程序：p[0..3] 约定为 DIP 矩形（与 Image/Gradient 同口径）。
        x0 = (c.p[0] + st.originDipX) * scale;
        y0 = (c.p[1] + st.originDipY) * scale;
        x1 = x0 + c.p[2] * scale;
        y1 = y0 + c.p[3] * scale;
    } else {   // Shape：p[9] 是描边半宽，SDF 会在该外扩范围内着色
        const float pad = c.p[9];
        x0 = c.p[0] - c.p[2] - pad;
        y0 = c.p[1] - c.p[3] - pad;
        x1 = c.p[0] + c.p[2] + pad;
        y1 = c.p[1] + c.p[3] + pad;
    }
    if (eff.IsIdentity()) return Rect{x0, y0, x1 - x0, y1 - y0};
    const Vec2 a = eff.Apply({x0, y0}), b = eff.Apply({x1, y0});
    const Vec2 d = eff.Apply({x0, y1}), e = eff.Apply({x1, y1});
    const float l = std::min(std::min(a.x, b.x), std::min(d.x, e.x));
    const float t = std::min(std::min(a.y, b.y), std::min(d.y, e.y));
    const float r = std::max(std::max(a.x, b.x), std::max(d.x, e.x));
    const float bo = std::max(std::max(a.y, b.y), std::max(d.y, e.y));
    return Rect{l, t, r - l, bo - t};
}

}  // namespace

// ---------------------------------------------------------------------------
// 运行时绘制程序注册（公共 API）
// ---------------------------------------------------------------------------

ProgramId RegisterPaintProgram(const PaintProgramDesc& desc, String& error) {
    if (desc.emit == nullptr || desc.stride == 0 || (desc.stride % 4u) != 0 ||
        desc.vs == nullptr || desc.ps == nullptr || desc.attribs.empty()) {
        error = L"RegisterPaintProgram: invalid desc";
        return kInvalidProgram;
    }
    for (const VertexAttrib& a : desc.attribs) {
        if (!KnownSemantic(a.semantic)) {
            error = L"RegisterPaintProgram: unknown semantic";
            return kInvalidProgram;
        }
        const size_t bytes = AttribBytes(a.format);
        if (bytes == 0 || a.offset > desc.stride || bytes > desc.stride - a.offset) {
            error = L"RegisterPaintProgram: attrib out of stride";
            return kInvalidProgram;
        }
    }
    ProgramId id = kFirstPaintProgram;
    for (; id < kMaxPaintPrograms && g_programs[id] != nullptr; ++id) {}
    if (id >= kMaxPaintPrograms) {
        error = L"RegisterPaintProgram: no free slot";
        return kInvalidProgram;
    }
    auto reg = std::make_unique<RegisteredProgram>();
    reg->nameStorage = desc.name != nullptr ? desc.name : "";
    reg->vsStorage = desc.vs;
    reg->psStorage = desc.ps;
    reg->desc = desc;
    reg->desc.name = reg->nameStorage.c_str();
    reg->desc.vs = reg->vsStorage.c_str();
    reg->desc.ps = reg->psStorage.c_str();
    g_programs[id] = std::move(reg);
    g_quadBytes[id] = desc.stride * 4u;
    g_stride[id] = static_cast<UINT>(desc.stride);
    return id;
}

const PaintProgramDesc* GetPaintProgram(ProgramId id) noexcept {
    return FindProgram(id);
}

bool MapPaintOpToProgram(PaintOp op, ProgramId id, String& error) {
    const uint32_t raw = static_cast<uint32_t>(op);
    if (raw != static_cast<uint32_t>(PaintOp::Image) &&
        raw != static_cast<uint32_t>(PaintOp::Mosaic) &&
        raw != static_cast<uint32_t>(PaintOp::Poly)) {
        error = L"MapPaintOpToProgram: only Image/Mosaic/Poly can be mapped";
        return false;
    }
    if (FindProgram(id) == nullptr) {
        error = L"MapPaintOpToProgram: program not registered";
        return false;
    }
    g_opProgram[raw] = id;
    return true;
}

// ---------------------------------------------------------------------------
// 内建绘制程序（Image / Mosaic / Poly）
//
// dui::Image 等 UI 元素和 Painter::AddImageQuad / AddMosaicQuad /
// AddPolygon 仍发内建 op（3/5/6），但渲染期统一走运行时绘制程序管线；
// 这里提供三个默认程序并自动映射，设备 Init 时自动启用。
// ---------------------------------------------------------------------------

namespace {

constexpr float kUnitSx[4] = {-1.f, 1.f, 1.f, -1.f};
constexpr float kUnitSy[4] = {-1.f, -1.f, 1.f, 1.f};

constexpr char kVSImageProg[] = R"(
struct VSIn {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float2 local : TEXCOORD1;
    float2 a     : TEXCOORD2;
    float2 b     : TEXCOORD3;
    float  mr    : TEXCOORD4;
    float4 color : COLOR;
};
struct VSOut {
    float4 svpos : SV_Position;
    float2 uv    : TEXCOORD0;
    float2 local : TEXCOORD1;
    float2 a     : TEXCOORD2;
    float2 b     : TEXCOORD3;
    float  mr    : TEXCOORD4;
    float4 color : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
}
VSOut VSMain(VSIn i) {
    VSOut o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.uv = i.uv; o.local = i.local; o.a = i.a; o.b = i.b; o.mr = i.mr;
    o.color = i.color;
    return o;
}
)";

constexpr char kPSImageProg[] = R"(
Texture2D g_tex : register(t0);
SamplerState g_sampler : register(s0);
struct PSIn {
    float4 svpos : SV_Position;
    float2 uv    : TEXCOORD0;
    float2 local : TEXCOORD1;
    float2 a     : TEXCOORD2;
    float2 b     : TEXCOORD3;
    float  mr    : TEXCOORD4;
    float4 color : COLOR;
};
float sdSegment(float2 p, float2 a, float2 b) {
    float2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}
float4 PSMain(PSIn i) : SV_Target {
    float cov = UnitClipCoverage(i.svpos.xy);
    if (i.mr > 0.0) {
        float d = sdSegment(i.local, i.a, i.b) - i.mr;
        cov *= 1.0 - smoothstep(-0.5, 0.5, d);
    }
    float4 t = g_tex.Sample(g_sampler, i.uv);   // BGRA8（straight alpha）
    float a = t.a * i.color.a * cov;
    return float4(t.rgb * i.color.rgb * a, a);   // straight → 预乘（ADR-013）
}
)";

constexpr char kVSMosaicProg[] = R"(
struct VSIn {
    float2 pos   : POSITION;
    float2 uv    : TEXCOORD0;
    float2 local : TEXCOORD1;
    float4 s     : TEXCOORD2;
    float2 k     : TEXCOORD3;
    float4 ab    : TEXCOORD4;
    float  mr    : TEXCOORD5;
    float4 color : COLOR;
};
struct VSOut {
    float4 svpos : SV_Position;
    float2 uv    : TEXCOORD0;
    float2 local : TEXCOORD1;
    float4 s     : TEXCOORD2;
    float2 k     : TEXCOORD3;
    float4 ab    : TEXCOORD4;
    float  mr    : TEXCOORD5;
    float4 color : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
}
VSOut VSMain(VSIn i) {
    VSOut o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.uv = i.uv; o.local = i.local; o.s = i.s; o.k = i.k; o.ab = i.ab;
    o.mr = i.mr; o.color = i.color;
    return o;
}
)";

constexpr char kPSMosaicProg[] = R"(
Texture2D g_tex : register(t0);
SamplerState g_sampler : register(s0);
struct PSIn {
    float4 svpos : SV_Position;
    float2 uv    : TEXCOORD0;
    float2 local : TEXCOORD1;
    float4 s     : TEXCOORD2;
    float2 k     : TEXCOORD3;
    float4 ab    : TEXCOORD4;
    float  mr    : TEXCOORD5;
    float4 color : COLOR;
};
float sdSegment(float2 p, float2 a, float2 b) {
    float2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}
float4 PSMain(PSIn i) : SV_Target {
    float cov = UnitClipCoverage(i.svpos.xy);
    if (i.mr > 0.0) {
        float d = sdSegment(i.local, i.ab.xy, i.ab.zw) - i.mr;
        cov *= 1.0 - smoothstep(-0.5, 0.5, d);
    }
    float2 src = float2(i.s.xy + i.uv.x * (i.s.z - i.s.x),
                        i.s.y + i.uv.y * (i.s.w - i.s.y));
    float2 ku = max(i.k, float2(1e-5, 1e-5));
    float2 center = (floor(src / ku) + 0.5) * ku;   // 全局对齐块网格
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            float2 off = (float2((float)x, (float)y) + 0.5) / 4.0 - 0.5;
            sum += g_tex.Sample(g_sampler, center + off * ku);
        }
    }
    float4 t = sum / 16.0;
    float a = t.a * i.color.a * cov;
    return float4(t.rgb * i.color.rgb * a, a);
}
)";

constexpr char kVSPolyProg[] = R"(
struct VSIn {
    float2 pos   : POSITION;
    float2 local : TEXCOORD0;
    float4 v0    : TEXCOORD1;
    float4 v1    : TEXCOORD2;
    float4 v2    : TEXCOORD3;
    float4 v3    : TEXCOORD4;
    float2 hc    : TEXCOORD5;
    float4 color : COLOR;
};
struct VSOut {
    float4 svpos : SV_Position;
    float2 local : TEXCOORD0;
    float4 v0    : TEXCOORD1;
    float4 v1    : TEXCOORD2;
    float4 v2    : TEXCOORD3;
    float4 v3    : TEXCOORD4;
    float2 hc    : TEXCOORD5;
    float4 color : COLOR;
};
cbuffer PerFrame : register(b0) {
    float2 g_rtSize;
}
VSOut VSMain(VSIn i) {
    VSOut o;
    o.svpos = float4(i.pos.x / g_rtSize.x * 2.0 - 1.0,
                     1.0 - i.pos.y / g_rtSize.y * 2.0, 0.0, 1.0);
    o.local = i.local; o.v0 = i.v0; o.v1 = i.v1; o.v2 = i.v2; o.v3 = i.v3;
    o.hc = i.hc; o.color = i.color;
    return o;
}
)";

constexpr char kPSPolyProg[] = R"(
struct PSIn {
    float4 svpos : SV_Position;
    float2 local : TEXCOORD0;
    float4 v0    : TEXCOORD1;
    float4 v1    : TEXCOORD2;
    float4 v2    : TEXCOORD3;
    float4 v3    : TEXCOORD4;
    float2 hc    : TEXCOORD5;
    float4 color : COLOR;
};
float sdSegment(float2 p, float2 a, float2 b) {
    float2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}
float4 PSMain(PSIn i) : SV_Target {
    float2 pts[8];
    pts[0] = i.v0.xy; pts[1] = i.v0.zw;
    pts[2] = i.v1.xy; pts[3] = i.v1.zw;
    pts[4] = i.v2.xy; pts[5] = i.v2.zw;
    pts[6] = i.v3.xy; pts[7] = i.v3.zw;
    int n = (int)(i.hc.y + 0.5);
    float dmin = 1e9;
    bool inside = false;
    for (int k = 0; k < n; ++k) {
        int j = (k + 1) % n;
        float2 a = pts[k];
        float2 b = pts[j];
        dmin = min(dmin, sdSegment(i.local, a, b));
        bool cond = ((a.y > i.local.y) != (b.y > i.local.y));
        if (cond) {
            float xint = a.x + (i.local.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (i.local.x < xint) inside = !inside;
        }
    }
    float d = inside ? -dmin : dmin;
    if (i.hc.x > 0.0) d = abs(d) - i.hc.x;
    float cov = (1.0 - smoothstep(-0.5, 0.5, d)) * UnitClipCoverage(i.svpos.xy);
    float a = i.color.a * cov;
    return float4(i.color.rgb * a, a);
}
)";

void EmitImageQuad(const EmitContext& e) {
    const PaintCommand& c = e.cmd;
    const PaintState& st = e.state;
    const float s = e.scale;
    const float x0 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX, s);
    const float y0 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY, s);
    const float x1 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX + c.p[2], s);
    const float y1 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY + c.p[3], s);
    const float w = x1 - x0, h = y1 - y0;
    if (w <= 0.f || h <= 0.f) {
        std::memset(e.out, 0, static_cast<size_t>(e.stride) * 4);
        return;
    }
    const float hw = w * 0.5f, hh = h * 0.5f;
    const float u0 = c.p[4], v0 = c.p[5], du = c.p[6], dv = c.p[7];
    const float cxPx = (x0 + x1) * 0.5f, cyPx = (y0 + y1) * 0.5f;
    const float cax = (c.p[8] + st.originDipX) * s - cxPx;
    const float cay = (c.p[9] + st.originDipY) * s - cyPx;
    const float cbx = (c.p[10] + st.originDipX) * s - cxPx;
    const float cby = (c.p[11] + st.originDipY) * s - cyPx;
    const float mr = c.p[12] * s;
    ImageVertex* v = reinterpret_cast<ImageVertex*>(e.out);
    for (int i = 0; i < 4; ++i) {
        const Vec2 q = e.X(x0 + (kUnitSx[i] < 0.f ? 0.f : w),
                           y0 + (kUnitSy[i] < 0.f ? 0.f : h));
        v[i] = ImageVertex{q.x, q.y,
                           kUnitSx[i] < 0.f ? u0 : u0 + du,
                           kUnitSy[i] < 0.f ? v0 : v0 + dv,
                           kUnitSx[i] * hw, kUnitSy[i] * hh,
                           cax, cay, cbx, cby, mr, c.color};
    }
}

void EmitMosaicQuad(const EmitContext& e) {
    const PaintCommand& c = e.cmd;
    const float s = e.scale;
    const float x = (c.p[0] + e.state.originDipX) * s;
    const float y = (c.p[1] + e.state.originDipY) * s;
    const float w = c.p[2] * s, h = c.p[3] * s;
    const float hw = w * 0.5f, hh = h * 0.5f;
    const float cxDip = c.p[0] + c.p[2] * 0.5f;
    const float cyDip = c.p[1] + c.p[3] * 0.5f;
    const float cax = (c.p[10] - cxDip) * s, cay = (c.p[11] - cyDip) * s;
    const float cbx = (c.p[12] - cxDip) * s, cby = (c.p[13] - cyDip) * s;
    const float mr = c.p[14] * s;
    MosaicVertex* v = reinterpret_cast<MosaicVertex*>(e.out);
    for (int i = 0; i < 4; ++i) {
        const Vec2 q = e.X(x + (kUnitSx[i] < 0.f ? 0.f : w),
                           y + (kUnitSy[i] < 0.f ? 0.f : h));
        v[i] = MosaicVertex{q.x, q.y,
                            kUnitSx[i] < 0.f ? 0.f : 1.f,
                            kUnitSy[i] < 0.f ? 0.f : 1.f,
                            kUnitSx[i] * hw, kUnitSy[i] * hh,
                            c.p[4], c.p[5], c.p[6], c.p[7],
                            c.p[8], c.p[9],
                            cax, cay, cbx, cby, mr, c.color};
    }
}

void EmitPolyQuad(const EmitContext& e) {
    const PaintCommand& c = e.cmd;
    const int n = static_cast<int>(c.p[0] + 0.5f);
    if (n < 3 || n > kMaxPolyVerts || e.polyVerts == nullptr ||
        c.resource + static_cast<uint32_t>(n) > e.polyVerts->size()) {
        std::memset(e.out, 0, static_cast<size_t>(e.stride) * 4);
        return;
    }
    const std::vector<Vec2>& pool = *e.polyVerts;
    const uint32_t base = c.resource;
    const float cx = c.p[6], cy = c.p[7];
    const float qhw = (c.p[4] - c.p[2]) * 0.5f + 1.f;
    const float qhh = (c.p[5] - c.p[3]) * 0.5f + 1.f;
    float vv[16] = {};
    for (int k = 0; k < n; ++k) {
        vv[k * 2] = pool[base + k].x - cx;
        vv[k * 2 + 1] = pool[base + k].y - cy;
    }
    PolyVertex* v = reinterpret_cast<PolyVertex*>(e.out);
    for (int i = 0; i < 4; ++i) {
        const Vec2 q = e.X(cx + kUnitSx[i] * qhw, cy + kUnitSy[i] * qhh);
        PolyVertex pv{};
        pv.x = q.x; pv.y = q.y;
        pv.lx = kUnitSx[i] * qhw; pv.ly = kUnitSy[i] * qhh;
        pv.v0x = vv[0];  pv.v0y = vv[1];  pv.v0z = vv[2];  pv.v0w = vv[3];
        pv.v1x = vv[4];  pv.v1y = vv[5];  pv.v1z = vv[6];  pv.v1w = vv[7];
        pv.v2x = vv[8];  pv.v2y = vv[9];  pv.v2z = vv[10]; pv.v2w = vv[11];
        pv.v3x = vv[12]; pv.v3y = vv[13]; pv.v3z = vv[14]; pv.v3w = vv[15];
        pv.halfStroke = c.p[1];
        pv.count = static_cast<float>(n);
        pv.color = c.color;
        v[i] = pv;
    }
}

void AddAttrib(PaintProgramDesc& d, const char* sem, uint8_t index, AttribFormat fmt,
               uint16_t offset) {
    VertexAttrib a;
    a.semantic = sem;
    a.index = index;
    a.format = fmt;
    a.offset = offset;
    d.attribs.push_back(a);
}

ProgramId g_builtinImage = kInvalidProgram;
ProgramId g_builtinMosaic = kInvalidProgram;
ProgramId g_builtinPoly = kInvalidProgram;

void EnsureBuiltinPrograms() {
    if (g_builtinImage != kInvalidProgram) return;
    String err;

    {
        PaintProgramDesc d;
        d.name = "dui.image";
        d.stride = static_cast<uint32_t>(sizeof(ImageVertex));
        d.vs = kVSImageProg;
        d.ps = kPSImageProg;
        d.blend = ProgramBlend::Premultiplied;
        d.sampler = ProgramSampler::LinearClamp;
        d.usesTexture = true;
        d.emit = &EmitImageQuad;
        AddAttrib(d, "POSITION", 0, AttribFormat::Float2, offsetof(ImageVertex, x));
        AddAttrib(d, "TEXCOORD", 0, AttribFormat::Float2, offsetof(ImageVertex, u));
        AddAttrib(d, "TEXCOORD", 1, AttribFormat::Float2, offsetof(ImageVertex, lx));
        AddAttrib(d, "TEXCOORD", 2, AttribFormat::Float2, offsetof(ImageVertex, ax));
        AddAttrib(d, "TEXCOORD", 3, AttribFormat::Float2, offsetof(ImageVertex, bx));
        AddAttrib(d, "TEXCOORD", 4, AttribFormat::Float, offsetof(ImageVertex, mr));
        AddAttrib(d, "COLOR", 0, AttribFormat::UByte4Norm, offsetof(ImageVertex, color));
        g_builtinImage = RegisterPaintProgram(d, err);
        if (g_builtinImage != kInvalidProgram &&
            g_opProgram[static_cast<uint32_t>(PaintOp::Image)] == kInvalidProgram)
            MapPaintOpToProgram(PaintOp::Image, g_builtinImage, err);
    }
    {
        PaintProgramDesc d;
        d.name = "dui.mosaic";
        d.stride = static_cast<uint32_t>(sizeof(MosaicVertex));
        d.vs = kVSMosaicProg;
        d.ps = kPSMosaicProg;
        d.blend = ProgramBlend::Premultiplied;
        d.sampler = ProgramSampler::LinearClamp;
        d.usesTexture = true;
        d.emit = &EmitMosaicQuad;
        AddAttrib(d, "POSITION", 0, AttribFormat::Float2, offsetof(MosaicVertex, x));
        AddAttrib(d, "TEXCOORD", 0, AttribFormat::Float2, offsetof(MosaicVertex, u));
        AddAttrib(d, "TEXCOORD", 1, AttribFormat::Float2, offsetof(MosaicVertex, lx));
        AddAttrib(d, "TEXCOORD", 2, AttribFormat::Float4, offsetof(MosaicVertex, s0));
        AddAttrib(d, "TEXCOORD", 3, AttribFormat::Float2, offsetof(MosaicVertex, ku));
        AddAttrib(d, "TEXCOORD", 4, AttribFormat::Float4, offsetof(MosaicVertex, ax));
        AddAttrib(d, "TEXCOORD", 5, AttribFormat::Float, offsetof(MosaicVertex, mr));
        AddAttrib(d, "COLOR", 0, AttribFormat::UByte4Norm, offsetof(MosaicVertex, color));
        g_builtinMosaic = RegisterPaintProgram(d, err);
        if (g_builtinMosaic != kInvalidProgram &&
            g_opProgram[static_cast<uint32_t>(PaintOp::Mosaic)] == kInvalidProgram)
            MapPaintOpToProgram(PaintOp::Mosaic, g_builtinMosaic, err);
    }
    {
        PaintProgramDesc d;
        d.name = "dui.poly";
        d.stride = static_cast<uint32_t>(sizeof(PolyVertex));
        d.vs = kVSPolyProg;
        d.ps = kPSPolyProg;
        d.blend = ProgramBlend::Premultiplied;
        d.sampler = ProgramSampler::None;
        d.usesTexture = false;
        d.emit = &EmitPolyQuad;
        AddAttrib(d, "POSITION", 0, AttribFormat::Float2, offsetof(PolyVertex, x));
        AddAttrib(d, "TEXCOORD", 0, AttribFormat::Float2, offsetof(PolyVertex, lx));
        AddAttrib(d, "TEXCOORD", 1, AttribFormat::Float4, offsetof(PolyVertex, v0x));
        AddAttrib(d, "TEXCOORD", 2, AttribFormat::Float4, offsetof(PolyVertex, v1x));
        AddAttrib(d, "TEXCOORD", 3, AttribFormat::Float4, offsetof(PolyVertex, v2x));
        AddAttrib(d, "TEXCOORD", 4, AttribFormat::Float4, offsetof(PolyVertex, v3x));
        AddAttrib(d, "TEXCOORD", 5, AttribFormat::Float2, offsetof(PolyVertex, halfStroke));
        AddAttrib(d, "COLOR", 0, AttribFormat::UByte4Norm, offsetof(PolyVertex, color));
        g_builtinPoly = RegisterPaintProgram(d, err);
        if (g_builtinPoly != kInvalidProgram &&
            g_opProgram[static_cast<uint32_t>(PaintOp::Poly)] == kInvalidProgram)
            MapPaintOpToProgram(PaintOp::Poly, g_builtinPoly, err);
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Painter
// ---------------------------------------------------------------------------

void Painter::Reset() {
    commands_.clear();
    states_.clear();
    states_.push_back(PaintState{});
    curState_ = 0;
    originDipX_ = 0.f;
    originDipY_ = 0.f;
    opacity_ = 1.f;
    polyVerts_.clear();   // 与 commands_ 同生命周期：跨帧复用，Reset 时清空
    keptTextures_.clear();   // 上一帧的临时纹理：此时上一帧已渲染完，可以释放
}

// 状态槽：与当前槽完全相同则复用，避免每元素一槽。
void Painter::UseState(const PaintState& next) {
    const PaintState& cur = states_[curState_];
    if (cur.originDipX == next.originDipX && cur.originDipY == next.originDipY &&
        cur.xform.a == next.xform.a && cur.xform.b == next.xform.b &&
        cur.xform.c == next.xform.c && cur.xform.d == next.xform.d &&
        cur.xform.tx == next.xform.tx && cur.xform.ty == next.xform.ty) return;
    states_.push_back(next);
    curState_ = static_cast<uint32_t>(states_.size()) - 1;
}

void Painter::SetOrigin(float dipX, float dipY, float) {
    originDipX_ = dipX;
    originDipY_ = dipY;
    PaintState next = states_[curState_];
    next.originDipX = dipX;
    next.originDipY = dipY;
    UseState(next);
}

void Painter::SetTransform(const Transform2D& dipXform) {
    PaintState next = states_[curState_];
    next.xform = dipXform;
    UseState(next);
}

// 累计不透明度：夹到 [0,1]，此后所有带色指令的 alpha 都乘它
void Painter::SetOpacity(float opacity) {
    if (opacity < 0.f) opacity = 0.f;
    if (opacity > 1.f) opacity = 1.f;
    opacity_ = opacity;
}

PaintCommand& Painter::NewCommand(PaintOp op, uint32_t resource, uint32_t packed) {
    commands_.push_back(PaintCommand{static_cast<uint32_t>(op), curState_, resource, packed, {}});
    return commands_.back();
}

// 0xAARRGGBB（straight）→ R8G8B8A8 内存序；alpha 乘 opacity（近似合成）
static uint32_t PackColor(Color color, float opacity) {
    const uint32_t a8 = static_cast<uint32_t>(static_cast<float>(color >> 24) * opacity + 0.5f);
    return ((color & 0xFFu) << 16) | (color & 0xFF00u) |
           ((color & 0xFF0000u) >> 16) | (a8 << 24);
}

PaintCommand& Painter::AddProgram(ProgramId id, uint32_t resource, Color color) {
    return NewCommand(static_cast<PaintOp>(id), resource, PackColor(color, opacity_));
}

void Painter::AddGlyphQuad(uint32_t page, float x, float y, float w, float h,
                           float u0, float v0, float u1, float v1, Color color) {
    if (w <= 0.f || h <= 0.f) return;
    // 字形坐标是布局空间物理像素（绑定当前 scale 下的图集位图），
    // origin 与变换在发射期施加；DPI 变化时此类指令需整体重收集。
    PaintCommand& c = NewCommand(PaintOp::Glyph, page, PackColor(color, opacity_));
    c.p[0] = x; c.p[1] = y; c.p[2] = w; c.p[3] = h;
    c.p[4] = u0; c.p[5] = v0; c.p[6] = u1; c.p[7] = v1;
}

// 图像四边形：把纹理的 srcUvRect 区域铺满 dipRect（DIP → 像素；origin 为滚动偏移）。
// srcUvRect 为空 → 整幅纹理（uv 0..1）。mask 非空 → 胶囊遮罩（圆头粗线）：
// 线段两端与半径都是 DIP，发射期转成相对四边形中心的物理像素。
void Painter::AddImageQuad(uint32_t texture, const Rect& dipRect, Color color, float,
                           const Rect& srcUvRect, const CapsuleMask& mask) {
    if (dipRect.w <= 0.f || dipRect.h <= 0.f) return;
    PaintCommand& c = NewCommand(PaintOp::Image, texture, PackColor(color, opacity_));
    c.p[0] = dipRect.x; c.p[1] = dipRect.y;
    c.p[2] = dipRect.w; c.p[3] = dipRect.h;
    if (srcUvRect.w > 0.f && srcUvRect.h > 0.f) {
        c.p[4] = srcUvRect.x; c.p[5] = srcUvRect.y;
        c.p[6] = srcUvRect.w; c.p[7] = srcUvRect.h;
    } else {
        c.p[4] = 0.f; c.p[5] = 0.f; c.p[6] = 1.f; c.p[7] = 1.f;
    }
    // 胶囊遮罩：a/b 绝对 DIP → 存成与矩形同一坐标系（去掉 origin），
    // 半径是长度，与 origin 无关。
    c.p[8] = mask.a.x - originDipX_; c.p[9] = mask.a.y - originDipY_;
    c.p[10] = mask.b.x - originDipX_; c.p[11] = mask.b.y - originDipY_;
    c.p[12] = mask.r;
}

// 马赛克四边形：源区域（uv 矩形）按块网格分块，每块取块内 4×4 采样平均色，
// 铺满 dipRect（DIP → 像素）。blockU/blockV = 块尺寸（uv 单位）—— 块网格
// 全局对齐（边界落在源的固定网格上），同一笔画的各段之间不错位。
void Painter::AddMosaicQuad(uint32_t texture, const Rect& dipRect, const Rect& srcUvRect,
                            float blockU, float blockV, Color color, float,
                            const CapsuleMask& mask) {
    if (dipRect.w <= 0.f || dipRect.h <= 0.f) return;
    if (blockU <= 0.f || blockV <= 0.f) return;
    PaintCommand& c = NewCommand(PaintOp::Mosaic, texture, PackColor(color, opacity_));
    c.p[0] = dipRect.x; c.p[1] = dipRect.y;
    c.p[2] = dipRect.w; c.p[3] = dipRect.h;
    c.p[4] = srcUvRect.x; c.p[5] = srcUvRect.y;
    c.p[6] = srcUvRect.w; c.p[7] = srcUvRect.h;
    c.p[8] = blockU; c.p[9] = blockV;
    c.p[10] = mask.a.x - originDipX_; c.p[11] = mask.a.y - originDipY_;
    c.p[12] = mask.b.x - originDipX_; c.p[13] = mask.b.y - originDipY_;
    c.p[14] = mask.r;
}

void Painter::AddGradientQuad(uint32_t lutTexture, const Rect& dipRect,
                              const CornerRadii& radii, Vec2 dirDip,
                              uint8_t spread, float period, float) {
    if (dipRect.w <= 0.f || dipRect.h <= 0.f) return;
    // spread 编进 resource 高 8 位，低 24 位留给 LUT 纹理 id；段合并按 resource
    // 自然区分不同 LUT / spread。
    const uint32_t encoded = (uint32_t(spread & 0xFF) << 24) | (lutTexture & 0x00FFFFFF);
    PaintCommand& c = NewCommand(PaintOp::Gradient, encoded, PackColor(0xFFFFFFFFu, opacity_));
    c.p[0] = dipRect.x; c.p[1] = dipRect.y; c.p[2] = dipRect.w; c.p[3] = dipRect.h;
    c.p[4] = radii.tl; c.p[5] = radii.tr; c.p[6] = radii.br; c.p[7] = radii.bl;
    c.p[8] = dirDip.x; c.p[9] = dirDip.y;
    c.p[10] = period > 0.f ? period : 1.f;
}

void StrokeDashedPolyline(Painter& p, const Vec2* pts, size_t n, Color color,
                          float widthDip, const Dash& dash, float scale) {
    if (pts == nullptr || n < 2 || widthDip <= 0.f) return;
    if (dash.on <= 0.f || dash.off <= 0.f) {
        // 实线退化：逐段直画
        for (size_t i = 0; i + 1 < n; ++i) p.StrokeLine(pts[i], pts[i + 1], color, widthDip, scale);
        return;
    }
    const float onLen = dash.on, offLen = dash.off;
    bool on = true;
    float remain = onLen;
    for (size_t i = 0; i + 1 < n; ++i) {
        const Vec2 a = pts[i], b = pts[i + 1];
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float segLen = std::sqrt(dx * dx + dy * dy);
        if (segLen <= 1e-6f) continue;
        float t = 0.f;
        while (t < segLen) {
            const float step = std::min(remain, segLen - t);
            const Vec2 s{a.x + dx * (t / segLen), a.y + dy * (t / segLen)};
            const Vec2 e{s.x + dx * (step / segLen), s.y + dy * (step / segLen)};
            if (on) p.StrokeLine(s, e, color, widthDip, scale);
            t += step;
            remain -= step;
            if (remain <= 1e-4f) { on = !on; remain = on ? onLen : offLen; }
        }
    }
}

// 形状图元：记录一条 Shape 指令（参数均为物理像素，调用方已完成 DIP → 像素换算）。
// 含 origin 的坐标与局部 SDF 参数原样保留，变换在发射期施加。
void Painter::PushShapeQuad(float cx, float cy, float hw, float hh,
                            float p0x, float p0y, float p1x, float p1y,
                            float extra, float halfStroke, Color color, uint32_t kind,
                            const CornerRadii& radii) {
    if (hw <= 0.f || hh <= 0.f) return;
    // 形状批的 cov 用 smoothstep(-0.5, 0.5, d)，需要 1 像素 AA 过渡带。
    // 调用方给的 hw/hh 正好是形状外沿，圆弧 / 圆头在左右（上下）极值处与 quad 边
    // 相切，外侧半透明边会被硬裁掉 → 看起来"被切平了一点"。外扩 1 物理像素，
    // 只放大采样范围，SDF 参数（半轴 / 线段端点 / 半 ext）不变，形状本身不动。
    hw += 1.f;
    hh += 1.f;
    PaintCommand& c = NewCommand(PaintOp::Shape, 0, PackColor(color, opacity_));
    c.p[0] = cx; c.p[1] = cy; c.p[2] = hw; c.p[3] = hh;
    c.p[4] = p0x; c.p[5] = p0y; c.p[6] = p1x; c.p[7] = p1y;
    c.p[8] = extra; c.p[9] = halfStroke; c.p[10] = static_cast<float>(kind);
    c.p[11] = radii.tl; c.p[12] = radii.tr; c.p[13] = radii.br; c.p[14] = radii.bl;
}

// 线段：胶囊 SDF（圆头端点），线宽 = widthDip
void Painter::StrokeLine(Vec2 p0, Vec2 p1, Color color, float widthDip, float scale) {
    p0.x += originDipX_;
    p0.y += originDipY_;
    p1.x += originDipX_;
    p1.y += originDipY_;
    float x0 = p0.x * scale;
    float y0 = p0.y * scale;
    float x1 = p1.x * scale;
    float y1 = p1.y * scale;
    const float wPx = std::max(widthDip * scale, 1.f);
    const float half = wPx * 0.5f;
    // 细轴对齐线（1px 级别）要落在像素中心：背景矩形在发射期已把边界取整到
    // 整物理像素，若线心停在小数相位，SDF 的 1px 过渡带会跨两行半透明，
    // 在容器底色（如白底）上露出一条虚边。斜线与粗线保持原样，不做吸附。
    if (wPx <= 1.5f) {
        const auto snap = [](float v) { return std::round(v - 0.5f) + 0.5f; };
        if (std::abs(y1 - y0) < 0.01f) {
            y0 = y1 = snap(y0);
            x0 = snap(x0); x1 = snap(x1);
        } else if (std::abs(x1 - x0) < 0.01f) {
            x0 = x1 = snap(x0);
            y0 = snap(y0); y1 = snap(y1);
        }
    }
    const float cx = (x0 + x1) * 0.5f;
    const float cy = (y0 + y1) * 0.5f;
    const float hw = std::abs(x1 - x0) * 0.5f + half;
    const float hh = std::abs(y1 - y0) * 0.5f + half;
    PushShapeQuad(cx, cy, hw, hh, x0 - cx, y0 - cy, x1 - cx, y1 - cy,
                  half, 0.f, color, 0);
}

// 椭圆填充
void Painter::FillEllipse(Vec2 center, float rxDip, float ryDip, Color color, float scale) {
    center.x += originDipX_;
    center.y += originDipY_;
    const float rx = rxDip * scale;
    const float ry = ryDip * scale;
    if (rx <= 0.f || ry <= 0.f) return;
    const float cx = center.x * scale;
    const float cy = center.y * scale;
    PushShapeQuad(cx, cy, rx, ry, rx, ry, 0.f, 0.f, 0.f, 0.f, color, 1);
}

// 椭圆描边：等距线偏移 halfStroke
void Painter::StrokeEllipse(Vec2 center, float rxDip, float ryDip, Color color,
                            float widthDip, float scale) {
    center.x += originDipX_;
    center.y += originDipY_;
    const float rx = rxDip * scale;
    const float ry = ryDip * scale;
    const float half = std::max(widthDip * scale, 1.f) * 0.5f;
    if (rx <= 0.f || ry <= 0.f) return;
    const float cx = center.x * scale;
    const float cy = center.y * scale;
    PushShapeQuad(cx, cy, rx + half, ry + half, rx, ry, 0.f, 0.f, 0.f, half, color, 1);
}

// 圆角矩形描边
void Painter::StrokeRoundRect(const Rect& dipRect, const CornerRadii& radii, float widthDip,
                              Color color, float scale) {
    // 盒边界对齐到整数物理像素：SDF 描边的 d=0 等值线若落在小数相位，1px 描边
    // 一侧会分散到两个像素各覆盖约 0.5（显得宽而淡），另一侧集中到单个像素近乎
    // 满覆盖（显得细而实）→ 左右/上下粗细不一。与 ShadowRoundRect 同一处理。
    const float x0 = SnapPx(static_cast<double>(dipRect.x) + originDipX_, scale);
    const float y0 = SnapPx(static_cast<double>(dipRect.y) + originDipY_, scale);
    const float x1 = SnapPx(static_cast<double>(dipRect.x) + originDipX_ + dipRect.w, scale);
    const float y1 = SnapPx(static_cast<double>(dipRect.y) + originDipY_ + dipRect.h, scale);
    const float w = x1 - x0;
    const float h = y1 - y0;
    if (w <= 0.f || h <= 0.f) return;
    const float half = std::max(widthDip * scale, 1.f) * 0.5f;
    float r[4] = {radii.tl * scale, radii.tr * scale, radii.br * scale, radii.bl * scale};
    for (int i = 0; i < 4; ++i) if (r[i] < 1.f) r[i] = 0.f;
    ClampRadii(r, w, h);
    const float cx = (x0 + x1) * 0.5f;
    const float cy = (y0 + y1) * 0.5f;
    const float hw = w * 0.5f;
    const float hh = h * 0.5f;
    PushShapeQuad(cx, cy, hw + half, hh + half, hw, hh, 0.f, 0.f, 0.f, half, color, 2,
                  CornerRadii{r[0], r[1], r[2], r[3]});
}

void Painter::StrokeRoundRect(const Rect& dipRect, float radiusDip, float widthDip,
                              Color color, float scale) {
    StrokeRoundRect(dipRect, CornerRadii(radiusDip), widthDip, color, scale);
}

// 三角形（箭头头部）：三点 DIP → 物理像素，顶点相对 quad 中心存放。
// kind 4 的字段复用：params.xy = v0，params.zw = v1，radii.xy = v2，extra = 描边半宽。
void Painter::FillTriangle(Vec2 p0, Vec2 p1, Vec2 p2, Color color, float scale) {
    p0.x += originDipX_; p0.y += originDipY_;
    p1.x += originDipX_; p1.y += originDipY_;
    p2.x += originDipX_; p2.y += originDipY_;
    const float a0 = p0.x * scale, a1 = p0.y * scale;
    const float b0 = p1.x * scale, b1 = p1.y * scale;
    const float c0 = p2.x * scale, c1 = p2.y * scale;
    const float minX = std::min(a0, std::min(b0, c0));
    const float maxX = std::max(a0, std::max(b0, c0));
    const float minY = std::min(a1, std::min(b1, c1));
    const float maxY = std::max(a1, std::max(b1, c1));
    const float cx = (minX + maxX) * 0.5f;
    const float cy = (minY + maxY) * 0.5f;
    const float hw = (maxX - minX) * 0.5f;
    const float hh = (maxY - minY) * 0.5f;
    if (hw <= 0.f || hh <= 0.f) return;
    PushShapeQuad(cx, cy, hw, hh, a0 - cx, a1 - cy, b0 - cx, b1 - cy,
                  0.f, 0.f, color, 4, CornerRadii{c0 - cx, c1 - cy, 0.f, 0.f});
}

void Painter::StrokeTriangle(Vec2 p0, Vec2 p1, Vec2 p2, Color color, float widthDip, float scale) {
    p0.x += originDipX_; p0.y += originDipY_;
    p1.x += originDipX_; p1.y += originDipY_;
    p2.x += originDipX_; p2.y += originDipY_;
    const float a0 = p0.x * scale, a1 = p0.y * scale;
    const float b0 = p1.x * scale, b1 = p1.y * scale;
    const float c0 = p2.x * scale, c1 = p2.y * scale;
    const float minX = std::min(a0, std::min(b0, c0));
    const float maxX = std::max(a0, std::max(b0, c0));
    const float minY = std::min(a1, std::min(b1, c1));
    const float maxY = std::max(a1, std::max(b1, c1));
    const float cx = (minX + maxX) * 0.5f;
    const float cy = (minY + maxY) * 0.5f;
    const float hw = (maxX - minX) * 0.5f;
    const float hh = (maxY - minY) * 0.5f;
    if (hw <= 0.f || hh <= 0.f) return;
    const float half = std::max(widthDip * scale, 1.f) * 0.5f;
    PushShapeQuad(cx, cy, hw + half, hh + half, a0 - cx, a1 - cy, b0 - cx, b1 - cy,
                  half, half, color, 4, CornerRadii{c0 - cx, c1 - cy, 0.f, 0.f});
}

// 通用多边形：顶点转物理像素存进顶点池，指令只记起始下标与包围盒。
// 半开描边带沿边界向两侧各偏移 halfStroke（与三角形描边同一口径）。
void Painter::FillPolygon(const Vec2* pts, int count, Color color, float scale) {
    if (pts == nullptr || count < 3 || count > kMaxPolyVerts) return;
    const uint32_t start = static_cast<uint32_t>(polyVerts_.size());
    float x0 = 0.f, y0 = 0.f, x1 = 0.f, y1 = 0.f;
    for (int i = 0; i < count; ++i) {
        const float px = (pts[i].x + originDipX_) * scale;
        const float py = (pts[i].y + originDipY_) * scale;
        polyVerts_.push_back(Vec2{px, py});
        if (i == 0) { x0 = x1 = px; y0 = y1 = py; continue; }
        x0 = std::min(x0, px); y0 = std::min(y0, py);
        x1 = std::max(x1, px); y1 = std::max(y1, py);
    }
    // 退化（所有顶点重合）：SDF 无意义，会在原点留下 2×2 的色块 → 不画。
    if (x1 <= x0 && y1 <= y0) {
        polyVerts_.resize(start);
        return;
    }
    PaintCommand& c = NewCommand(PaintOp::Poly, start, PackColor(color, opacity_));
    c.p[0] = static_cast<float>(count);
    c.p[1] = 0.f;                                 // 描边半宽（物理像素）
    c.p[2] = x0; c.p[3] = y0; c.p[4] = x1; c.p[5] = y1;   // 包围盒（物理像素）
    c.p[6] = (x0 + x1) * 0.5f; c.p[7] = (y0 + y1) * 0.5f; // 中心（物理像素）
}

void Painter::StrokePolygon(const Vec2* pts, int count, Color color, float widthDip, float scale) {
    if (pts == nullptr || count < 3 || count > kMaxPolyVerts) return;
    const float half = std::max(widthDip * scale, 1.f) * 0.5f;
    const uint32_t start = static_cast<uint32_t>(polyVerts_.size());
    float x0 = 0.f, y0 = 0.f, x1 = 0.f, y1 = 0.f;
    for (int i = 0; i < count; ++i) {
        const float px = (pts[i].x + originDipX_) * scale;
        const float py = (pts[i].y + originDipY_) * scale;
        polyVerts_.push_back(Vec2{px, py});
        if (i == 0) { x0 = x1 = px; y0 = y1 = py; continue; }
        x0 = std::min(x0, px); y0 = std::min(y0, py);
        x1 = std::max(x1, px); y1 = std::max(y1, py);
    }
    // 退化（所有顶点重合）→ 不画。
    if (x1 <= x0 && y1 <= y0) {
        polyVerts_.resize(start);
        return;
    }
    PaintCommand& c = NewCommand(PaintOp::Poly, start, PackColor(color, opacity_));
    c.p[0] = static_cast<float>(count);
    c.p[1] = half;                                // 描边半宽（物理像素）
    // 包围盒含描边外扩（视口剔除用）
    c.p[2] = x0 - half; c.p[3] = y0 - half; c.p[4] = x1 + half; c.p[5] = y1 + half;
    c.p[6] = (x0 + x1) * 0.5f; c.p[7] = (y0 + y1) * 0.5f;
}

// 像素对齐的边框带（CSS border 的内描边语义，用于圆角边框）：
// 外缘与背景填充同一条 d=0 边界（round 到整物理像素）→ 边框与底色之间不露缝；
// 内缘与布局的内容盒起点同口径 —— round((盒边 + 边框宽) * scale)；
// 带宽取四边里最窄的那个物理内缩 → 子项（按钮 hover 背景）压不到边框。
// 描边中心线落在像素中心 → 该像素覆盖率 1，相邻像素 0，整条边框实心。
void Painter::StrokeBorderBand(const Rect& dipRect, const CornerRadii& radii, float widthDip,
                                Color color, float scale) {
    const float ox0 = SnapPx(static_cast<double>(dipRect.x) + originDipX_, scale);
    const float oy0 = SnapPx(static_cast<double>(dipRect.y) + originDipY_, scale);
    const float ox1 = SnapPx(static_cast<double>(dipRect.x) + originDipX_ + dipRect.w, scale);
    const float oy1 = SnapPx(static_cast<double>(dipRect.y) + originDipY_ + dipRect.h, scale);
    const float w = ox1 - ox0, h = oy1 - oy0;
    if (w <= 0.f || h <= 0.f) return;
    const float ix0 = SnapPx(static_cast<double>(dipRect.x) + originDipX_ + widthDip, scale);
    const float iy0 = SnapPx(static_cast<double>(dipRect.y) + originDipY_ + widthDip, scale);
    const float ix1 = SnapPx(static_cast<double>(dipRect.x) + originDipX_ + dipRect.w - widthDip, scale);
    const float iy1 = SnapPx(static_cast<double>(dipRect.y) + originDipY_ + dipRect.h - widthDip, scale);
    float npx = std::min(std::min(ix0 - ox0, ox1 - ix1), std::min(iy0 - oy0, oy1 - iy1));
    npx = std::max(1.f, npx);
    if (w <= npx || h <= npx) return;          // 边框比盒子还宽：退化，不画
    const float half = npx * 0.5f;
    // 路径盒 = 外盒内缩 npx（带宽铺在外缘内侧），中心与外盒同心
    const float cx = (ox0 + ox1) * 0.5f, cy = (oy0 + oy1) * 0.5f;
    const float hw = (w - npx) * 0.5f, hh = (h - npx) * 0.5f;
    float r[4] = {radii.tl * scale - half, radii.tr * scale - half,
                  radii.br * scale - half, radii.bl * scale - half};
    for (int i = 0; i < 4; ++i) if (r[i] < 0.f) r[i] = 0.f;
    ClampRadii(r, hw * 2.f, hh * 2.f);
    PushShapeQuad(cx, cy, hw + half, hh + half, hw, hh, 0.f, 0.f, 0.f, half, color, 2,
                  CornerRadii{r[0], r[1], r[2], r[3]});
}

// 阴影（box-shadow 子集）：kind 3 = 阴影圆角矩形，halfStroke 复用为 blur 像素。
// quad 外扩 blur 让衰减带有采样范围；SDF 参数（半 ext / 圆角）仍是元素盒本身。
void Painter::ShadowRoundRect(const Rect& dipRect, const CornerRadii& radii, float blurDip,
                              Color color, float scale) {
    if (blurDip <= 0.f) return;
    // 盒边界对齐到整数物理像素：DPI 缩放会让 d=0 边界落在任意小数相位，
    // 上下（左右）像素中心到边界的距离相差 2×小数部分 → 四边投影浓度不等。
    const float x0 = SnapPx(static_cast<double>(dipRect.x) + originDipX_, scale);
    const float y0 = SnapPx(static_cast<double>(dipRect.y) + originDipY_, scale);
    const float x1 = SnapPx(static_cast<double>(dipRect.x) + originDipX_ + dipRect.w, scale);
    const float y1 = SnapPx(static_cast<double>(dipRect.y) + originDipY_ + dipRect.h, scale);
    const float w = x1 - x0;
    const float h = y1 - y0;
    if (w <= 0.f || h <= 0.f) return;
    float r[4] = {radii.tl * scale, radii.tr * scale, radii.br * scale, radii.bl * scale};
    for (int i = 0; i < 4; ++i) if (r[i] < 1.f) r[i] = 0.f;
    ClampRadii(r, w, h);
    const float blur = blurDip * scale;
    const float cx = (x0 + x1) * 0.5f;
    const float cy = (y0 + y1) * 0.5f;
    const float hw = w * 0.5f;
    const float hh = h * 0.5f;
    PushShapeQuad(cx, cy, hw + blur, hh + blur, hw, hh, 0.f, 0.f, 0.f, blur, color, 3,
                  CornerRadii{r[0], r[1], r[2], r[3]});
}

void Painter::ShadowRoundRect(const Rect& dipRect, float radiusDip, float blurDip,
                              Color color, float scale) {
    ShadowRoundRect(dipRect, CornerRadii(radiusDip), blurDip, color, scale);
}

void Painter::FillRoundedRect(const Rect& dipRect, const CornerRadii& radii, Color color,
                              float opacity, float) {
    if (dipRect.w <= 0.f || dipRect.h <= 0.f) return;
    // 存 DIP 原值：origin / scale / 变换都在发射期施加（10-Rendering §6.2）
    // opacity 是本图元的额外因子，再乘 Painter 的累计不透明度（祖先链）
    PaintCommand& c = NewCommand(PaintOp::Rect, 0, PackColor(color, opacity * opacity_));
    c.p[0] = dipRect.x; c.p[1] = dipRect.y;
    c.p[2] = dipRect.w; c.p[3] = dipRect.h;
    c.p[4] = radii.tl; c.p[5] = radii.tr; c.p[6] = radii.br; c.p[7] = radii.bl;
}

void Painter::FillRoundedRect(const Rect& dipRect, float radiusDip, Color color, float opacity, float scale) {
    FillRoundedRect(dipRect, CornerRadii(radiusDip), color, opacity, scale);
}

// ---------------------------------------------------------------------------
// Device
// ---------------------------------------------------------------------------

bool Device::EnablePaintProgram(ProgramId id, bool prewarm, String& error) {
    if (FindProgram(id) == nullptr) {
        error = L"EnablePaintProgram: program not registered";
        return false;
    }
    enabledPrograms_ |= (uint64_t{1} << id);
    if (prewarm) return EnsurePaintProgram(id, error);
    return true;
}

bool Device::EnsurePaintProgram(ProgramId id, String& error) {
    if (!HasPaintProgram(id)) {
        error = L"EnsurePaintProgram: program not enabled";
        return false;
    }
    const PaintProgramDesc* desc = FindProgram(id);
    if (desc == nullptr) return false;
    ProgramSlot& slot = programs_[id];
    if (slot.ready) return true;
    if (slot.failed) { error = L"paint program already failed"; return false; }
    if (dev_ == nullptr) { error = L"paint program: device not initialized"; return false; }

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    std::string psSrc = desc->injectUnitClip ? WithUnitClip(desc->ps) : desc->ps;
    if (!CompileShader(desc->vs, "VSMain", "vs_5_0", &vsBlob, error)) return false;
    if (!CompileShader(psSrc.c_str(), "PSMain", "ps_5_0", &psBlob, error)) {
        vsBlob->Release();
        return false;
    }

    std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
    elements.reserve(desc->attribs.size());
    for (const VertexAttrib& a : desc->attribs) {
        elements.push_back({a.semantic, a.index, AttribDxgi(a.format), 0, a.offset,
                            D3D11_INPUT_PER_VERTEX_DATA, 0});
    }
    HRESULT hr = dev_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                          nullptr, &slot.vs);
    if (SUCCEEDED(hr))
        hr = dev_->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
                                     vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                     &slot.layout);
    if (SUCCEEDED(hr))
        hr = dev_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(),
                                     nullptr, &slot.ps);
    vsBlob->Release();
    psBlob->Release();
    if (FAILED(hr)) {
        error = L"CreatePaintProgram failed";
        slot.failed = true;
        return false;
    }

    if (desc->sampler != ProgramSampler::None) {
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        const D3D11_TEXTURE_ADDRESS_MODE addr =
            desc->sampler == ProgramSampler::LinearRepeat   ? D3D11_TEXTURE_ADDRESS_WRAP :
            desc->sampler == ProgramSampler::LinearMirror   ? D3D11_TEXTURE_ADDRESS_MIRROR :
                                                              D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressU = sd.AddressV = sd.AddressW = addr;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        hr = dev_->CreateSamplerState(&sd, &slot.sampler);
        if (FAILED(hr)) {
            error = L"CreateSamplerState(paint program) failed";
            slot.failed = true;
            return false;
        }
    }
    slot.ready = true;
    return true;
}

void Device::BindPaintProgram(ProgramId id) {
    if (!HasPaintProgram(id)) return;
    ProgramSlot& slot = programs_[id];
    if (!slot.ready && !EnsurePaintProgram(id, lastError_)) return;
    ctx_->IASetInputLayout(slot.layout);
    ctx_->VSSetShader(slot.vs, nullptr, 0);
    ctx_->PSSetShader(slot.ps, nullptr, 0);
    if (slot.sampler != nullptr) ctx_->PSSetSamplers(0, 1, &slot.sampler);
}

Device::~Device() {
    if (ctx_) ctx_->ClearState();
    for (ProgramSlot& slot : programs_) {
        if (slot.vs != nullptr) slot.vs->Release();
        if (slot.ps != nullptr) slot.ps->Release();
        if (slot.layout != nullptr) slot.layout->Release();
        if (slot.sampler != nullptr) slot.sampler->Release();
    }
    for (ID3D11DeviceChild* res : {reinterpret_cast<ID3D11DeviceChild*>(rtv_),
                                   reinterpret_cast<ID3D11DeviceChild*>(vs_),
                                   reinterpret_cast<ID3D11DeviceChild*>(ps_),
                                   reinterpret_cast<ID3D11DeviceChild*>(layout_),
                                   reinterpret_cast<ID3D11DeviceChild*>(vb_),
                                   reinterpret_cast<ID3D11DeviceChild*>(ib_),
                                   reinterpret_cast<ID3D11DeviceChild*>(cb_),
                                   reinterpret_cast<ID3D11DeviceChild*>(cbClip_),
                                   reinterpret_cast<ID3D11DeviceChild*>(blend_),
                                   reinterpret_cast<ID3D11DeviceChild*>(blendGlyph_),
                                   reinterpret_cast<ID3D11DeviceChild*>(raster_),
                                   reinterpret_cast<ID3D11DeviceChild*>(vsG_),
                                   reinterpret_cast<ID3D11DeviceChild*>(psG_),
                                   reinterpret_cast<ID3D11DeviceChild*>(layoutG_),
                                   reinterpret_cast<ID3D11DeviceChild*>(sampler_),
                                   reinterpret_cast<ID3D11DeviceChild*>(vsS_),
                                   reinterpret_cast<ID3D11DeviceChild*>(psS_),
                                   reinterpret_cast<ID3D11DeviceChild*>(layoutS_),
                                   reinterpret_cast<ID3D11DeviceChild*>(vsGrad_),
                                   reinterpret_cast<ID3D11DeviceChild*>(psGrad_),
                                   reinterpret_cast<ID3D11DeviceChild*>(layoutGrad_),
                                   reinterpret_cast<ID3D11DeviceChild*>(samplerGrad_[0]),
                                   reinterpret_cast<ID3D11DeviceChild*>(samplerGrad_[1]),
                                   reinterpret_cast<ID3D11DeviceChild*>(samplerGrad_[2])}) {
        if (res != nullptr) res->Release();
    }
    for (GlyphPageTex& t : pages_) {
        if (t.tex != nullptr) t.tex->Release();
        if (t.srv != nullptr) t.srv->Release();
    }
    for (ImageTex& t : images_) {
        if (t.tex != nullptr) t.tex->Release();
        if (t.srv != nullptr) t.srv->Release();
    }
    ReleaseOffscreen();
    // visual 持有交换链的引用，先释放视觉树再释放交换链
    if (dcompVisual_ != nullptr) dcompVisual_->Release();
    if (dcompTarget_ != nullptr) dcompTarget_->Release();
    if (dcompDevice_ != nullptr) dcompDevice_->Release();
    if (swap_ != nullptr) swap_->Release();
    if (ctx_ != nullptr) ctx_->Release();
    if (dev_ != nullptr) dev_->Release();
}

bool Device::Init(HWND hwnd, bool transparent, String& error) {
    transparent_ = transparent;
    constexpr D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
    };
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, kLevels, 3,
                                   D3D11_SDK_VERSION, &dev_, nullptr, &ctx_);
    if (FAILED(hr)) {
        error = L"D3D11CreateDevice failed";
        return false;
    }

    RECT rc{};
    GetClientRect(hwnd, &rc);
    const float w = static_cast<float>(rc.right - rc.left);
    const float h = static_cast<float>(rc.bottom - rc.top);

    IDXGIFactory2* factory = nullptr;
    hr = CreateDXGIFactory1(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory));
    if (SUCCEEDED(hr)) {
        // Flip Model + BGRA8 + 2 缓冲（10-Rendering §5 已定）。统一走 Composition
        // 交换链，AlphaMode 只改取值、不再分流创建方式；IGNORE 时普通窗口无额外开销。
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = static_cast<UINT>(w);
        sd.Height = static_cast<UINT>(h);
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.AlphaMode = transparent ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE;
        hr = factory->CreateSwapChainForComposition(dev_, &sd, nullptr, &swap_);
        factory->Release();
    }
    if (FAILED(hr)) {
        error = L"CreateSwapChainForComposition failed";
        return false;
    }

    // 窗口带 WS_EX_NOREDIRECTIONBITMAP，内容完全由这棵视觉树交给 DWM 合成。
    IDXGIDevice* dxgiDevice = nullptr;
    hr = dev_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice));
    if (SUCCEEDED(hr)) {
        hr = DCompositionCreateDevice(dxgiDevice, IID_PPV_ARGS(&dcompDevice_));
        dxgiDevice->Release();
    }
    if (SUCCEEDED(hr)) hr = dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget_);
    if (SUCCEEDED(hr)) hr = dcompDevice_->CreateVisual(&dcompVisual_);
    if (SUCCEEDED(hr)) hr = dcompVisual_->SetContent(swap_);
    if (SUCCEEDED(hr)) hr = dcompTarget_->SetRoot(dcompVisual_);
    if (SUCCEEDED(hr)) hr = dcompDevice_->Commit();
    if (FAILED(hr)) {
        error = L"DirectComposition setup failed";
        return false;
    }

    // 着色器（进程内编译一次；d3dcompiler_47.dll 为系统组件）
    ID3DBlob* vsBlob = nullptr;
    if (!CompileShader(kVS, "VSMain", "vs_5_0", &vsBlob, error)) return false;
    hr = dev_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_);
    if (SUCCEEDED(hr)) {
        constexpr D3D11_INPUT_ELEMENT_DESC kLayout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        hr = dev_->CreateInputLayout(kLayout, 5, vsBlob->GetBufferPointer(),
                                     vsBlob->GetBufferSize(), &layout_);
    }
    vsBlob->Release();
    if (FAILED(hr)) {
        error = L"CreateVertexShader/InputLayout failed";
        return false;
    }

    ID3DBlob* psBlob = nullptr;
    if (!CompileShader(kPS.c_str(), "PSMain", "ps_5_0", &psBlob, error)) return false;
    hr = dev_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_);
    psBlob->Release();
    if (FAILED(hr)) {
        error = L"CreatePixelShader failed";
        return false;
    }

    // 字形管线（图集采样批，10-Rendering §6.1 分批）
    ID3DBlob* vsGBlob = nullptr;
    if (!CompileShader(kVSG, "VSMain", "vs_5_0", &vsGBlob, error)) return false;
    hr = dev_->CreateVertexShader(vsGBlob->GetBufferPointer(), vsGBlob->GetBufferSize(), nullptr, &vsG_);
    if (SUCCEEDED(hr)) {
        constexpr D3D11_INPUT_ELEMENT_DESC kLayoutG[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        hr = dev_->CreateInputLayout(kLayoutG, 3, vsGBlob->GetBufferPointer(),
                                     vsGBlob->GetBufferSize(), &layoutG_);
    }
    vsGBlob->Release();
    if (FAILED(hr)) {
        error = L"CreateVertexShader/InputLayout(glyph) failed";
        return false;
    }

    ID3DBlob* psGBlob = nullptr;
    if (!CompileShader(kPSG.c_str(), "PSMain", "ps_5_0", &psGBlob, error)) return false;
    hr = dev_->CreatePixelShader(psGBlob->GetBufferPointer(), psGBlob->GetBufferSize(), nullptr, &psG_);
    psGBlob->Release();
    if (FAILED(hr)) {
        error = L"CreatePixelShader(glyph) failed";
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    // POINT：字形 quad 整像素对齐且 1:1 映射，点采样零插值（双线性会糊边）
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    hr = dev_->CreateSamplerState(&sd, &sampler_);
    if (FAILED(hr)) {
        error = L"CreateSamplerState failed";
        return false;
    }

    // 形状管线（SDF 图元批）
    ID3DBlob* vsSBlob = nullptr;
    if (!CompileShader(kVSS, "VSMain", "vs_5_0", &vsSBlob, error)) return false;
    hr = dev_->CreateVertexShader(vsSBlob->GetBufferPointer(), vsSBlob->GetBufferSize(), nullptr, &vsS_);
    if (SUCCEEDED(hr)) {
        constexpr D3D11_INPUT_ELEMENT_DESC kLayoutS[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0,  8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32_FLOAT,   0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 4, DXGI_FORMAT_R32_FLOAT,      0, 56, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 60, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        hr = dev_->CreateInputLayout(kLayoutS, 7, vsSBlob->GetBufferPointer(),
                                     vsSBlob->GetBufferSize(), &layoutS_);
    }
    vsSBlob->Release();
    if (FAILED(hr)) {
        error = L"CreateVertexShader/InputLayout(shape) failed";
        return false;
    }

    ID3DBlob* psSBlob = nullptr;
    if (!CompileShader(kPSS.c_str(), "PSMain", "ps_5_0", &psSBlob, error)) return false;
    hr = dev_->CreatePixelShader(psSBlob->GetBufferPointer(), psSBlob->GetBufferSize(), nullptr, &psS_);
    psSBlob->Release();
    if (FAILED(hr)) {
        error = L"CreatePixelShader(shape) failed";
        return false;
    }


    // 渐变管线（LUT 采样 + 圆角矩形 SDF）：独立顶点格式 GradientVertex
    ID3DBlob* vsGradBlob = nullptr;
    if (!CompileShader(kVSGrad, "VSMain", "vs_5_0", &vsGradBlob, error)) return false;
    hr = dev_->CreateVertexShader(vsGradBlob->GetBufferPointer(), vsGradBlob->GetBufferSize(),
                                  nullptr, &vsGrad_);
    if (SUCCEEDED(hr)) {
        constexpr D3D11_INPUT_ELEMENT_DESC kLayoutGrad[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT,          0,  8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,       0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,       0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        hr = dev_->CreateInputLayout(kLayoutGrad, 6, vsGradBlob->GetBufferPointer(),
                                     vsGradBlob->GetBufferSize(), &layoutGrad_);
    }
    vsGradBlob->Release();
    if (FAILED(hr)) {
        error = L"CreateVertexShader/InputLayout(gradient) failed";
        return false;
    }

    ID3DBlob* psGradBlob = nullptr;
    if (!CompileShader(kPSGrad.c_str(), "PSMain", "ps_5_0", &psGradBlob, error)) return false;
    hr = dev_->CreatePixelShader(psGradBlob->GetBufferPointer(), psGradBlob->GetBufferSize(),
                                 nullptr, &psGrad_);
    psGradBlob->Release();
    if (FAILED(hr)) {
        error = L"CreatePixelShader(gradient) failed";
        return false;
    }

    // 三种地址模式：0 Pad=CLAMP（端点色延伸）/ 1 Repeat=WRAP / 2 Reflect=MIRROR。
    // 线性过滤：LUT 是 N×1 色带，线性插值得到平滑 stop 过渡。
    const D3D11_TEXTURE_ADDRESS_MODE kAddr[3] = {
        D3D11_TEXTURE_ADDRESS_CLAMP,
        D3D11_TEXTURE_ADDRESS_WRAP,
        D3D11_TEXTURE_ADDRESS_MIRROR,
    };
    for (int i = 0; i < 3; ++i) {
        D3D11_SAMPLER_DESC sg{};
        sg.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sg.AddressU = kAddr[i];
        sg.AddressV = sg.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sg.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sg.MaxLOD = D3D11_FLOAT32_MAX;
        hr = dev_->CreateSamplerState(&sg, &samplerGrad_[i]);
        if (FAILED(hr)) {
            error = L"CreateSamplerState(gradient) failed";
            return false;
        }
    }

    // 常量缓冲：仅 rtSize（正交投影在 VS 内完成）
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = dev_->CreateBuffer(&cbd, nullptr, &cb_);
    if (FAILED(hr)) {
        error = L"CreateBuffer(cb) failed";
        return false;
    }

    D3D11_BUFFER_DESC clipCbd{};
    clipCbd.ByteWidth = sizeof(UnitClipCb);
    clipCbd.Usage = D3D11_USAGE_DEFAULT;
    clipCbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = dev_->CreateBuffer(&clipCbd, nullptr, &cbClip_);
    if (FAILED(hr)) {
        error = L"CreateBuffer(cbClip) failed";
        return false;
    }

    // 静态索引缓冲：每 quad 6 索引
    std::vector<uint32_t> indices;
    indices.reserve(static_cast<size_t>(kMaxQuads) * 6);
    for (uint32_t q = 0; q < kMaxQuads; ++q) {
        const uint32_t b = q * 4;
        const uint32_t qidx[6] = {b, b + 1, b + 2, b, b + 2, b + 3};
        for (const uint32_t i : qidx) indices.push_back(i);   // 不用 insert：其实现含 EH 路径（/EHs-c- 下 C4530）
    }
    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint32_t));
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA idata{indices.data(), 0, 0};
    hr = dev_->CreateBuffer(&ibd, &idata, &ib_);
    if (FAILED(hr)) {
        error = L"CreateBuffer(ib) failed";
        return false;
    }

    // 预乘 Alpha 混合（ADR-013）+ CullNone（quad 顶点序不依赖缠绕方向）
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = dev_->CreateBlendState(&bd, &blend_);
    if (FAILED(hr)) {
        error = L"CreateBlendState failed";
        return false;
    }

    // 字形专用混合（ClearType 子像素）：dst 因子取 1 − 覆盖率，逐通道 —— 也就是
    // dst = 文字色×cov + dst×(1−cov)，这才是真正的子像素抗锯齿。
    // 需要 dual-source blending：PS 的 SV_Target1（覆盖率）只作为混合因子来源，
    // 不写入 RT。设备不支持时 blendGlyph_ 留空，渲染期回退统一 alpha 混合。
    D3D11_BLEND_DESC bg{};
    bg.RenderTarget[0].BlendEnable = TRUE;
    bg.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bg.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC1_COLOR;
    bg.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bg.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bg.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC1_ALPHA;
    bg.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bg.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(dev_->CreateBlendState(&bg, &blendGlyph_))) blendGlyph_ = nullptr;

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    // 裁剪（scissor）：滚动容器的内容裁到视口内（每单元 RSSetScissorRects）
    rd.ScissorEnable = TRUE;
    hr = dev_->CreateRasterizerState(&rd, &raster_);
    if (FAILED(hr)) {
        error = L"CreateRasterizerState failed";
        return false;
    }

    // 内建绘制程序（Image/Mosaic/Poly）：注册并默认启用，UI 层的 dui::Image 等
    // 内建指令才有对应 shader 可画。
    EnsureBuiltinPrograms();
    {
        const ProgramId builtins[3] = {g_builtinImage, g_builtinMosaic, g_builtinPoly};
        for (int i = 0; i < 3; ++i) {
            if (builtins[i] == kInvalidProgram) continue;
            String err;
            EnablePaintProgram(builtins[i], false, err);
        }
    }

    return CreateSizeDependent(Vec2{w, h}, error);
}

bool Device::CreateSizeDependent(const Vec2& clientPx, String& error) {
    if (rtv_ != nullptr) {
        rtv_->Release();
        rtv_ = nullptr;
    }
    ID3D11Texture2D* back = nullptr;
    HRESULT hr = swap_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
    if (SUCCEEDED(hr)) {
        hr = dev_->CreateRenderTargetView(back, nullptr, &rtv_);
        back->Release();
    }
    if (FAILED(hr)) {
        error = L"RenderTargetView failed";
        return false;
    }
    width_ = clientPx.x;
    height_ = clientPx.y;
    // PerFrame 常量里的 g_rtSize = 当前渲染目标的尺寸（顶点着色器用它做 NDC 映射）。
    // 这里记住已写入的值，RenderToTarget 只在目标尺寸变化时再刷新一次
    // （离屏目标与交换链尺寸不同 → 切换目标时必须同步改，否则整幅画歪）。
    cbW_ = width_;
    cbH_ = height_;
    const float rt[4] = {width_, height_, 0.f, 0.f};
    ctx_->UpdateSubresource(cb_, 0, nullptr, rt, 0, 0);
    return true;
}

void Device::Resize(const Vec2& clientPx) {
    if (swap_ == nullptr || clientPx.x <= 0.f || clientPx.y <= 0.f) return;
    if (clientPx.x == width_ && clientPx.y == height_) return;

    if (rtv_ != nullptr) {   // ResizeBuffers 前必须释放后台缓冲引用
        rtv_->Release();
        rtv_ = nullptr;
    }
    if (FAILED(swap_->ResizeBuffers(0, static_cast<UINT>(clientPx.x), static_cast<UINT>(clientPx.y),
                                    DXGI_FORMAT_UNKNOWN, 0))) {
        return;   // 设备丢失的完整恢复路径列 P0 后段（10-Rendering §7）
    }
    String err;
    CreateSizeDependent(clientPx, err);
}

void Device::EnsureVertexBuffer(uint32_t vertexCount) {
    if (vb_ != nullptr && vbCapacity_ >= vertexCount) return;
    if (vb_ != nullptr) {
        vb_->Release();
        vb_ = nullptr;
    }
    while (vbCapacity_ < vertexCount) vbCapacity_ = vbCapacity_ == 0 ? 4096 : vbCapacity_ * 2;
    D3D11_BUFFER_DESC bd{};
    // 多批共用一块动态 VB，容量按最大顶点尺寸预留（多边形批 92B 最大）——
    // 按小的算会让多边形批的顶点写越界。
    bd.ByteWidth = vbCapacity_ * sizeof(PolyVertex);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &vb_))) return;
}

void Device::Render(const DrawUnit* units, uint32_t unitCount, float scale) {
    RenderToTarget(units, unitCount, scale, rtv_, width_, height_,
                   transparent_ ? 0.f : 1.f);
}

// 发射 + 提交到指定渲染目标。窗口路径（交换链）与离屏路径共用这一份代码：
// 只有 RTV / viewport / 清屏 alpha 三个参数不同，其余（指令 → 顶点 → 段 →
// DrawIndexed）完全一致 —— 故离屏产物与屏幕画面天然同源。
bool Device::RenderToTarget(const DrawUnit* units, uint32_t unitCount, float scale,
                             ID3D11RenderTargetView* rtv, float rtW, float rtH, float clearAlpha) {
    if (rtv == nullptr || rtW <= 0.f || rtH <= 0.f) return false;
    // PerFrame 的 g_rtSize 必须与**当前渲染目标**一致（顶点着色器按它做 NDC 映射）。
    // 离屏目标尺寸与交换链不同 → 切换目标时刷新一次；窗口路径尺寸不变则不刷新。
    if (cbW_ != rtW || cbH_ != rtH) {
        const float rt[4] = { rtW, rtH, 0.f, 0.f };
        ctx_->UpdateSubresource(cb_, 0, nullptr, rt, 0, 0);
        cbW_ = rtW;
        cbH_ = rtH;
    }
    // transparent 窗口清成全透明，DWM 按视觉树的 alpha 与桌面合成；
    // 普通窗口仍用原来的不透明黑底，视觉不变。
    const float kClear[4] = {0.f, 0.f, 0.f, clearAlpha};
    ctx_->ClearRenderTargetView(rtv, kClear);
    if (units == nullptr || unitCount == 0) return true;

    // 每条指令 = 一个 quad；VB 按段顺序线性排布（段内 stride 一致）
    uint32_t totalVerts = 0;
    for (uint32_t i = 0; i < unitCount; ++i)
        totalVerts += static_cast<uint32_t>(units[i].painter->Commands().size()) * 4;
    if (totalVerts == 0) return true;

    EnsureVertexBuffer(totalVerts);
    if (vb_ == nullptr) return false;

    segments_.clear();
    unitFirstSeg_.clear();
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx_->Map(vb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    auto* dst = static_cast<uint8_t*>(m.pData);
    uint32_t written = 0;   // 已写入字节数；各段 quad 字节数均为 16 的倍数 → 写入地址对齐
    constexpr float kSx[4] = {-1.f, 1.f, 1.f, -1.f};
    constexpr float kSy[4] = {-1.f, -1.f, 1.f, 1.f};

    for (uint32_t u = 0; u < unitCount; ++u) {
        const uint32_t firstSeg = static_cast<uint32_t>(segments_.size());
        unitFirstSeg_.push_back(firstSeg);   // scissor 是单元级 → 段不得跨单元合并
        const Painter& p = *units[u].painter;
        const Rect& unitClip = units[u].clipPx;
        for (const PaintCommand& c : p.Commands()) {
            // 运行时程序：动态 op 直接用 id 查表；内建 3/5/6 走映射表（UI 层
            // dui::Image 等元素仍发内建指令）。未启用 → 跳过，且绝不编译 shader。
            const ProgramId pid = ProgramOfOp(c.op);
            const bool useProgram = pid != kInvalidProgram;
            const bool needsProgram = c.op >= kFirstPaintProgram ||
                c.op == static_cast<uint32_t>(PaintOp::Image) ||
                c.op == static_cast<uint32_t>(PaintOp::Mosaic) ||
                c.op == static_cast<uint32_t>(PaintOp::Poly);
            if (needsProgram && (!useProgram || !HasPaintProgram(pid))) continue;
            const PaintState& st = p.States()[c.state];
            const float opx = st.originDipX * scale, opy = st.originDipY * scale;
            // E = Translate(originPx) · xform(px) · Translate(−originPx)：
            // 顶点位置已是 (布局 + origin)·scale，先去 origin、施加变换、再加回来。
            const Transform2D eff = p.StateTransform(c.state, scale);
            // 指令级视口剔除：与单元 scissor 不相交就不发射顶点、不进段。
            // kPad 覆盖 SDF 的 1 像素 AA 过渡带与描边外扩，避免误剔除边缘图元。
            if (unitClip.w <= 0.f || unitClip.h <= 0.f) continue;
            const Rect box = CommandBounds(c, st, eff, scale);
            constexpr float kPad = 2.f;
            if (box.Right() + kPad <= unitClip.x || box.x - kPad >= unitClip.Right() ||
                box.Bottom() + kPad <= unitClip.y || box.y - kPad >= unitClip.Bottom()) continue;
            const bool ident = eff.IsIdentity();
            auto Xf = [&](float x, float y) -> Vec2 {
                return ident ? Vec2{x, y} : eff.Apply(Vec2{x, y});
            };

            uint8_t* out = dst + written;
            if (useProgram) {
                // 业务回调只写 4 个顶点到 out；DUI 负责 stride、段合并和 DrawCall。
                const PaintProgramDesc& prog = g_programs[pid]->desc;
                EmitContext ctx{c, st, scale, Vec2{opx, opy}, eff, out, g_stride[pid],
                                &p.PolyVerts()};
                prog.emit(ctx);
            } else if (c.op == static_cast<uint32_t>(PaintOp::Rect)) {
                // 与 ShadowRoundRect 同规则：边界取整到整数物理像素，背景与投影
                // 共用同一条 d=0 边界，四边采样相位一致。
                const float x0 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX, scale);
                const float y0 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY, scale);
                const float x1 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX + c.p[2], scale);
                const float y1 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY + c.p[3], scale);
                const float w = x1 - x0, h = y1 - y0;
                float rr[4] = {c.p[4] * scale, c.p[5] * scale, c.p[6] * scale, c.p[7] * scale};
                for (int i = 0; i < 4; ++i) if (rr[i] < 1.f) rr[i] = 0.f;
                ClampRadii(rr, w, h);
                const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
                const float hw = w * 0.5f, hh = h * 0.5f;
                // quad 外扩 1 物理像素（与 Shape 批 PushShapeQuad 同规则）：容下 SDF
                // 过渡带的外半侧。不外扩时 quad 边界与形状边界重合 → 外半侧被裁掉，
                // 实际只有 0.5px 过渡：轴对齐边无感（外侧像素中心恰在 d=+0.5，cov=0），
                // 但旋转 / 斜边只剩半条过渡带 → 明显台阶。SDF 参数（hw/hh/半径）不变。
                const float qhw = hw + 1.f, qhh = hh + 1.f;
                Vertex* v = reinterpret_cast<Vertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(cx + kSx[i] * qhw, cy + kSy[i] * qhh);
                    v[i] = Vertex{q.x, q.y, kSx[i] * qhw, kSy[i] * qhh, hw, hh,
                                  rr[0], rr[1], rr[2], rr[3], c.color};
                }
            } else if (c.op == static_cast<uint32_t>(PaintOp::Glyph)) {
                // 字形位图按整像素 hinting 光栅，quad 必须落在整像素网格上：
                // origin（DIP×scale）几乎必然带小数，不取整会让 POINT 采样错位，
                // 覆盖率被相邻 texel 稀释 → 笔画变细、整体发灰（与抗锯齿模式无关）。
                // c.p[0]/p[1] 本身恒为整数（相位/取整在发射期完成），floor 只抹 origin 小数。
                const float x = std::floor(c.p[0] + opx);
                const float y = std::floor(c.p[1] + opy);
                const float w = c.p[2], h = c.p[3];
                const float us[4] = {c.p[4], c.p[6], c.p[6], c.p[4]};
                const float vs[4] = {c.p[5], c.p[5], c.p[7], c.p[7]};
                GlyphVertex* v = reinterpret_cast<GlyphVertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(x + (kSx[i] < 0.f ? 0.f : w), y + (kSy[i] < 0.f ? 0.f : h));
                    v[i] = GlyphVertex{q.x, q.y, us[i], vs[i], c.color};
                }
            } else if (c.op == static_cast<uint32_t>(PaintOp::Image)) {
                // 独立顶点格式：位置 + 源 uv + 局部坐标 + 胶囊遮罩
                // 四边对齐到整数物理像素（与 Rect / ShadowRoundRect 同口径）：
                // 图像落点若是小数像素（如 2 DIP 边框在 125% 下 = 2.5px），整幅图
                // 会被线性采样重采而发糊，且边缘向一侧多溢 1 像素，把相邻的边框
                // 挤窄（表现为左右 / 上下边框粗细不一）。
                const float x0 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX, scale);
                const float y0 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY, scale);
                const float x1 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX + c.p[2], scale);
                const float y1 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY + c.p[3], scale);
                const float w = x1 - x0, h = y1 - y0;
                if (w <= 0.f || h <= 0.f) continue;
                const float hw = w * 0.5f, hh = h * 0.5f;
                const float u0 = c.p[4], v0 = c.p[5], du = c.p[6], dv = c.p[7];
                // 胶囊遮罩：线段两端相对 quad 中心（物理像素，中心取吸附后的 quad 中心）
                const float cxPx = (x0 + x1) * 0.5f, cyPx = (y0 + y1) * 0.5f;
                const float cax = (c.p[8] + st.originDipX) * scale - cxPx;
                const float cay = (c.p[9] + st.originDipY) * scale - cyPx;
                const float cbx = (c.p[10] + st.originDipX) * scale - cxPx;
                const float cby = (c.p[11] + st.originDipY) * scale - cyPx;
                const float mr = c.p[12] * scale;
                ImageVertex* v = reinterpret_cast<ImageVertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(x0 + (kSx[i] < 0.f ? 0.f : w), y0 + (kSy[i] < 0.f ? 0.f : h));
                    v[i] = ImageVertex{q.x, q.y,
                                       kSx[i] < 0.f ? u0 : u0 + du,
                                       kSy[i] < 0.f ? v0 : v0 + dv,
                                       kSx[i] * hw, kSy[i] * hh,
                                       cax, cay, cbx, cby, mr, c.color};
                }
            } else if (c.op == static_cast<uint32_t>(PaintOp::Mosaic)) {
                // 位置 + 目标矩形内归一化位置 + 局部坐标 + 源 uv 矩形
                // + 块尺寸（uv）+ 胶囊遮罩
                const float x = (c.p[0] + st.originDipX) * scale;
                const float y = (c.p[1] + st.originDipY) * scale;
                const float w = c.p[2] * scale, h = c.p[3] * scale;
                const float hw = w * 0.5f, hh = h * 0.5f;
                const float cxDip = c.p[0] + c.p[2] * 0.5f;
                const float cyDip = c.p[1] + c.p[3] * 0.5f;
                const float cax = (c.p[10] - cxDip) * scale, cay = (c.p[11] - cyDip) * scale;
                const float cbx = (c.p[12] - cxDip) * scale, cby = (c.p[13] - cyDip) * scale;
                const float mr = c.p[14] * scale;
                MosaicVertex* v = reinterpret_cast<MosaicVertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(x + (kSx[i] < 0.f ? 0.f : w), y + (kSy[i] < 0.f ? 0.f : h));
                    v[i] = MosaicVertex{q.x, q.y,
                                        kSx[i] < 0.f ? 0.f : 1.f,
                                        kSy[i] < 0.f ? 0.f : 1.f,
                                        kSx[i] * hw, kSy[i] * hh,
                                        c.p[4], c.p[5], c.p[6], c.p[7],
                                        c.p[8], c.p[9],
                                        cax, cay, cbx, cby, mr, c.color};
                }
            } else if (c.op == static_cast<uint32_t>(PaintOp::Gradient)) {
                const float x0 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX, scale);
                const float y0 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY, scale);
                const float x1 = SnapPx(static_cast<double>(c.p[0]) + st.originDipX + c.p[2], scale);
                const float y1 = SnapPx(static_cast<double>(c.p[1]) + st.originDipY + c.p[3], scale);
                const float w = x1 - x0, h = y1 - y0;
                float rr[4] = {c.p[4] * scale, c.p[5] * scale, c.p[6] * scale, c.p[7] * scale};
                for (int i = 0; i < 4; ++i) if (rr[i] < 1.f) rr[i] = 0.f;
                ClampRadii(rr, w, h);
                const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
                const float hw = w * 0.5f, hh = h * 0.5f;
                const float qhw = hw + 1.f, qhh = hh + 1.f;
                // CSS 渐变线长度：|w·dx| + |h·dy|；把角点投影映射到 [0,1] 渐变轴。
                const float gradLen = std::fabs(w * c.p[8]) + std::fabs(h * c.p[9]);
                const float invLen = gradLen > 0.f ? 1.f / gradLen : 0.f;
                const float invPeriod = c.p[10] > 0.f ? 1.f / c.p[10] : 1.f;
                GradientVertex* v = reinterpret_cast<GradientVertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(cx + kSx[i] * qhw, cy + kSy[i] * qhh);
                    // u 必须按外扩角（qhw/qhh）算，与顶点位置同一斜率：GPU 在顶点间
                    // 线性插值 u，盒边缘 x=cx±hw 处才恰好得到 [0,1] 端点。若用几何角
                    // hw 算而位置外扩，盒内渐变会被压缩 hw/qhw 倍（小盒偏差显著）。
                    // period < 1（Repeat/Reflect）时再除以周期 → 盒内跨多个周期，
                    // 由 sampler 的 WRAP/MIRROR 地址模式展开。
                    const float proj = (kSx[i] * qhw * c.p[8] + kSy[i] * qhh * c.p[9]) * invLen;
                    const float gradU = (0.5f + proj) * invPeriod;
                    v[i] = GradientVertex{q.x, q.y, gradU,
                                          kSx[i] * qhw, kSy[i] * qhh, hw, hh,
                                          rr[0], rr[1], rr[2], rr[3], c.color};
                }
            } else if (c.op == static_cast<uint32_t>(PaintOp::Poly)) {
                // 通用多边形：顶点取自 Painter 的多边形池（物理像素），按中心相对化。
                // quad = 包围盒（含描边外扩）再外扩 1 像素 → 容下 SDF 的 1 像素 AA 过渡带。
                const int n = static_cast<int>(c.p[0] + 0.5f);
                const std::vector<Vec2>& pool = p.PolyVerts();
                const uint32_t base = c.resource;
                if (n < 3 || n > kMaxPolyVerts ||
                    base + static_cast<uint32_t>(n) > pool.size()) continue;
                const float cx = c.p[6], cy = c.p[7];
                const float qhw = (c.p[4] - c.p[2]) * 0.5f + 1.f;
                const float qhh = (c.p[5] - c.p[3]) * 0.5f + 1.f;
                float vv[16] = {};   // 8 个顶点 × 2 分量（相对中心）
                for (int k = 0; k < n; ++k) {
                    vv[k * 2] = pool[base + k].x - cx;
                    vv[k * 2 + 1] = pool[base + k].y - cy;
                }
                PolyVertex* v = reinterpret_cast<PolyVertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(cx + kSx[i] * qhw, cy + kSy[i] * qhh);
                    PolyVertex pv{};
                    pv.x = q.x; pv.y = q.y;
                    pv.lx = kSx[i] * qhw; pv.ly = kSy[i] * qhh;
                    pv.v0x = vv[0];  pv.v0y = vv[1];  pv.v0z = vv[2];  pv.v0w = vv[3];
                    pv.v1x = vv[4];  pv.v1y = vv[5];  pv.v1z = vv[6];  pv.v1w = vv[7];
                    pv.v2x = vv[8];  pv.v2y = vv[9];  pv.v2z = vv[10]; pv.v2w = vv[11];
                    pv.v3x = vv[12]; pv.v3y = vv[13]; pv.v3z = vv[14]; pv.v3w = vv[15];
                    pv.halfStroke = c.p[1];
                    pv.count = static_cast<float>(n);
                    pv.color = c.color;
                    v[i] = pv;
                }
            } else {   // Shape：参数已含 origin 的物理像素，局部 SDF 字段不施加变换
                const float cx = c.p[0], cy = c.p[1], hw = c.p[2], hh = c.p[3];
                ShapeVertex* v = reinterpret_cast<ShapeVertex*>(out);
                for (int i = 0; i < 4; ++i) {
                    const Vec2 q = Xf(cx + kSx[i] * hw, cy + kSy[i] * hh);
                    v[i] = ShapeVertex{q.x, q.y, kSx[i] * hw, kSy[i] * hh,
                                       c.p[4], c.p[5], c.p[6], c.p[7],
                                       c.p[11], c.p[12], c.p[13], c.p[14],
                                       c.p[8], c.p[10], c.p[9], c.color};
                }
            }

            // 段合并：同单元、同批、同资源、且单段 quad 数不超静态 IB 容量
            if (segments_.size() > firstSeg) {
                EmittedSegment& last = segments_.back();
                if (last.op == c.op && last.resource == c.resource && last.quadCount < kMaxQuads) {
                    ++last.quadCount;
                } else {
                    segments_.push_back(EmittedSegment{written, 1, c.op, c.resource});
                }
            } else {
                segments_.push_back(EmittedSegment{written, 1, c.op, c.resource});
            }
            written += g_quadBytes[useProgram ? pid : c.op];
        }
    }
    unitFirstSeg_.push_back(static_cast<uint32_t>(segments_.size()));
    ctx_->Unmap(vb_, 0);

    constexpr D3D11_VIEWPORT kVp{0.f, 0.f, 0.f, 0.f, 0.f, 1.f};
    D3D11_VIEWPORT vp = kVp;
    vp.Width = rtW;
    vp.Height = rtH;

    ctx_->IASetIndexBuffer(ib_, DXGI_FORMAT_R32_UINT, 0);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetConstantBuffers(0, 1, &cb_);
    ctx_->RSSetState(raster_);
    ctx_->RSSetViewports(1, &vp);
    ctx_->OMSetRenderTargets(1, &rtv, nullptr);
    ctx_->OMSetBlendState(blend_, nullptr, 0xFFFFFFFFu);

    // 按段提交：段顺序 = 指令顺序，故单元内严格 painter's algorithm。
    // IB 是 0-based 局部 quad 索引，每段把 VB 绑到自身字节起点 →
    // StartIndexLocation = 0 / BaseVertexLocation = 0，不再需要负 base。
    ID3D11Buffer* vb = vb_;
    uint32_t lastOp = 0xFFFFFFFFu, lastRes = 0xFFFFFFFFu;
    for (uint32_t u = 0; u < unitCount; ++u) {
        const uint32_t first = unitFirstSeg_[u], last = unitFirstSeg_[u + 1];
        if (first == last) continue;

        // per-unit 圆角裁剪：scissor 仍负责轴对齐边界，这里补 SDF 圆角覆盖率。
        UnitClipCb clip{};
        const ClipShape& shape = units[u].clipShape;
        if (shape.enabled && shape.halfW > 0.f && shape.halfH > 0.f) {
            clip.rect[0] = shape.centerX;
            clip.rect[1] = shape.centerY;
            clip.rect[2] = shape.halfW;
            clip.rect[3] = shape.halfH;
            clip.radii[0] = shape.r0;
            clip.radii[1] = shape.r1;
            clip.radii[2] = shape.r2;
            clip.radii[3] = shape.r3;
            clip.enabled[0] = 1.f;
        }
        ctx_->UpdateSubresource(cbClip_, 0, nullptr, &clip, 0, 0);
        ctx_->PSSetConstantBuffers(1, 1, &cbClip_);

        // 裁剪（scissor）：滚动容器的内容裁到视口内；空矩形表示整单元不画
        const Rect& c = units[u].clipPx;
        D3D11_RECT sr{};
        if (c.w > 0.f && c.h > 0.f) {
            // 裁剪边界对齐到物理像素网格：左/上向下、右/下向上取整。
            // 原先四边统一 truncate 会把 320.75 截成 320，吞掉视口最右侧 1 像素，
            // 而背景 SDF 边界按 round 对齐到 321 → 列表行右侧露白边。
            // floor/ceil 保证 scissor 永不小于浮点视口，边缘像素不会被裁掉。
            sr.left = static_cast<LONG>(std::floor(c.x));
            sr.top = static_cast<LONG>(std::floor(c.y));
            sr.right = static_cast<LONG>(std::ceil(c.x + c.w));
            sr.bottom = static_cast<LONG>(std::ceil(c.y + c.h));
        }
        ctx_->RSSetScissorRects(1, &sr);

        for (uint32_t s = first; s < last; ++s) {
            const EmittedSegment& seg = segments_[s];
            // 运行时程序：未启用 = 不编译、不绘制；首次使用才 Ensure（失败记忆）
            const ProgramId pid = ProgramOfOp(seg.op);
            const bool useProgram = pid != kInvalidProgram;
            const PaintProgramDesc* progDesc = useProgram ? &g_programs[pid]->desc : nullptr;
            if (progDesc != nullptr && !EnsurePaintProgram(pid, lastError_)) continue;
            if (seg.op != lastOp) {
                switch (seg.op) {
                case 0:   // Rect
                    ctx_->IASetInputLayout(layout_);
                    ctx_->VSSetShader(vs_, nullptr, 0);
                    ctx_->PSSetShader(ps_, nullptr, 0);
                    break;
                case 1:   // Glyph
                    ctx_->IASetInputLayout(layoutG_);
                    ctx_->VSSetShader(vsG_, nullptr, 0);
                    ctx_->PSSetShader(psG_, nullptr, 0);
                    ctx_->PSSetSamplers(0, 1, &sampler_);
                    break;
                case 2:   // Shape
                    ctx_->IASetInputLayout(layoutS_);
                    ctx_->VSSetShader(vsS_, nullptr, 0);
                    ctx_->PSSetShader(psS_, nullptr, 0);
                    break;
                case 4:   // Gradient：LUT 采样 + SDF 裁形
                    ctx_->IASetInputLayout(layoutGrad_);
                    ctx_->VSSetShader(vsGrad_, nullptr, 0);
                    ctx_->PSSetShader(psGrad_, nullptr, 0);
                    break;
                default:  // 运行时程序（含映射后的内建 3/5/6）
                    if (useProgram) BindPaintProgram(pid);
                    break;
                }
                // 字形批走 dual-source 混合；程序描述里的 blend 优先。
                ID3D11BlendState* bs = blend_;
                if (progDesc != nullptr) {
                    if (progDesc->blend == ProgramBlend::Opaque) bs = nullptr;
                    else if (progDesc->blend == ProgramBlend::DualSource)
                        bs = blendGlyph_ != nullptr ? blendGlyph_ : blend_;
                } else if (seg.op == 1 && blendGlyph_ != nullptr) {
                    bs = blendGlyph_;
                }
                ctx_->OMSetBlendState(bs, nullptr, 0xFFFFFFFFu);
                lastOp = seg.op;
                lastRes = 0xFFFFFFFFu;
            }
            // 跨图集页 / 跨纹理 / 跨 spread 才切换 SRV 与 sampler
            const bool needsTexture = seg.op == static_cast<uint32_t>(PaintOp::Glyph) ||
                seg.op == static_cast<uint32_t>(PaintOp::Gradient) ||
                (progDesc != nullptr && progDesc->usesTexture);
            if (needsTexture && seg.resource != lastRes) {
                ID3D11ShaderResourceView* srv;
                if (seg.op == static_cast<uint32_t>(PaintOp::Glyph)) {
                    srv = FindGlyphSrv(seg.resource);
                } else {
                    const bool gradient = seg.op == static_cast<uint32_t>(PaintOp::Gradient);
                    const uint32_t texId = gradient ? (seg.resource & 0x00FFFFFFu) : seg.resource;
                    srv = FindImageSrv(texId);
                    if (srv != nullptr && gradient) {
                        const uint8_t spread = static_cast<uint8_t>(seg.resource >> 24);
                        ctx_->PSSetSamplers(0, 1, &samplerGrad_[spread > 2 ? 0 : spread]);
                    }
                }
                if (srv == nullptr) continue;
                ctx_->PSSetShaderResources(0, 1, &srv);
                lastRes = seg.resource;
            }
            UINT off = seg.byteStart;
            UINT stride = g_stride[useProgram ? pid : seg.op];
            ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &off);
            ctx_->DrawIndexed(seg.quadCount * 6, 0, 0);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 离屏渲染（导出 / 离屏合成）
// ---------------------------------------------------------------------------

void Device::ReleaseOffscreen() {
    if (offscreenStaging_ != nullptr) { offscreenStaging_->Release(); offscreenStaging_ = nullptr; }
    if (offscreenRtv_ != nullptr) { offscreenRtv_->Release(); offscreenRtv_ = nullptr; }
    if (offscreenTex_ != nullptr) { offscreenTex_->Release(); offscreenTex_ = nullptr; }
    offscreenW_ = 0;
    offscreenH_ = 0;
}

// 离屏 RT + staging（按尺寸缓存复用）。格式与交换链一致（B8G8R8A8_UNORM），
// 单采样 —— CopyResource 要求源 USAGE_DEFAULT、目标 USAGE_STAGING + CPU_READ。
bool Device::EnsureOffscreen(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return false;
    if (offscreenTex_ != nullptr && offscreenW_ == w && offscreenH_ == h) return true;
    ReleaseOffscreen();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &offscreenTex_);
    if (FAILED(hr)) return false;
    hr = dev_->CreateRenderTargetView(offscreenTex_, nullptr, &offscreenRtv_);
    if (FAILED(hr)) { ReleaseOffscreen(); return false; }

    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    hr = dev_->CreateTexture2D(&sd, nullptr, &offscreenStaging_);
    if (FAILED(hr)) { ReleaseOffscreen(); return false; }
    offscreenW_ = w;
    offscreenH_ = h;
    return true;
}

// 把绘制单元渲染到离屏 RT 并读回 BGRA8（straight alpha、顶向下、stride = w*4）。
// 渲染本身复用窗口路径的 RenderToTarget → 产物与屏幕画面同源。
bool Device::RenderToTexture(const DrawUnit* units, uint32_t unitCount, float scale,
                              uint32_t w, uint32_t h, std::vector<uint8_t>& outBgra) {
    if (dev_ == nullptr || ctx_ == nullptr) return false;
    if (!EnsureOffscreen(w, h)) return false;
    if (!RenderToTarget(units, unitCount, scale, offscreenRtv_, float(w), float(h), 1.f)) return false;

    // GPU 纹理不能直接 Map：先拷到 staging（USAGE_STAGING + CPU_READ）。
    ctx_->CopyResource(offscreenStaging_, offscreenTex_);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx_->Map(offscreenStaging_, 0, D3D11_MAP_READ, 0, &m))) return false;

    const size_t rowBytes = static_cast<size_t>(w) * 4;
    outBgra.resize(rowBytes * h);
    const uint8_t* src = static_cast<const uint8_t*>(m.pData);
    for (uint32_t y = 0; y < h; ++y) {
        // D3D11 的纹理内存是**顶向下**（视口原点在左上，NDC +1 落在内存第 0 行）
        // → 读回的行序与业务约定一致，直接顺序拷贝即可（自测 probe 已验证）。
        const uint8_t* s = src + static_cast<size_t>(m.RowPitch) * y;
        uint8_t* d = outBgra.data() + rowBytes * y;
        std::memcpy(d, s, rowBytes);
        // 混合是预乘（PS 内完成 straight→预乘）→ 读回是预乘值。
        // alpha = 255 的整行（不透明底图）原样保留；否则反预乘回 straight。
        bool opaque = true;
        for (uint32_t x = 0; x < w; ++x) {
            if (d[x * 4 + 3] != 255) { opaque = false; break; }
        }
        if (opaque) continue;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t* p = d + x * 4;
            const uint32_t a = p[3];
            if (a == 255) continue;
            if (a == 0) { p[0] = p[1] = p[2] = 0; continue; }
            for (int c = 0; c < 3; ++c) {
                const uint32_t v = (static_cast<uint32_t>(p[c]) * 255u + a / 2u) / a;
                p[c] = static_cast<uint8_t>(v > 255u ? 255u : v);
            }
        }
    }
    ctx_->Unmap(offscreenStaging_, 0);
    return true;
}

ID3D11ShaderResourceView* Device::FindGlyphSrv(uint32_t id) {
    for (GlyphPageTex& t : pages_) {
        if (t.id == id) return t.srv;
    }
    return nullptr;
}

bool Device::HasGlyphPage(uint32_t id) const noexcept {
    for (const GlyphPageTex& t : pages_) if (t.id == id) return true;
    return false;
}

bool Device::HasImage(uint32_t id) const noexcept {
    for (const ImageTex& t : images_) if (t.id == id) return true;
    return false;
}

void Device::UploadGlyphPage(uint32_t id, uint32_t w, uint32_t h, const uint8_t* bits) {
    GlyphPageTex* pt = nullptr;
    for (GlyphPageTex& t : pages_) {
        if (t.id == id) { pt = &t; break; }
    }
    if (pt == nullptr) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;   // 字形页：R/G/B = 子像素覆盖率，A = 最大值
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex))) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;
        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(dev_->CreateShaderResourceView(tex, &srvd, &srv))) {
            tex->Release();
            return;
        }
        GlyphPageTex np;
        np.id = id;
        np.tex = tex;
        np.srv = srv;
        pages_.push_back(np);
        pt = &pages_.back();
    }
    const D3D11_BOX box{0, 0, 0, w, h, 1};
    ctx_->UpdateSubresource(pt->tex, 0, &box, bits, w * 4, 0);   // 行跨按 RGBA8 计
}

void Device::ReleaseGlyphPage(uint32_t id) {
    for (auto it = pages_.begin(); it != pages_.end(); ++it) {
        if (it->id == id) {
            if (it->tex != nullptr) it->tex->Release();
            if (it->srv != nullptr) it->srv->Release();
            pages_.erase(it);
            return;
        }
    }
}

void Device::Present() {
    // 全时 Present(0, 0)（ADR-013，2026-11 修订）：不等 vblank 立即提交，主循环不被
    // VSync 阻塞 —— 原来 Present(1, 0) 要等最多 16.7ms，这期间到达的 WM_MOUSEMOVE
    // 只能等下一轮消息循环，拖动/滑块跟手延迟稳定多出一帧。内容经 composition 交换
    // 链交给 DWM 合成，上屏时机由合成节拍决定、不走扫描输出直连，因此不会撕裂。
    if (swap_ != nullptr) swap_->Present(0, 0);
}

// ---------------------------------------------------------------------------
// 图像纹理（BGRA8）
// ---------------------------------------------------------------------------

ID3D11ShaderResourceView* Device::FindImageSrv(uint32_t id) {
    for (ImageTex& t : images_) {
        if (t.id == id) return t.srv;
    }
    return nullptr;
}

void Device::UploadImage(uint32_t id, uint32_t w, uint32_t h, const uint8_t* bgra) {
    ImageTex* pt = nullptr;
    for (ImageTex& t : images_) {
        if (t.id == id) { pt = &t; break; }
    }
    if (pt == nullptr) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;   // 与交换链同格式（非 sRGB）
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex))) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
        srvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MipLevels = 1;
        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(dev_->CreateShaderResourceView(tex, &srvd, &srv))) {
            tex->Release();
            return;
        }
        ImageTex np;
        np.id = id;
        np.tex = tex;
        np.srv = srv;
        images_.push_back(np);
        pt = &images_.back();
    }
    const D3D11_BOX box{0, 0, 0, w, h, 1};
    ctx_->UpdateSubresource(pt->tex, 0, &box, bgra, w * 4, 0);   // 行距 = w*4 字节
}

void Device::ReleaseImage(uint32_t id) {
    for (auto it = images_.begin(); it != images_.end(); ++it) {
        if (it->id == id) {
            if (it->tex != nullptr) it->tex->Release();
            if (it->srv != nullptr) it->srv->Release();
            images_.erase(it);
            return;
        }
    }
}

void Device::PruneStaleResources() {
    // 多窗口：全局图集/仓库回收资源时只通知了触发回收的那个 Device，
    // 其它 Device 仍持有已失效的纹理。每帧渲染前自查一遍，清掉"全局已无、
    // 本设备还有"的残留；Release 找不到 id 是 no-op，故可安全重复调用。
    const auto& atlas = text::Engine::Get().Atlas();
    for (size_t i = 0; i < pages_.size();) {
        if (!atlas.HasPage(pages_[i].id)) {
            ReleaseGlyphPage(pages_[i].id);
        } else {
            ++i;
        }
    }
    TextureStore& store = TextureStore::Instance();
    for (size_t i = 0; i < images_.size();) {
        if (!store.Has(images_[i].id)) {
            ReleaseImage(images_[i].id);
        } else {
            ++i;
        }
    }
}

// ---------------------------------------------------------------------------
// 纹理仓库（进程级单例）：控件登记纹理 → App 层每帧同步到 GPU
// ---------------------------------------------------------------------------

TextureStore& TextureStore::Instance() {
    static TextureStore inst;
    return inst;
}

bool TextureStore::Has(uint32_t id) const noexcept {
    return ids_.find(id) != ids_.end();
}

std::shared_ptr<ImageTexture> TextureStore::Register(uint32_t w, uint32_t h,
                                                     std::vector<uint8_t>&& pixels) {
    return RegisterShared(w, h, std::make_shared<std::vector<uint8_t>>(std::move(pixels)));
}

std::shared_ptr<ImageTexture> TextureStore::RegisterShared(
    uint32_t w, uint32_t h, std::shared_ptr<std::vector<uint8_t>> pixels) {
    if (pixels == nullptr) pixels = std::make_shared<std::vector<uint8_t>>();
    auto tex = std::make_shared<ImageTexture>();
    tex->id = nextId_++;
    tex->width = w;
    tex->height = h;
    tex->pixels = std::move(pixels);
    tex->dirty = true;
    textures_.push_back(tex);
    ids_.insert(tex->id);
    return tex;
}

void TextureStore::Sync(Device& dev) {
    for (auto it = textures_.begin(); it != textures_.end(); ) {
        if (it->use_count() == 1) {
            // 只有仓库还持有 → 控件已释放该纹理：回收 GPU 资源
            dev.ReleaseImage((*it)->id);
            ids_.erase((*it)->id);
            it = textures_.erase(it);
            continue;
        }
        // 与字形页同理：dirty 是进程级共享标志，新 Device（新窗口）首次渲染时
        // 纹理已非 dirty，但本设备尚无这份纹理 → 必须补传。
        if ((*it)->pixels != nullptr &&
            ((*it)->dirty || !dev.HasImage((*it)->id))) {
            dev.UploadImage((*it)->id, (*it)->width, (*it)->height, (*it)->pixels->data());
            (*it)->dirty = false;
        }
        ++it;
    }
}

}  // namespace dui::graphics
