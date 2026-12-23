// ============================================================================
//  Icon/main.cpp — 内置图标示例
//
//  演示：全部 61 个 dui::IconName 图样（9 个状态/窗口 + 52 个 MDL2 系统图标）、
//        SetFontSize 控制尺寸、Color 继承 + When(State::Hover) 换色、
//        SetIcon 运行时换图样、SetGlyph 直接用码位。
//  图标优先用系统 Segoe MDL2 Assets 字体字形渲染，字体缺失时回退框架自绘矢量。
//
//  构建产物：Build\Icon\Debug|Release\Icon.exe
// ============================================================================

#include <windows.h>

#include <algorithm>
#include <iterator>

#include "DUI/DUI.h"

namespace {

// 全部内置图样：名称即 dui::IconName 成员，前 9 个有矢量回退，其余仅字体渲染。
static const dui::IconName kNames[] = {
    // 状态 / 窗口（有矢量回退）
    dui::IconName::Check,        dui::IconName::CheckChecked,
    dui::IconName::Radio,        dui::IconName::RadioChecked,
    dui::IconName::Minimize,     dui::IconName::Restore,
    dui::IconName::Maximize,     dui::IconName::Close,        dui::IconName::Search,
    // MDL2 系统图标（仅字体渲染）
    dui::IconName::Ringer,       dui::IconName::Repeat,       dui::IconName::Sync,
    dui::IconName::Recent,       dui::IconName::Home,         dui::IconName::Page,
    dui::IconName::Power,        dui::IconName::Color,        dui::IconName::Calendar,
    dui::IconName::Paste,        dui::IconName::Copy,         dui::IconName::Play,
    dui::IconName::Pause,        dui::IconName::PageLeft,     dui::IconName::PageRight,
    dui::IconName::Save,         dui::IconName::Delete,       dui::IconName::Up,
    dui::IconName::Down,         dui::IconName::Add,          dui::IconName::Remove,
    dui::IconName::Lock,         dui::IconName::Share,        dui::IconName::Setting,
    dui::IconName::Contact,      dui::IconName::Unpin,        dui::IconName::Pinned,
    dui::IconName::Microphone,   dui::IconName::Volume,       dui::IconName::ChevronLeft,
    dui::IconName::ChevronRight, dui::IconName::System,       dui::IconName::Globe,
    dui::IconName::Error,        dui::IconName::Unlock,       dui::IconName::CircleBlock,
    dui::IconName::Add2,         dui::IconName::Remove2,      dui::IconName::Progress,
    dui::IconName::FavoriteStar, dui::IconName::FavoriteStarFill, dui::IconName::HalfStar,
    dui::IconName::Article,      dui::IconName::QRCode,       dui::IconName::CompletedSolid,
    dui::IconName::Heart,        dui::IconName::HeartFill,
    dui::IconName::Folder,       dui::IconName::FolderOpen,   dui::IconName::Accept,
    dui::IconName::CheckboxFill, dui::IconName::CheckboxFillChecked,
};
static const wchar_t* kLabels[] = {
    L"Check", L"CheckChecked", L"Radio", L"RadioChecked", L"Minimize",
    L"Restore", L"Maximize", L"Close", L"Search",
    L"Ringer", L"Repeat", L"Sync", L"Recent", L"Home", L"Page", L"Power", L"Color",
    L"Calendar", L"Paste", L"Copy", L"Play", L"Pause", L"PageLeft", L"PageRight",
    L"Save", L"Delete", L"Up", L"Down", L"Add", L"Remove", L"Lock", L"Share",
    L"Setting", L"Contact", L"Unpin", L"Pinned",
    L"Microphone", L"Volume", L"ChevronLeft", L"ChevronRight", L"System",
    L"Globe", L"Error", L"Unlock", L"CircleBlock", L"Add2",
    L"Remove2", L"Progress", L"FavoriteStar", L"FavoriteStarFill", L"HalfStar",
    L"Article", L"QRCode", L"CompletedSolid", L"Heart", L"HeartFill",
    L"Folder", L"FolderOpen", L"Accept",
    L"CheckboxFill", L"CheckboxFillChecked",
};

void NewCaption(dui::Panel* parent, const wchar_t* text) {
    parent->AddChild<dui::Text>(text, dui::Style().FontSize(12.f).Color(0xFF777777));
}

class IconWindow final : public dui::Window {
public:
    IconWindow()
        : dui::Window(dui::WindowOptions{
              .title  = L"Icon · 内置图标（MDL2 字体）",
              .width  = 900.f,
              .height = 1180.f,
          }) {}

protected:
    void OnCreate() override {
        dui::Panel* root = Root();
        root->SetStyle(dui::Style()
            .FlexDirection(dui::FlexDirection::Column)
            .Padding(16.f)
            .Gap(10.f)
            .Background(0xFFF3F3F3)
            .Color(0xFF222222)
            .FontSize(13.f));

        root->AddChild<dui::Text>(L"内置图标（MDL2 字体）", dui::Style()
            .FontSize(18.f).FontWeight(dui::FontWeight::SemiBold));

        // ---- 全部图样一览（一个网格）-----------------------------------------
        NewCaption(root, L"61 个内置图样（字号 22）；名称用强类型 dui::IconName，前 9 个有矢量回退");
        constexpr int kCols = 5;
        for (int start = 0; start < static_cast<int>(std::size(kNames)); start += kCols) {
            dui::Panel* line = root->AddChild<dui::Panel>(dui::Style()
                .FlexDirection(dui::FlexDirection::Row)
                .Gap(8.f));
            const int end = std::min(start + kCols, static_cast<int>(std::size(kNames)));
            for (int i = start; i < end; ++i) {
                dui::Panel* cell = line->AddChild<dui::Panel>(dui::Style()
                    .Width(164.f).Height(42.f)
                    .FlexDirection(dui::FlexDirection::Row)
                    .AlignItems(dui::Align::Center)
                    .Gap(8.f)
                    .Padding(dui::Thickness(4.f, 10.f))
                    .Background(0xFFFFFFFF)
                    .CornerRadius(4.f));
                dui::Icon* icon = cell->AddChild<dui::Icon>(dui::Style().Color(0xFF2563EB));
                icon->SetFontSize(22.f);
                icon->SetIcon(kNames[i]);
                cell->AddChild<dui::Text>(kLabels[i], dui::Style().FontSize(11.f));
            }
        }

        // ---- 字号：SetFontSize 决定尺寸（自然尺寸 = 字号）---------------------
        NewCaption(root, L"字号：SetFontSize() 决定字形与自然盒尺寸（不设字号时默认 16）");
        dui::Panel* sizes = root->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .AlignItems(dui::Align::Center)
            .Gap(20.f)
            .Height(60.f));
        for (float sz : {16.f, 24.f, 32.f, 48.f}) {
            dui::Icon* icon = sizes->AddChild<dui::Icon>(dui::Style().Color(0xFF1F2937));
            icon->SetFontSize(sz);
            icon->SetIcon(dui::IconName::Search);
        }

