/* Direct3D 11: the device, the window's swap chain and presenting a picture.
 *
 * Stage 1 of the GPU renderer (docs/GPU_RENDERER.md): the picture still comes
 * from the software GS (RGBA8 in memory) and is drawn to the window with a
 * full-screen triangle. Later stages run the GS itself in compute shaders on
 * this device. Shaders are compiled at start-up (d3dcompiler_47, part of
 * Windows 10+). If anything fails the caller falls back to GDI.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "d3d.h"
#include "shaders.h"
#include "overlay.h"
#include "png.h"

ID3D11Device *g_dev;
ID3D11DeviceContext *g_ctx;
static IDXGISwapChain1 *g_swap;
static ID3D11RenderTargetView *g_rtv;
static ID3D11Texture2D *g_frame;            /* the picture to show */
static ID3D11ShaderResourceView *g_frame_srv;
static int g_frame_w, g_frame_h;
static ID3D11VertexShader *g_vs;
static ID3D11PixelShader *g_ps;
static ID3D11SamplerState *g_samp;
static HWND g_hwnd;
static UINT g_bb_w, g_bb_h;
static int g_tearing;

static const char k_present_hlsl[] =
    "Texture2D<float4> pic : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs_main(uint id : SV_VertexID) {\n"
    "    V o; float2 t = float2((id << 1) & 2, id & 2);\n"
    "    o.uv = t; o.pos = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); return o;\n"
    "}\n"
    "float4 ps_main(V i) : SV_Target { return float4(pic.Sample(smp, i.uv).rgb, 1); }\n";

ID3DBlob *d3d_compile(const char *src, size_t len, const char *entry, const char *target) {
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(src, len, NULL, NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        ep_log("d3d", "shader %s failed (%08lx): %s", entry, (unsigned long)hr,
               err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static int make_rtv(void) {
    ID3D11Texture2D *bb = NULL;
    if (FAILED(IDXGISwapChain1_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 0;
    HRESULT hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)bb, NULL, &g_rtv);
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(bb, &d);
    g_bb_w = d.Width; g_bb_h = d.Height;
    ID3D11Texture2D_Release(bb);
    return SUCCEEDED(hr);
}

int d3d_init(HWND hwnd) {
    g_hwnd = hwnd;
    UINT flags = getenv("EP_D3D_DEBUG") ? D3D11_CREATE_DEVICE_DEBUG : 0;
    D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, &want, 1, D3D11_SDK_VERSION, &g_dev,
                                   &got, &g_ctx);
    if (FAILED(hr)) { ep_log("d3d", "no Direct3D 11 device (%08lx)", (unsigned long)hr); return 0; }

    IDXGIDevice *xdev = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice, (void **)&xdev);
    IDXGIDevice_GetAdapter(xdev, &adapter);
    IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    {
        DXGI_ADAPTER_DESC ad;
        if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &ad))) {
            char name[128];
            WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name, NULL, NULL);
            ep_log("d3d", "Direct3D 11 on %s (%u MB video memory)", name, (unsigned)(ad.DedicatedVideoMemory >> 20));
        }
    }
    /* Presenting never waits for the monitor (sync interval 0: the game paces
     * itself on the emulated vblank). [Video] vsync = true (default): without
     * ALLOW_TEARING the picture still changes only between screen refreshes
     * (the newest frame wins), so no tearing and no waiting; false allows
     * tearing (a frame shown mid-refresh: a line through the picture in
     * motion) for the least delay. */
    if (!config_bool("Video", "vsync")) {
        IDXGIFactory5 *f5 = NULL;
        BOOL allow = FALSE;
        if (SUCCEEDED(IDXGIFactory2_QueryInterface(factory, &IID_IDXGIFactory5, (void **)&f5))) {
            if (SUCCEEDED(IDXGIFactory5_CheckFeatureSupport(f5, DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof allow)))
                g_tearing = allow != FALSE;
            IDXGIFactory5_Release(f5);
        }
    }
    DXGI_SWAP_CHAIN_DESC1 sd = {0};
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)g_dev, hwnd, &sd, NULL, NULL, &g_swap);
    IDXGIFactory2_MakeWindowAssociation(factory, hwnd, DXGI_MWA_NO_ALT_ENTER);
    IDXGIFactory2_Release(factory);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(xdev);
    if (FAILED(hr)) { ep_log("d3d", "no swap chain (%08lx)", (unsigned long)hr); return 0; }
    if (!make_rtv()) return 0;

    ID3DBlob *vs = d3d_compile(k_present_hlsl, sizeof k_present_hlsl - 1, "vs_main", "vs_5_0");
    ID3DBlob *ps = d3d_compile(k_present_hlsl, sizeof k_present_hlsl - 1, "ps_main", "ps_5_0");
    if (!vs || !ps) return 0;
    ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs), NULL, &g_vs);
    ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(ps), ID3D10Blob_GetBufferSize(ps), NULL, &g_ps);
    ID3D10Blob_Release(vs);
    ID3D10Blob_Release(ps);
    D3D11_SAMPLER_DESC smp = {0};
    smp.Filter = config_bool("Video", "smooth") ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(g_dev, &smp, &g_samp);
    ep_log("d3d", "presenting with Direct3D 11 (flip model%s)", g_tearing ? ", tearing allowed" : "");
    shaders_start(g_dev);               /* compiles while the game boots */
    return 1;
}

