# DUI 字体与图标指南（Font 开发者文档）

## 1. 快速开始

### 1.1 字体相关属性

| 属性             | 类型                  | 继承         | 说明                                                             |
| ---------------- | --------------------- | ------------ | ---------------------------------------------------------------- |
| `FontFamily`     | `const wchar_t*`      | 是           | 字体族名。**只存指针不拷字符串**（§2.2）                         |
| `FontSize`       | `float`（DIP）        | 是           | 字号，默认 14                                                    |
| `FontWeight`     | `dui::FontWeight`     | 是           | `Normal` / `Medium` / `SemiBold` / `Bold`（枚举，不是 CSS 数字） |
| `Italic`          | `bool`                | 是           | true = 斜体（同 CSS `font-style`，只做 normal/italic 子集）       |
| `TextDecoration` | `dui::TextDecoration` | 否（同 CSS） | `Underline` / `LineThrough`，位标志可组合                        |
| `LineHeight`     | `float`（倍数）       | 是           | 行高倍数，默认 1.2                                               |
| `LetterSpacing`  | `float`（DIP）        | 是           | 字距                                                             |
| `WordSpacing`    | `float`（DIP）        | 是           | 词距（只加宽词间空格）                                           |
| `TextAlign`      | `dui::TextAlign`      | 是           | `Start` / `Center` / `End`                                       |
| `TextOverflow`   | `dui::TextOverflow`   | 是           | `Clip` / `Ellipsis`                                              |

```cpp
root->AddChild<dui::Text>(L"中文与 English 混排", dui::Style()
    .FontFamily(L"Microsoft YaHei")   // 系统族名
    .FontSize(16.f)
    .FontWeight(dui::FontWeight::SemiBold)
    .Color(0xFF1F2937));
```

### 1.2 默认字体

不设 `FontFamily` 时，引擎用**微软雅黑**（`Microsoft YaHei`），字号 14 DIP，行高 1.2，字重 `Normal`。

字体相关属性都是**继承属性**：在父级设一次，下面整棵树跟着走（与 CSS 一致）。

![示例 FNT-1：系统字体族名 / 字重 / 字号](Font/FNT-1.png)

---

## 2. 系统字体

### 2.1 用族名

`FontFamily` 填**系统已安装的字体族名**（不是字体文件名，是族名）：

```cpp
dui::Style().FontFamily(L"Microsoft YaHei");   // 微软雅黑
dui::Style().FontFamily(L"SimSun");            // 宋体
dui::Style().FontFamily(L"Consolas");          // Consolas
```

### 2.2 族名是"只存指针" ★

```cpp
Style& FontFamily(const wchar_t* name);   // 零拷贝共享，生命周期由调用方保证
```

**框架不拷贝这个字符串** —— 它只把指针存进样式值。所以：

| 写法                                                                  | 结果                        |
| --------------------------------------------------------------------- | --------------------------- |
| `FontFamily(L"Microsoft YaHei")`                                      | ✅ 字符串字面量，静态存储期 |
| `FontFamily(family.c_str())`，`family` 是**成员**或 **`static` 局部** | ✅ 活到使用期结束           |
| `FontFamily(local.c_str())`，`local` 是**函数局部 `String`**          | ❌ **悬空**                 |

悬空的后果很隐蔽：排版时读到垃圾族名，**DWrite 静默回退默认字体** —— 不报错、不抛异常。表现是：字体图标（PUA 码位）**全部渲染成方框 □**。

```cpp
// ❌ 错：local 出函数即析构
void Setup() {
    dui::String family = dui::LoadFontFamily(path);
    text->SetStyle(dui::Style().FontFamily(family.c_str()));   // 悬空
}

// ✅ 对：static 局部（活到进程结束）
static const dui::String family = dui::LoadFontFamily(path);
text->SetStyle(dui::Style().FontFamily(family.c_str()));
```

### 2.3 族名不存在 → 静默回退

族名拼错、或目标机器没装这个字体，**没有任何报错**，只是回退到默认字体（微软雅黑）。想要"找不到就降级"，用公共 API 显式判定：

```cpp
if (!dui::HasFontFamily(L"SimSun")) {
    // 降级：换族名，或提示用户安装
}
```

`dui::HasFontFamily(family)` 的判定范围：**系统已安装的族** + **经 `LoadFontFamily` / `LoadFontFamilyFromMemory` 装入的自定义族**。空串 / `nullptr` → `false`。

### 2.4 字重：必须用枚举

`dui::FontWeight` 是 4 值小枚举 `{Normal=0, Medium=1, SemiBold=2, Bold=3}`，进文本引擎前换算成合法的 DWrite 字重（400 / 500 / 600 / 700）。

**不能直接用 CSS 数字**：DWrite 的合法字重是 100~1000，把枚举序号 0/1/2/3 原样塞进去属非法值，DWrite 会"就近匹配"到字体家族里**最细的那个面**（微软雅黑 Light）→ 整段文字偏细偏灰。

