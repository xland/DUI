// ============================================================================
//  DUI/Core/Clipboard.cpp — 系统剪贴板的 Win32 实现
// ============================================================================

#include "Core/Clipboard.h"

#include <cstring>

#include <windows.h>
#include <shellapi.h>   // DragQueryFileW / CF_HDROP
#include <objidl.h>     // IStream（WIC PNG 编码）
#include <wincodec.h>   // WIC：剪贴板 "PNG" 注册格式

// WIC 是系统库（与 Graphics/ImageCodec.cpp 同一做法：随编译单元携带链接指令）。
#pragma comment(lib, "windowscodecs.lib")

#ifndef CF_DIBV5
#define CF_DIBV5 17
#endif

namespace dui {

namespace {

// WIC 工厂（进程级；首次写剪贴板 PNG 时创建）。COM 初始化与 ImageCodec.cpp
// 一致：已在别的模式初始化时 RPC_E_CHANGED_MODE 不影响后续工厂创建。
IWICImagingFactory* WicFactory() {
    static IWICImagingFactory* factory = []() -> IWICImagingFactory* {
        static const HRESULT comInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        (void)comInit;
        IWICImagingFactory* f = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) {
            return nullptr;
        }
        return f;
    }();
    return factory;
}

// BGRA8（顶向下、straight alpha）→ PNG 字节流。剪贴板 "PNG" 注册格式供浏览器 /
// Electron 应用（微信、飞书等新版客户端）读取。
bool EncodePng(const Clipboard::Image& img, std::vector<uint8_t>& out) {
    out.clear();
    IWICImagingFactory* factory = WicFactory();
    if (factory == nullptr) return false;
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || stream == nullptr) return false;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    bool ok = false;
    do {
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
            encoder == nullptr)
            break;
        if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(encoder->CreateNewFrame(&frame, &props))) break;
        if (FAILED(frame->Initialize(props))) break;
        if (FAILED(frame->SetSize(img.width, img.height))) break;
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&fmt))) break;
        if (!IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA)) break;
        const UINT stride = img.width * 4;
        if (FAILED(frame->WritePixels(img.height, stride, stride * img.height,
                                      const_cast<uint8_t*>(img.pixels.data()))))
            break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(encoder->Commit())) break;

        STATSTG stat{};
        if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) break;
        const SIZE_T size = static_cast<SIZE_T>(stat.cbSize.QuadPart);
        if (size == 0) break;
        HGLOBAL mem = nullptr;
        if (FAILED(GetHGlobalFromStream(stream, &mem)) || mem == nullptr) break;
        const void* p = GlobalLock(mem);
        if (p == nullptr) break;
        out.assign(static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + size);
        GlobalUnlock(mem);
        ok = true;
    } while (false);
    if (frame != nullptr) frame->Release();
    if (props != nullptr) props->Release();
    if (encoder != nullptr) encoder->Release();
    stream->Release();
    return ok;
}

// 头 + 像素拷进一块 GMEM_MOVEABLE 全局内存（SetClipboardData 的载荷形式）。
HGLOBAL AllocClipMem(const void* header, SIZE_T headerSize,
                     const uint8_t* pixels, SIZE_T pixelBytes) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, headerSize + pixelBytes);
    if (mem == nullptr) return nullptr;
    void* p = GlobalLock(mem);
    if (p == nullptr) {
        GlobalFree(mem);
        return nullptr;
    }
    std::memcpy(p, header, headerSize);
    if (pixelBytes != 0) {
        std::memcpy(static_cast<uint8_t*>(p) + headerSize, pixels, pixelBytes);
    }
    GlobalUnlock(mem);
    return mem;
}