        // ---- 自定义码位：SetGlyph 直接用 MDL2 码位 -----------------------------
        NewCaption(root, L"自定义码位：SetGlyph(码位) 直接用系统字体图标（默认 MDL2）");
        dui::Panel* glyphRow = root->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .AlignItems(dui::Align::Center)
            .Gap(20.f)
            .Height(60.f));
        for (wchar_t cp : {L'\uE700' /*Menu*/, L'\uE8FB' /*Accept*/, L'\uE711' /*Cancel*/, L'\uE721' /*Search*/}) {
            dui::Icon* icon = glyphRow->AddChild<dui::Icon>(dui::Style().Color(0xFF059669));
            icon->SetFontSize(28.f);
            icon->SetGlyph(cp);
        }

        // ---- 颜色：Color 继承 + hover 变体 ------------------------------------
        NewCaption(root, L"颜色：Color 是继承属性；When(State::Hover) 可直接换色");
        dui::Panel* colorRow = root->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .AlignItems(dui::Align::Center)
            .Gap(16.f)
            .Height(48.f)
            .Color(0xFF374151));
        dui::Icon* hoverIcon = colorRow->AddChild<dui::Icon>(dui::Style()
            .When(dui::State::Hover, dui::Style().Color(0xFFE81123)));
        hoverIcon->SetFontSize(32.f);
        hoverIcon->SetIcon(dui::IconName::Close);
        colorRow->AddChild<dui::Text>(L"悬停左侧图标变红（Color 由父级继承）");

        // ---- 运行时换图样 -----------------------------------------------------
        NewCaption(root, L"运行时：SetIcon 换图样（点击卡片在 check ↔ checkChecked 间切换）");
        dui::Panel* toggle = root->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .AlignItems(dui::Align::Center)
            .Gap(12.f)
            .Height(48.f)
            .Padding(8.f)
            .Background(0xFFFFFFFF)
            .CornerRadius(4.f)
            .Cursor(dui::Cursor::Hand));
        dui::Icon* sw = toggle->AddChild<dui::Icon>(dui::Style().Color(0xFF2563EB));
        sw->SetFontSize(24.f);
        sw->SetIcon(dui::IconName::Check);
        dui::Text* hint = toggle->AddChild<dui::Text>(L"未选中");
        toggle->OnClick([sw, hint](dui::PointerEvent&) {
            const bool checked = sw->Name() == dui::IconName::CheckChecked;
            sw->SetIcon(checked ? dui::IconName::Check : dui::IconName::CheckChecked);
            hint->SetText(checked ? L"未选中" : L"已选中");
        });
    }
};

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    dui::App app;
    IconWindow window;
    return app.Run(window);
}
