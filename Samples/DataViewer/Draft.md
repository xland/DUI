# DataViewer 实现草案（待审 v1）

状态：**仅草案，未实现**。本文件用于审方案；确认前不改框架代码、不写表格逻辑。

## 1. 已定事项

| 项                  | 结论                                                                                            | 来源             |
| ------------------- | ----------------------------------------------------------------------------------------------- | ---------------- |
| 同步方案            | **方案 B**：给 `dui::Scroller` 加 `OnScrollChanged` 回调，四个区域都用 `Scroller`，事件驱动同步 | 用户选择“选这个” |
| 表头语义            | **纵向固定、横向跟随数据列滚动**；否则列标题与数据列错位                                        | 用户确认“对”     |
| 数据规模 / 删除行为 | 暂按默认 **300 行 × 12 列**、删除按钮**真删除并刷新**                                           | 用户确认“对”     |

## 2. 目标

用现有元素（`Panel` / `Text` / `Button` / `Scroller`）模拟一个可滚动表格：

- 大量数据：程序生成 300 行 × 12 列。
- 表头固定：纵向不随数据滚动；横向跟随数据列滚动。
- 内容区横向、纵向都可滚动。
- 首列（序号）与尾列（删除按钮）固定，不随横向滚动。
- 删除按钮点击后从数据模型删除该行并重建视图，保留当前滚动位置。

## 3. 框架改动：`Scroller::OnScrollChanged`

### 3.1 API 草案

在 `DUI/UI/Scroller.h` 增加：

```cpp
using ScrollChangedHandler =
    std::function<void(Scroller* sender, Vec2 oldOffset, Vec2 newOffset)>;

void OnScrollChanged(ScrollChangedHandler fn);
```

- 只提供 `std::function` 形态；示例用 lambda 捕获窗口 `this`，不再加成员函数模板重载。
- 存储为 `std::function` 成员，未绑定时为空。

### 3.2 触发时机

在 `DUI/UI/Scroller.cpp::SetScrollOffset` 中：

1. 先按 `MaxScrollX()` / `MaxScrollY()` clamp。
2. 若 clamp 后与旧值完全相同，直接返回（现有逻辑已如此）。
3. 赋值 `offset_ = clamped` 后、调用 `InvalidatePaint()` 前后均可触发；草案选择**赋值后立即触发**。
4. 回调参数带 `sender`，便于一个处理函数服务四个 `Scroller`。

### 3.3 防重入

`SetScrollOffset` 已有“值不变则 return”语义，因此双向同步链会自然终止：

```text
body 改 x → header 被 SetScrollOffset 到同一 x → header 回调再写 body → body 值未变 → 停止
```

草案**不额外加 `syncing_` 标志**，避免冗余状态；若实现时发现环，再补最小守卫。

## 4. 示例布局草案

窗口根 `Panel`（列方向，`Padding(16)`）：

```text
┌─ 标题 / 操作提示（固定高度）────────────────────────────┐
├─ 表头行（40 DIP）──────────────────────────────────────┤
│ ┌────────┬──────────────────────────────┬────────┐     │
│ │ 序号   │ header Scroller（仅横滚）    │ 操作   │     │
│ └────────┴──────────────────────────────┴────────┘     │
├─ 内容行（FlexGrow(1)）─────────────────────────────────┤
│ ┌────────┬──────────────────────────────┬────────┐     │
│ │ 冻结列 │ body Scroller（横 + 纵）     │ 冻结列 │     │
│ │ Scroller│                              │ Scroller│   │
│ └────────┴──────────────────────────────┴────────┘     │
└────────────────────────────────────────────────────────┘
```

尺寸约定：

- 序号列：64 DIP 固定宽。
- 操作列：96 DIP 固定宽。
- 数据列：12 列 × 140 DIP，内容宽 1680 DIP。
- 行高：36 DIP；表头高：40 DIP；内容高：300 × 36 = 10800 DIP。
- 表头、左冻结列、右冻结列把滚动条厚度设为 0（`TrackWidth/ThumbWidth/TrackHeight/ThumbHeight` 全 0），视觉上只保留 body 的滚动条。
- 角落单元格“序号”“操作”是静态 `Panel` + `Text`，不属于任何 `Scroller`。

## 5. 滚动同步规则

四个 `Scroller` 都绑定 `OnScrollChanged`，以 body 为主，但允许从任意区域滚动：

| 源        | 同步目标                                                     |
| --------- | ------------------------------------------------------------ |
| body      | header.x = body.x；leftIndex.y = body.y；rightOps.y = body.y |
| header    | body.x = header.x                                            |
| leftIndex | body.y = leftIndex.y                                         |
| rightOps  | body.y = rightOps.y                                          |

- header 只写 `x`，其 `y` 恒为 0。
- 两个冻结列只写 `y`，其 `x` 恒为 0。
- 所有写入都走 `SetScrollOffset`，依赖“值不变则 return”终止回环。

## 6. 数据与删除

- 数据模型：`std::vector<Row>`，`Row` 包含序号和 12 个单元格字符串，生成时写入窗口成员，避免协程/闭包捕获栈对象。
- 构建视图：四个区域各自清空并重建子项；每行对应一个对象，右冻结列同位置放 `Button`。
- 删除：按钮 `OnClick` 捕获行索引 → 从 `std::vector<Row>` 删除 → 记录当前 body offset → 重建四区 → 恢复 body offset → 由 `OnScrollChanged` 同步其他三区 → `ClampScroll()` 收敛到最后一行。
- 重建期间保留滚动位置，避免删掉中间行后视图跳回顶部。

## 7. 涉及文件（实施时）

| 文件                          | 改动                                                    |
| ----------------------------- | ------------------------------------------------------- |
| `DUI/UI/Scroller.h`           | 新增 `ScrollChangedHandler`、`OnScrollChanged()`、成员  |
| `DUI/UI/Scroller.cpp`         | `SetScrollOffset` 实际变更时触发回调                    |
| `Doc/Event.md:564`            | 当前写“`Scroller` 没有自己的事件 API”；需改为说明新回调 |
| `Samples/DataViewer/main.cpp` | 替换当前占位骨架，实现上述表格                          |

不新增控件类型，不引入独立表格类；表格逻辑留在 Sample 内。

## 8. 验证计划

- 按项目约定：只编译 `DUI/DUI.vcxproj` 的 Debug + Release，要求零警告。
- **不编译 Samples/示例工程**，由你自行编译验证示例。
- 不做运行验证、截图或临时调试脚本，除非你另行要求。

## 9. 待审确认点

1. `OnScrollChanged` 签名是否接受 `std::function<void(Scroller*, Vec2, Vec2)>`？
2. 四个 `Scroller` 的滚动条厚度设 0、只在 body 显示滚动条，是否接受？
3. 默认 300 行 × 12 列、删除真删并保留滚动位置，是否确认？
4. 是否同意把 `Doc/Event.md` 中“`Scroller` 没有自己的事件 API”改为新回调说明？

确认后我再按本文件实现。