// mime → 剪贴板格式 ID。文本不走这里（ReadText/WriteText 用 CF_UNICODETEXT）。
// "image/png" → 注册名 "PNG"（浏览器 / Office 写入剪贴板的既定注册名）；
// "image/dib" → CF_DIB；未知 mime 原样当注册格式名（mime 是 ASCII，逐字符拷贝）
UINT FormatOf(const char* mime) {
    if (mime == nullptr || mime[0] == '\0') return 0;
    if (std::strcmp(mime, "image/png") == 0) return RegisterClipboardFormatW(L"PNG");
    if (std::strcmp(mime, "image/dib") == 0) return CF_DIB;
    wchar_t name[128];
    size_t i = 0;
    for (; mime[i] != '\0' && i < 127; ++i) name[i] = static_cast<wchar_t>(mime[i]);
    name[i] = L'\0';
    return RegisterClipboardFormatW(name);
}

}  // namespace

// ---------------------------------------------------------------------------
// 图像（CF_DIB ↔ BGRA8）
// ---------------------------------------------------------------------------

// CF_DIB → BGRA8（straight alpha、顶向下）。仅支持标准 BGRA 布局：
// 32bpp（BI_RGB / BI_BITFIELDS 标准掩码）与 24bpp（BI_RGB）；
// 系统会从 CF_DIBV5 自动合成 CF_DIB，故 DIBV5 来源同样覆盖
bool DecodeDib(const void* data, SIZE_T size, Clipboard::Image& out) {
    if (data == nullptr || size < sizeof(BITMAPINFOHEADER)) return false;
    const auto* bi = static_cast<const BITMAPINFOHEADER*>(data);
    const int32_t height = bi->biHeight;
    const uint32_t width = static_cast<uint32_t>(bi->biWidth);
    const uint32_t bpp = static_cast<uint32_t>(bi->biBitCount);
    if (width == 0 || height == 0 || width > 0x100000u) return false;
    if (bpp != 32 && bpp != 24) return false;
    if (bi->biCompression != BI_RGB && bi->biCompression != BI_BITFIELDS) return false;

    const bool topDown = height < 0;
    const uint32_t rows = topDown ? static_cast<uint32_t>(-height) : static_cast<uint32_t>(height);
    const SIZE_T stride = (static_cast<SIZE_T>(width) * bpp + 31) / 32 * 4;   // 行 4 字节对齐
    SIZE_T offset = static_cast<SIZE_T>(bi->biSize);
    if (bi->biClrUsed != 0) {
        offset += static_cast<SIZE_T>(bi->biClrUsed) * 4;
    } else if (bpp <= 8) {
        offset += (SIZE_T(1) << bpp) * 4;
    }
    if (bi->biCompression == BI_BITFIELDS && bi->biSize == sizeof(BITMAPINFOHEADER)) {
        offset += 12;   // V1 头的三个掩码 DWORD 跟在头后
    }
    if (offset >= size) return false;

    const uint8_t* base = static_cast<const uint8_t*>(data) + offset;
    if (static_cast<SIZE_T>(rows) * stride > size - offset) return false;

    out.width = width;
    out.height = rows;
    out.pixels.resize(static_cast<size_t>(width) * rows * 4);

    for (uint32_t y = 0; y < rows; ++y) {
        const uint32_t srcRow = topDown ? y : rows - 1 - y;   // 底向上 DIB → 顶向下像素
        const uint8_t* src = base + static_cast<SIZE_T>(srcRow) * stride;
        uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * width * 4;
        if (bpp == 32) {
            std::memcpy(dst, src, static_cast<size_t>(width) * 4);
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4 + 0] = src[x * 3 + 0];
                dst[x * 4 + 1] = src[x * 3 + 1];
                dst[x * 4 + 2] = src[x * 3 + 2];
                dst[x * 4 + 3] = 255;
            }
        }
    }

    // BI_RGB DIB 的 alpha 常不被写源填写（全 0）→ 全 0 视为不透明
    if (bpp == 32) {
        bool alphaUsed = false;
        for (size_t i = 3; i < out.pixels.size(); i += 4) {
            if (out.pixels[i] != 0) { alphaUsed = true; break; }
        }
        if (!alphaUsed) {
            for (size_t i = 3; i < out.pixels.size(); i += 4) out.pixels[i] = 255;
        }
    }
    return true;
}

