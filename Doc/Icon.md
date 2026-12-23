# DUI 图标指南（Icon 开发者文档）

DUI 有两条图标路线：

- **内置图标 `dui::Icon`**（§1）：用系统自带的 Segoe MDL2 Assets 字体渲染，带矢量回退，零外部资源依赖 —— 适合勾选框、窗口按钮、少量通用系统图标；
- **字体图标 iconfont**（§2）：用自定义字体文件打包的业务图标集 —— 适合几十上百个业务图标。

两者的字体装载、族名生命周期、`FontFamily` 只存指针等通用规则见 [Font.md](./Font.md)。

---

## 1. 框架内置图标（`dui::Icon`）

### 1.1 内置名称一览

`dui::Icon` 用 Win10+ 系统自带的 **Segoe MDL2 Assets** 字体渲染 PUA 码位。**前 9 个状态/窗口图样在字体缺失时有矢量回退；其余 MDL2 系统图标仅字体渲染，无矢量回退（字体缺失就不画）。**

**状态 / 窗口图样（有矢量回退）**

| `dui::IconName`                               | 用途                     | MDL2 码位                          |
| --------------------------------------------- | ------------------------ | ---------------------------------- |
| `Check` / `CheckChecked`                      | 复选框（未选 / 选中）    | `E739` / `E73A`                    |
| `Radio` / `RadioChecked`                      | 单选框                   | `ECCA` / `ECCB`                    |
| `Minimize` / `Maximize` / `Restore` / `Close` | 窗口按钮（自绘标题栏用） | `E921` / `E922` / `E923` / `E8BB`  |
| `Search`                                      | 搜索                     | `E721`                             |

**MDL2 系统图标（仅字体渲染，无矢量回退）**

| `dui::IconName` | 码位 | `dui::IconName` | 码位 | `dui::IconName` | 码位 |
| --------------- | ---- | --------------- | ---- | --------------- | ---- |
| `Ringer`    | `EA8F` | `Repeat`    | `E8EE` | `Sync`      | `E895` |
| `Recent`    | `E823` | `Home`      | `E80F` | `Page`      | `E7C3` |
| `Power`     | `E7E8` | `Color`     | `E790` | `Calendar`  | `E787` |
| `Paste`     | `E77F` | `Copy`      | `E8C8` | `Play`      | `E768` |
| `Pause`     | `E769` | `PageLeft`  | `E760` | `PageRight` | `E761` |
| `Save`      | `E74E` | `Delete`    | `E74D` | `Up`        | `E74A` |
| `Down`      | `E74B` | `Add`       | `ECC8` | `Remove`    | `ECC9` |
| `Lock`      | `E72E` | `Share`     | `E72D` | `Setting`   | `E713` |
| `Contact`   | `E77B` | `Unpin`     | `E77A` | `Pinned`    | `E840` |
| `Microphone`| `E720` | `Volume`    | `E767` | `ChevronLeft` | `E76B` |
| `ChevronRight` | `E76C` | `System` | `E770` | `Globe`     | `E774` |
| `Error`     | `E783` | `Unlock`    | `E785` | `CircleBlock` | `F140` |
| `Add2`      | `F164` | `Remove2`   | `F166` | `Progress`  | `F16A` |
| `FavoriteStar` | `E734` | `FavoriteStarFill` | `E735` | `HalfStar` | `F0E7` |
| `Article`   | `F000` | `QRCode`    | `ED14` | `CompletedSolid` | `EC61` |
| `Heart`     | `EB51` | `HeartFill` | `EB52` | `Folder`    | `F12B` |
| `FolderOpen`| `E838` | `Accept`    | `E8FB` | `CheckboxFill` | `E73B` |
| `CheckboxFillChecked` | `E73D` | | | | |

### 1.2 用法

