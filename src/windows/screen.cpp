#include "screen.hpp"
#include "scale.hpp"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <cstring>
#include <optional>

namespace slate {
namespace {
// Taking more samples than the graphics card's own filter keeps small text readable when
// the picture shrinks. When it grows, pixels keep their sharp edges.
constexpr char shaders[] = R"(
cbuffer Place : register(b0) { float4 area; float2 size; float2 ratio; };
Texture2D image : register(t0);
SamplerState linearly : register(s0);
struct Corner { float4 at : SV_Position; float2 uv : TEXCOORD; };
Corner corner(uint i : SV_VertexID) {
    float2 c = float2(i & 1, i >> 1);
    Corner v;
    v.at = float4(lerp(area.xy, area.zw, c), 0, 1);
    v.uv = c;
    return v;
}
float4 picture(Corner v) : SV_Target {
    float2 p = v.uv * size;
    if (ratio.x <= 1) {
        float2 middle = floor(p) + 0.5, off = p - middle, flat = 0.5 - 0.5 * ratio;
        off = (off - clamp(off, -flat, flat)) / ratio;
        return float4(image.SampleLevel(linearly, (middle + off) / size, 0).rgb, 1);
    }
    int n = (int)min(ceil(ratio.x), 6);
    float3 sum = 0;
    [loop] for (int y = 0; y < n; ++y)
        [loop] for (int x = 0; x < n; ++x)
            sum += image.SampleLevel(linearly, (p + ((float2(x, y) + 0.5) / n - 0.5) * ratio) / size, 0).rgb;
    return float4(sum / (n * n), 1);
}
float4 sprite(Corner v) : SV_Target { return image.SampleLevel(linearly, v.uv, 0); }
)";
struct Constants {
    float area[4], size[2], ratio[2];
};
bool good(HRESULT r) {
    return SUCCEEDED(r);
}
// Where the remote pointer goes in the window. The remote screen has this size.
Rect spot(const Surface::Layout& l, const Surface::Pointer& p, int width, int height) {
    const auto& s = *p.shape;
    const double sx = double(l.target.w) / width, sy = double(l.target.h) / height;
    return {l.target.x + int((p.x - s.x) * sx), l.target.y + int((p.y - s.y) * sy),
            std::max(1, int(s.w * sx)), std::max(1, int(s.h * sy))};
}
// The three colors with this part of their strength, in 1/255.
Pixel faded(Pixel c, Pixel strength) {
    const auto part = [&](int shift) { return ((c >> shift & 255) * strength + 127) / 255 << shift; };
    return part(16) | part(8) | part(0);
}
void allowMessages() {
    // Drawing can need an answer from this thread's windows.
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 1, QS_SENDMESSAGE);
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}
} // namespace

struct Surface::Gpu {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<IDXGIFactory2> factory;
    Com<IDXGISwapChain1> chain;
    Com<ID3D11RenderTargetView> target;
    Com<ID3D11VertexShader> corner;
    Com<ID3D11PixelShader> picture, sprite;
    Com<ID3D11SamplerState> sampler;
    Com<ID3D11BlendState> blend;
    Com<ID3D11Buffer> constants;
    Com<ID3D11Texture2D> image, arrow;
    Com<ID3D11ShaderResourceView> imageView, arrowView;
    std::shared_ptr<const CursorShape> arrowShape;
    int w = 0, h = 0, imageW = 0, imageH = 0;
    UINT flags = 0;

