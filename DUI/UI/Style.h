// ============================================================================
//  DUI/UI/Style.h — 样式：属性、状态、级联解析与链式构造（合一的 Style）
//  （03-Style / 15-Properties 的运行时形态；解析实现在 UI/StyleResolve.cpp，
//   Style 链式方法实现在 UI/Style.cpp）
//
//  已定案并在此落形的关键契约：
//    · 静态外观（含布局属性）全部在 Style 里；Set(Prop) 只承载运行时动态值
//    · 用一次的样式内联（dui::Style() 链式临时），需要复用的才起名
//    · 状态变体归 Style::When：变体是样式方案的一部分，随方案一起被共享；
//      运行时状态位仍在 Element 上，只决定「当前取哪个变体」
//    · 相同内容的 Style 经 InternStyle 内容寻址（hash-cons）后只存一份
// ============================================================================

#pragma once

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include "Core/Core.h"

namespace dui {

// ---------------------------------------------------------------------------
// 属性与状态（15-Properties 属性主表的运行时形态；M3 引入编译期属性表）
// ---------------------------------------------------------------------------

enum class Prop : uint16_t {
    Unknown = 0,
    // 文本与字体
    Color, FontSize, FontWeight, LineHeight, TextAlign, FontFamily,
    // 文本编辑（TextBox/TextArea）：选区底色 / 光标色
    SelectionColor, CaretColor,
    // 指针形态（鼠标光标；语义同 CSS 的 cursor）
    Cursor,
    // 盒模型
    Padding, Margin, CornerRadius, Opacity, BackgroundColor,
    // 边框（CSS border 子集：实线、等宽；占盒内空间，见 15-Properties §4.3）
    BorderWidth, BorderColor,
    // 尺寸
    Width, Height, MinWidth, MaxWidth,
    // Paint 级变换（不改布局盒；10-Rendering §6.3）：平移 DIP / 旋转度 / 等比倍率
    TranslationX, TranslationY, Rotation, Scale,
    // 布局
    Display, FlexDirection, FlexShrink, FlexGrow, Gap, JustifyContent, AlignItems,
    // 布局（续）
    //   FlexWrap      u = 1 换行 / 0 不换行（仅 Row；同 CSS flex-wrap 的 wrap/nowrap 子集）
    FlexWrap,
    // 滚动条（dui::Scroller 自绘轨道/滑块；宽度 = 纵向条厚，高度 = 横向条厚）
    ScrollbarTrackWidth, ScrollbarTrackHeight,
    ScrollbarTrackBackgroundColor, ScrollbarTrackCornerRadius,
    ScrollbarTrackBorderColor, ScrollbarTrackBorderWidth,
    ScrollbarThumbWidth, ScrollbarThumbHeight,
    ScrollbarThumbBackgroundColor, ScrollbarThumbCornerRadius,
    ScrollbarThumbBorderColor, ScrollbarThumbBorderWidth,
    // 定位（04-Layout §4.3）：追加在表尾，不重排已有属性 ID
    Position, Left, Top, Right, Bottom, ZIndex,
    // Grid（04-Layout §4.2）：轨道列表是变长声明，实体存 Style（见 FindTracks）；
    // 这两个 Prop 只作名义声明 / 失效标志，另四个是标量放置属性。
    GridTemplateColumns, GridTemplateRows, GridRow, GridColumn, GridRowSpan, GridColumnSpan,
    // 阴影（box-shadow 子集；10-Rendering）：f = blur(DIP)，extra[0/1] = offsetX/Y(DIP)，
    // u = 颜色 ARGB（0 = 无阴影）。只投元素边框盒，走 Shape 批 kind=3 的 SDF 衰减带。
    Shadow,
    // 字体样式 / 文本装饰（M5.51；追加在表尾，不重排已有属性 ID）：
    //   Italic        u = 1 斜体 / 0 常规（继承属性，同 CSS font-style 的 normal/italic 子集）
    //   TextDecoration u = dui::TextDecoration 位标志（Underline / LineThrough；不继承，同 CSS）
    Italic, TextDecoration,
    // 布局 / 文本补充（M5.52；追加在表尾，不重排已有属性 ID）：
    //   LetterSpacing f = 字距（DIP；引擎按 em 千分比下发）
    //   AlignSelf     u = dui::Align（Auto = 未设 → 取父 alignItems）
    //   MinHeight / MaxHeight  f = DIP（与 Min/MaxWidth 对称）
    //   RowGap / ColumnGap    f = DIP（行列间距；未设则回落 gap）
    //   FlexBasis     f = DIP（主轴基准尺寸；按元素盒语义，与 Width 一致）
    //   Visible       u = 1 表示可见 / 0 表示隐藏（继承属性；CSS visibility 子集）
    //   Overflow      u = dui::Overflow（Visible / Hidden / Scroll）
    LetterSpacing, AlignSelf, MinHeight, MaxHeight, RowGap, ColumnGap, FlexBasis,
    Visible, Overflow,
    // 词距（M5.55；追加在表尾，不重排已有属性 ID）：
    //   WordSpacing f = 词距（DIP；引擎按 em 千分比下发给空格字符区间）
    WordSpacing,
    // 文本溢出表现（M5.56；追加在表尾）：
    //   TextOverflow u = dui::TextOverflow（Clip / Ellipsis；继承属性，同 CSS）
    TextOverflow,
    // 边框线型（M5.57；追加在表尾）：
    //   BorderStyle u = dui::BorderStyle（Solid / Dashed / Dotted；非继承）
    BorderStyle,
    // 窗口拖动区（M5.61；追加在表尾，不重排已有属性 ID）：
    //   AppRegion u = dui::AppRegion（None / Drag / NoDrag；**继承属性**）
    AppRegion,
    // 文本选择（M5.63；追加在表尾）：
    //   UserSelect u = 0/1（**非继承**；同 CSS user-select，默认 none = 不可选）
    UserSelect,
    // 线性渐变背景（追加在表尾，不重排已有属性 ID）：
    //   BackgroundGradient 只作名义声明 / 失效标志（Paint 类）；实体是变长 stops，
    //   存 Style 内（见 FindGradient）。与 BackgroundColor 互斥，后设者胜。
    BackgroundGradient,
    // 百分比尺寸（追加在表尾，不重排已有属性 ID）：
    //   f = 百分数（0..100，与 dui::Percent 的 Grid 轨道同口径）。
    //   与同名 DIP 属性互斥（Width/WidthPercent 等），同一样式层后设者胜；
    //   跨派生 / 覆盖层按级联就近者胜。语义都是元素盒尺寸（同 Width/Height）。
    WidthPercent, HeightPercent, MinWidthPercent, MaxWidthPercent,
    MinHeightPercent, MaxHeightPercent, FlexBasisPercent,
    // 宽高比（追加在表尾）：f = 宽/高（显式 > 0）；u = 1 表示自动（取元素自身比例，
    // 目前仅 Image/Gif 有原始像素比例）。只设一个维度时用它推导另一个，两个都设则不介入。
    AspectRatio,
    // 多行分布 / 百分比定位 / 百分比内外边距（追加在表尾，不重排已有属性 ID）：
    //   AlignContent u = dui::Justify（作用于换行 Flex 的行 / Grid 的行）；
    //   LeftPercent 等 f = 百分数（0..100，基准为包含块）；
    //   PaddingPercent / MarginPercent f/extra = 四边百分数（左/上/右/下）。
    AlignContent,
    LeftPercent, TopPercent, RightPercent, BottomPercent,
    PaddingPercent, MarginPercent,
    // 文本软换行（追加在表尾，不重排已有属性 ID）：
    //   NoWrap u = 1 禁软换行 / 0 按可用宽折行（非继承；CSS white-space:nowrap 子集）。
    //   仅多行编辑（TextArea）有意义：显式 \n 两种模式都照常分行；设 1 后行不再被
    //   可用宽折断，编辑框随最长行长宽 —— 与"不写 Width 的 autoSize 多行编辑框 +
    //   提交态按同一文本自行渲染"的所见即所得配套。单行 TextBox 本就不折行。
    NoWrap,
};

// 状态位（03-Style §6.2 已定全集）；disabled/selected 等写入方见文档
enum class State : uint32_t {
    Hover     = 1u << 0,
    Pressed   = 1u << 1,
    Focused   = 1u << 2,
    Disabled  = 1u << 3,
    Selected  = 1u << 4,
    ReadOnly  = 1u << 5,
    Invalid   = 1u << 6,
    Open      = 1u << 7,
};

enum class Display : uint8_t { Flex, Grid, None };

// Grid 轨道（04-Layout §4.2）：结构化定义，不做 CSS 字符串解析。
// value 语义：Fixed = DIP，Flex = 份数，Percent = 百分数（0..100），Auto 忽略。
enum class GridTrackKind : uint8_t { Fixed, Flex, Auto, Percent };
struct GridTrack {
    GridTrackKind kind  = GridTrackKind::Auto;
    float         value = 0.f;
};
inline GridTrack Fixed(float dip)        { return {GridTrackKind::Fixed, dip}; }
inline GridTrack Flex(float shares)      { return {GridTrackKind::Flex, shares}; }
inline GridTrack Percent(float percent)  { return {GridTrackKind::Percent, percent}; }
inline constexpr GridTrack Auto{GridTrackKind::Auto, 0.f};

// 线性渐变（CSS linear-gradient 语义；变长声明，实体存 Style）
//   angleDeg = CSS 角度：0° 向上、90° 向右、180° 向下、270° 向左（顺时针）。
//   stops    = 色标，offset ∈ [0,1]，按 CSS 规则线性插值；同一 offset 两色 = 硬边。
//   spread   = Pad（端点色延伸，CSS linear-gradient 默认）/ Reflect（镜像，DUI 扩展）/
//              Repeat（同向重复，CSS repeating-linear-gradient）。
struct GradientStop {
    float offset = 0.f;   // 0..1
    Color color  = 0;     // 0xAARRGGBB
};
inline GradientStop Stop(float offset, Color c) noexcept { return {offset, c}; }
enum class GradientSpread : uint8_t { Pad, Reflect, Repeat };
struct LinearGradient {
    float angleDeg = 180.f;                     // CSS 角度，默认 180° = 从上到下
    std::vector<GradientStop> stops;
    GradientSpread spread = GradientSpread::Pad;
};

enum class FlexDirection : uint8_t { Row, Column };
enum class Position : uint8_t { Static, Relative, Absolute, Fixed };   // 04-Layout §4.3
enum class Justify : uint8_t { Start, Center, End, SpaceBetween, SpaceAround, SpaceEvenly };  // 主轴对齐（04-Layout §4.1）
// 交叉轴对齐：Stretch 拉满 / Start / Center / End（贴末端）/ Baseline（首行基线对齐）
enum class Align : uint8_t { Stretch, Start, Center, End, Baseline };
// 溢出处理（CSS overflow 子集）：Visible 不裁剪 / Hidden 裁剪到 padding box（边框内缘）/
// Scroll 裁剪但不显示滚动条（框架的滚动用 Scroller 控件实现）
enum class Overflow : uint8_t { Visible, Hidden, Scroll };
enum class FontWeight : uint8_t { Normal, Medium, SemiBold, Bold };
// CSS text-decoration 子集（位标志，可组合）：下划线 / 删除线。
// 无 overline —— DWrite 的 text layout 没有该装饰，引擎也不画。
enum class TextDecoration : uint8_t {
    None        = 0,
    Underline   = 1 << 0,
    LineThrough = 1 << 1,
};
inline constexpr TextDecoration operator|(TextDecoration a, TextDecoration b) noexcept {
    return static_cast<TextDecoration>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
// 位标志判定：装饰值以 uint32 存进样式槽
inline constexpr bool HasDecoration(uint32_t bits, TextDecoration d) noexcept {
    return (bits & static_cast<uint32_t>(d)) != 0u;
}
// dui::FontWeight（枚举序号 0-3）→ DWRITE_FONT_WEIGHT（100-1000）。
// 传给文本引擎的字重一律先过此函数：直接把 1/2/3 塞给 DWrite 属非法值，
// 就近匹配会选中家族里最细的 Light/Thin 面 → 文字全局偏细偏灰。
inline uint32_t DWriteWeight(uint32_t fontWeight) {
    switch (fontWeight) {
    case 1:  return 500;   // Medium
    case 2:  return 600;   // SemiBold
    case 3:  return 700;   // Bold
    default: return 400;   // Normal / 未设置
    }
}
// 文本在内容盒内的水平对齐（15-Properties §4.1）；继承属性，默认 Start
enum class TextAlign : uint8_t { Start, Center, End };
// 边框线型（CSS border-style 子集；非继承）：
// Solid = 实线；Dashed = 虚线；Dotted = 点线
enum class BorderStyle : uint8_t { Solid, Dashed, Dotted };
// 窗口拖动区（app-region；12-Windowing §6.2；**继承属性**）：
//   None   = 未设置（默认）：不参与拖动
//   Drag   = 该元素区域可拖动窗口（等价 HTCAPTION，拖动由系统接管）
//   NoDrag = 该元素区域不参与拖动，对**子树**生效（挖掉父级的 Drag，恢复交互）
// 语义：父设 Drag → 子元素默认继承（点标题文字也能拖窗）；子元素显式设 NoDrag
// 才恢复交互 —— 与 Electron 的 -webkit-app-region 同语义。
enum class AppRegion : uint8_t { None, Drag, NoDrag };
// 文本溢出表现（CSS text-overflow 子集；继承属性，同 CSS）
enum class TextOverflow : uint8_t { Clip, Ellipsis };
enum class Easing : uint8_t { Linear, EaseIn, EaseOut, EaseInOut };   // AnimConfig::easing（05-Animation §4）

// 鼠标光标形态（语义同 CSS 的 cursor；仅系统内置形态）
enum class Cursor : uint8_t {
    Arrow, IBeam, Hand, Wait, Crosshair, Move, SizeAll, SizeWE, SizeNS,
    SizeNWSE, SizeNESW, NotAllowed, Help,
};

// 样式值：prop + 主值（f/u）+ Thickness 扩展槽。
// 注：15-Properties §2 原案 StyleValue 为 8B 定长；M3 为内嵌四边 Thickness
// 扩到 20B（换 12B 变长 Decl 形态列为后续优化，03-Style §8）。
struct StyleValue {
    Prop     prop = Prop::Unknown;
    float    f = 0.f;        // 数值类主值；Thickness 的 left
    uint32_t u = 0;          // 枚举 / 颜色
    float    extra[3] = {};  // Thickness 的 top / right / bottom
    const wchar_t* family = nullptr;   // FontFamily：零拷贝共享，生命周期由调用方保证（建议字面量）
};

inline Thickness ValueAsThickness(const StyleValue& v) noexcept {
    return {v.f, v.extra[0], v.extra[1], v.extra[2]};
}

// 四边厚度类属性：f = left，extra = top/right/bottom。运行时 Set 传标量时
// 按四边同值展开，与 Style::Padding(float) / Margin(float) 一致。
inline bool IsThicknessProp(Prop p) noexcept {
    return p == Prop::Padding || p == Prop::PaddingPercent ||
           p == Prop::Margin  || p == Prop::MarginPercent ||
           p == Prop::BorderWidth;
}

// 四角圆角类属性：f = 左上，extra = 右上/右下/左下（CSS border-radius 顺序）。
// 运行时 Set 传标量时按四角同值展开。
inline bool IsCornerRadiusProp(Prop p) noexcept {
    return p == Prop::CornerRadius;
}

inline CornerRadii ValueAsCornerRadii(const StyleValue& v) noexcept {
    return {v.f, v.extra[0], v.extra[1], v.extra[2]};
}

// ---------------------------------------------------------------------------
// Style：一份样式声明集，既是构建产物也是构建器——链式方法返回 *this，
// `dui::Style().Gap(20.f)` 的临时可直接传给 SetStyle / AddChild（按值拷贝持有）。
// 也可起名 / 派生（Derive 会保活基样式，可被多元素共享，见 03-Style §2）。
// ---------------------------------------------------------------------------
class Element;

class Style {
public:
    Style() = default;
    explicit Style(const char* name) noexcept { name_ = name; }   // 具名：注册表键 / 调试标识

    // 派生：只存与基样式的差异（解析沿 parent_ 链回溯）。不用构造函数表达——
    // Style(const Style&) 必须留给拷贝构造。
    // 基样式经全局表 Intern 后以 shared_ptr 共享持有：不要求静态期存活，
    // 相同内容的基命中同一实例，派生样式随之继续 hash-cons 合并。
    static Style Derive(const Style& base);

    // 沿派生链由近及远查找（03-Style §5 第 4 层）；找不到返回 nullptr
    const StyleValue* Find(Prop p) const;
    // 互斥属性对查找：同一层取声明顺序靠后的一条，跨派生链取最近层。
    // 供尺寸 DIP / 百分比成对属性（Width/WidthPercent 等）共用。
    const StyleValue* FindEither(Prop a, Prop b) const;

    // 状态变体：给样式方案定义「某状态下覆盖哪些声明」。变体本身也支持派生，
    // 解析沿其 parent_ 链回溯。同名状态后设覆盖先设。Style 保持值语义。
    Style& When(State s, const Style& variant);
    const Style* StateVariant(State s) const noexcept;
    // 某状态变体涉及的 Prop 失效标志并集（含变体派生链），供 SetState 标脏
    uint32_t VariantFlags(State s) const noexcept;

    const Style* Parent() const noexcept { return parent_.get(); }
    const char*  Name()   const noexcept { return name_; }

    // 内容寻址（hash-cons）：相同内容的 Style 共享同一份不可变实例。
    // 哈希/相等覆盖 decls、变体、网格轨道、渐变、派生链与字体族指针。
    size_t ContentHash() const noexcept;
    bool ContentEquals(const Style& o) const noexcept;

    // 遍历外读生效值（15-Properties §5.2；含级联第 1 层动画值）
    static Color Resolve(const Element* element, Prop p);

    // ------------------------------------------------------------------
    // 链式构造（参数类型写全限定 dui::Xxx —— 方法名与枚举名同名，
    // 类作用域内会被成员名遮蔽）
    // ------------------------------------------------------------------

    // 布局（静态外观的一部分，与视觉属性同层）
    Style& Display(dui::Display v);
    Style& FlexDirection(dui::FlexDirection v);
    // 尺寸：DIP 与百分比互斥，同一层后设者胜（跨层按级联就近者胜）。
    // 百分比 0..100，基准是父内容盒；Width/Height 系列是元素盒尺寸。
    Style& Width(float dip);
    Style& Height(float dip);
    Style& WidthPercent(float percent);
    Style& HeightPercent(float percent);
    // Paint 级变换（不改布局盒；度 / 倍率 / DIP）
    Style& TranslationX(float dip);
    Style& TranslationY(float dip);
    Style& Rotation(float deg);
    Style& Scale(float v);
    Style& MinWidth(float dip);
    Style& MaxWidth(float dip);
    Style& MinWidthPercent(float percent);
    Style& MaxWidthPercent(float percent);
    Style& MinHeight(float dip);
    Style& MaxHeight(float dip);
    Style& MinHeightPercent(float percent);
    Style& MaxHeightPercent(float percent);
    Style& FlexGrow(float v);
    Style& FlexShrink(float v);
    Style& FlexBasis(float dip);                    // 主轴基准尺寸（元素盒语义，同 Width）
    Style& FlexBasisPercent(float percent);         // 主轴基准：父内容盒的百分比
    // 宽高比（宽/高）：显式值固定比例；无参数则尽量用元素自身比例（Image/Gif 原始像素）
    Style& AspectRatio(float wOverH);   // 16:9 → 16.f / 9.f
    Style& AspectRatio();               // 自动比例：有原始比例才生效
    Style& JustifyContent(dui::Justify v);       // 主轴：剩余空间分配
    Style& AlignItems(dui::Align v);             // 交叉轴：子项对齐
    Style& AlignSelf(dui::Align v);              // 交叉轴：单项覆盖（Auto = 未设）
    Style& FlexWrap(bool on);                    // 主轴放不下时断行（仅 Row；true = 换行）
    Style& AlignContent(dui::Justify v);        // 多行/多行轨道在交叉轴的分布（默认 Start）
    // Grid（04-Layout §4.2）：轨道列表是变长声明，实体存本对象内，
    // FindTracks 沿派生链由近及远找第一个非空定义。
    Style& GridTemplateColumns(std::initializer_list<GridTrack> tracks);
    Style& GridTemplateRows(std::initializer_list<GridTrack> tracks);
    const std::vector<GridTrack>* FindTracks(Prop p) const noexcept;
    // 定位（04-Layout §4.3）：Left/Top/Right/Bottom 单位 DIP 或百分比（相对包含块），
    // 未设的一边 = Auto；DIP 与百分比成对互斥，后设者胜。
    Style& Position(dui::Position v);
    Style& Left(float dip);
    Style& Top(float dip);
    Style& Right(float dip);
    Style& Bottom(float dip);
    Style& LeftPercent(float percent);
    Style& TopPercent(float percent);
    Style& RightPercent(float percent);
    Style& BottomPercent(float percent);
    // zIndex：同一 CB 内的 Absolute 按值升序绘制（同值按树序）；默认 0
    Style& ZIndex(int32_t v);

    // 视觉与文本
    Style& Background(dui::Color c);   // 纯色背景（与 Background(LinearGradient) 互斥，后设者胜）
    // 线性渐变背景（CSS linear-gradient 语义；变长声明，沿派生链由近及远查找）。
    // 设置渐变会清掉纯色背景声明，反之亦然 —— 二者是同一背景的两种形态。
    Style& Background(const dui::LinearGradient& g);
    const dui::LinearGradient* FindGradient() const noexcept;
    Style& Color(dui::Color c);
    Style& FontSize(float dip);
    Style& FontWeight(dui::FontWeight v);
    Style& Italic(bool on);                      // 斜体（继承属性；同 CSS font-style 的 normal/italic 子集）
    Style& TextDecoration(dui::TextDecoration v);   // 下划线 / 删除线（位标志，可组合）
    Style& FontFamily(const wchar_t* name);      // 系统已安装字体族；指针需存活到样式使用期
    Style& LineHeight(float multiple);
    Style& LetterSpacing(float dip);              // 字距（DIP；同 CSS letter-spacing）
    Style& WordSpacing(float dip);                // 词距（DIP；同 CSS word-spacing，只加宽词间空格）
    Style& TextAlign(dui::TextAlign v);          // 内容盒内水平对齐（继承属性）
    Style& TextOverflow(dui::TextOverflow v);    // 文本溢出表现（继承属性；Ellipsis = 末尾省略号）
    Style& Opacity(float v);                     // 0..1
    // 可见性（**继承属性**；CSS `visibility` 子集）：false = 占位但不画、不命中
    // （注意与 `Display::None` 区分：那个是彻底不参与布局）
    Style& Visible(bool on);
    // 溢出：Hidden 裁剪到元素盒（padding box）；Scroll 裁剪但不画滚动条（滚动用 Scroller 控件）
    Style& Overflow(dui::Overflow v);
    // 窗口拖动区（app-region；继承属性）：该元素区域可拖动窗口（拖动由系统接管）。
    // 子元素设 NoDrag 可挖洞（恢复交互，如标题栏里的按钮）。
    // 仅对无边框窗口有意义（12-Windowing §6.2）。
    Style& AppRegion(dui::AppRegion v);
    // 文本编辑（TextBox/TextArea）
    Style& SelectionColor(dui::Color c);        // 选区底色（默认半透明蓝）
    Style& CaretColor(dui::Color c);            // 光标色（默认取文本色）
    // 文本选择（CSS user-select 子集；M5.63）：true = 允许用户拖选本元素文本并复制；
    // 默认 false（不允许选择）。仅 dui::Text 有效（非继承）。
    Style& UserSelect(bool on);
    // 文本不软换行（CSS white-space:nowrap 子集；非继承）：显式 \n 照常分行，
    // 行不再按可用宽折断。仅多行编辑（TextArea）有意义 —— 配合"不写 Width 的
    // 自动尺寸"，编辑框随最长行长宽；单行 TextBox 本就不折行，此属性无效果。
    Style& NoWrap(bool on);
    // 指针形态（鼠标光标；语义同 CSS 的 cursor）
    // 生效范围 = 指针位于该元素上时；命中链就近者胜（未指定则沿链取父级的，
    // 与 CSS 的 cursor 继承同效）。不需要 hover 变体：指针不在元素上时，
    // 任何光标形态都不可见。
    Style& Cursor(dui::Cursor v);
    Style& Padding(const Thickness& t);
    Style& Padding(float all);                   // 四边同值
    Style& Margin(const Thickness& t);           // 外边距：占位但不属于元素盒（04-Layout §3）
    Style& Margin(float all);                    // 四边同值
    // 百分比内外边距（0..100）：左右按父内容盒宽、上下按父内容盒高解析；
    // 与 DIP 形态互斥，后设者胜。Thickness 口径同上（左/上/右/下）。
    Style& PaddingPercent(const Thickness& t);
    Style& PaddingPercent(float all);
    Style& MarginPercent(const Thickness& t);
    Style& MarginPercent(float all);
    Style& Gap(float dip);
    // 行列间距（未设则各自回落 Gap）：Flex 换行时 columnGap = 项间距、
    // rowGap = 行间距；Grid 里分别为列 / 行间距
    Style& RowGap(float dip);
    Style& ColumnGap(float dip);
    // 圆角半径：四角独立（CSS border-radius 顺序：左上 / 右上 / 右下 / 左下）。
    // 标量重载 = 四角同值。绘制侧逐角求 SDF（Graphics 层），相邻角之和超出边长
    // 时按 CSS 规则同比例缩小（见 15-Properties §4.1）。
    Style& CornerRadius(float dip);
    Style& CornerRadius(const CornerRadii& r);
    // 边框（CSS border 子集）：实线/虚线、等宽或分边；占盒内空间，内容区在其内缘之后。
    // 圆角随元素 CornerRadius（内缘半径 = 元素半径 − 边框宽）；分边时圆角不生效。
    Style& BorderWidth(float dip);              // 四边同宽
    Style& BorderWidth(const Thickness& t);     // 分边（左 / 上 / 右 / 下，同 Thickness 口径）
    Style& BorderColor(dui::Color c);
    Style& BorderStyle(dui::BorderStyle v);     // 实线 / 虚线 / 点线（非继承）
    // 阴影（box-shadow 子集）：blur = 模糊半径 DIP，color 含 alpha（0 = 无阴影），
    // offsetX/Y = 偏移 DIP。只投元素边框盒（圆角矩形），SDF 衰减带近似高斯；
    // 不支持 inset / spread / 多阴影，也不随元素 Opacity 变化。
    Style& Shadow(float blurDip, dui::Color color, float offsetXDip = 0.f, float offsetYDip = 0.f);

    // 滚动条轨道 / 滑块（dui::Scroller 自绘部分）
    // 宽度 = 纵向条厚度，高度 = 横向条厚度；默认厚 8 DIP、直角、无边框；
    // 轨道贴视口边缘（纵向占最右、横向占最下，不留内缩间隙）
    // 滑块默认色 0x30000000（约 19% 黑）、轨道 0x14000000（约 8% 黑）；
    // 指针悬停在滑块上时由 Scroller 加深（alpha ×1.6）
    Style& TrackWidth(float dip);
    Style& TrackHeight(float dip);
    Style& TrackBackground(dui::Color c);
    Style& TrackCornerRadius(float dip);
    Style& TrackBorderColor(dui::Color c);
    Style& TrackBorderWidth(float dip);
    Style& ThumbWidth(float dip);
    Style& ThumbHeight(float dip);
    Style& ThumbBackground(dui::Color c);
    Style& ThumbCornerRadius(float dip);
    Style& ThumbBorderColor(dui::Color c);
    Style& ThumbBorderWidth(float dip);

private:
    friend class Element;
    friend class StyleInterner;   // hash-cons 需要读全字段做相等比较

    StyleValue& Ensure(Prop p);
    Style& SetU(Prop p, uint32_t u);
    Style& SetF(Prop p, float f);
    void Drop(Prop p);   // 撤掉本层声明（互斥属性对用：后设者胜）

    std::vector<StyleValue>               decls_;
    std::vector<GridTrack>                gridCols_;   // 04-Layout §4.2：变长轨道，随 Style 值拷贝
    std::vector<GridTrack>                gridRows_;
    LinearGradient                        gradient_;   // 线性渐变背景（变长声明，随 Style 值拷贝）
    bool                                  hasGradient_ = false;
    std::vector<std::pair<State, Style>>  variants_;   // 状态变体（差异集），随 Style 值拷贝
    std::shared_ptr<const Style> parent_;  // 派生基，经 Intern 共享持有（自动保活）
    const char*  name_ = nullptr;         // 注册表键 / 调试标识；匿名样式为 nullptr
};

// 内容寻址共享表：相同内容的 Style 只存一份，返回 shared_ptr 自动管理生命周期。
// 归属 Window（UI 单线程，无锁）；表内持 weak_ptr，最后一个使用者释放后自动回收。
class StyleInterner {
public:
    // 命中已有实例则复用；否则冻结一份副本入表。哈希冲突按内容相等确认。
    std::shared_ptr<const Style> Intern(const Style& s);

private:
    struct Entry { size_t hash; std::weak_ptr<const Style> style; };
    std::vector<Entry> entries_;   // UI 单线程线性表：样式种类是编译期常量级，线性查找足够
};

// 全局共享表（函数内静态，UI 单线程无锁）。样式是内容寻址资源，跨窗口共享更省。
// 表内只持 weak_ptr：最后一个使用者释放后实例自动销毁，下次 Intern 会重建。
StyleInterner& SharedStyleInterner() noexcept;

// ---------------------------------------------------------------------------
// 级联解析与失效（实现在 UI/StyleResolve.cpp；03-Style §5 / 15-Properties §5）
// ---------------------------------------------------------------------------

// Grid 轨道列表（04-Layout §4.2）：TrackList 是变长声明，不走 StyleValue；
// 沿 Style 派生链找第一个非空定义（不可动画、无状态变体、无本地覆盖）。
const std::vector<GridTrack>* GridTracksOf(const Element* e, Prop p);

// 线性渐变背景（变长声明）：走与 TryResolveElement 相同的层序
// （状态变体 → 本地覆盖 → Style 派生链），支持 When(Hover, Background(gradient))。
// 不可动画。返回 nullptr = 无渐变（绘制用纯色 BackgroundColor）。
const LinearGradient* ResolveGradient(const Element* e);

// 遍历期继承态（15-Properties §5.1）：布局/绘制自上而下遍历时随递归下传
struct StyleContext {
    Color    color      = 0xFF000000;
    float    fontSize   = 14.f;
    float    lineHeight = 1.2f;
    float    letterSpacing = 0.f;     // 继承的字距（DIP）
    float    wordSpacing = 0.f;       // 继承的词距（DIP；加宽词间空格）
    uint32_t fontWeight = 0;
    bool    italic = false;           // 继承的斜体（默认常规）
    uint32_t textAlign = 0;            // 继承的 dui::TextAlign（默认 Start）
    uint32_t textOverflow = 0;         // 继承的 dui::TextOverflow（默认 Clip）
    bool    visible = true;            // 继承的可见性（默认可见；false = 占位但不画）
    const wchar_t* family = nullptr;   // 继承字体族；nullptr = 引擎默认（微软雅黑）
    float    scale = 1.f;   // 遍历期 DPI 缩放（图像类控件据此把像素尺寸换算为 DIP）
    // 百分比尺寸的基准（父内容盒，DIP）：Measure/Arrange 逐层下传。
    // 不用传入的 avail 是因为 Scroller 主轴会以 1e6 测量内容；百分比应对准视口。
    Vec2     percentBasis{};

    // 进入元素 e 时计算子级继承态（继承属性：自身链命中则用，否则透传父值）
    StyleContext Child(const Element* e) const;
};

// 失效标志（15-Properties §3；M3 将 Text 并入 Layout）
enum PropFlags : uint32_t {
    kFlagNone   = 0,
    kFlagLayout = 1u << 0,
    kFlagPaint  = 1u << 1,
    kFlagText   = 1u << 2,
};

// 尺寸：DIP / 百分比互斥解析（层 1..4，与 TryResolveElement 同层序）。
// kind = None 表示未设置；DIP 的 value 是 DIP，Percent 的 value 是 0..100。
enum class SizeKind : uint8_t { None, Dip, Percent };
struct SizeSpec {
    SizeKind kind  = SizeKind::None;
    float    value = 0.f;
};
// 互斥属性对（DIP / 百分比等）：返回级联胜出的一条完整 StyleValue
// （prop = Unknown 表示没设置）。尺寸 / 定位 / 四边厚度共用同一套层序。
StyleValue ResolveSizeValue(const Element* e, Prop dipProp, Prop percentProp);
SizeSpec ResolveSizeSpec(const Element* e, Prop dipProp, Prop percentProp);

// 层 1..4（动画值 → 状态变体 → 本地覆盖 → Style 派生链）
bool TryResolveElement(const Element* e, Prop p, StyleValue& out);
// 层 1..5（TryResolveElement + 继承属性的父计算值）
bool TryResolve(const Element* e, Prop p, const StyleContext& ctx, StyleValue& out);
// 遍历内完整解析（层 2..7，含内建默认）
StyleValue ResolveProperty(const Element* e, Prop p, const StyleContext& ctx);
// 遍历外完整解析（继承属性向上找最近设置者，15-Properties §5.2）
StyleValue ResolveProperty(const Element* e, Prop p);
StyleValue BuiltinDefault(Prop p);
uint32_t PropFlagsOf(Prop p);
// 脱离文档流（04-Layout §4.3）：布局 / 绘制 / 命中三处共用同一判断
bool IsOutOfFlow(const Element* e);
bool IsFixed(const Element* e);
// 布局期统计的 Fixed 元素数：命中测试据此短路窗口级 Fixed 预扫（零额外遍历）
void ResetFixedCount() noexcept;
void NoteFixed() noexcept;
uint32_t FixedCount() noexcept;
// 最近定位祖先（04-Layout §4.3）：沿 Parent 链找第一个 position != Static 的祖先，
// 找不到时退回根（初始包含块 = 窗口客户区）。
const Element* ContainingBlockOf(const Element* e);
// 布局期把每个 Absolute 登记到它的包含块名下，绘制 / 命中在包含块处统一消费。
void ResetAbsoluteAnchors() noexcept;
void NoteAbsoluteAnchor(const Element* cb, Element* e);
uint32_t AbsoluteCount() noexcept;
// zIndex（04-Layout §4.3）：只对 Absolute 生效，Fixed 恒为 0。
int32_t ZIndexOf(const Element* e);
// e 处应绘制的脱离流项按 zIndex 升序、同值按树序（稳定排序）返回。启用锚点后
// 数据源为"归属 e 的 Absolute（可跨中间容器）+ e 的直接 Fixed 子项"；缓冲按递归
// 深度分层跨帧复用，热路径零分配；depth 由遍历方逐层下传。
const std::vector<Element*>& ZOrderedOutOfFlow(const Element* e, uint32_t depth);
// 布局期统计是否存在非默认 zIndex 的 Absolute：为 0 时绘制/命中完全不进排序路径
void ResetZIndexCount() noexcept;
void NoteZIndex() noexcept;
uint32_t ZIndexCount() noexcept;
// 是否要走有序脱离流列表：树里有 Absolute（需按包含块提升）或用了 zIndex。
bool UseOrderedOutOfFlow() noexcept;

// 元素自身 Paint 级变换（布局绝对 DIP 空间的仿射矩阵，含级联层 1 动画值）。
// App/Frame.cpp 收集与 UI/Event.cpp 命中测试逆变换共用；实现在 UI/StyleResolve.cpp。
Transform2D ElementTransform(const Element* e) noexcept;

}  // namespace dui