```cpp
dui::Style().FontWeight(dui::FontWeight::SemiBold);   // ✅ 枚举 → 600
```

### 2.5 行高 / 字距 / 词距

```cpp
dui::Style().LineHeight(1.5f)        // 行高倍数（相对字号）
            .LetterSpacing(1.f)       // 字距：DIP，字符之后加距（同 CSS）
            .WordSpacing(4.f);        // 词距：只加宽词间空格
```

字距 / 词距加宽后的宽度由排版引擎自己算进排版 → **测量与折行天然一致**，不会把文本撑散成多行。

### 2.6 CSS 路径的字体栈（代码路径不支持）

**CSS 文件**里的 `font-family` 支持逗号分隔的字体栈，取**第一个本机可用**的族名：

```css
font-family: "Times New Roman", SimSun, serif;
```

- 成对引号（`"…"` / `'…'`）会被剥掉；
- 泛型关键字映射到本机代表字体：`sans-serif` → 微软雅黑，`serif` → Times New Roman，`monospace` → Consolas。

**代码里的 `Style::FontFamily()` 只接受单个族名**，没有列表语义（要字体栈就自己挑一个存在的族名）。

---

## 3. 自定义字体文件

### 3.1 装入字体文件

```cpp
dui::String family = dui::LoadFontFamily(L"C:\\fonts\\iconfont.ttf");
// 失败返回空串
```

- 装入的是**进程内字体集合**，**不写注册表、不影响别的进程**；
- 可多次调用装入不同字体，每个字体自带一个集合，族名各自独立；
- 建议在 `OnCreate` 阶段调用。

### 3.2 族名从哪来

返回的族名 = 字体文件里**第一个字体面的族名**（iconfont 这类单字体重通常就叫 `iconfont`）：

```cpp
static const dui::String family = dui::LoadFontFamily(path);
if (family.empty()) { /* 加载失败 */ }
text->SetStyle(dui::Style().FontFamily(family.c_str()));
```

### 3.3 格式限制

| 格式             | 支持 | 说明                                                                                        |
| ---------------- | ---- | ------------------------------------------------------------------------------------------- |
| `ttf` / `otf`    | ✅   |                                                                                             |
| `ttc`            | ✅   | 字体集合                                                                                    |
| `woff` / `woff2` | ❌   | Web 字体封装（Brotli 压缩 + 表变换），需先用工具（Google `woff2` 或 `fontTools`）转成 `ttf` |

### 3.4 字体文件放哪

两种常见做法：

1. **随 exe 分发**：字体文件拷到 exe 目录，运行时按 `GetModuleFileNameW` 定位（`Samples/CustomFont` 的做法）；
2. **嵌进 exe 资源**：见下一节。

---

## 4. exe 内置字体

### 4.1 从内存装入

```cpp
dui::String family = dui::LoadFontFamilyFromMemory(bytes, size);
```

- `bytes` 指向**完整的 SFNT 文件字节**，`size` 是长度；
- 引擎内部**拷贝一份** → **调用返回后源缓冲可以立即释放**；
- 失败返回空串。

### 4.2 资源嵌入的做法

字体作为 exe 资源（`RT_RCDATA`）：

```cpp
HMODULE  hmod  = GetModuleHandleW(nullptr);
HRSRC    hres  = FindResourceW(hmod, L"IDR_FONT", L"RT_RCDATA");
HGLOBAL  hglob = LoadResource(hmod, hres);
const void* bytes = GlobalLock(hglob);
dui::String family =
    dui::LoadFontFamilyFromMemory(bytes, SizeofResource(hmod, hres));
GlobalUnlock(hglob);
```

配套的 `.rc`：

```rc
IDR_FONT RCDATA "fonts/iconfont.ttf"
```

> 资源里的字体是**原始二进制**，RC 不会压缩它。

![示例 FNT-3：从内存加载字体](Font/FNT-3.png)

---

## 5. 字体图标（iconfont）

### 5.1 图标就是字符

**图标字体就是普通字体**，图标是字体里的**私有区（PUA）码位**（`U+E000`~`U+F8FF`）。渲染时把它当一个字符画出来：

```cpp
wchar_t glyph[2] = {0xE694, 0};      // "map" 图标的码位
text->SetText(glyph);
```

码表来自字体包附带的 `iconfont.json`（`font_class` → `unicode`）。

### 5.2 四步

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

### 5.3 坑：族名悬空 → 全部方框 □

见 §2.2。图标字体最容易撞上这个坑：族名一悬空，**所有图标同时变成 □**（而不是"某个图标不对"），因为整段文本都回退到了默认字体。

排查顺序：先确认 `LoadFontFamily` 返回非空 → 再确认 `family` 的存储期够长 → 最后确认 `FontSize` 够大（太小可能挤成方块）。

### 5.4 坑：`static` 的初始化器里别写条件运算符 ★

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

### 5.5 字号与颜色

- 图标字体通常要 **24~32 DIP 起**（PUA 字形按 em 缩放，太小会糊成一团）；
- 颜色走 `Color` —— 它是**文字**，不是矢量图标，没有独立的描边色；
- 图标之间要用 `Gap` / `Padding` 排布，别指望字体自带边距。