    bool start(HWND window) {
        const auto create = procedure<PFN_D3D11_CREATE_DEVICE>(L"d3d11.dll", "D3D11CreateDevice");
        const auto compile = procedure<pD3DCompile>(L"d3dcompiler_47.dll", "D3DCompile");
        if (!create || !compile) return false;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                            D3D_FEATURE_LEVEL_10_0};
        if (!good(create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                         3, D3D11_SDK_VERSION, device.out(), nullptr, context.out())))
            return false;
        auto dxgi = device.as<IDXGIDevice1>();
        Com<IDXGIAdapter> adapter;
        if (!dxgi || !good(dxgi->GetAdapter(adapter.out()))) return false;
        DXGI_ADAPTER_DESC about{};
        adapter->GetDesc(&about);
        // Microsoft's own adapter calculates everything on the processor. GDI does that faster.
        if (about.VendorId == 0x1414) return false;
        if (!good(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(factory.out()))))
            return false;
        if (auto newer = factory.as<IDXGIFactory5>()) {
            BOOL tearing = FALSE;
            if (good(newer->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing,
                                                sizeof(tearing))) &&
                tearing)
                flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        }
        const auto build = [&](const char* entry, const char* profile) {
            Com<ID3DBlob> code, problems;
            compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, entry, profile,
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.out(), problems.out());
            return code;
        };
        const auto v = build("corner", "vs_4_0"), p = build("picture", "ps_4_0"),
                   s = build("sprite", "ps_4_0");
        if (!v || !p || !s ||
            !good(device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr,
                                             corner.out())) ||
            !good(device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr,
                                            picture.out())) ||
            !good(
                device->CreatePixelShader(s->GetBufferPointer(), s->GetBufferSize(), nullptr, sprite.out())))
            return false;
        D3D11_SAMPLER_DESC sampling{};
        sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampling.MaxLOD = D3D11_FLOAT32_MAX;
        D3D11_BLEND_DESC mixing{};
        auto& mix = mixing.RenderTarget[0];
        mix.BlendEnable = TRUE;
        mix.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        mix.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        mix.SrcBlendAlpha = D3D11_BLEND_ONE;
        mix.DestBlendAlpha = D3D11_BLEND_ZERO;
        mix.BlendOp = mix.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        mix.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        const D3D11_BUFFER_DESC buffer{
            sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        if (!good(device->CreateSamplerState(&sampling, sampler.out())) ||
            !good(device->CreateBlendState(&mixing, blend.out())) ||
            !good(device->CreateBuffer(&buffer, nullptr, constants.out())))
            return false;
        // From here on only Direct3D can draw in this window.
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width = d.Height = 8;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 3; // One more than usual, so presenting does not have to wait.
        d.Scaling = DXGI_SCALING_NONE;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        d.Flags = flags;
        if (!good(factory->CreateSwapChainForHwnd(device.get(), window, &d, nullptr, nullptr, chain.out())))
            return false;
        w = h = 8;
        factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
        return true;
    }
    bool texture(int tw, int th, Com<ID3D11Texture2D>& out, Com<ID3D11ShaderResourceView>& view,
                 const D3D11_SUBRESOURCE_DATA* data) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = UINT(tw);
        d.Height = UINT(th);
        d.MipLevels = d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        return good(device->CreateTexture2D(&d, data, out.out())) &&
               good(device->CreateShaderResourceView(out.get(), nullptr, view.out()));
    }
    bool resize(int tw, int th) {
        if (image && tw == imageW && th == imageH) return true;
        Com<ID3D11Texture2D> next;
        Com<ID3D11ShaderResourceView> nextView;
        if (!texture(tw, th, next, nextView, nullptr)) return false;
        if (image) {
            const D3D11_BOX part{0, 0, 0, UINT(std::min(tw, imageW)), UINT(std::min(th, imageH)), 1};
            context->CopySubresourceRegion(next.get(), 0, 0, 0, 0, image.get(), 0, &part);
        }
        image = std::move(next);
        imageView = std::move(nextView);
        imageW = tw;
        imageH = th;
        return true;
    }
    void update(const Framebuffer& f, std::span<const Rect> list) {
        for (auto& r : list) {
            const D3D11_BOX box{UINT(r.x), UINT(r.y), 0, UINT(r.right()), UINT(r.bottom()), 1};
            context->UpdateSubresource(image.get(), 0, &box, f.at(r.x, r.y), UINT(f.width()) * 4, 0);
        }
    }
    void quad(const Rect& to, float sizeW, float sizeH, float ratioX, float ratioY, ID3D11PixelShader* shader,
              ID3D11ShaderResourceView* const* view, ID3D11BlendState* mix) {
        const auto x = [&](int v) { return float(v) / float(w) * 2 - 1; };
        const auto y = [&](int v) { return 1 - float(v) / float(h) * 2; };
        const Constants c{
            {x(to.x), y(to.y), x(to.right()), y(to.bottom())}, {sizeW, sizeH}, {ratioX, ratioY}};
        context->UpdateSubresource(constants.get(), 0, nullptr, &c, 0, 0);
        const D3D11_VIEWPORT port{0, 0, float(w), float(h), 0, 1};
        context->RSSetViewports(1, &port);
        context->OMSetRenderTargets(1, target.list(), nullptr);
        context->OMSetBlendState(mix, nullptr, 0xffffffff);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context->VSSetShader(corner.get(), nullptr, 0);
        context->VSSetConstantBuffers(0, 1, constants.list());
        context->PSSetShader(shader, nullptr, 0);
        context->PSSetConstantBuffers(0, 1, constants.list());
        context->PSSetSamplers(0, 1, sampler.list());
        context->PSSetShaderResources(0, 1, view);
        context->Draw(4, 0);
    }
    bool draw(const Layout& l, const Pointer& p) {
        if (l.w <= 0 || l.h <= 0) return true;
        if (l.w != w || l.h != h) {
            context->OMSetRenderTargets(0, nullptr, nullptr);
            target.reset();
            if (!good(chain->ResizeBuffers(0, UINT(l.w), UINT(l.h), DXGI_FORMAT_UNKNOWN, flags)))
                return false;
            w = l.w;
            h = l.h;
        }
        Com<ID3D11Texture2D> back;
        if (!good(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(back.out()))))
            return false;
        // The first buffer always is the one to draw in, so one view of it is enough.
        if (!target && !good(device->CreateRenderTargetView(back.get(), nullptr, target.out()))) return false;
        const Rect all{0, 0, w, h}, seen = intersect(all, l.target);
        if (seen != all || !image) {
            const float shade[] = {GetRValue(l.shade) / 255.f, GetGValue(l.shade) / 255.f,
                                   GetBValue(l.shade) / 255.f, 1};
            context->ClearRenderTargetView(target.get(), shade);
        }
        if (image && !seen.empty()) {
            if (l.target.w == imageW && l.target.h == imageH) {
                // Pixel for pixel, which needs no shader.
                const UINT x = UINT(seen.x - l.target.x), y = UINT(seen.y - l.target.y);
                const D3D11_BOX part{x, y, 0, x + UINT(seen.w), y + UINT(seen.h), 1};
                context->CopySubresourceRegion(back.get(), 0, UINT(seen.x), UINT(seen.y), 0, image.get(), 0,
                                               &part);
            } else
                quad(l.target, float(imageW), float(imageH), float(imageW) / float(l.target.w),
                     float(imageH) / float(l.target.h), picture.get(), imageView.list(), nullptr);
        }
        if (p.shape && image && !seen.empty()) {
            const auto& s = *p.shape;
            if (arrowShape != p.shape) {
                const D3D11_SUBRESOURCE_DATA data{s.pixels.data(), UINT(s.w) * 4, 0};
                arrowShape = texture(s.w, s.h, arrow, arrowView, &data) ? p.shape : nullptr;
            }
            if (arrowShape)
                quad(spot(l, p, imageW, imageH), 1, 1, 1, 1, sprite.get(), arrowView.list(), blend.get());
        }
        // Zero replaces a frame that still waits, and tearing lets a full screen show it at once.
        const HRESULT shown = chain->Present(0, flags ? DXGI_PRESENT_ALLOW_TEARING : 0);
        return shown != DXGI_ERROR_DEVICE_REMOVED && shown != DXGI_ERROR_DEVICE_RESET;
    }
    bool copy(Framebuffer& out) {
        if (!image) return false;
        D3D11_TEXTURE2D_DESC d{};
        image->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Com<ID3D11Texture2D> readable;
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!good(device->CreateTexture2D(&d, nullptr, readable.out()))) return false;
        context->CopyResource(readable.get(), image.get());
        if (!good(context->Map(readable.get(), 0, D3D11_MAP_READ, 0, &map))) return false;
        out.resize(imageW, imageH);
        for (int y = 0; y < imageH; ++y)
            std::memcpy(out.at(0, y), static_cast<Byte*>(map.pData) + size_t(y) * map.RowPitch,
                        size_t(imageW) * 4);
        context->Unmap(readable.get(), 0);
        return true;
    }
};

