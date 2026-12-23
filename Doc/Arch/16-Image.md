# 图像

面向使用者的完整指南见 [Image.md](../Image.md)（图像控件、尺寸与 DPI、富文本插图、剪贴板与 data URI）。

相关：[10-Rendering.md](./10-Rendering.md)（批与呈现）、[11-Text.md](./11-Text.md)（字形图集，同构的"CPU 侧数据在 UI、GPU 侧资源在 Graphics"分层）、[04-Layout.md](./04-Layout.md)（自然尺寸与布局）、[12-Windowing.md](./12-Windowing.md)（DPI）。

---

## 1. 能力与边界

| 项 | 现状 |
| --- | --- |
| 支持格式 | **Windows 默认能解码的**：`PNG / JPEG / BMP / DIB / GIF（含动画）/ TIFF / ICO` 等（取决于系统安装的 WIC 解码器）；矢量 `SVG` 由 `dui::Svg` 走 Direct2D 内置解析（见 §4.4） |
| 动画 | `Image::LoadAnimatedFile` / `Gif::LoadFile` 支持 GIF 多帧（disposal 合成 + 帧延迟）；`dui::Gif` 提供 `Pause/Play/Stop/SetLoopCount`，默认无限循环；`Image` 的静态接口仍只取第 0 帧 |
| 不支持 | Windows 解不了的格式（WebP / AVIF 等）；浏览器级 SVG（`<text>` / 滤镜 / CSS 等，见 §4.4）；TIFF 多帧 / APNG 等其它动画格式 |
| 缩放 | 默认**自然尺寸**显示；显式给 `Width`/`Height` 时按 **contain**（等比缩放 + 居中）适配，图像永不变形 |
| 圆角 / 遮罩 | 不支持（图像按矩形贴图，无 SDF 裁形） |
| 多倍图 | 不支持（只有 1 倍图；高 DPI 下按物理像素 1:1 显示，见 §4） |

---

## 2. 分层与数据流

```
dui::Image / dui::Gif (UI 层)
   │  LoadFile / LoadMemory / LoadAnimatedFile
   ▼
graphics::DecodeImageFile / DecodeAnimatedImageFile (Graphics 层, WIC)  →  BGRA8 像素（straight alpha）
   │
   ▼
graphics::TextureStore::Register()   ← CPU 侧像素存这里（shared_ptr 句柄由控件持有）
   │
   │  App 层每帧：TextureStore::Sync(device)
   ▼
Device::UploadImage()  →  ID3D11Texture2D（B8G8R8A8_UNORM）+ SRV
   │
   ▼
Painter::AddImageQuad()  →  图像批（独立顶点格式 ImageVertex，PS 换成彩色纹理采样）
```

- **UI 层不碰 D3D**：控件只持有 `std::shared_ptr<void>`（指向 `graphics::ImageTexture`，公共头不引入 windows.h —— 与 `TextBox::para_` 的 pimpl 模式一致）。
- **WIC 在 Graphics 层**：解码是平台能力（WIC 是系统组件），放 Graphics 层避免 UI 层直接依赖 Windows API（01-Layering §1）。
- **纹理仓库是进程级单例**（`graphics::TextureStore::Instance()`），与字形图集同构：CPU 侧数据在 UI 层，GPU 侧资源在 Graphics 层，App 层每帧同步一次。
- **动画链路**：`Image` 持有帧序列并向 `AnimationClock` 登记 → App 层窗口定时器按节拍唤醒 → 按帧延迟切帧时只替换同一 `ImageTexture` 的像素并标脏 → `TextureStore::Sync` 用同一 id 更新 GPU 纹理（`Device::UploadImage` 复用纹理 + `UpdateSubresource`）。不重复 `Register`，否则每帧都会新建 GPU 纹理。这是**帧/内容动画**，不经过样式系统；属性补间另见 [05-Animation.md](./05-Animation.md)。

### 2.1 链接

WIC 的 import lib 在 SDK 里叫 **`windowscodecs.lib`**（没有 `wincodec.lib`），且不在 MSVC 默认链接列表里。做法：在 `Graphics/ImageCodec.cpp` 里 `#pragma comment(lib, "windowscodecs.lib")` 随该编译单元携带链接指令 —— 不必改根目录 `DUI.props` 的公共编译基线（它同时提供 `CLSID_WICImagingFactory` / `IID_IWICImagingFactory` 符号）。