bool Clipboard::ReadImage(Image& out) {
    out = Image{};
    if (!OpenClipboard(nullptr)) return false;
    bool ok = false;
    if (HANDLE h = GetClipboardData(CF_DIB)) {
        if (void* p = GlobalLock(h)) {
            ok = DecodeDib(p, GlobalSize(h), out);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return ok;
}

bool Clipboard::WriteImage(const Image& img) {
    if (img.width == 0 || img.height == 0) return false;
    const SIZE_T pixelBytes = static_cast<SIZE_T>(img.width) * img.height * 4;
    if (img.pixels.size() < pixelBytes) return false;

    // 同时提供三种格式（与旧版一致的多格式策略，兼容各类粘贴目标）：
    //   1) CF_DIBV5：带 alpha 掩码与 sRGB 色彩空间头 —— Office / 微信 / WPS /
    //      Illustrator 等原生应用优先读取；
    //   2) CF_DIB：旧式 32bpp BI_RGB 顶向下 DIB —— 只认 CF_DIB 的传统程序兜底；
    //   3) "PNG" 注册格式：浏览器 / Electron 应用读取。
    // 像素均为 BGRA8（straight alpha、顶向下）。

    BITMAPV5HEADER v5{};
    v5.bV5Size = sizeof(BITMAPV5HEADER);
    v5.bV5Width = static_cast<LONG>(img.width);
    v5.bV5Height = -static_cast<LONG>(img.height);   // 负高 = 顶向下
    v5.bV5Planes = 1;
    v5.bV5BitCount = 32;
    v5.bV5Compression = BI_BITFIELDS;                // 让接收端识别 alpha
    v5.bV5SizeImage = static_cast<DWORD>(pixelBytes);
    v5.bV5RedMask = 0x00FF0000u;
    v5.bV5GreenMask = 0x0000FF00u;
    v5.bV5BlueMask = 0x000000FFu;
    v5.bV5AlphaMask = 0xFF000000u;
    v5.bV5CSType = LCS_sRGB;
    v5.bV5Intent = LCS_GM_GRAPHICS;
    HGLOBAL memV5 = AllocClipMem(&v5, sizeof(v5), img.pixels.data(), pixelBytes);

    BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(BITMAPINFOHEADER);
    bi.biWidth = static_cast<LONG>(img.width);
    bi.biHeight = -static_cast<LONG>(img.height);   // 负高 = 顶向下
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    bi.biSizeImage = static_cast<DWORD>(pixelBytes);
    HGLOBAL memDib = AllocClipMem(&bi, sizeof(bi), img.pixels.data(), pixelBytes);

    std::vector<uint8_t> png;
    HGLOBAL memPng = nullptr;
    if (EncodePng(img, png) && !png.empty()) {
        memPng = AllocClipMem(nullptr, 0, png.data(), png.size());
    }
    if (memV5 == nullptr && memDib == nullptr && memPng == nullptr) return false;

    // OpenClipboard 可能被其他程序瞬时占用（剪贴板历史 / 粘贴监控等）：短时重试。
    bool opened = false;
    for (int i = 0; i < 8 && !opened; ++i) {
        opened = OpenClipboard(nullptr) != FALSE;
        if (!opened) Sleep(10);
    }
    if (!opened) {
        if (memV5 != nullptr) GlobalFree(memV5);
        if (memDib != nullptr) GlobalFree(memDib);
        if (memPng != nullptr) GlobalFree(memPng);
        return false;
    }
    EmptyClipboard();
    // SetClipboardData 成功后系统接管 mem（置空避免误释放）；失败需自行释放
    bool ok = false;
    if (memV5 != nullptr) {
        if (SetClipboardData(CF_DIBV5, memV5) != nullptr) { memV5 = nullptr; ok = true; }
    }
    if (memDib != nullptr) {
        if (SetClipboardData(CF_DIB, memDib) != nullptr) { memDib = nullptr; ok = true; }
    }
    if (memPng != nullptr) {
        const UINT cfPng = RegisterClipboardFormatW(L"PNG");
        if (cfPng != 0 && SetClipboardData(cfPng, memPng) != nullptr) memPng = nullptr;
    }
    CloseClipboard();
    if (memV5 != nullptr) GlobalFree(memV5);
    if (memDib != nullptr) GlobalFree(memDib);
    if (memPng != nullptr) GlobalFree(memPng);
    return ok;
}

// ---------------------------------------------------------------------------
// 文件列表（CF_HDROP）
// ---------------------------------------------------------------------------

bool Clipboard::ReadFiles(std::vector<String>& out) {
    out.clear();
    if (!OpenClipboard(nullptr)) return false;
    bool ok = false;
    // CF_HDROP 句柄归系统所有：只读不 GlobalFree / GlobalUnlock。
    if (HANDLE h = GetClipboardData(CF_HDROP)) {
        const HDROP drop = static_cast<HDROP>(h);
        const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        out.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            const UINT n = ::DragQueryFileW(drop, i, nullptr, 0);
            std::vector<wchar_t> buf(static_cast<size_t>(n) + 1);
            ::DragQueryFileW(drop, i, buf.data(), static_cast<UINT>(buf.size()));
            out.emplace_back(buf.data());
        }
        ok = count > 0;
    }
    CloseClipboard();
    return ok;
}

// ---------------------------------------------------------------------------
// 文本（CF_UNICODETEXT）
// ---------------------------------------------------------------------------

bool Clipboard::ReadText(String& out) {
    out.clear();
    if (!OpenClipboard(nullptr)) return false;
    bool ok = false;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            out = p;
            GlobalUnlock(h);
            ok = true;
        }
    }
    CloseClipboard();
    return ok;
}