struct Surface::Gdi {
    struct Bitmap {
        HBITMAP handle{};
        Pixel* pixels{};
        int w = 0, h = 0;
        ~Bitmap() {
            if (handle) DeleteObject(handle);
        }
        bool resize(int nw, int nh) {
            if (nw == w && nh == h) return handle != nullptr;
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), nw, -nh, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
            void* memory{};
            HBITMAP next = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &memory, nullptr, 0);
            if (!next) return false;
            if (handle)
                for (int y = 0; y < std::min(h, nh); ++y)
                    std::memcpy(static_cast<Pixel*>(memory) + size_t(y) * size_t(nw),
                                pixels + size_t(y) * size_t(w), size_t(std::min(w, nw)) * 4);
            if (handle) DeleteObject(handle);
            handle = next;
            pixels = static_cast<Pixel*>(memory);
            w = nw;
            h = nh;
            return true;
        }
    };
    // Windows ends a device context together with the thread that made it. So nobody keeps one,
    // and every drawing makes its own, which takes microseconds.
    struct Canvas {
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ before;
        explicit Canvas(const Bitmap& b) : before(SelectObject(dc, b.handle)) {}
        Canvas(const Canvas&) = delete;
        ~Canvas() {
            SelectObject(dc, before);
            DeleteDC(dc);
        }
    };
    Bitmap image, back;
    std::shared_ptr<const CursorShape> arrowShape; // The window shows it there.
    Rect arrowAt;
    std::vector<Pixel> arrowColors; // Each as strong as it is solid.

    void update(const Framebuffer& f, std::span<const Rect> list) {
        GdiFlush();
        for (auto& r : list)
            for (int y = r.y; y < r.bottom(); ++y)
                std::memcpy(image.pixels + size_t(y) * size_t(image.w) + r.x, f.at(r.x, y), size_t(r.w) * 4);
    }
    // Draws a part of the window. If the picture is scaled, that has to be the buffer.
    void part(HDC dc, const Canvas& source, const Layout& l, const Rect& area) {
        const Rect seen = intersect(area, l.target);
        if (seen != area) {
            const RECT r{area.x, area.y, area.right(), area.bottom()};
            SetDCBrushColor(dc, l.shade);
            FillRect(dc, &r, HBRUSH(GetStockObject(DC_BRUSH)));
        }
        if (seen.empty() || !image.handle) return;
        if (l.target.w == image.w && l.target.h == image.h) {
            BitBlt(dc, seen.x, seen.y, seen.w, seen.h, source.dc, seen.x - l.target.x, seen.y - l.target.y,
                   SRCCOPY);
            return;
        }
        GdiFlush();
        scale(image.pixels, image.w, image.h, back.pixels, back.w, l.target, seen);
    }
    // Adds the pointer to a part of the buffer.
    void arrow(const Rect& area) {
        const Rect seen = intersect(area, arrowAt);
        std::vector<Pixel> part(size_t(seen.area()));
        scale(arrowColors.data(), arrowShape->w, arrowShape->h, part.data(), seen.w,
              {arrowAt.x - seen.x, arrowAt.y - seen.y, arrowAt.w, arrowAt.h}, {0, 0, seen.w, seen.h});
        GdiFlush();
        const Pixel* in = part.data();
        for (int y = seen.y; y < seen.bottom(); ++y) {
            Pixel* out = back.pixels + size_t(y) * size_t(back.w) + seen.x;
            for (int x = 0; x < seen.w; ++x, ++in, ++out)
                *out = *in + faded(*out, 255 - (*in >> 24));
        }
    }
    void draw(HWND window, const Layout& l, const Pointer& p, std::span<const Rect> changed, bool all) {
        const Rect whole{0, 0, l.w, l.h};
        if (whole.empty()) return;
        HDC front = GetDC(window);
        std::vector<Rect> parts;
        const Rect to = p.shape && image.handle ? spot(l, p, image.w, image.h) : Rect{};
        if (all || !image.handle)
            parts.push_back(whole);
        else {
            for (auto& r : changed) {
                const double sx = double(l.target.w) / image.w, sy = double(l.target.h) / image.h;
                const int x = l.target.x + int(r.x * sx) - 1, y = l.target.y + int(r.y * sy) - 1;
                parts.push_back(intersect(whole, {x, y, l.target.x + int(r.right() * sx) + 2 - x,
                                                  l.target.y + int(r.bottom() * sy) + 2 - y}));
            }
            // The new place comes first, so a pointer never disappears on its way.
            if (overlap(to, arrowAt) && (to != arrowAt || p.shape != arrowShape))
                parts.push_back(intersect(whole, unite(to, arrowAt)));
            else if (to != arrowAt)
                for (auto& r : {to, arrowAt})
                    parts.push_back(intersect(whole, r));
        }
        if (p.shape && p.shape != arrowShape) {
            arrowColors = p.shape->pixels;
            for (auto& c : arrowColors)
                c = faded(c, c >> 24) | (c & 0xff000000);
        }
        arrowShape = p.shape;
        arrowAt = to;
        const Canvas source(image);
        std::optional<Canvas> buffer;
        const bool exact = l.target.w == image.w && l.target.h == image.h;
        for (auto& r : parts) {
            if (r.empty()) continue;
            // Nobody should see a place without its pointer.
            const bool below = overlap(r, to);
            if (exact && !below) {
                part(front, source, l, r);
                continue;
            }
            if (!buffer) {
                if (!back.resize(l.w, l.h)) continue;
                buffer.emplace(back);
            }
            part(buffer->dc, source, l, r);
            if (below) arrow(r);
            BitBlt(front, r.x, r.y, r.w, r.h, buffer->dc, r.x, r.y, SRCCOPY);
        }
        GdiFlush();
        ReleaseDC(window, front);
    }
};

