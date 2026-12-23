// ============================================================================
//  DataViewerVirtual/main.cpp — 虚拟化无限表格
//
//  外观与 DataViewer 一致；数据不预先建 300 行，而是：
//    · 只保留固定行池（约一屏 + overscan）；
//    · 占位面板撑出总高度 → 滚动条比例正确；
//    · 行视图用 Absolute + Top 定位到索引位置，滚动时复用并换数据；
//    · 滚到接近底部时按块追加新数据，逻辑上无限。
//
//  构建产物（Build 布局，DUI.slnx 根目录相对）：
//    中间产物  Build\Temp\DataViewerVirtual\Debug|Release\
//    最终产物  Build\DataViewerVirtual\Debug|Release\DataViewerVirtual.exe
// ============================================================================

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "DUI/DUI.h"

namespace {

constexpr int     kColCount     = 12;
constexpr float   kIndexWidth   = 64.f;
constexpr float   kOpsWidth     = 96.f;
constexpr float   kBarThick     = 8.f;
constexpr float   kOpsColWidth  = kOpsWidth + kBarThick;
constexpr float   kColWidth     = 140.f;
constexpr float   kRowHeight    = 36.f;
constexpr float   kHeadHeight   = 40.f;
constexpr float   kDataWidth    = kColWidth * kColCount;

constexpr int64_t kInitialRows  = 200;
constexpr int64_t kAppendRows   = 200;
constexpr int64_t kAppendMargin = 40;    // 距末尾不足 40 行时追加
constexpr int64_t kOverscan     = 2;
constexpr size_t  kPoolSize     = 48;    // 约 3 屏，窗口缩放也够用

constexpr dui::Color kInk         = 0xFF1F2937;
constexpr dui::Color kMuted       = 0xFF6B7280;
constexpr dui::Color kGrid        = 0xFFE5E7EB;
constexpr dui::Color kHeadBg      = 0xFFF3F4F6;
constexpr dui::Color kRowEven     = 0xFFFFFFFF;
constexpr dui::Color kRowOdd      = 0xFFF9FAFB;
constexpr dui::Color kDeleteBg    = 0xFFDC2626;
constexpr dui::Color kDeleteHover = 0xFFB91C1C;
constexpr dui::Color kTableBorder = 0xFF2563EB;

const dui::Style kDeleteHoverStyle = dui::Style().Background(kDeleteHover);

struct Row {
    std::vector<std::wstring> cells;
};

struct RowView {
    dui::Panel*                       indexCell = nullptr;
    dui::Text*                        indexText = nullptr;
    dui::Panel*                       line      = nullptr;
    std::array<dui::Text*, kColCount> cells     = {};
    dui::Panel*                       ops       = nullptr;
    dui::Button*                      del       = nullptr;
    int64_t                           index     = -1;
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

// Absolute 行视图：Top 由虚拟索引决定；不参与父容器 extent。
dui::Style AbsoluteCell(float width, float height, float top, dui::Color bg, bool row = false) {
    dui::Style s = dui::Style()
        .Position(dui::Position::Absolute).Left(0.f).Top(top)
        .Width(width).Height(height).FlexShrink(0.f)
        .JustifyContent(dui::Justify::Center).AlignItems(dui::Align::Center)
        .Background(bg)
        .BorderColor(kGrid)
        .BorderWidth(dui::Thickness(0.f, 0.f, 1.f, 1.f));
    if (row) s.FlexDirection(dui::FlexDirection::Row);
    return s;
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

class DataViewerVirtualWindow final : public dui::Window {
public:
    DataViewerVirtualWindow()
        : dui::Window(dui::WindowOptions{
              .title  = L"DataViewerVirtual",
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
        info->AddChild<dui::Text>(L"DataViewerVirtual — 虚拟化无限表格", dui::Style()
            .FontSize(20.f).Color(kInk).FontWeight(dui::FontWeight::SemiBold)
            .FlexShrink(0.f));
        info->AddChild<dui::Text>(
            L"接近底部自动追加数据 · 只复用可见行 · 序号列与删除列不随横向滚动",
            dui::Style().FontSize(13.f).Color(kMuted).FlexShrink(0.f));

        liveRows_ = kInitialRows;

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
        for (int c = 1; c <= kColCount; ++c) {
            const std::wstring label = L"列 " + std::to_wstring(c);
            dui::Panel* cell = header_->AddChild<dui::Panel>(
                GridCell(kColWidth, kHeadHeight, kHeadBg));
            cell->AddChild<dui::Text>(label.c_str(), kHeadText);
        }
        AddCorner(headRow, L"操作", kOpsColWidth);

        dui::Panel* bodyRow = table->AddChild<dui::Panel>(dui::Style()
            .FlexDirection(dui::FlexDirection::Row)
            .FlexGrow(1.f).FlexBasis(0.f).FlexShrink(0.f)
            .AlignItems(dui::Align::Stretch));

        left_ = bodyRow->AddChild<dui::Scroller>(NoScrollBars()
            .Position(dui::Position::Relative)
            .Width(kIndexWidth).FlexShrink(0.f)
            .Background(0xFFFFFFFF));
        indexSpacer_ = left_->AddChild<dui::Panel>(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kIndexWidth).Height(TotalHeight()).FlexShrink(0.f));
        body_ = bodyRow->AddChild<dui::Scroller>(dui::Style()
            .FlexDirection(dui::FlexDirection::Column)
            .FlexGrow(1.f).FlexBasis(0.f).FlexShrink(0.f)
            .TrackWidth(0.f).ThumbWidth(0.f)
            .Background(0xFFFFFFFF));
        spacer_ = body_->AddChild<dui::Panel>(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kDataWidth).Height(TotalHeight()).FlexShrink(0.f));
        right_ = bodyRow->AddChild<dui::Scroller>(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kOpsColWidth).FlexShrink(0.f)
            .TrackHeight(0.f).ThumbHeight(0.f)
            .Background(0xFFFFFFFF));
        opsSpacer_ = right_->AddChild<dui::Panel>(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kOpsWidth).Height(TotalHeight()).FlexShrink(0.f));