---

## 3. 绘制批

- 顶点格式**独立于字形批**（`ImageVertex`：pos + uv + 局部坐标 + 胶囊遮罩 + color，48 B/顶点）→ 自有 `vsI_` / `layoutI_` / `psI_`（`kPSI`：采样彩色纹理 × 颜色 → 预乘输出，ADR-013）。
- 采样器：字形用 POINT（1:1 像素对齐），图像用 **LINEAR**（图像常被缩放绘制）。
- 发射期段合并键含 `resource`（纹理 id），跨纹理自然断段并切换 SRV —— 与字形按图集页分组同构（不再需要 `ImageGroup`）。
- 图像是七类 `PaintOp` 之一（Rect / Glyph / Shape / Image / Gradient / Mosaic / Poly），按收集顺序发射与提交，不再固定排在形状批之后。
- **遮罩**：图像批支持**胶囊遮罩**（线段 + 半径 → 圆头粗线），用于橡皮擦 / 马赛克的自由涂抹笔画；原先的椭圆遮罩已被胶囊遮罩取代。

### 3.1 z 序

B2 有序显示列表落地后，单元内段顺序 = 指令顺序（10-Rendering §6.1），图像与兄弟元素的 z 序天然正确。旧固定批序时代 `App/Frame.cpp` 里 `Kind::Image` 单独切绘制单元的绕法已删除（M5.19）：图像与兄弟同单元按树序提交，少了两个多余的单元边界，也就少了两次断段。

---

## 4. DPI

- 自然尺寸 = 图像像素尺寸 ÷ 当前 DPI 缩放（`StyleContext::scale`）→ 100% 下 1 图像像素 = 1 物理像素，**跨 DPI 不糊**。
- 绘制时纹理铺满内容盒 → 物理尺寸 = 布局尺寸 × scale。
- `StyleContext` 新增 `scale` 字段（遍历期 DPI 缩放），由 `RunLayout(root, sizeDip, scale)` 灌入（App 层传 `native.Scale()`）。
- 不做多倍图（`@2x`）挑选：跨 DPI 时同一张图按物理像素 1:1 显示，密度不足时由线性插值兜底。

## 4.1 布局与适配

图像控件有两个特殊处理（`UI/Layout.cpp` + `UI/Image.cpp`），避免图像被布局拉伸变形：

1. **不被交叉轴 Stretch 拉满**：`AlignItems` 默认 Stretch 会把子项交叉轴拉满 → 图像会被横向拉宽。`Kind::Image` 子项未显式给该轴尺寸时，交叉轴用**自然尺寸**（显式给了 `Width`/`Height` 才按用户尺寸铺开）。
2. **不参与主轴收缩**：空间不足时 flex-shrink 会压缩子项高度 → 图像被压扁。`Kind::Image` 子项从收缩计算中排除（保持自然尺寸，空间不足时溢出而非变形）。
3. **绘制按 contain 等比居中**：`Image::OnPaint` 把纹理按 `min(盒宽/自然宽, 盒高/自然高)` 等比缩放后居中绘制 —— 即便盒子比例与图像不同（用户显式给了宽高），图像内容也不变形。

## 4.2 GIF 动画

