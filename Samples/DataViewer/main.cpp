// ============================================================================
//  DataViewer/main.cpp — 用现有元素模拟表格（固定表头 + 冻结首列/尾列）
//
//  四个 Scroller 组成 3×2 网格：表头只横滚、左右冻结列只纵滚、中间数据区双向滚。
//  Scroller::OnScrollChanged 负责把四个偏移量联动起来；滚动条只在数据区显示。
//
//  构建产物（Build 布局，DUI.slnx 根目录相对）：
//    中间产物  Build\Temp\DataViewer\Debug|Release\
//    最终产物  Build\DataViewer\Debug|Release\DataViewer.exe
// ============================================================================

#include <windows.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "DUI/DUI.h"

namespace {

constexpr int   kRowCount = 300;
constexpr int   kColCount = 12;
constexpr float kIndexWidth = 64.f;
constexpr float kOpsWidth   = 96.f;
constexpr float kBarThick   = 8.f;
constexpr float kOpsColWidth = kOpsWidth + kBarThick;   // 末列右侧预留纵向滚动条
constexpr float kColWidth   = 140.f;
constexpr float kRowHeight  = 36.f;
constexpr float kHeadHeight = 40.f;
constexpr float kDataWidth  = kColWidth * kColCount;

constexpr dui::Color kInk        = 0xFF1F2937;
constexpr dui::Color kMuted      = 0xFF6B7280;
constexpr dui::Color kGrid       = 0xFFE5E7EB;
constexpr dui::Color kHeadBg     = 0xFFF3F4F6;
constexpr dui::Color kRowEven    = 0xFFFFFFFF;
constexpr dui::Color kRowOdd     = 0xFFF9FAFB;
constexpr dui::Color kDeleteBg   = 0xFFDC2626;
constexpr dui::Color kDeleteHover = 0xFFB91C1C;
constexpr dui::Color kTableBorder = 0xFF2563EB;

const dui::Style kDeleteHoverStyle = dui::Style().Background(kDeleteHover);

struct Row {
    int                       no = 0;
    std::vector<std::wstring> cells;
};

dui::Style NoScrollBars() {
    return dui::Style()
        .TrackWidth(0.f).ThumbWidth(0.f)
        .TrackHeight(0.f).ThumbHeight(0.f);
}

dui::Style GridCell(float width, float height, dui::Color bg) {
    return dui::Style()
        .Width(width).Height(height)
        .FlexShrink(0.f)
        .JustifyContent(dui::Justify::Center)
        .AlignItems(dui::Align::Center)
        .Background(bg)
        .BorderColor(kGrid)
        .BorderWidth(dui::Thickness(0.f, 0.f, 1.f, 1.f));
}

const dui::Style kCellText = dui::Style()
    .FontSize(13.f).Color(kInk).FlexShrink(0.f);

const dui::Style kHeadText = dui::Style()
    .FontSize(13.f).Color(kInk).FontWeight(dui::FontWeight::SemiBold).FlexShrink(0.f);

const dui::Style kDeleteButton = dui::Style()
    .Width(72.f).Height(24.f).FlexShrink(0.f)
    .FontSize(12.f).Color(0xFFFFFFFF)
    .Background(kDeleteBg).CornerRadius(4.f)
    .TextAlign(dui::TextAlign::Center)
    .JustifyContent(dui::Justify::Center).AlignItems(dui::Align::Center)
    .Cursor(dui::Cursor::Hand)
    .When(dui::State::Hover, kDeleteHoverStyle);

void ClearChildren(dui::Panel* panel) {
    while (!panel->Children().empty()) {
        panel->RemoveChild(panel->Children().back());
    }
}

void AddTextCell(dui::Panel* parent, const std::wstring& text,
                 float width, float height, dui::Color bg, const dui::Style& textStyle) {
    dui::Panel* cell = parent->AddChild<dui::Panel>(GridCell(width, height, bg));
    cell->AddChild<dui::Text>(text.c_str(), textStyle);
}

class DataViewerWindow final : public dui::Window {
public:
    DataViewerWindow()
        : dui::Window(dui::WindowOptions{
              .title  = L"DataViewer",
              .width  = 1000.f,
              .height = 700.f,
          }) {}

protected:
    void OnCreate() override {
        dui::Panel* root = Root();
        root->SetStyle(dui::Style()
            .FlexDirection(dui::FlexDirection::Column)
            .Background(0xFFF5F5F5));

        dui::Panel* info = root->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Column)
            .Gap(4.f)
            .Padding(dui::Thickness(10.f, 12.f))
            .Background(kHeadBg)
            .FlexShrink(0.f));
        info->AddChild<dui::Text>(L"DataViewer — 固定表头与冻结列", dui::Style()
            .FontSize(20.f).Color(kInk).FontWeight(dui::FontWeight::SemiBold)
            .FlexShrink(0.f));
        info->AddChild<dui::Text>(
            L"滚轮纵向滚动 · Shift + 滚轮横向滚动 · 序号列与删除列不随横向滚动",
            dui::Style().FontSize(13.f).Color(kMuted).FlexShrink(0.f));

        GenerateRows();

