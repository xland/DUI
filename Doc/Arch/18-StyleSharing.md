# 样式共享与状态覆盖（已实现）

> 状态：**已实现**。本文描述最终落地形态，对应 `Style.h/.cpp`、`Element.h/.cpp`、`StyleResolve.cpp` 的改动。
> 目标场景：几千个元素的列表，绝大多数样式相同，hover 时单个元素变样。

## 1. 结论

样式系统从「元素拥有样式」翻转为「元素持有共享样式方案」：

- `Style` 自带 `When(State, Style)`，状态变体成为样式方案的一部分；
- `SetStyle` / `AddChild` 对样式**内容寻址（hash-cons）**：相同内容只存一份，多个元素共享；
- 共享实例用 `shared_ptr<const Style>` 持有，最后一个使用者释放后自动回收；
- 使用者全程无感：写一次 `static const Style`，传给 N 个元素，既「写一次」又「存一份」。

与最初草案的差异（简化实现，目标不变）：

| 草案设想 | 最终实现 | 原因 |
| --- | --- | --- |
| 独立 `StyleScheme` 冻结类型 + 双结构 | `Style` 本身即共享单元，保持值语义 | 避免重构几十个链式方法；改动面大幅缩小 |
| `Window` 持有 Interner | 全局 `SharedStyleInterner()`（函数内静态） | UI 单线程无锁；样式是内容寻址资源，跨窗口共享更省 |
| 冻结时预计算 `variantFlags[8]` | `Style::VariantFlags(s)` 现算（含变体派生链） | 变体数量是常数级，省一处状态同步 |
| 删除 `Element::When` | 删除，无任何兼容入口 | 变体只在 `Style::When` 定义；旧的 `elem->When(...)` 调用点全部迁移为样式里的 `.When(...)` |
| 迁移约 30 处调用点 | 全部迁移 | 变体必须写在样式方案里才能随方案共享，元素级兼容入口已移除 |
| `Derive` 的 `parent_` 用 `shared_ptr` 保活 | 已做：`Derive` 把基样式 `Intern` 后以 `shared_ptr<const Style>` 持有 | 消除"基样式必须静态期存活"的陷阱；相同内容的基命中同一实例，派生样式仍能合并 |

## 2. 实现要点

### 2.1 `Style` 新增（值语义不变）

```cpp
Style& When(State s, const Style& variant);        // 定义状态变体（差异集），同状态后设覆盖先设
const Style* StateVariant(State s) const noexcept; // 查变体
uint32_t VariantFlags(State s) const noexcept;      // 变体的 Prop 失效标志并集（含派生链）
size_t ContentHash() const noexcept;               // 内容哈希（hash-cons 用）
bool ContentEquals(const Style& o) const noexcept; // 内容相等
static Style Derive(const Style& base);            // 派生：Intern 基样式后以 shared_ptr 持有
// 私有：std::vector<std::pair<State, Style>> variants_;
//      std::shared_ptr<const Style> parent_;       // 派生基（自动保活）
```

`Find`、全部链式方法**未改动**。变体仍是完整 `Style`，可派生（`Find` 沿其 `parent_` 回溯）。`Derive` 改为把基样式 `Intern` 后以 `shared_ptr<const Style>` 持有，去掉了静态期存活要求；`ContentHash` / `ContentEquals` 按基实例指针比较，派生样式仍按内容合并。

### 2.2 `StyleInterner`——全局内容寻址表

```
class StyleInterner {
    std::shared_ptr<const Style> Intern(const Style& s);
    // 线性表 vector<{hash, weak_ptr<const Style>}>：样式种类编译期常量级，线性查找足够
};
StyleInterner& SharedStyleInterner() noexcept;   // 函数内静态，UI 单线程无锁
```

- `Intern`：算 `ContentHash` → 同 hash 桶内按 `ContentEquals` 确认 → 命中复用，否则冻结副本入表；
- 哈希/相等覆盖：`decls`、`variants`（递归）、`gridCols/gridRows`、`gradient`、`parent_`、`name_`；浮点按位比较；`family` 按指针值（不同串不合并，安全侧）；
- 表内只持 `weak_ptr`，过期项在 `Intern` 时顺带清除；元素持 `shared_ptr`，最后一个释放后实例自动销毁。

### 2.3 `Element` 改动