```cpp
dui::Icon* icon = cell->AddChild<dui::Icon>(dui::Style()
    .Color(0xFF2563EB)            // 颜色是继承属性
    .When(dui::State::Hover, dui::Style().Color(0xFFE81123)));  // 悬停换色
icon->SetFontSize(20.f);          // 字号 = 尺寸（默认 16，不设则用默认值）
icon->SetIcon(dui::IconName::Check);

// 运行时换图样
icon->SetIcon(checked ? dui::IconName::Check : dui::IconName::CheckChecked);
```

直接用任意 MDL2 码位（`SetGlyph`），或指定其他系统字体族：

```cpp
icon->SetGlyph(0xE700);                    // Menu，MDL2 默认字体
icon->SetGlyph(0xE8FB, L"Segoe MDL2 Assets"); // 等价的显式字体族写法
icon->SetGlyph(0xE721, L"Segoe Fluent Icons"); // Win11 的 Fluent 字体（码位须该族存在）
```

完整码位表与说明见微软官方文档：[Segoe UI Symbol 和 Segoe MDL2 Assets 图标字体](https://learn.microsoft.com/zh-cn/windows/apps/design/iconography/segoe-ui-symbol-font)（含每个图标的名称与 Unicode 值，可据此检索码位）。注意：`E0-`～`E5-` 段的码位被官方标记为旧版、不建议新代码使用；Win11 起官方推荐改用 [Segoe Fluent Icons](https://learn.microsoft.com/zh-cn/windows/apps/design/iconography/segoe-fluent-icons-font)，`SetGlyph` 传其码位并把 `family` 设为 `L"Segoe Fluent Icons"` 即可。

- `SetGlyph` 的 `family` 是**指针只存不拷**，传字面量或长生命周期串；传 `nullptr` = MDL2；
- 自定义码位与 MDL2 系统图标无矢量回退（字体缺失就不画）；9 个状态/窗口图样仍有矢量回退；
- `Name()` 在 `SetGlyph` 后返回 `IconName::None`，`Glyph()` 返回当前码位。

- **尺寸**：`SetFontSize(size)` 一处控制字形与自然盒尺寸（默认 16 DIP），无需分别设 Width/Height；显式 Width/Height 仍可覆盖布局盒；字号变化触发重排；
- **实现**：优先走 MDL2 字体字形（`text::Engine::Shape` + `Draw`，行高贴紧 em、段落盒居中）；仅 9 个状态/窗口图样有矢量回退，MDL2 系统图标与自定义码位在字体缺失时不画 —— 全程零外部资源依赖；
- **颜色**：走继承的 `Color`，支持悬停变体。

![示例 FNT-4：框架内置图标](Font/FNT-4.png)

### 1.3 什么时候用哪个

|          | 内置 `dui::Icon`                                 | 字体图标（iconfont）           |
| -------- | ------------------------------------------------ | ------------------------------ |
| 图样数量 | 9 个状态/窗口名 + 52 个 MDL2 图标名 + 任意码位   | 几十上百个（一个字体文件打包） |
| 资源     | 零依赖（系统字体 + 矢量回退）                    | 需要字体文件                   |
| 任意尺寸 | ✅ 字号 / 矢量回退缩放                           | ✅ 字号缩放（但小尺寸会糊）    |
| 颜色     | `Color`（继承 / 悬停变体）                       | `Color`                        |
| 适合     | 勾选 / 单选 / 窗口按钮                           | 业务图标集                     |

**勾选框、单选框、窗口按钮 → 用内置 Icon**（状态齐全、零资源依赖）；**几十个业务图标 → 用 iconfont**（一个字体文件搞定）。

---

## 2. 字体图标（iconfont）

### 2.1 图标就是字符

**图标字体就是普通字体**，图标是字体里的**私有区（PUA）码位**（`U+E000`~`U+F8FF`）。渲染时把它当一个字符画出来：

```cpp
wchar_t glyph[2] = {0xE694, 0};      // "map" 图标的码位
text->SetText(glyph);
```

码表来自字体包附带的 `iconfont.json`（`font_class` → `unicode`）。

### 2.2 四步

```cpp
// ① 装入字体（文件或内存）→ ② 拿族名
static const dui::String family = dui::LoadFontFamily(path);   // "iconfont"
// ③ 用该族渲染码位
cell->AddChild<dui::Text>(glyph, dui::Style()
    .FontFamily(family.c_str())
    .FontSize(30.f)
    .Color(0xFF2563EB));
// ④ 文字标签照常用系统字体
cell->AddChild<dui::Text>(L"map", dui::Style().FontSize(12.f));
```

![示例 FNT-2：字体图标（iconfont.ttf）](Font/FNT-2.png)

### 2.3 坑：族名悬空 → 全部方框 □

见 [Font.md](./Font.md) §2.2。图标字体最容易撞上这个坑：族名一悬空，**所有图标同时变成 □**（而不是"某个图标不对"），因为整段文本都回退到了默认字体。

排查顺序：先确认 `LoadFontFamily` 返回非空 → 再确认 `family` 的存储期够长 → 最后确认 `FontSize` 够大（太小可能挤成方块）。

### 2.4 坑：`static` 的初始化器里别写条件运算符 ★

**MSVC 对「函数内 `static` + 非平凡类型 + 条件运算符初始化」会生成错误代码**（VS 18 Community / MSVC 14.51，`/Od` 与 `/O2` 均复现）：

```cpp
// ❌ 错：结果恒为空串（有时连分支都走错）
static const dui::String family =
    bytes.empty() ? dui::String() : dui::LoadFontFamilyFromMemory(bytes.data(), bytes.size());
```

最小复现（`std::wstring`）：

| 写法                                                                     | 结果        |
| ------------------------------------------------------------------------ | ----------- |
| `const std::wstring a = cond ? X() : f();`（非 static）                  | ✅ 正常     |
| `static const std::wstring b = cond ? X() : f();`                        | ❌ **空串** |
| `static const std::wstring c = cond ? X() : Y();`（无函数调用）          | ❌ **空串** |
| `static const int d = cond ? 0 : 42;`（平凡类型）                        | ✅ 正常     |
| `static const std::wstring e = f();`（直接调用，无三元）                 | ✅ 正常     |
| `static const std::wstring g = [&]{ if (c) return X(); return f(); }();` | ✅ 正常     |

**规避写法**：

```cpp
// ✅ 直接调用，失败自然返回空串
static const dui::String family = dui::LoadFontFamilyFromMemory(bytes.data(), bytes.size());

// ✅ 需要分支就用 if/else 或 lambda，别用三元
static const dui::String family = [&]() -> dui::String {
    if (bytes.empty()) return dui::String();
    return dui::LoadFontFamilyFromMemory(bytes.data(), bytes.size());
}();
```

> 框架与现有示例里只有 `Samples/CustomFont` 用到这种 `static` 族名，且**没有三元** → 不受影响。

### 2.5 字号与颜色

- 图标字体通常要 **24~32 DIP 起**（PUA 字形按 em 缩放，太小会糊成一团）；
- 颜色走 `Color` —— 它是**文字**，不是矢量图标，没有独立的描边色；
- 图标之间要用 `Gap` / `Padding` 排布，别指望字体自带边距。

---

## 3. 已知限制与坑

1. **图标字体的方框 □ = 族名没生效**：先查 `LoadFontFamily` 返回值，再查族名存储期，最后查字号（§2.3、[Font.md](./Font.md) §2.2）。
2. **`Icon` 的描边按盒尺寸等比缩放**：很小的尺寸（<12 DIP）下线宽会偏粗，很大时会偏细 —— 必要时换 iconfont。
3. **矢量回退只覆盖 9 个状态/窗口图样**：其余 MDL2 图标、自定义码位在字体缺失时不画（§1.1）。
4. **字体图标按普通文字排版**：基线、字距、行高都跟着系统字体走；想精确控制位置得用 `Canvas` 自绘。
5. **`SetFontSize` 过小会糊**：内置 Icon 的字体字形与 iconfont 都受字号下限约束（§1.2、§2.5）。