---

## 6. 框架内置图标（`dui::Icon`）

### 6.1 内置名称一览

`dui::Icon` 用 Win10+ 系统自带的 **Segoe MDL2 Assets** 字体渲染 PUA 码位。前 9 个状态/窗口图样在字体缺失时有矢量回退；其余 MDL2 系统图标仅字体渲染（无矢量回退）。

**状态 / 窗口图样（有矢量回退）**

| `dui::IconName`                               | 用途                     | MDL2 码位                     |
| --------------------------------------------- | ------------------------ | ----------------------------- |
| `Check` / `CheckChecked`                      | 复选框（未选 / 选中）    | `E739` / `E73A`               |
| `Radio` / `RadioChecked`                      | 单选框                   | `ECCA` / `ECCB`               |
| `Minimize` / `Maximize` / `Restore` / `Close` | 窗口按钮（自绘标题栏用） | `E921` / `E922` / `E923` / `E8BB` |
| `Search`                                      | 搜索                     | `E721`                        |

**MDL2 系统图标（仅字体渲染）**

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
| `Heart`     | `EB51` | `HeartFill` | `EB52` |             |        |

### 6.2 用法

```cpp
dui::Icon* icon = cell->AddChild<dui::Icon>(dui::Style()
    .Color(0xFF2563EB));          // 颜色是继承属性
icon->SetFontSize(20.f);          // 字号 = 尺寸（默认 16，不设则用默认值）
icon->SetIcon(dui::IconName::Check);

// 悬停换色
icon->When(dui::State::Hover, dui::Style().Color(0xFFE81123));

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
- **实现**：优先走 MDL2 字体字形（`text::Engine::Shape` + `Draw`，行高贴紧 em、段落盒居中）；字体不存在或 DWrite 不可用时回退到矢量形状指令 → 始终零外部资源依赖；
- **颜色**：走继承的 `Color`，支持悬停变体。

![示例 FNT-4：框架内置图标](Font/FNT-4.png)

### 6.3 什么时候用哪个

|          | 内置 `dui::Icon`                       | 字体图标（iconfont）           |
| -------- | -------------------------------------- | ------------------------------ |
| 图样数量 | 9 个状态/窗口名 + 47 个 MDL2 图标名 + 任意码位 | 几十上百个（一个字体文件打包） |
| 资源     | 零依赖（系统字体 + 矢量回退）      | 需要字体文件                   |
| 任意尺寸 | ✅ 字号 / 矢量回退缩放            | ✅ 字号缩放（但小尺寸会糊）    |
| 颜色     | `Color`（继承 / 悬停变体）          | `Color`                        |
| 适合     | 勾选 / 单选 / 窗口按钮             | 业务图标集                     |

**勾选框、单选框、窗口按钮 → 用内置 Icon**（状态齐全、零资源依赖）；**几十个业务图标 → 用 iconfont**（一个字体文件搞定）。

---

## 7. 已知限制与坑

1. **`FontFamily` 只存指针**（★）：族名串必须活过整个使用期；局部 `String` 出函数即悬空 → 静默回退默认字体（图标表现为全方框 □）。
2. **`static` 的初始化器里别写条件运算符**（★ MSVC codegen bug）：非平凡类型 + 函数内 `static` + 三元 → 结果恒空或走错分支；直接调用 / if-else lambda 正常（§5.4）。
3. **族名不存在不报错**：DWrite 静默回退默认字体 —— 拼错族名的表现是"字体没变"，不是异常。要显式降级用 `dui::HasFontFamily()`（§2.3）。
4. **字重必须用 `dui::FontWeight` 枚举**：枚举序号 0~3 不是合法 DWrite 字重，直接传会被就近匹配到最细的字面（Light）→ 全局文字偏细偏灰。
5. **只支持 `ttf` / `otf` / `ttc`**：`woff` / `woff2` 是 Web 封装，需先转换。
6. **自定义字体只在进程内**：不写注册表、不影响别的进程；卸载即失效。
7. **图标字体的方框 □ = 族名没生效**：先查 `LoadFontFamily` 返回值，再查族名存储期，最后查字号。
8. **字形图集 LRU 上限 8 MB**：字体集很大 + 字号很多时会反复淘汰；DPI 变化会批量产生新尺寸的字形。
9. **`Style::FontFamily()` 不支持字体栈**：只有 CSS 路径支持逗号分隔列表（§2.6）。
10. **`Icon` 的描边按盒尺寸等比缩放**：很小的尺寸（<12 DIP）下线宽会偏粗，很大时会偏细 —— 必要时换 iconfont。
11. **透明窗口下半透明叠加是近似的**：预乘 Alpha 合成下，深底亮字与半透明层叠的表现与不透明窗口不完全一致。
12. **字体图标按普通文字排版**：基线、字距、行高都跟着系统字体走；想精确控制位置得用 `Canvas` 自绘。
