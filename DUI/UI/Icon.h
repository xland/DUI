// ============================================================================
//  DUI/UI/Icon.h — 内置图标（Segoe MDL2 Assets 字体图标包装）
//
//  内置图样映射到 Win10+ 系统自带的 Segoe MDL2 Assets PUA 码位：9 个状态/窗口
//  图样（有矢量回退）+ 一批常用系统图标；也可通过 SetGlyph 直接传任意码位
//  （默认 MDL2，可指定其他系统字体族）。绘制走文本引擎（Shape + Draw），
//  尺寸由 SetFontSize 指定（字号即自然尺寸），颜色走继承的 Prop::Color。
//  字体缺失 / DWrite 不可用时回退到框架自绘矢量 DrawIcon —— 不引入资源依赖。
// ============================================================================

#pragma once

#include "UI/Element.h"

namespace dui {

// 内置图标名称（强类型，编译期校验）
// 前 9 个为状态/窗口图样，字体缺失时有矢量回退；其余为 MDL2 系统图标，仅字体渲染。
enum class IconName : uint8_t {
    None,
    Check, CheckChecked,
    Radio, RadioChecked,
    Minimize, Restore, Maximize, Close,
    Search,
    // ---- MDL2 系统图标（仅字体渲染，无矢量回退）----
    Ringer, Repeat, Sync, Recent, Home,
    Page, Power, Color, Calendar, Paste,
    Copy, Play, Pause, PageLeft, PageRight,
    Save, Delete, Up, Down,
    Add, Remove, Lock, Share, Setting,
    Contact, Unpin, Pinned,
    Microphone, Volume, ChevronLeft, ChevronRight, System,
    Globe, Error, Unlock, CircleBlock, Add2,
    Remove2, Progress, FavoriteStar, FavoriteStarFill, HalfStar,
    Article, QRCode, CompletedSolid, Heart, HeartFill,
    Folder, FolderOpen, Accept, CheckboxFill, CheckboxFillChecked,
};

// 底层矢量绘制（回退路径）：dipBox 为绝对 DIP 矩形，color 通常取自 Prop::Color。
void DrawIcon(graphics::Painter& p, IconName name, const Rect& dipBox,
              Color color, float scale);

class Icon : public Element {
public:
    Icon();
    explicit Icon(IconName name);
    ~Icon() override;   // 释放文本引擎段落缓存

    IconName Name() const noexcept { return name_; }  // 自定义码位时为 None
    wchar_t  Glyph() const noexcept { return glyph_; } // 当前码位（0 = 未设置）

    // 字号（DIP，默认 16）：既是字形大小，也决定自然尺寸；改变会触发重排。
    float FontSize() const noexcept { return fontSize_; }
    Icon& SetFontSize(float size);

    // 选内置图样（强类型名称）。等价于 SetGlyph(对应码位)，并切回 MDL2 字体。
    Icon& SetIcon(IconName name);

    // 直接用系统字体码位，如 SetGlyph(0xE700)。family 传 nullptr 用 MDL2；
    // 传其他已安装字体族名则用该字体 —— 指针只存不拷，须存活到下次 Set*。
    Icon& SetGlyph(wchar_t codepoint, const wchar_t* family = nullptr);

    void OnPaint(graphics::Painter& p, const StyleContext& ctx, float scale) override;

protected:
    // 自然尺寸 = 字号（正方形）；显式 Width/Height 仍可由布局覆盖。
    Vec2 MeasureContent(const StyleContext&, const Vec2&) const override {
        return {fontSize_, fontSize_};
    }

private:
    IconName name_ = IconName::None;
    wchar_t  glyph_ = 0;            // 当前渲染码位（PUA 在 BMP，单个 wchar_t 足够）
    const wchar_t* family_ = nullptr;  // nullptr = Segoe MDL2 Assets
    float    fontSize_ = 16.f;      // 字号 = 自然尺寸
    void*    para_ = nullptr;       // text::Paragraph*（内部头 pimpl）
};

}  // namespace dui
