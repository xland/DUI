// ============================================================================
//  DUI/Graphics/Device.h — D3D11 设备与交换链（内部头，不进 DUI.h）
//
//  为什么单独成头：Device 的成员全是 D3D11 / DXGI / DirectComposition 类型，
//  必须包含 <d3d11.h>。而 d3d11.h 会经 rpc.h → rpcndr.h 引入
//  `#define small char` 这类 MIDL 遗留宏 —— 公共头一旦带上它，业务代码里
//  任何叫 small 的变量都会变成 char（Samples/Image 就踩过这个坑）。
//  故公共的 Graphics.h 只留 Painter / 顶点指令 / TextureStore（纯 C++），
//  D3D 设备留在本内部头，由 App 层使用。
//
//  对齐已定决策：ADR-001（D3D11 + DXGI）、ADR-010（DirectComposition）、
//  ADR-013（BGRA8、预乘 Alpha、立即 Present）。
// ============================================================================
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>

#include <vector>

#include "Core/Core.h"
#include "Graphics/Graphics.h"

namespace dui::graphics {

class Device {
public:
    Device() = default;
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    // transparent = true → PREMULTIPLIED + 全透明清屏，背景可透视桌面（ADR-010）；
    // 默认 false → IGNORE + 不透明清屏，视觉与普通窗口一致。
    bool Init(HWND hwnd, bool transparent, String& error);

    // 幂等：尺寸未变直接返回。DPI 变化与窗口缩放共用此入口（12-Windowing §5）
    void Resize(const Vec2& clientPx);

    Painter& GetPainter() noexcept { return painter_; }
    // 清屏 + 按指令顺序发射顶点并提交（scale 用于 DIP → 物理像素换算）
    void Render(const DrawUnit* units, uint32_t unitCount, float scale);
    // 离屏渲染：把绘制单元渲染到 w×h 的离屏 RT 并读回 BGRA8。
    // 走的是与窗口渲染**同一条管线**（收集 → 发射 → 提交），只是目标换成离屏
    // 纹理；读回后逐行翻转（D3D 纹理底向上 → 业务约定顶向下）并反预乘，
    // 输出 stride = w*4 的 straight alpha 像素。
    bool RenderToTexture(const DrawUnit* units, uint32_t unitCount, float scale,
                          uint32_t w, uint32_t h, std::vector<uint8_t>& outBgra);
    // 全时立即提交（ADR-013，2026-11 修订）：不等 vblank，主循环不阻塞在 VSync 上。
    void Present();

    // 运行时绘制程序：按 ProgramId 懒编译/缓存 VS/PS/layout/sampler；未启用的
    // program 不编译、对应指令直接跳过。prewarm=true 时 Enable 阶段即编译。
    bool EnablePaintProgram(ProgramId id, bool prewarm, String& error);
    bool HasPaintProgram(ProgramId id) const noexcept {
        return id < kMaxPaintPrograms && (enabledPrograms_ & (uint64_t{1} << id)) != 0;
    }
    // 首次使用时懒初始化（失败记忆，不每帧重试）；绑定在提交期调用。
    bool EnsurePaintProgram(ProgramId id, String& error);
    void BindPaintProgram(ProgramId id);
    const String& LastError() const noexcept { return lastError_; }

    // 字形图集页（R8）：创建或全量更新；页被 LRU 整页释放后调 Release
    void UploadGlyphPage(uint32_t id, uint32_t w, uint32_t h, const uint8_t* bits);
    void ReleaseGlyphPage(uint32_t id);
    // 本设备是否已持有该页 / 图像（进程级图集的 dirty 标志对所有设备共享，
    // 新设备的首次渲染须靠它判定"缺资源"并全量补传，见 Frame.cpp / TextureStore::Sync）
    bool HasGlyphPage(uint32_t id) const noexcept;
    bool HasImage(uint32_t id) const noexcept;

    // 图像纹理（BGRA8）：创建或全量更新；控件释放纹理后由 TextureStore 调 Release
    void UploadImage(uint32_t id, uint32_t w, uint32_t h, const uint8_t* bgra);
    void ReleaseImage(uint32_t id);