- `style_`：`const Style*` + `unique_ptr<Style> ownedStyle_` → `shared_ptr<const Style>`；
- `SetStyle(s)`：`style_ = SharedStyleInterner().Intern(s)`；
- 删除 `Element::When` / `AdoptStyle` / `StateVariant` 兼容入口：变体只能在 `Style::When(s, variant)` 定义，随方案一起 `Intern`；元素只持状态位；
- `SetState(s,on)`：标脏改用 `style_->VariantFlags(s)`；
- 删除 `stateVariants_` 成员与 `StateVariantFlags()` 私有方法。

## 3. 级联层序（优先级不变，仅数据源变化）

| 层 | 来源 | 说明 |
| --- | --- | --- |
| 1 动画值 | 元素 `animated_` | 不变 |
| 2 状态变体 | `style_->StateVariant(st)` → 其 `Find(p)` | 变体随共享方案走；逐状态按 `kStatePriority` 仲裁 |
| 3 本地覆盖 | 元素 `overrides_` | 不变 |
| 4 基础样式 | `style_->Find(p)` | 不变 |
| 5 继承 | `StyleContext` | 不变 |
| 6 主题 | 未启用 | 不变 |
| 7 内建默认 | `BuiltinDefault` | 不变 |

`ResolveGradient` 层 2 直接经 `e->StylePtr()->StateVariant(st)` 读共享方案，`GridTracksOf`/`FindTracks` 走 `StylePtr()`，均自动适配。

## 4. 使用者写法（统一为「传 Style」一种）

### 4.1 定义一次，复用 N 次

```cpp
// Styles.h（主题文件）
inline const dui::Style kListItem = dui::Style()
    .Height(40.f).Background(0xFFFFFFFF).Padding(10.f)
    .When(dui::State::Hover,   dui::Style().Background(0xFFF3F4F6))
    .When(dui::State::Pressed, dui::Style().Background(0xFFE5E7EB));

// 使用：写一次，传 N 次；几千个元素共享同一方案
for (...) root->AddChild<dui::Panel>(kListItem);
```

### 4.2 一次性样式（同样写法，无需关心共享）

```cpp
root->AddChild<dui::Panel>(dui::Style()
    .Height(32.f).FlexGrow(1.f)
    .FlexDirection(dui::FlexDirection::Row));
```

### 4.3 每元素变体不同（真实差异，用派生）

```cpp
static const dui::Style kButtonBase = dui::Style()
    .Width(46.f).Height(36.f).FlexShrink(0.f)
    .AlignItems(dui::Align::Center).JustifyContent(dui::Justify::Center)
    .Cursor(dui::Cursor::Hand).AppRegion(dui::AppRegion::NoDrag);

dui::Panel* MakeIconButton(dui::Panel* bar, dui::IconName name, dui::Color hoverBg) {
    auto* btn = bar->AddChild<dui::Panel>(
        dui::Style::Derive(kButtonBase)
            .When(dui::State::Hover, dui::Style().Background(hoverBg)));
    auto* icon = btn->AddChild<dui::Icon>(dui::Style().Width(12.f).Height(12.f));
    icon->SetIcon(name);
    return btn;
}
// min/max 的 hoverBg 相同 → 命中同一方案；close 不同 → 第二份方案。
```

变体一律写在样式方案里（上面用 `Style::Derive(base).When(...)`）；元素级 `btn->When(...)` 入口已删除。

## 5. 生命周期

- **元素全销毁后样式即释放**，不等窗口：表内只持 `weak_ptr`，元素析构 → `shared_ptr` 引用归零 → 方案销毁。
- 动态样式（每次生成不同内容）不会泄漏：每个内容是独立方案，最后一个引用者走后即释放。

## 6. 约束与注意

- `Derive` 的基样式经 `Intern` 后以 `shared_ptr<const Style>` 持有：基样式可以是函数内临时对象，不再要求静态期存活；变体按值拷进方案时共享同一基实例。
- 共享表 UI 单线程无锁；`SetStyle` 应在 UI 线程调用（与框架其余部分一致）。
- `Style::FontFamily` 指针只存不拷（既有契约），参与相等比较的是指针值。

## 7. 验证

- `DUI.vcxproj` Debug + Release 编译零警告（已通过）。
- 示例回归由使用者编译验证（项目约定：AI 不编译示例）。