        BindSync(header_);
        BindSync(left_);
        BindSync(body_);
        BindSync(right_);

        CreateRowPool();
        RefreshVisible(true);
    }

private:
    float TotalHeight() const {
        return static_cast<float>(liveRows_) * kRowHeight;
    }

    // 三列共用一个逻辑高度：数据区撑出横滚内容，左右列撑出纵滚范围和滚动条。
    void UpdateContentHeight() {
        indexSpacer_->SetStyle(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kIndexWidth).Height(TotalHeight()).FlexShrink(0.f));
        spacer_->SetStyle(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kDataWidth).Height(TotalHeight()).FlexShrink(0.f));
        opsSpacer_->SetStyle(dui::Style()
            .Position(dui::Position::Relative)
            .Width(kOpsWidth).Height(TotalHeight()).FlexShrink(0.f));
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
                RefreshVisible(false);
            } else if (sender == header_) {
                body_->SetScrollOffset({now.x, body_->ScrollOffset().y});
            } else if (sender == left_ || sender == right_) {
                body_->SetScrollOffset({body_->ScrollOffset().x, now.y});
            }
        });
    }

    void CreateRowPool() {
        pool_.reserve(kPoolSize);
        for (size_t i = 0; i < kPoolSize; ++i) {
            RowView v;

            v.indexCell = indexSpacer_->AddChild<dui::Panel>(
                AbsoluteCell(kIndexWidth, kRowHeight, 0.f, kRowEven));
            v.indexText = v.indexCell->AddChild<dui::Text>(L"", kCellText);

            v.line = spacer_->AddChild<dui::Panel>(
                AbsoluteCell(kDataWidth, kRowHeight, 0.f, kRowEven, true));
            for (int c = 0; c < kColCount; ++c) {
                dui::Panel* cell = v.line->AddChild<dui::Panel>(
                    GridCell(kColWidth, kRowHeight, kRowEven));
                v.cells[c] = cell->AddChild<dui::Text>(L"", kCellText);
            }

            v.ops = opsSpacer_->AddChild<dui::Panel>(
                AbsoluteCell(kOpsWidth, kRowHeight, 0.f, kRowEven));
            pool_.push_back(v);

            RowView* view = &pool_.back();
            view->del = view->ops->AddChild<dui::Button>(L"删除", kDeleteButton);
            view->del->OnClick([this, view](dui::PointerEvent&) {
                if (view->index >= 0) DeleteRow(view->index);
            });
        }
    }

    Row& EnsureRow(int64_t index) {
        const auto found = rows_.find(index);
        if (found != rows_.end()) return found->second;

        Row row;
        row.cells.reserve(kColCount);
        for (int c = 1; c <= kColCount; ++c) {
            row.cells.push_back(L"R" + std::to_wstring(index + 1) +
                                L" / C" + std::to_wstring(c));
        }
        return rows_.emplace(index, std::move(row)).first->second;
    }

    // 第 slot 个“仍存在”的行对应的原始索引（被删除的行按墓碑跳过）。
    int64_t IndexForSlot(int64_t slot) const {
        int64_t index = slot;
        for (int64_t removed : deleted_) {
            if (removed <= index) ++index;
            else break;
        }
        return index;
    }

    void AppendIfNeeded(float offsetY) {
        const float bottom = offsetY + body_->Viewport().h;
        const float threshold = static_cast<float>(liveRows_ - kAppendMargin) * kRowHeight;
        if (bottom < threshold) return;
        liveRows_ += kAppendRows;
        UpdateContentHeight();
    }

    void Hide(RowView& view) {
        view.index = -1;
        view.indexCell->SetStyle(dui::Style().Visible(false));
        view.line->SetStyle(dui::Style().Visible(false));
        view.ops->SetStyle(dui::Style().Visible(false));
    }

    void RefreshVisible(bool force) {
        AppendIfNeeded(body_->ScrollOffset().y);

        const float firstFloat = body_->ScrollOffset().y / kRowHeight - kOverscan;
        int64_t firstSlot = firstFloat > 0.f ? static_cast<int64_t>(firstFloat) : 0;
        if (!force && firstSlot == lastFirstSlot_) return;
        lastFirstSlot_ = firstSlot;

        for (size_t i = 0; i < pool_.size(); ++i) {
            RowView& view = pool_[i];
            const int64_t slot = firstSlot + static_cast<int64_t>(i);
            if (slot >= liveRows_) {
                Hide(view);
                continue;
            }

            const int64_t index = IndexForSlot(slot);
            const Row& row = EnsureRow(index);
            const dui::Color bg = (slot % 2 == 0) ? kRowEven : kRowOdd;
            const float top = static_cast<float>(slot) * kRowHeight;

            view.index = index;
            view.indexCell->SetStyle(AbsoluteCell(kIndexWidth, kRowHeight, top, bg));
            view.indexText->SetText(std::to_wstring(index + 1));
            view.line->SetStyle(AbsoluteCell(kDataWidth, kRowHeight, top, bg, true));
            for (int c = 0; c < kColCount; ++c) {
                view.cells[c]->SetText(row.cells[c]);
            }
            view.ops->SetStyle(AbsoluteCell(kOpsWidth, kRowHeight, top, bg));
        }
    }

    void DeleteRow(int64_t index) {
        if (!deleted_.insert(index).second) return;
        rows_.erase(index);
        --liveRows_;
        UpdateContentHeight();

        const dui::Vec2 offset = body_->ScrollOffset();
        const float maxY = std::max(
            0.f, TotalHeight() - body_->Viewport().h);
        body_->SetScrollOffset({offset.x, std::min(offset.y, maxY)});
        RefreshVisible(true);
    }

    std::unordered_map<int64_t, Row> rows_;
    std::set<int64_t>                deleted_;
    int64_t                          liveRows_       = 0;
    int64_t                          lastFirstSlot_  = -1;
    std::vector<RowView>             pool_;

    dui::Scroller* header_      = nullptr;
    dui::Scroller* left_        = nullptr;
    dui::Scroller* body_        = nullptr;
    dui::Scroller* right_       = nullptr;
    dui::Panel*    indexSpacer_ = nullptr;
    dui::Panel*    spacer_      = nullptr;
    dui::Panel*    opsSpacer_   = nullptr;
};

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    dui::App app;
    DataViewerVirtualWindow window;
    return app.Run(window);
}