        dui::Panel* table = root->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Column)
            .FlexGrow(1.f).FlexBasis(0.f).FlexShrink(0.f)
            .BorderWidth(1.f).BorderColor(kTableBorder)
            .Background(0xFFFFFFFF));

        dui::Panel* headRow = table->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .Height(kHeadHeight).FlexShrink(0.f));
        AddCorner(headRow, L"序号", kIndexWidth);
        header_ = headRow->AddChild<dui::Scroller>(NoScrollBars()
            .FlexDirection(dui::FlexDirection::Row)
            .FlexGrow(1.f).FlexBasis(0.f).FlexShrink(0.f)
            .Background(kHeadBg));
        AddCorner(headRow, L"操作", kOpsColWidth);

        dui::Panel* bodyRow = table->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .FlexGrow(1.f).FlexBasis(0.f).FlexShrink(0.f)
            .AlignItems(dui::Align::Stretch));

        left_ = bodyRow->AddChild<dui::Scroller>(NoScrollBars()
            .Width(kIndexWidth).FlexShrink(0.f)
            .Background(0xFFFFFFFF));
        // 数据区只保留横向滚动条；纵向条改由最右侧冻结列承担。
        body_ = bodyRow->AddChild<dui::Scroller>(dui::Style()
            .FlexDirection(dui::FlexDirection::Column)
            .FlexGrow(1.f).FlexBasis(0.f).FlexShrink(0.f)
            .TrackWidth(0.f).ThumbWidth(0.f)
            .Background(0xFFFFFFFF));
        right_ = bodyRow->AddChild<dui::Scroller>(dui::Style()
            .Width(kOpsColWidth).FlexShrink(0.f)
            .TrackHeight(0.f).ThumbHeight(0.f)
            .Background(0xFFFFFFFF));

        BindSync(header_);
        BindSync(left_);
        BindSync(body_);
        BindSync(right_);

        RebuildViews();
    }

private:
    void GenerateRows() {
        rows_.reserve(kRowCount);
        for (int r = 1; r <= kRowCount; ++r) {
            Row row;
            row.no = r;
            row.cells.reserve(kColCount);
            for (int c = 1; c <= kColCount; ++c) {
                row.cells.push_back(L"R" + std::to_wstring(r) + L" / C" + std::to_wstring(c));
            }
            rows_.push_back(std::move(row));
        }
    }

    void AddCorner(dui::Panel* parent, const wchar_t* label, float width) {
        dui::Panel* cell = parent->AddChild<dui::Panel>(GridCell(width, kHeadHeight, kHeadBg));
        cell->AddChild<dui::Text>(label, kHeadText);
    }

    void BindSync(dui::Scroller* scroller) {
        scroller->OnScrollChanged([this](dui::Scroller* sender, dui::Vec2, dui::Vec2 now) {
            if (sender == body_) {
                header_->SetScrollOffset({now.x, 0.f});
                left_->SetScrollOffset({0.f, now.y});
                right_->SetScrollOffset({0.f, now.y});
            } else if (sender == header_) {
                body_->SetScrollOffset({now.x, body_->ScrollOffset().y});
            } else if (sender == left_ || sender == right_) {
                body_->SetScrollOffset({body_->ScrollOffset().x, now.y});
            }
        });
    }

    void RebuildViews() {
        const dui::Vec2 offset = body_->ScrollOffset();

        ClearChildren(header_);
        ClearChildren(left_);
        ClearChildren(body_);
        ClearChildren(right_);

        for (int c = 1; c <= kColCount; ++c) {
            AddTextCell(header_, L"列 " + std::to_wstring(c),
                        kColWidth, kHeadHeight, kHeadBg, kHeadText);
        }

        for (const Row& row : rows_) {
            const dui::Color bg = (row.no % 2 == 0) ? kRowEven : kRowOdd;

            AddTextCell(left_, std::to_wstring(row.no),
                        kIndexWidth, kRowHeight, bg, kCellText);

            dui::Panel* line = body_->AddChild<dui::Panel>(dui::Style()
                .FlexDirection(dui::FlexDirection::Row)
                .Width(kDataWidth).Height(kRowHeight).FlexShrink(0.f));
            for (const std::wstring& cell : row.cells) {
                AddTextCell(line, cell, kColWidth, kRowHeight, bg, kCellText);
            }

            dui::Panel* ops = right_->AddChild<dui::Panel>(
                GridCell(kOpsWidth, kRowHeight, bg));
            const int no = row.no;
            ops->AddChild<dui::Button>(L"删除", kDeleteButton)
                ->OnClick([this, no](dui::PointerEvent&) { DeleteRow(no); });
        }

        // 删除行后内容变短：先按新行数收敛 y，再让 OnScrollChanged 同步其余三区。
        const float maxY = std::max(
            0.f, static_cast<float>(rows_.size()) * kRowHeight - body_->Viewport().h);
        body_->SetScrollOffset({offset.x, std::min(offset.y, maxY)});
    }

    void DeleteRow(int no) {
        const auto it = std::find_if(rows_.begin(), rows_.end(),
                                     [no](const Row& row) { return row.no == no; });
        if (it == rows_.end()) return;
        rows_.erase(it);
        RebuildViews();
    }

    std::vector<Row> rows_;
    dui::Scroller*   header_ = nullptr;
    dui::Scroller*   left_   = nullptr;
    dui::Scroller*   body_   = nullptr;
    dui::Scroller*   right_  = nullptr;
};

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    dui::App app;
    DataViewerWindow window;
    return app.Run(window);
}