static void resize_if_needed(void) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    UINT w = (UINT)(rc.right - rc.left), h = (UINT)(rc.bottom - rc.top);
    if (!w || !h || (w == g_bb_w && h == g_bb_h)) return;
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    if (g_rtv) { ID3D11RenderTargetView_Release(g_rtv); g_rtv = NULL; }
    IDXGISwapChain1_ResizeBuffers(g_swap, 0, w, h, DXGI_FORMAT_UNKNOWN, g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    make_rtv();
}

/* the picture as RGBA8 rows (the GS's 0xAABBGGRR words are R8G8B8A8 in memory) */
void d3d_upload_frame(const uint32_t *px, int w, int h) {
    if (w != g_frame_w || h != g_frame_h) {
        if (g_frame_srv) ID3D11ShaderResourceView_Release(g_frame_srv);
        if (g_frame) ID3D11Texture2D_Release(g_frame);
        g_frame = NULL; g_frame_srv = NULL;
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_frame))) return;
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_frame, NULL, &g_frame_srv);
        g_frame_w = w; g_frame_h = h;
    }
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_frame, 0, NULL, px, (UINT)w * 4, 0);
}

void d3d_device(void **dev, void **ctx) { *dev = g_dev; *ctx = g_ctx; }

/* show a picture that is already on the GPU (the GPU GS's display texture) */
void d3d_present_srv(void *srv, int w, int h) {
    ID3D11ShaderResourceView *keep = g_frame_srv;
    int kw = g_frame_w, kh = g_frame_h;
    g_frame_srv = (ID3D11ShaderResourceView *)srv;
    g_frame_w = w; g_frame_h = h;
    d3d_present();
    g_frame_srv = keep;
    g_frame_w = kw; g_frame_h = kh;
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);   /* the GS writes it next */
}

/* what the window shows (the swap chain's picture, shaders included) as
 * present_shot_N.png, for checking post-processing without capturing the
 * screen: requested with each screenshot (gfx.c screenshots(): a script "shot"
 * step or EP_SHOT) through g_present_shot = N + 1 */
volatile int g_present_shot;
static void present_shot(void) {
    int want = g_present_shot;
    if (!want) return;
    g_present_shot = 0;
    ID3D11Texture2D *bb = NULL, *st = NULL;
    if (FAILED(IDXGISwapChain1_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(bb, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            uint32_t *px = (uint32_t *)malloc((size_t)d.Width * d.Height * 4);
            for (UINT y = 0; y < d.Height; y++)
                for (UINT x = 0; x < d.Width; x++)
                    px[y * d.Width + x] = ((const uint32_t *)((const uint8_t *)m.pData + y * m.RowPitch))[x] | 0xFF000000u;
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st, 0);
            char name[64];
            snprintf(name, sizeof name, "present_shot_%d.png", want - 1);
            write_png(name, px, (int)d.Width, (int)d.Height);
            free(px);
            ep_log("d3d", "%s (%ux%u)", name, d.Width, d.Height);
        }
        ID3D11Texture2D_Release(st);
    }
    ID3D11Texture2D_Release(bb);
}