- **解码**：`Graphics/ImageCodec.cpp` 用 WIC `GetFrameCount` / `GetFrame(i)` 取帧，`IWICMetadataQueryReader` 读 `/logscrdesc/Width,Height`（逻辑屏幕）、`/imgdesc/Left,Top`（局部帧偏移）、`/grctlext/Delay`（单位 10ms）、`/grctlext/Disposal`。**LZW / 调色板 / 容器解析由 WIC 负责**，框架只实现动画语义。
- **合成**：disposal 0/1 保留画布、2 把该帧区域清成透明背景、3 恢复叠加前的画布快照；局部帧按偏移叠加，透明像素（`alpha=0`）保留历史内容。每帧输出逻辑屏幕全尺寸 BGRA8，因此所有帧尺寸一致，contain 与纹理更新都不需要特殊处理。
- **播放**：UI 层统一 ticker（`AnimationClock`）同时驱动帧动画、光标闪烁与命令式属性动画（[05-Animation.md](./05-Animation.md) §5），App 层只启停**一个**窗口定时器：有帧动画或属性动画时 20ms 节拍、只有闪烁时 500ms，最小化 / 空闲停表。各 `Image` 用绝对时刻判断自己是否到点，多个不同延迟的 GIF 互不影响。`Delay` 为 0/1 时按浏览器惯例兜到 100ms。播放中的控件在 `AnimationClock` 中**唯一登记**（`Add` 去重）；`Tick` 用快照遍历，达到循环上限时返回结束标记由 ticker 集中注销，不在遍历中改注册表。
- **代价**：内存 ≈ 帧数 × 逻辑屏幕宽 × 高 × 4；每次切帧整张 `UpdateSubresource`。长动画 / 大图需改成按需解码。

## 4.3 播放控制（`dui::Gif`）

`dui::Gif` 是 `dui::Image` 的薄派生控件：帧解码、纹理复用、contain、布局与统一 ticker 全部继承，只承载播放状态机的公共 API。帧状态结构（`Animation`）留在 `UI/Image.cpp`，`Image` 提供 4 个 protected 播放原语，`Gif` 只做转发 —— 公共头不暴露内部结构，也不重复帧播放逻辑。

| 方法 | 语义 |
| --- | --- |
| `Pause()` | 停当前帧、保留游标、从 ticker 注销（暂停期间不空转） |
| `Play()` | 从暂停处继续；`nextTickMs` 清零重新起算，跳过暂停时长。已播完设定轮数时从头重播 |
| `Stop()` | 回首帧、重置已完成轮数、注销；**保留帧序列**，`Play()` 可从头重播 |
| `SetLoopCount(n)` | `0` = 无限（默认）；`n > 0` 播完 n 轮停在最后一帧并注销。可在加载前设置，改值立即生效但不重置当前轮 |

- `LoadFile` 与 `LoadAnimatedFile` 都是虚函数，且在 `Gif` 上等价（统一走多帧解码），避免经 `Image*` 调用时静默退化成静态单帧；单帧图退化为静态显示。
- **不解析 GIF 文件内的 Netscape 循环次数**（`DecodedAnimation` 无该字段）：循环次数只由 `SetLoopCount` 控制，默认无限。
- 明确不做：帧完成回调、seek、逐帧事件、播放速度调节。
- 完整交互演示见 `Samples/Image`（`Pause` / `Play` / `Stop` / `SetLoopCount` 按钮 + 状态反馈）。

## 4.4 SVG（`dui::Svg`）

- **能力来源**：WIC 没有系统内置 SVG 解码器；Windows 内置的是 Direct2D 的 `ID2D1DeviceContext5::CreateSvgDocument` / `DrawSvgDocument`（`d2d1_3.h`，Win10 1703+，与 ADR-009 基线一致）。`d2d1.lib` 随 `Graphics/SvgRaster.cpp` 携带链接指令，仍是系统组件、无第三方依赖。
- **链路**：`Graphics/SvgRaster.cpp` 把 SVG 按目标像素尺寸画到 D2D 位图 → `CopyFromBitmap` 到 `CPU_READ` 位图后 `Map` 读回 → 预乘 alpha 转 straight（PS 里再预乘，ADR-013）→ `TextureStore::Register` → 现有图像批。D2D 的 `CPU_READ` 不能与 `TARGET` 组合，故需要两张位图。**渲染核心（D3D11 / 四批顶点 / 交换链）零改动**。
- **UI 层不碰 Win32**：文件读取（`ReadSvgFile`）也放 Graphics 层；`Svg` 只持有原始 SVG 字节。
- **矢量清晰度**：加载时不立即光栅（此时布局未跑、还不知道显示尺寸）；`Svg::OnPaint` 按内容盒 DIP × `scale` 生成纹理，尺寸或 DPI 变化才重做，稳态零开销。纹理同步从帧首移到收集之后、Render 之前，保证新纹理当帧上传。
- **固有尺寸**：取根 `<svg>` 的 `viewBox`（其次 `width` / `height`），单位按 DIP；都没有时默认 24×24，也可用 `Style().Width()/Height()` 显式指定。`MeasureContent` 不依赖纹理，首次布局就有尺寸。
- **图标级子集**（官方明确）：支持 `svg/g/path/rect/circle/ellipse/line/polygon/polyline/use/defs/clipPath/linearGradient/radialGradient/stop/image` 等元素与 `fill/stroke/transform/viewBox/preserveAspectRatio` 等 presentation 属性；**不支持** `<text>`、`<filter>`、`<mask>`、`<pattern>`、`<style>`/CSS、动画、外部资源，`<image>` 仅接受 base64 内联。
- **静默降级**：遇到不支持的元素/属性会被忽略、其余内容尽量渲染且**不报错**，`LastError()` 拿不到线索。导出规范：文字转路径、不用滤镜/蒙版、不用 CSS。
- **长度单位**：1703 只支持无单位值和百分比；`px/pt/pc/cm/mm/in` 要 1709，`em/ex` 一直不支持。示例素材因此只用无单位值。
- 需要浏览器级 SVG 兼容时微软建议改用 WebView，那违背轻量/无依赖约束，不做。