    // 清理本设备上"全局资源已回收但本设备纹理仍在"的残留（多窗口场景）。
    // 每个 Device 每帧渲染前调用：页 id 不在图集、纹理 id 不在仓库 → 释放。
    // 替代原来"淘汰/回收只通知当前 Device"的做法，避免其它窗口的 GPU 资源泄漏。
    void PruneStaleResources();

private:
    bool CreateSizeDependent(const Vec2& clientPx, String& error);
    void EnsureVertexBuffer(uint32_t vertexCount);
    ID3D11ShaderResourceView* FindGlyphSrv(uint32_t id);
    ID3D11ShaderResourceView* FindImageSrv(uint32_t id);
    // 发射 + 提交到指定渲染目标（窗口路径与离屏路径共用同一份代码）
    bool RenderToTarget(const DrawUnit* units, uint32_t unitCount, float scale,
                         ID3D11RenderTargetView* rtv, float rtW, float rtH, float clearAlpha);
    // 离屏 RT + staging（按尺寸缓存复用；尺寸变了才重建）
    bool EnsureOffscreen(uint32_t w, uint32_t h);
    void ReleaseOffscreen();

    ID3D11Device*           dev_ = nullptr;
    ID3D11DeviceContext*    ctx_ = nullptr;
    IDXGISwapChain1*        swap_ = nullptr;
    // DirectComposition 视觉树：所有窗口内容都经它交给 DWM 合成（ADR-010）
    IDCompositionDevice*    dcompDevice_ = nullptr;
    IDCompositionTarget*    dcompTarget_ = nullptr;
    IDCompositionVisual*    dcompVisual_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    ID3D11VertexShader*     vs_ = nullptr;
    ID3D11PixelShader*      ps_ = nullptr;
    ID3D11InputLayout*      layout_ = nullptr;
    ID3D11Buffer*           vb_ = nullptr;
    ID3D11Buffer*           ib_ = nullptr;
    ID3D11Buffer*           cb_ = nullptr;
    ID3D11Buffer*           cbClip_ = nullptr;   // b1：per-unit 圆角裁剪 SDF
    ID3D11BlendState*       blend_ = nullptr;
    ID3D11RasterizerState*  raster_ = nullptr;
    // 字形管线（图集采样批）
    ID3D11VertexShader*     vsG_ = nullptr;
    ID3D11PixelShader*      psG_ = nullptr;
    ID3D11InputLayout*      layoutG_ = nullptr;
    ID3D11SamplerState*     sampler_ = nullptr;
    ID3D11BlendState*       blendGlyph_ = nullptr;   // 字形专用：dst 因子取 1 - 覆盖率（逐通道）
    // 形状管线（SDF 图元批）
    ID3D11VertexShader*     vsS_ = nullptr;
    ID3D11PixelShader*      psS_ = nullptr;
    ID3D11InputLayout*      layoutS_ = nullptr;
    // 渐变管线（LUT 采样 + 圆角矩形 SDF 裁形）：独立顶点格式 GradientVertex。
    // 三个 sampler 对应 spread：CLAMP=Pad / WRAP=Repeat / MIRROR=Reflect。
    ID3D11VertexShader*     vsGrad_ = nullptr;
    ID3D11PixelShader*      psGrad_ = nullptr;
    ID3D11InputLayout*      layoutGrad_ = nullptr;
    ID3D11SamplerState*     samplerGrad_[3] = {nullptr, nullptr, nullptr};
    struct GlyphPageTex {
        uint32_t id = 0;
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
    };
    struct ImageTex {
        uint32_t id = 0;
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
    };
    std::vector<GlyphPageTex> pages_;
    std::vector<ImageTex> images_;
    // 运行时绘制程序：每 Device 一份 GPU 对象缓存 + 启用位（ProgramId 直接当下标）
    struct ProgramSlot {
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11InputLayout* layout = nullptr;
        ID3D11SamplerState* sampler = nullptr;
        bool ready = false;
        bool failed = false;
    };
    ProgramSlot programs_[kMaxPaintPrograms];
    uint64_t enabledPrograms_ = 0;
    String lastError_;
    // 离屏渲染（导出 / 离屏合成）：RT + staging，按尺寸缓存复用
    ID3D11Texture2D*         offscreenTex_ = nullptr;
    ID3D11RenderTargetView*  offscreenRtv_ = nullptr;
    ID3D11Texture2D*         offscreenStaging_ = nullptr;
    uint32_t offscreenW_ = 0, offscreenH_ = 0;
    // 发射期缓冲：段描述符 + 单元段范围前缀（单元 i 的段为 [first[i], first[i+1])）
    std::vector<EmittedSegment> segments_;
    std::vector<uint32_t> unitFirstSeg_;
    uint32_t vbCapacity_ = 0;
    bool     transparent_ = false;
    float    width_ = 0.f;
    float    height_ = 0.f;
    // PerFrame 常量（g_rtSize）里已写入的目标尺寸：与当前渲染目标一致时才无需刷新。
    float    cbW_ = 0.f, cbH_ = 0.f;
    Painter  painter_;
};

}  // namespace dui::graphics