/* "Compiling shader..." as a texture (white text on black, drawn once with GDI) */
static ID3D11ShaderResourceView *g_msg_srv;
static int g_msg_w, g_msg_h;
static void make_message(const char *text) {
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontA(-32, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0,
                             "Segoe UI");
    HGDIOBJ old_font = SelectObject(dc, font);
    SIZE sz;
    GetTextExtentPoint32A(dc, text, (int)strlen(text), &sz);
    int w = sz.cx + 16, h = sz.cy + 8;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bm && bits) {
        HGDIOBJ old_bm = SelectObject(dc, bm);
        memset(bits, 0, (size_t)w * h * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(200, 200, 200));
        TextOutA(dc, 8, 4, text, (int)strlen(text));
        GdiFlush();
        uint32_t *px = (uint32_t *)bits;            /* BGRA -> RGBA (grey text: same either way) */
        for (int k = 0; k < w * h; k++) px[k] |= 0xFF000000u;
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd = {px, (UINT)w * 4, 0};
        ID3D11Texture2D *tex = NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &sd, &tex))) {
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &g_msg_srv);
            ID3D11Texture2D_Release(tex);
            g_msg_w = w; g_msg_h = h;
        }
        SelectObject(dc, old_bm);
        DeleteObject(bm);
    }
    SelectObject(dc, old_font);
    DeleteObject(font);
    DeleteDC(dc);
}

void d3d_present(void) {
    resize_if_needed();
    if (!g_rtv) return;
    static const float black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_rtv, black);
    if (shaders_pending()) {
        /* the [Video] shader is still compiling (shaders.c): a black screen with a
         * note rather than the game without its shader (owner, 2026-12-07) */
        if (!g_msg_srv) make_message("Compiling shader...");
        if (g_msg_srv) {
            D3D11_VIEWPORT vp = {(float)(((int)g_bb_w - g_msg_w) / 2), (float)(((int)g_bb_h - g_msg_h) / 2),
                                 (float)g_msg_w, (float)g_msg_h, 0, 1};
            ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rtv, NULL);
            ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
            ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
            ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_msg_srv);
            ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
            ID3D11DeviceContext_Draw(g_ctx, 3, 0);
        }
        present_shot();
        IDXGISwapChain1_Present(g_swap, 0, g_tearing ? DXGI_PRESENT_ALLOW_TEARING : DXGI_PRESENT_DO_NOT_WAIT);
        return;
    }
    if (g_frame_srv) {
        /* [Video] scale: 1x/2x/4x/8x show the game's picture at that whole
         * multiple of its size, centred (every game pixel the same size; the
         * largest multiple that fits when the window is smaller); stretch fills
         * the window keeping the 4:3 shape (black bars) */
        static int mult = -1;
        if (mult < 0) {
            const char *s = config_str("Video", "scale");
            mult = atoi(s);
            if (mult != 1 && mult != 2 && mult != 4 && mult != 8) mult = 0;
        }
        int bw = (int)g_bb_w, bh = (int)g_bb_h, vw, vh;
        if (mult && g_frame_w > 0 && g_frame_h > 0) {
            int m = mult;
            while (m > 1 && (g_frame_w * m > bw || g_frame_h * m > bh)) m--;
            vw = g_frame_w * m; vh = g_frame_h * m;
        } else if (bw * 3 > bh * 4) {
            vh = bh; vw = (bh * 4 + 1) / 3;
        } else {
            vw = bw; vh = (bw * 3 + 2) / 4;
        }
        D3D11_VIEWPORT vp = {(float)((bw - vw) / 2), (float)((bh - vh) / 2), (float)vw, (float)vh, 0, 1};
        /* [Video] shader (shaders.c): the preset draws the picture into the same area */
        /* [Video] shader_area = window: the preset gets the whole window and keeps
         * the shape itself (bezel presets such as Mega Bezel draw the frame around it) */
        static int whole = -1;
        if (whole < 0) whole = _stricmp(config_str("Video", "shader_area"), "window") == 0;
        if (shaders_draw(g_dev, g_ctx, g_frame_srv, g_frame_w, g_frame_h, g_rtv, whole ? 0 : (bw - vw) / 2,
                         whole ? 0 : (bh - vh) / 2, whole ? bw : vw, whole ? bh : vh)) {
            overlay_draw(g_rtv, (int)g_bb_w, (int)g_bb_h);   /* the settings menu, when open */
            present_shot();
            IDXGISwapChain1_Present(g_swap, 0, g_tearing ? DXGI_PRESENT_ALLOW_TEARING : DXGI_PRESENT_DO_NOT_WAIT);
            return;
        }
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_frame_srv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    }
    /* vsync (no ALLOW_TEARING): Windows queues frames for the next refresh and
     * would block us when the queue is full (always, when the window is hidden
     * behind others): DO_NOT_WAIT drops the frame instead, the game never waits */
    overlay_draw(g_rtv, (int)g_bb_w, (int)g_bb_h);
    present_shot();
    IDXGISwapChain1_Present(g_swap, 0, g_tearing ? DXGI_PRESENT_ALLOW_TEARING : DXGI_PRESENT_DO_NOT_WAIT);
}