Surface::Surface(std::function<void()> t) : trouble(std::move(t)) {}
Surface::~Surface() {
    detach();
}
void Surface::attach(HWND h, bool useGpu) {
    detach();
    starting = true;
    // Starting Direct3D takes a while. The connection does not wait for it.
    begun = false;
    starter = std::jthread([this, h, useGpu] {
        {
            std::lock_guard lock(guard);
            begun = true;
            begun.notify_one();
            window = h;
            failed = false;
            start(useGpu);
        }
        settle();
        starting = false;
    });
    begun.wait(false);
}
void Surface::start(bool useGpu) {
    if (useGpu) {
        gpu = std::make_unique<Gpu>();
        if (!gpu->start(window)) {
            const bool taken = bool(gpu->chain);
            gpu.reset();
            if (taken) return fail();
        }
    }
    if (!gpu) gdi = std::make_unique<Gdi>();
    method = gpu ? 1 : 2;
    fit();
    draw({}, true);
}
void Surface::detach() {
    if (starter.joinable()) {
        while (starting)
            allowMessages();
        starter.join();
    }
    while (!guard.try_lock())
        allowMessages();
    gpu.reset();
    gdi.reset();
    window = nullptr;
    method = 0;
    guard.unlock();
}
// Makes room for the remote screen. Without enough memory for it, GDI shows nothing until
// the size changes.
void Surface::fit() {
    if (width <= 0 || height <= 0) return;
    if (gdi) failed = !gdi->image.resize(width, height);
    if (gpu && !gpu->resize(width, height)) fail();
}
void Surface::fail() {
    if (!failed.exchange(true)) trouble();
}
void Surface::place(const Layout& l) {
    {
        std::lock_guard lock(wishGuard);
        if (wished == l) return;
        wished = l;
    }
    refresh();
}
void Surface::show(const Pointer& p) {
    {
        std::lock_guard lock(wishGuard);
        if (pointer.shape == p.shape && (!p.shape || (pointer.x == p.x && pointer.y == p.y))) return;
        pointer = p;
    }
    wanted |= Moved;
    settle();
}
void Surface::draw(std::span<const Rect> changed, bool all) {
    if (failed || !window) return;
    Layout l;
    Pointer p;
    {
        std::lock_guard lock(wishGuard);
        l = wished;
        p = pointer;
    }
    if (gdi) gdi->draw(window, l, p, changed, all);
    if (gpu && !gpu->draw(l, p)) fail();
}
// Everyone who had the lock calls this without it, because the others do not wait for the lock.
void Surface::settle() {
    // Whoever draws at the moment does it again for everyone who asked meanwhile.
    while (wanted && guard.try_lock()) {
        if (const int what = wanted.exchange(0)) draw({}, what & Everything);
        guard.unlock();
    }
}
void Surface::refresh() {
    wanted |= Everything;
    settle();
}
void Surface::resize(int w, int h) {
    {
        std::lock_guard lock(guard);
        width = w;
        height = h;
        fit();
    }
    settle();
}
bool Surface::store(const Framebuffer& f, std::span<const Rect> list) {
    if (failed || f.width() != width || f.height() != height) return false;
    if (gpu && gpu->image) gpu->update(f, list);
    if (gdi && gdi->image.handle) gdi->update(f, list);
    for (auto& r : list)
        fresh.add(r);
    return true;
}
void Surface::prepare(const Framebuffer& f, std::span<const Rect> list) {
    {
        std::lock_guard lock(guard);
        // The graphics card starts to fetch the pixels now, not when it has to draw them.
        if (store(f, list) && gpu) gpu->context->Flush();
    }
    settle();
}
void Surface::update(const Framebuffer& f, std::span<const Rect> list) {
    {
        std::lock_guard lock(guard);
        if (store(f, list)) draw(fresh.rects(), wanted.exchange(0) & Everything);
        fresh.clear();
    }
    settle();
}
bool Surface::copy(Framebuffer& out) {
    bool copied = false;
    {
        while (!guard.try_lock())
            allowMessages();
        std::lock_guard lock(guard, std::adopt_lock);
        if (gpu)
            copied = gpu->copy(out);
        else if (gdi && gdi->image.handle) {
            GdiFlush();
            out.resize(gdi->image.w, gdi->image.h);
            std::memcpy(out.at(0, 0), gdi->image.pixels, size_t(out.width()) * size_t(out.height()) * 4);
            copied = true;
        }
    }
    settle();
    return copied;
}
} // namespace slate