---

## 5. 已知限制

1. 只有 contain 一种适配（等比缩放 + 居中）；没有 `cover` / `fill` / `object-position`。
2. 无圆角、阴影、遮罩（图像走的是纹理采样路径，没有 SDF 裁形）。
3. 动画仅支持 GIF；不解析文件内 Netscape 循环次数（由 `Gif::SetLoopCount` 覆盖，默认无限）；`Image::LoadFile` / `LoadMemory` 等静态接口仍只取第 0 帧，`Gif::LoadFile` 统一走多帧解码。
4. 纹理常驻显存直到控件释放（无 LRU 淘汰；字形图集有 LRU，见 11-Text §4）。
5. 图像元素无子元素（`dui::Image` 继承 `Element` 而非 `Panel`）。
6. SVG 只是图标级子集（见 §4.4）：不支持文字/滤镜/CSS，不支持项静默忽略；1703 上不支持带绝对单位的长度值。

---

## 6. 用法

```cpp
auto* img = root->AddChild<dui::Image>(dui::Style().Padding(6.f));
if (!img->LoadFile(L"logo.png")) {
    // 失败原因在 img->LastError()
}

auto* gif = root->AddChild<dui::Gif>(dui::Style().Width(320.f).Height(134.f));
if (!gif->LoadFile(L"demo.gif")) {
    // 失败原因在 gif->LastError()
}
gif->SetLoopCount(3);   // 播 3 轮后停在最后一帧；0 = 无限

auto* svg = root->AddChild<dui::Svg>(dui::Style().Width(96.f).Height(96.f));
if (!svg->LoadSvgFile(L"icon.svg")) {
    // 失败原因在 svg->LastError()
}
svg->LoadSvgMemory(kSvgBytes, kSvgSize);   // 也可从内存加载
```

- `LoadFile(const wchar_t*)` / `LoadFile(const String&)`：`Image` 为静态单帧；`Gif` 统一走多帧解码并自动播放。
- `LoadAnimatedFile(const wchar_t*)` / `LoadAnimatedFile(const String&)`：加载动画 GIF 并自动播放；在 `Gif` 上与 `LoadFile` 等价。
- `dui::Gif` 的 `Pause()` / `Play()` / `Stop()` / `SetLoopCount()`：见 §4.3。
- `dui::Svg` 的 `LoadSvgFile(const wchar_t*/const String&)` / `LoadSvgMemory(const void*, uint32_t)`：见 §4.4；`IntrinsicSize()` 返回 viewBox 固有尺寸（DIP）。
- `LoadMemory(const void*, uint32_t)`：从内存加载（格式由内容嗅探）。
- `Clear()`：清除图像并停止动画（GPU 纹理在下一次纹理同步时回收）。
- `PixelWidth() / PixelHeight()`：图像像素尺寸。
- `Prop::Opacity` 由绘制层统一折进累计不透明度（自身与祖先链），纹理按该因子淡出；`Prop::Padding` 决定内容盒（图像画在内容盒内）。