bool Clipboard::WriteText(const String& text) {
    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem == nullptr) return false;
    if (void* p = GlobalLock(mem)) {
        std::memcpy(p, text.c_str(), bytes);
        GlobalUnlock(mem);
    } else {
        GlobalFree(mem);
        return false;
    }
    if (!OpenClipboard(nullptr)) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    // SetClipboardData 成功后系统接管 mem；失败需自行释放
    const bool ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    if (!ok) GlobalFree(mem);
    CloseClipboard();
    return ok;
}

// ---------------------------------------------------------------------------
// 任意格式（mime + 字节载荷）
// ---------------------------------------------------------------------------

bool Clipboard::HasFormat(const char* mime) {
    const UINT fmt = FormatOf(mime);
    if (fmt == 0) return false;
    return IsClipboardFormatAvailable(fmt) != FALSE;
}

bool Clipboard::ReadFormat(const char* mime, std::vector<uint8_t>& bytes) {
    bytes.clear();
    const UINT fmt = FormatOf(mime);
    if (fmt == 0) return false;
    if (!OpenClipboard(nullptr)) return false;
    bool ok = false;
    if (HANDLE h = GetClipboardData(fmt)) {
        if (void* p = GlobalLock(h)) {
            // GlobalSize 是分配粒度（可能略大于逻辑长度），读取按上界安全
            const SIZE_T size = GlobalSize(h);
            bytes.assign(static_cast<const uint8_t*>(p),
                         static_cast<const uint8_t*>(p) + size);
            GlobalUnlock(h);
            ok = !bytes.empty();
        }
    }
    CloseClipboard();
    return ok;
}

bool Clipboard::WriteFormat(const char* mime, const void* data, uint32_t size) {
    if (data == nullptr || size == 0) return false;
    const UINT fmt = FormatOf(mime);
    if (fmt == 0) return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (mem == nullptr) return false;
    if (void* p = GlobalLock(mem)) {
        std::memcpy(p, data, size);
        GlobalUnlock(mem);
    } else {
        GlobalFree(mem);
        return false;
    }
    if (!OpenClipboard(nullptr)) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(fmt, mem) != nullptr;
    if (!ok) GlobalFree(mem);
    CloseClipboard();
    return ok;
}

}  // namespace dui
