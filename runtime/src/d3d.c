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
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "d3d.h"
#include "shaders.h"
#include "overlay.h"
#include "png.h"
#include "gs/gs_gpu.h"
#include "perf_hud.h"
#include "thread_check.h"

ID3D11Device *g_dev;
ID3D11DeviceContext *g_ctx;
static IDXGISwapChain1 *g_swap;
static ID3D11RenderTargetView *g_rtv;
static ID3D11Texture2D *g_frame;            /* the picture to show */
static ID3D11ShaderResourceView *g_frame_srv;
static int g_frame_w, g_frame_h;
static int g_frame_scale = 1;               /* the picture's scale (internal resolution; 1 native) */
static ID3D11VertexShader *g_vs;
static ID3D11PixelShader *g_ps_down;        /* a picture larger than where it goes: an area filter */
static ID3D11Buffer *g_down_cb;
static ID3D11PixelShader *g_ps;
static ID3D11PixelShader *g_ps_alpha;       /* a shader's picture with its alpha (blended over the background) */
static ID3D11BlendState *g_blend_pm;        /* premultiplied alpha: src + dst * (1 - src alpha) */
static ID3D11SamplerState *g_samp, *g_samp_smooth;   /* sharp (point) and [Video] smooth (linear) */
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
    "float4 ps_main(V i) : SV_Target { return float4(pic.Sample(smp, i.uv).rgb, 1); }\n"
    "float4 ps_alpha(V i) : SV_Target { return pic.Sample(smp, i.uv); }\n"
    /* the internal resolution above the window's (6x in a 1080p window): each output pixel the
     * mean of n x n bilinear taps spread over its footprint (foot: one output pixel in uv), so
     * fine detail averages instead of shimmering as point sampling would */
    "cbuffer D : register(b0) { float2 foot; float taps; float pad; };\n"
    "float4 ps_down(V i) : SV_Target {\n"
    "    int n = (int)taps; float3 c = 0;\n"
    "    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++)\n"
    "        c += pic.SampleLevel(smp, i.uv + foot * ((float2(x, y) + 0.5) / n - 0.5), 0).rgb;\n"
    "    return float4(c / (n * n), 1);\n"
    "}\n";

/* ---- HDR output -------------------------------------------------------------
 * [Video] hdr = auto: when the window's display is in HDR mode (Windows HDR on)
 * the swap chain becomes HDR10 (R10G10B10A2, PQ / Rec.2020; checked about once a
 * second, so switching Windows HDR or moving the window to another display
 * follows). The picture (with an SDR shader preset) is drawn into g_sdr as
 * before, then this pass expands it to HDR: gamma 2.2 to linear, saturation,
 * highlights pushed from paper white (hdr_brightness) toward hdr_peak (the
 * brighter a pixel, the more: y^3), Rec.709 -> Rec.2020, PQ (SMPTE ST 2084).
 * Presets with their own HDR output (shaders.c shaders_hdr) write HDR10 straight
 * into the back buffer instead. The settings menu is drawn into g_ui and laid
 * over at paper white without expansion (ui = 1: its colours are premultiplied
 * by ImGui's blending into a cleared target). Same idea as RetroArch's HDR
 * option (a final pass after the shader chain), written from scratch. */
static const char k_hdr_hlsl[] =
    "Texture2D<float4> src : register(t0);\n"
    "cbuffer P : register(b0) { float paper; float peak; float sat; float ui; };\n"
    "float3 pq(float3 nits) {\n"
    "    float3 y = pow(saturate(nits / 10000.0), 0.1593017578125);\n"
    "    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);\n"
    "}\n"
    "float4 ps_hdr(float4 pos : SV_Position) : SV_Target {\n"
    "    float4 s = src.Load(int3(pos.xy, 0));\n"
    "    float a = 1;\n"
    "    if (ui > 0.5) { a = s.a; s.rgb = a > 0.0001 ? s.rgb / a : 0; }\n"
    "    float3 l = pow(saturate(s.rgb), 2.2);\n"
    "    if (ui < 0.5) {\n"
    "        float y = dot(l, float3(0.2126, 0.7152, 0.0722));\n"
    "        l = max(y + (l - y) * sat, 0);\n"
    "        l *= lerp(1.0, peak / paper, y * y * y);\n"
    "    }\n"
    "    float3x3 to2020 = { 0.627404, 0.329283, 0.043313,  0.069097, 0.919540, 0.011362,  0.016391, 0.088013, 0.895595 };\n"
    "    return float4(pq(mul(to2020, l) * paper), a);\n"
    "}\n";

static int g_hdr;                           /* the swap chain is HDR10 now */
static int g_hdr_failed;                    /* HDR10 not possible here: stay SDR */
static float g_paper = 200, g_peak = 600, g_sat = 1;
static ID3D11Texture2D *g_sdr_tex, *g_ui_tex;
static ID3D11RenderTargetView *g_sdr_rtv, *g_ui_rtv;
static ID3D11ShaderResourceView *g_sdr_srv, *g_ui_srv;
static UINT g_sdr_w, g_sdr_h;
static ID3D11PixelShader *g_ps_hdr;
static ID3D11Buffer *g_hdr_cb;
static ID3D11BlendState *g_blend_ui;
static IDXGIFactory1 *g_dxgi;               /* for finding the window's display */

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
    {
        ID3DBlob *pa = d3d_compile(k_present_hlsl, sizeof k_present_hlsl - 1, "ps_alpha", "ps_5_0");
        if (pa) {
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pa), ID3D10Blob_GetBufferSize(pa), NULL,
                                           &g_ps_alpha);
            ID3D10Blob_Release(pa);
        }
        D3D11_BLEND_DESC pb = {0};
        pb.RenderTarget[0].BlendEnable = TRUE;
        pb.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        pb.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        pb.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        pb.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        pb.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        pb.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        pb.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11Device_CreateBlendState(g_dev, &pb, &g_blend_pm);
        ID3DBlob *pd = d3d_compile(k_present_hlsl, sizeof k_present_hlsl - 1, "ps_down", "ps_5_0");
        if (pd) {
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pd), ID3D10Blob_GetBufferSize(pd), NULL,
                                           &g_ps_down);
            ID3D10Blob_Release(pd);
        }
        D3D11_BUFFER_DESC cd = {0};
        cd.ByteWidth = 16;
        cd.Usage = D3D11_USAGE_DYNAMIC;
        cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Device_CreateBuffer(g_dev, &cd, NULL, &g_down_cb);
    }
    D3D11_SAMPLER_DESC smp = {0};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(g_dev, &smp, &g_samp);
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;      /* [Video] smooth, chosen each frame (live) */
    ID3D11Device_CreateSamplerState(g_dev, &smp, &g_samp_smooth);
    {   /* HDR output pass (used when the display is in HDR mode) */
        ID3DBlob *hp = d3d_compile(k_hdr_hlsl, sizeof k_hdr_hlsl - 1, "ps_hdr", "ps_5_0");
        if (hp) {
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(hp), ID3D10Blob_GetBufferSize(hp), NULL,
                                           &g_ps_hdr);
            ID3D10Blob_Release(hp);
        }
        D3D11_BUFFER_DESC bd = {0};
        bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_hdr_cb);
        D3D11_BLEND_DESC bl = {0};
        bl.RenderTarget[0].BlendEnable = TRUE;
        bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11Device_CreateBlendState(g_dev, &bl, &g_blend_ui);
        if (!g_ps_hdr || !g_hdr_cb || !g_blend_ui) g_hdr_failed = 1;
    }
    ep_log("d3d", "presenting with Direct3D 11 (flip model%s), picture %ux%u", g_tearing ? ", tearing allowed" : "",
           g_bb_w, g_bb_h);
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
    HRESULT hr = IDXGISwapChain1_ResizeBuffers(g_swap, 0, w, h, DXGI_FORMAT_UNKNOWN,
                                               g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    make_rtv();
    /* logged: a back buffer smaller than the window is stretched by Windows, which
     * blurs fine shader masks into colour bands (owner's 4K report, 2026-12-08) */
    if (FAILED(hr)) ep_log("d3d", "resizing the picture to %ux%u failed (%08lx): it stays %ux%u", w, h, (unsigned long)hr,
                           g_bb_w, g_bb_h);
    else ep_log("d3d", "picture %ux%u", g_bb_w, g_bb_h);
}

/* the display holding most of the window: 1 in HDR mode, 0 not, -1 unknown (minimized) */
static int display_is_hdr(void) {
    if (!g_dxgi || !IDXGIFactory1_IsCurrent(g_dxgi)) {     /* display changes make the factory stale */
        if (g_dxgi) IDXGIFactory1_Release(g_dxgi);
        g_dxgi = NULL;
        if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&g_dxgi))) return -1;
    }
    RECT wr;
    if (IsIconic(g_hwnd) || !GetWindowRect(g_hwnd, &wr)) return -1;
    long best = 0;
    int hdr = -1;
    IDXGIAdapter1 *ad;
    for (UINT a = 0; IDXGIFactory1_EnumAdapters1(g_dxgi, a, &ad) != DXGI_ERROR_NOT_FOUND; a++) {
        IDXGIOutput *out;
        for (UINT o = 0; IDXGIAdapter1_EnumOutputs(ad, o, &out) != DXGI_ERROR_NOT_FOUND; o++) {
            IDXGIOutput6 *o6 = NULL;
            if (SUCCEEDED(IDXGIOutput_QueryInterface(out, &IID_IDXGIOutput6, (void **)&o6))) {
                DXGI_OUTPUT_DESC1 d;
                RECT i;
                if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &d)) && IntersectRect(&i, &wr, &d.DesktopCoordinates)) {
                    long area = (long)(i.right - i.left) * (i.bottom - i.top);
                    if (area > best) { best = area; hdr = d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020; }
                }
                IDXGIOutput6_Release(o6);
            }
            IDXGIOutput_Release(out);
        }
        IDXGIAdapter1_Release(ad);
    }
    return hdr;
}

/* [Video] hdr and its levels (re-read when the settings menu changes them);
 * the display's mode is looked up about once a second */
static int hdr_wanted(void) {
    static int gen = -1, mode, cached;
    static ULONGLONG last;
    if (gen != config_generation()) {
        gen = config_generation();
        const char *s = config_str("Video", "hdr");
        mode = !_stricmp(s, "off") ? 0 : !_stricmp(s, "on") ? 2 : 1;
        g_paper = (float)config_num("Video", "hdr_brightness", 80, 480);
        g_peak = (float)config_num("Video", "hdr_peak", 80, 10000);
        if (g_peak < g_paper) g_peak = g_paper;
        g_sat = (float)config_num("Video", "hdr_saturation", 0.5, 2);
    }
    if (mode != 1) return mode == 2;
    ULONGLONG now = GetTickCount64();
    if (!last || now - last >= 1000) {
        last = now;
        int h = display_is_hdr();
        if (h >= 0) cached = h;
    }
    return cached;
}

static void release_hdr_targets(void) {
    if (g_sdr_srv) ID3D11ShaderResourceView_Release(g_sdr_srv);
    if (g_sdr_rtv) ID3D11RenderTargetView_Release(g_sdr_rtv);
    if (g_sdr_tex) ID3D11Texture2D_Release(g_sdr_tex);
    if (g_ui_srv) ID3D11ShaderResourceView_Release(g_ui_srv);
    if (g_ui_rtv) ID3D11RenderTargetView_Release(g_ui_rtv);
    if (g_ui_tex) ID3D11Texture2D_Release(g_ui_tex);
    g_sdr_srv = g_ui_srv = NULL; g_sdr_rtv = g_ui_rtv = NULL; g_sdr_tex = g_ui_tex = NULL;
    g_sdr_w = g_sdr_h = 0;
}

static int make_target(ID3D11Texture2D **t, ID3D11RenderTargetView **r, ID3D11ShaderResourceView **s) {
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = g_bb_w; td.Height = g_bb_h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;      /* no banding when the highlights are stretched */
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, t)) &&
           SUCCEEDED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)*t, NULL, r)) &&
           SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)*t, NULL, s));
}

/* the SDR picture and the menu, the back buffer's size */
static int hdr_targets(void) {
    if (g_sdr_tex && g_sdr_w == g_bb_w && g_sdr_h == g_bb_h) return 1;
    release_hdr_targets();
    if (!make_target(&g_sdr_tex, &g_sdr_rtv, &g_sdr_srv) || !make_target(&g_ui_tex, &g_ui_rtv, &g_ui_srv)) {
        release_hdr_targets();
        return 0;
    }
    g_sdr_w = g_bb_w; g_sdr_h = g_bb_h;
    return 1;
}

/* the swap chain to HDR10 or back to SDR */
static void hdr_switch(int on) {
    IDXGISwapChain3 *sc3 = NULL;
    if (FAILED(IDXGISwapChain1_QueryInterface(g_swap, &IID_IDXGISwapChain3, (void **)&sc3))) { g_hdr_failed = 1; return; }
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    if (g_rtv) { ID3D11RenderTargetView_Release(g_rtv); g_rtv = NULL; }
    release_hdr_targets();
    UINT flags = g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    DXGI_COLOR_SPACE_TYPE cs = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    UINT support = 0;
    if (on && (FAILED(IDXGISwapChain1_ResizeBuffers(g_swap, 0, g_bb_w, g_bb_h, DXGI_FORMAT_R10G10B10A2_UNORM, flags)) ||
               FAILED(IDXGISwapChain3_CheckColorSpaceSupport(sc3, cs, &support)) ||
               !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ||
               FAILED(IDXGISwapChain3_SetColorSpace1(sc3, cs)))) {
        ep_log("d3d", "HDR10 output not available: staying SDR");
        g_hdr_failed = 1;
        on = 0;
    }
    if (!on) {
        IDXGISwapChain1_ResizeBuffers(g_swap, 0, g_bb_w, g_bb_h, DXGI_FORMAT_R8G8B8A8_UNORM, flags);
        IDXGISwapChain3_SetColorSpace1(sc3, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    }
    IDXGISwapChain3_Release(sc3);
    g_hdr = on;
    make_rtv();
    if (on) ep_log("d3d", "HDR10 output: paper white %.0f nits, peak %.0f nits, saturation %.2f", g_paper, g_peak, g_sat);
    else ep_log("d3d", "SDR output");
}

/* the HDR pass: src (g_sdr: the picture, or g_ui: the menu, blended) into the back buffer */
static void hdr_pass(ID3D11ShaderResourceView *srv, int ui) {
    float cb[4] = {g_paper, g_peak, g_sat, (float)ui};
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_hdr_cb, 0, NULL, cb, 0, 0);
    D3D11_VIEWPORT vp = {0, 0, (float)g_bb_w, (float)g_bb_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_hdr, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_hdr_cb);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &srv);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, ui ? g_blend_ui : NULL, NULL, 0xffffffffu);
    ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, NULL, NULL, 0xffffffffu);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);   /* a render target again next frame */
}

/* the picture as RGBA8 rows (the GS's 0xAABBGGRR words are R8G8B8A8 in memory) */
void d3d_upload_frame(const uint32_t *px, int w, int h) {
    TC_GPU();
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
    g_frame_scale = 1;
}

void d3d_device(void **dev, void **ctx) { *dev = g_dev; *ctx = g_ctx; }

/* show a picture that is already on the GPU (the GPU GS's display texture) */
void d3d_present_srv(void *srv, int w, int h) {
    TC_GPU();
    ID3D11ShaderResourceView *keep = g_frame_srv;
    int kw = g_frame_w, kh = g_frame_h, ks = g_frame_scale;
    g_frame_srv = (ID3D11ShaderResourceView *)srv;
    g_frame_w = w; g_frame_h = h;
    g_frame_scale = gs_gpu_display_scale();
    if (g_frame_scale < 1 || w % g_frame_scale || h % g_frame_scale) g_frame_scale = 1;
    d3d_present();
    g_frame_srv = keep;
    g_frame_w = kw; g_frame_h = kh; g_frame_scale = ks;
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);   /* the GS writes it next */
}

/* what the window shows (the swap chain's picture, shaders included) as
 * present_shot_N.png, for checking post-processing without capturing the
 * screen: requested with each screenshot (gfx.c screenshots(): a script "shot"
 * step or EP_SHOT) through g_present_shot = N + 1 */
volatile int g_present_shot;

/* a rectangle of the back buffer as RGBA (HDR10 turned into a viewable SDR
 * picture, paper white = 255); NULL on failure. peak/over: HDR statistics */
static uint32_t *read_back_buffer(int x, int y, int w, int h, int *hdr_out, double *peak_out, double *over_out) {
    ID3D11Texture2D *bb = NULL, *st = NULL;
    uint32_t *px = NULL;
    if (w <= 0 || h <= 0) return NULL;
    if (FAILED(IDXGISwapChain1_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return NULL;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(bb, &d);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > (int)d.Width) w = (int)d.Width - x;
    if (y + h > (int)d.Height) h = (int)d.Height - y;
    d.Width = (UINT)w; d.Height = (UINT)h;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    if (w > 0 && h > 0 && SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) {
        D3D11_BOX box = {(UINT)x, (UINT)y, 0, (UINT)(x + w), (UINT)(y + h), 1};
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)bb, 0, &box);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            px = (uint32_t *)malloc((size_t)d.Width * d.Height * 4);
            int hdr = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
            double peak = 0;
            size_t over = 0;
            static float nits[1024];            /* PQ code -> nits (SMPTE ST 2084 inverse) */
            if (hdr && nits[1023] == 0)
                for (int k = 0; k < 1024; k++) {
                    double v = pow(k / 1023.0, 1 / 78.84375), n = v - 0.8359375;
                    nits[k] = (float)(10000 * pow((n > 0 ? n : 0) / (18.8515625 - 18.6875 * v), 1 / 0.1593017578125));
                }
            for (UINT yy = 0; px && yy < d.Height; yy++)
                for (UINT xx = 0; xx < d.Width; xx++) {
                    uint32_t p = ((const uint32_t *)((const uint8_t *)m.pData + yy * m.RowPitch))[xx];
                    if (hdr) {  /* HDR10 back to a viewable SDR picture (paper white = 255) + statistics */
                        double r = nits[p & 1023], g = nits[(p >> 10) & 1023], b = nits[(p >> 20) & 1023];
                        double lum = 0.2627 * r + 0.6780 * g + 0.0593 * b;
                        if (lum > peak) peak = lum;
                        if (lum > g_paper * 1.05) over++;
                        double c[3] = {1.660491 * r - 0.587641 * g - 0.072850 * b,     /* Rec.2020 -> 709 */
                                       -0.124550 * r + 1.132900 * g - 0.008349 * b,
                                       -0.018151 * r - 0.100579 * g + 1.118730 * b};
                        uint32_t o = 0xFF000000u;
                        for (int k = 0; k < 3; k++) {
                            double v = c[k] / g_paper;
                            v = v < 0 ? 0 : v > 1 ? 1 : v;
                            o |= (uint32_t)(pow(v, 1 / 2.2) * 255 + 0.5) << (8 * k);
                        }
                        p = o;
                    }
                    px[yy * d.Width + xx] = p | 0xFF000000u;
                }
            ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st, 0);
            if (hdr_out) *hdr_out = hdr;
            if (peak_out) *peak_out = peak;
            if (over_out) *over_out = 100.0 * over / ((double)d.Width * d.Height);
        }
        ID3D11Texture2D_Release(st);
    }
    ID3D11Texture2D_Release(bb);
    return px;
}

/* what the window shows (the swap chain's picture, shaders included) as
 * present_shot_N.png, for checking post-processing without capturing the
 * screen: requested with each screenshot (gfx.c screenshots(): a script "shot"
 * step or EP_SHOT) through g_present_shot = N + 1 */
static void present_shot(void) {
    int want = g_present_shot;
    if (!want) return;
    g_present_shot = 0;
    int hdr = 0;
    double peak = 0, over = 0;
    uint32_t *px = read_back_buffer(0, 0, (int)g_bb_w, (int)g_bb_h, &hdr, &peak, &over);
    if (!px) return;
    char name[64];
    snprintf(name, sizeof name, "present_shot_%d.png", want - 1);
    write_png(name, px, (int)g_bb_w, (int)g_bb_h);
    free(px);
    if (hdr)
        ep_log("d3d", "%s (%ux%u, HDR10 shown at paper white: peak %.0f nits, %.1f%% of pixels above paper white)",
               name, g_bb_w, g_bb_h, peak, over);
    else
        ep_log("d3d", "%s (%ux%u)", name, g_bb_w, g_bb_h);
}

/* F12 (gfx.c): the player's screenshot. The picture as shown (shaders, widescreen,
 * HDR as SDR), without the black bars and without the FPS counter or menu: taken
 * before they are drawn. Written as a PNG by a background thread (the game does
 * not wait for the disk). */
static int g_pic_x, g_pic_y, g_pic_w, g_pic_h;     /* where the picture is in the back buffer */
static char g_shot_name[MAX_PATH];
static volatile LONG g_shot_wanted;
void d3d_screenshot(const char *path) {
    snprintf(g_shot_name, sizeof g_shot_name, "%s", path);
    InterlockedExchange(&g_shot_wanted, 1);
}
typedef struct { char name[MAX_PATH]; uint32_t *px; int w, h; } ShotJob;
/* a compressed PNG with Windows' own encoder (WIC); write_png (tests) stores the
 * pixels uncompressed: 25 MB for a 4K picture */
static int write_png_wic(const char *path, const uint32_t *rgba, int w, int h) {
    wchar_t wpath[MAX_PATH];
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH)) return 0;
    int ok = 0;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *f = NULL;
    IWICStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    IPropertyBag2 *props = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                   (void **)&f)) &&
        SUCCEEDED(IWICImagingFactory_CreateStream(f, &st)) &&
        SUCCEEDED(IWICStream_InitializeFromFilename(st, wpath, GENERIC_WRITE)) &&
        SUCCEEDED(IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatPng, NULL, &enc)) &&
        SUCCEEDED(IWICBitmapEncoder_Initialize(enc, (IStream *)st, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(enc, &fr, &props)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Initialize(fr, props))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppRGBA;
        if (SUCCEEDED(IWICBitmapFrameEncode_SetSize(fr, (UINT)w, (UINT)h)) &&
            SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(fr, &fmt))) {
            /* the encoder may want another layout: then convert to 24-bit BGR */
            uint8_t *conv = NULL;
            const BYTE *src = (const BYTE *)rgba;
            UINT stride = (UINT)w * 4;
            if (!IsEqualGUID(&fmt, &GUID_WICPixelFormat32bppRGBA)) {
                fmt = GUID_WICPixelFormat24bppBGR;
                IWICBitmapFrameEncode_SetPixelFormat(fr, &fmt);
                stride = ((UINT)w * 3 + 3) & ~3u;
                conv = (uint8_t *)malloc((size_t)stride * h);
                if (conv)
                    for (int y = 0; y < h; y++)
                        for (int x = 0; x < w; x++) {
                            uint32_t c = rgba[(size_t)y * w + x];
                            uint8_t *d = conv + (size_t)y * stride + x * 3;
                            d[0] = (uint8_t)(c >> 16); d[1] = (uint8_t)(c >> 8); d[2] = (uint8_t)c;
                        }
                src = conv;
            }
            if (src && SUCCEEDED(IWICBitmapFrameEncode_WritePixels(fr, (UINT)h, stride, stride * (UINT)h, (BYTE *)src)) &&
                SUCCEEDED(IWICBitmapFrameEncode_Commit(fr)) && SUCCEEDED(IWICBitmapEncoder_Commit(enc)))
                ok = 1;
            free(conv);
        }
    }
    if (props) IPropertyBag2_Release(props);
    if (fr) IWICBitmapFrameEncode_Release(fr);
    if (enc) IWICBitmapEncoder_Release(enc);
    if (st) IWICStream_Release(st);
    if (f) IWICImagingFactory_Release(f);
    if (SUCCEEDED(co)) CoUninitialize();
    return ok;
}
static DWORD WINAPI shot_thread(LPVOID arg) {
    tc_thread(TC_JOB, "screenshot");
    ShotJob *j = (ShotJob *)arg;
    int ok = write_png_wic(j->name, j->px, j->w, j->h) || write_png(j->name, j->px, j->w, j->h);
    ep_log("d3d", "screenshot %s (%dx%d)%s", j->name, j->w, j->h, ok ? "" : ": not written");
    free(j->px);
    free(j);
    return 0;
}
static void player_shot(void) {
    if (!InterlockedExchange(&g_shot_wanted, 0)) return;
    int w = g_pic_w > 0 ? g_pic_w : (int)g_bb_w, h = g_pic_h > 0 ? g_pic_h : (int)g_bb_h;
    uint32_t *px = read_back_buffer(g_pic_w > 0 ? g_pic_x : 0, g_pic_w > 0 ? g_pic_y : 0, w, h, NULL, NULL, NULL);
    if (!px) { ep_log("d3d", "screenshot: the picture could not be read"); return; }
    ShotJob *j = (ShotJob *)malloc(sizeof *j);
    if (!j) { free(px); return; }
    snprintf(j->name, sizeof j->name, "%s", g_shot_name);
    j->px = px; j->w = w; j->h = h;
    HANDLE t = CreateThread(NULL, 0, shot_thread, j, 0, NULL);
    if (t) CloseHandle(t); else shot_thread(j);
}

/* "Compiling shader..." as a texture (white text on black, drawn once with GDI) */
static ID3D11ShaderResourceView *g_msg_srv;

/* The settings menu inside the picture (owner, 2026-12-15: through the CRT shader like the
 * game): with a shader preset on, the picture is copied into g_mp (its own size), the menu
 * drawn over it (overlay_draw_in_picture, laid out in the picture's shape lw x lh), and the
 * preset gets that instead. g_menu_in_pic: done this frame, so finish() does not draw it
 * again over the shader's output. */
static ID3D11Texture2D *g_mp_tex;
static ID3D11RenderTargetView *g_mp_rtv;
static ID3D11ShaderResourceView *g_mp_srv;
static int g_mp_w, g_mp_h, g_menu_in_pic;

static ID3D11ShaderResourceView *menu_into_picture(ID3D11ShaderResourceView *src, int w, int h, int lw, int lh,
                                                   int nw, int wx, int wy, int ww, int wh) {
    if (!src || w <= 0 || h <= 0) return NULL;
    if (w != g_mp_w || h != g_mp_h) {
        if (g_mp_srv) ID3D11ShaderResourceView_Release(g_mp_srv);
        if (g_mp_rtv) ID3D11RenderTargetView_Release(g_mp_rtv);
        if (g_mp_tex) ID3D11Texture2D_Release(g_mp_tex);
        g_mp_tex = NULL; g_mp_rtv = NULL; g_mp_srv = NULL; g_mp_w = g_mp_h = 0;
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_mp_tex)) ||
            FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_mp_tex, NULL, &g_mp_rtv)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_mp_tex, NULL, &g_mp_srv))) {
            ep_log("d3d", "no texture for the menu inside the picture: drawn over it");
            return NULL;
        }
        g_mp_w = w; g_mp_h = h;
    }
    D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_mp_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &src);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
    ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
    overlay_draw_in_picture(g_mp_rtv, w, h, lw, lh, nw, wx, wy, ww, wh);
    return g_mp_srv;
}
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

/* ---- [Video] background ------------------------------------------------------
 * A picture around the game's picture instead of black bars (owner, 2026-12-09:
 * the ornament wall of tools/bezel_bg.py behind crt-consumer-nobloom). A PNG (or
 * any format Windows reads), the path relative to the program's folder or absolute;
 * empty: black. It fills the window (scaled to cover it, centred), with mipmaps so a
 * 4K picture stays clean in a small window. Read every frame (the settings menu
 * changes it live); loaded again only when the setting changes. Not drawn when a
 * shader draws the whole window (Mega Bezel: it gets ours, background_feed). */
static ID3D11ShaderResourceView *g_bg_srv;
static int g_bg_w, g_bg_h;
static char g_bg_setting[MAX_PATH] = "\x01";        /* what is loaded ("\x01": nothing tried yet) */

static void background_load(const char *setting) {
    if (g_bg_srv) { ID3D11ShaderResourceView_Release(g_bg_srv); g_bg_srv = NULL; }
    snprintf(g_bg_setting, sizeof g_bg_setting, "%s", setting);
    if (!*setting) return;
    char path[MAX_PATH * 2];
    if (setting[0] == '\\' || setting[0] == '/' || (setting[0] && setting[1] == ':')) {
        snprintf(path, sizeof path, "%s", setting);
    } else {
        char dir[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, dir, sizeof dir);
        char *slash = n ? strrchr(dir, '\\') : NULL;
        if (slash) *slash = 0; else strcpy(dir, ".");
        snprintf(path, sizeof path, "%s\\%s", dir, setting);
    }
    wchar_t wpath[MAX_PATH * 2];
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH * 2)) return;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICFormatConverter *cv = NULL;
    UINT w = 0, h = 0;
    uint8_t *px = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                   (void **)&f)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, wpath, NULL, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr)) &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &cv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppRGBA,
                                                 WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(IWICFormatConverter_GetSize(cv, &w, &h)) && w && h && w <= 16384 && h <= 16384 &&
        (px = (uint8_t *)malloc((size_t)w * h * 4)) != NULL &&
        SUCCEEDED(IWICFormatConverter_CopyPixels(cv, NULL, w * 4, w * h * 4, px))) {
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = w; td.Height = h; td.MipLevels = 0; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ID3D11Texture2D *tex = NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &tex))) {
            ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)tex, 0, NULL, px, w * 4, 0);
            if (SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, NULL, &g_bg_srv)))
                ID3D11DeviceContext_GenerateMips(g_ctx, g_bg_srv);
            ID3D11Texture2D_Release(tex);
        }
    }
    free(px);
    if (cv) IWICFormatConverter_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (f) IWICImagingFactory_Release(f);
    if (SUCCEEDED(co)) CoUninitialize();
    g_bg_w = (int)w; g_bg_h = (int)h;
    if (g_bg_srv) ep_log("d3d", "background %s (%ux%u)", path, w, h);
    else ep_log("d3d", "background %s: could not be read (black instead)", path);
}

/* [Video] background_blur and background_brightness (owner, 2026-12-09; both live):
 * the picture is blurred and darkened on the GPU into a texture once, whenever the
 * picture, either slider or the window's size changes; each frame only draws that.
 * Blur: a Gaussian in two passes (across, then down), its width 0-4% of the window's
 * height (100: about 43 pixels at 1080p). The passes read a smaller mip level of the
 * picture (from mipmaps made at load), so the kernel stays under 40 taps for any blur
 * and a 4K picture is not sampled sparsely in a small window. */
static const char k_blur_hlsl[] =
    "Texture2D<float4> src : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "cbuffer B : register(b0) { float2 stp; float lod; float sigma; float bright; float radius; float2 pad; };\n"
    "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "float4 ps_blur(V i) : SV_Target {\n"
    "    float3 acc = 0; float wsum = 0; int r = (int)radius;\n"
    "    [loop] for (int k = -r; k <= r; k++) {\n"
    "        float w = sigma > 0 ? exp(-0.5 * k * k / (sigma * sigma)) : (k == 0 ? 1.0 : 0.0);\n"
    "        acc += w * src.SampleLevel(smp, i.uv + stp * k, lod).rgb; wsum += w;\n"
    "    }\n"
    "    return float4(acc / wsum * bright, 1);\n"
    "}\n";
static ID3D11PixelShader *g_ps_blur;
static ID3D11Buffer *g_blur_cb;
static ID3D11Texture2D *g_bgp_tex[2];
static ID3D11RenderTargetView *g_bgp_rtv[2];
static ID3D11ShaderResourceView *g_bgp_srv[2];
static int g_bgp_w, g_bgp_h;                 /* the size of the processed textures */
static int g_bgp_key[5] = {-1};              /* what they were made for: window w h, blur, brightness, load count */
static int g_bg_loads;                       /* counts background_load calls (a new picture) */

static int background_targets(int w, int h) {
    if (g_bgp_tex[0] && g_bgp_w == w && g_bgp_h == h) return 1;
    for (int i = 0; i < 2; i++) {
        if (g_bgp_srv[i]) { ID3D11ShaderResourceView_Release(g_bgp_srv[i]); g_bgp_srv[i] = NULL; }
        if (g_bgp_rtv[i]) { ID3D11RenderTargetView_Release(g_bgp_rtv[i]); g_bgp_rtv[i] = NULL; }
        if (g_bgp_tex[i]) { ID3D11Texture2D_Release(g_bgp_tex[i]); g_bgp_tex[i] = NULL; }
    }
    D3D11_TEXTURE2D_DESC td = {0};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    for (int i = 0; i < 2; i++)
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_bgp_tex[i])) ||
            FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_bgp_tex[i], NULL, &g_bgp_rtv[i])) ||
            FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_bgp_tex[i], NULL, &g_bgp_srv[i])))
            return 0;
    g_bgp_w = w; g_bgp_h = h;
    return 1;
}

/* one blur pass: src (at mip level lod) -> target i, along stp (uv per tap) */
static void blur_pass(ID3D11ShaderResourceView *src, float lod, int i, float sx, float sy, float sigma, float radius,
                      float bright) {
    float cb[8] = {sx, sy, lod, sigma, bright, radius, 0, 0};
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_blur_cb, 0, NULL, cb, 0, 0);
    D3D11_VIEWPORT vp = {0, 0, (float)g_bgp_w, (float)g_bgp_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_bgp_rtv[i], NULL);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_blur, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_blur_cb);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &src);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp_smooth);
    ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
}

/* the picture to show for a bw x bh window (loaded, blurred, darkened as set), its
 * shown size in cw x ch; NULL: none */
static ID3D11ShaderResourceView *background_prepare(int bw, int bh, float *cw_out, float *ch_out) {
    const char *s = config_str("Video", "background");
    if (strcmp(s, g_bg_setting) != 0) { background_load(s); g_bg_loads++; }
    if (!g_bg_srv || g_bg_w <= 0 || g_bg_h <= 0) return NULL;
    /* cover: the smallest size with the picture's shape that fills the window */
    float sc = (float)bw / g_bg_w > (float)bh / g_bg_h ? (float)bw / g_bg_w : (float)bh / g_bg_h;
    float cw = g_bg_w * sc, ch = g_bg_h * sc;
    *cw_out = cw; *ch_out = ch;
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    ID3D11ShaderResourceView *show = g_bg_srv;
    int blur = (int)config_num("Video", "background_blur", 0, 100);
    int bright = (int)config_num("Video", "background_brightness", 0, 100);
    if (!g_ps_blur) {
        ID3DBlob *pb = d3d_compile(k_blur_hlsl, sizeof k_blur_hlsl - 1, "ps_blur", "ps_5_0");
        if (pb) {
            ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL,
                                           &g_ps_blur);
            ID3D10Blob_Release(pb);
        }
        D3D11_BUFFER_DESC bd = {0};
        bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_blur_cb);
    }
    if (g_ps_blur && g_blur_cb && g_samp_smooth) {
        int key[5] = {bw, bh, blur, bright, g_bg_loads};
        /* the mip level to work at: no finer than the size it is shown at, and coarse
         * enough that the blur is at most 6 texels there */
        float sigma0 = blur / 100.0f * 0.04f * bh / sc;          /* in the picture's own pixels */
        int levels = 1;
        while ((g_bg_w >> levels) > 0 || (g_bg_h >> levels) > 0) levels++;
        int lv = 0;
        while (lv + 1 < levels && (g_bg_w >> (lv + 1)) >= cw && (g_bg_h >> (lv + 1)) >= ch) lv++;
        while (lv + 1 < levels && sigma0 / (float)(1 << lv) > 6.0f) lv++;
        int tw = g_bg_w >> lv, th = g_bg_h >> lv;
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
        int ready = memcmp(key, g_bgp_key, sizeof key) == 0 && g_bgp_w == tw && g_bgp_h == th;
        if (!ready && background_targets(tw, th)) {
            float sg = sigma0 / (float)(1 << lv);
            float r = ceilf(3.0f * sg);
            if (r > 40) r = 40;
            blur_pass(g_bg_srv, (float)lv, 0, 1.0f / tw, 0, sg, r, 1.0f);
            blur_pass(g_bgp_srv[0], 0, 1, 0, 1.0f / th, sg, r, bright / 100.0f);
            memcpy(g_bgp_key, key, sizeof key);
            ready = 1;
        }
        if (ready && g_bgp_srv[1]) show = g_bgp_srv[1];
    }
    return show;
}

static int background_draw(ID3D11RenderTargetView *rt, int bw, int bh) {
    float cw, ch;
    ID3D11ShaderResourceView *show = background_prepare(bw, bh, &cw, &ch);
    if (!show) return 0;
    D3D11_VIEWPORT vp = {(bw - cw) / 2, (bh - ch) / 2, cw, ch, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rt, NULL);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &show);
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, g_samp_smooth ? &g_samp_smooth : &g_samp);
    ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
    return 1;
}

/* Mega Bezel's copy of the background (shaders.c g_mbz): once the picture, the sliders
 * and the window size have rested for half a second, the processed picture is read
 * back and written as a PNG in %TEMP% (on its own thread), then handed to shaders.c,
 * which compiles it in. Unprocessed (brightness 100, blur 0): the file itself. */
typedef struct { char path[MAX_PATH * 2]; uint32_t *px; int w, h, bright, blur; } BgJob;
static volatile LONG g_feed_busy;           /* a PNG is being written */
static BgJob *volatile g_feed_done;         /* ... and is ready to hand over */
static int g_feed_seq;
static char g_feed_old[2][MAX_PATH * 2];    /* the last two written (deleted in turn, at exit) */

static DWORD WINAPI feed_thread(LPVOID arg) {
    tc_thread(TC_JOB, "picture feed");
    BgJob *j = (BgJob *)arg;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int ok = write_png_wic(j->path, j->px, j->w, j->h);
    if (SUCCEEDED(co)) CoUninitialize();
    free(j->px); j->px = NULL;
    if (!ok) { ep_log("d3d", "could not write %s (Mega Bezel keeps its picture)", j->path); free(j); j = NULL; }
    InterlockedExchangePointer((PVOID volatile *)&g_feed_done, j);
    InterlockedExchange(&g_feed_busy, 0);
    return 0;
}

static void feed_cleanup(void) {
    for (int i = 0; i < 2; i++) if (g_feed_old[i][0]) DeleteFileA(g_feed_old[i]);
}

static void background_feed(int bw, int bh) {
    static int fed[5] = {-1}, pend[5] = {-2};
    static ULONGLONG since;
    BgJob *done = (BgJob *)InterlockedExchangePointer((PVOID volatile *)&g_feed_done, NULL);
    if (done) {
        shaders_feed_background(done->path, done->bright, done->blur);
        free(done);
    }
    const char *set = config_str("Video", "background");
    int blur = (int)config_num("Video", "background_blur", 0, 100);
    int bright = (int)config_num("Video", "background_brightness", 0, 100);
    float cw, ch;
    ID3D11ShaderResourceView *show = *set ? background_prepare(bw, bh, &cw, &ch) : NULL;
    if (!show) {
        if (fed[0] != 0) { shaders_feed_background("", 100, 0); memset(fed, 0, sizeof fed); }
        return;
    }
    int key[5] = {bw, bh, blur, bright, g_bg_loads};
    if (!memcmp(key, fed, sizeof key) || g_feed_busy) return;
    ULONGLONG now = GetTickCount64();
    if (memcmp(key, pend, sizeof key)) { memcpy(pend, key, sizeof key); since = now; return; }
    if (now - since < 500) return;
    memcpy(fed, key, sizeof key);
    if (show == g_bg_srv) {                 /* as it is: the file */
        char path[MAX_PATH * 2];
        if (set[0] == '\\' || set[0] == '/' || (set[0] && set[1] == ':')) snprintf(path, sizeof path, "%s", set);
        else {
            char dir[MAX_PATH];
            DWORD n = GetModuleFileNameA(NULL, dir, sizeof dir);
            char *slash = n ? strrchr(dir, '\\') : NULL;
            if (slash) *slash = 0; else strcpy(dir, ".");
            snprintf(path, sizeof path, "%s\\%s", dir, set);
        }
        shaders_feed_background(path, 100, 0);
        return;
    }
    /* the processed texture (g_bgp_tex[1], RGBA8) read back, cut to the window's shape (centred,
     * as background_draw covers the window): Mega Bezel fits its background to the height and
     * filled the sides of a narrower picture with mirrored copies (owner, 2026-12-12) */
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(g_bgp_tex[1], &d);
    UINT cx = 0, cy = 0, cwid = d.Width, chei = d.Height;
    if ((double)d.Width * bh > (double)d.Height * bw) {          /* wider than the window */
        cwid = (UINT)((double)d.Height * bw / bh + 0.5);
        if (cwid < 1) cwid = 1;
        cx = (d.Width - cwid) / 2;
    } else {
        chei = (UINT)((double)d.Width * bh / bw + 0.5);
        if (chei < 1) chei = 1;
        cy = (d.Height - chei) / 2;
    }
    D3D11_BOX box = {cx, cy, 0, cx + cwid, cy + chei, 1};
    d.Width = cwid; d.Height = chei;
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st))) return;
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)g_bgp_tex[1], 0,
                                              &box);
    D3D11_MAPPED_SUBRESOURCE m;
    BgJob *j = (BgJob *)calloc(1, sizeof *j);
    if (j && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        j->w = (int)d.Width; j->h = (int)d.Height; j->bright = bright; j->blur = blur;
        j->px = (uint32_t *)malloc((size_t)j->w * j->h * 4);
        for (int y = 0; j->px && y < j->h; y++)
            memcpy(j->px + (size_t)y * j->w, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)j->w * 4);
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
    if (!j || !j->px) { if (j) free(j->px); free(j); return; }
    char tmp[MAX_PATH];
    if (!GetTempPathA(sizeof tmp, tmp)) strcpy(tmp, ".\\");
    int slot = g_feed_seq & 1;
    snprintf(j->path, sizeof j->path, "%seternal-poison-bg-%lu-%d.png", tmp, GetCurrentProcessId(), g_feed_seq++);
    if (g_feed_old[slot][0]) DeleteFileA(g_feed_old[slot]);
    snprintf(g_feed_old[slot], sizeof g_feed_old[slot], "%s", j->path);
    static int once;
    if (!once) { once = 1; atexit(feed_cleanup); }
    InterlockedExchange(&g_feed_busy, 1);
    HANDLE t = CreateThread(NULL, 0, feed_thread, j, 0, NULL);
    if (t) CloseHandle(t);
    else { free(j->px); free(j); InterlockedExchange(&g_feed_busy, 0); }
}

/* the end of every frame: the HDR passes, the settings menu, the test capture, present.
 * scene_in_bb: an HDR preset already wrote the picture as HDR10 into the back buffer. */
static void finish(int scene_in_bb) {
    if (g_hdr) {
        if (!scene_in_bb) hdr_pass(g_sdr_srv, 0);
        player_shot();
        if (overlay_visible() && (!g_menu_in_pic || overlay_over_picture())) {   /* the menu / FPS counter at paper white, over the HDR picture */
            static const float clear0[4] = {0, 0, 0, 0};
            ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_ui_rtv, clear0);
            overlay_draw(g_ui_rtv, (int)g_bb_w, (int)g_bb_h);
            hdr_pass(g_ui_srv, 1);
        }
    } else {
        player_shot();
        if (!g_menu_in_pic || overlay_over_picture()) overlay_draw(g_rtv, (int)g_bb_w, (int)g_bb_h);   /* the settings menu, when open */
    }
    present_shot();
    /* vsync (no ALLOW_TEARING): Windows queues frames for the next refresh and
     * would block us when the queue is full (always, when the window is hidden
     * behind others): DO_NOT_WAIT drops the frame instead, the game never waits */
    HRESULT hr = IDXGISwapChain1_Present(g_swap, 0, g_tearing ? DXGI_PRESENT_ALLOW_TEARING : DXGI_PRESENT_DO_NOT_WAIT);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) g_perf_present_drops++;     /* the performance overlay */
}

void d3d_present(void) {
    TC_GPU();
    resize_if_needed();
    if (!g_hdr_failed) {
        int want = hdr_wanted();
        if (want != g_hdr) hdr_switch(want);
    }
    if (!g_rtv) return;
    g_menu_in_pic = 0;
    /* a shader preset gets the native picture (docs/HIGH_RESOLUTION.md section 8): the GS is
     * asked for it from the next frame on */
    {
        int native = shaders_enabled() || shaders_pending();
        gs_gpu_display_native(native);
        /* both on: a note, once each time they meet (owner, 2026-12-11) */
        static int clash;
        int now = native && gs_gpu_hw_on() && gs_hw_scale() > 1;
        if (now && !clash)
            overlay_toast("Shader preset on: native resolution", 6.0);
        clash = now;
    }
    if (g_hdr && !hdr_targets()) {
        ep_log("d3d", "no HDR intermediate textures: SDR output");
        g_hdr_failed = 1;
        hdr_switch(0);
        if (!g_rtv) return;
    }
    /* where the picture goes: the back buffer, or with HDR the SDR picture for the HDR pass */
    ID3D11RenderTargetView *rt = g_hdr ? g_sdr_rtv : g_rtv;
    static const float black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_rtv, black);
    if (rt != g_rtv) ID3D11DeviceContext_ClearRenderTargetView(g_ctx, rt, black);
    if (shaders_pending()) {
        /* the [Video] shader is still compiling (shaders.c): a black screen with a
         * note rather than the game without its shader (owner, 2026-12-07) */
        if (!g_msg_srv) make_message("Compiling shader...");
        if (g_msg_srv) {
            D3D11_VIEWPORT vp = {(float)(((int)g_bb_w - g_msg_w) / 2), (float)(((int)g_bb_h - g_msg_h) / 2),
                                 (float)g_msg_w, (float)g_msg_h, 0, 1};
            ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rt, NULL);
            ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
            ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
            ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &g_msg_srv);
            ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
            ID3D11DeviceContext_Draw(g_ctx, 3, 0);
        }
        finish(0);
        return;
    }
    if (g_frame_srv) {
        /* [Video] scale (owner, 2026-12-08: the three that matter for shaders):
         * stretch: as large as fits, 4:3 (16:9 with widescreen): the TV's shape;
         * stretch_aspect: as large as fits with square game pixels (640:448, a
         * little wider than 4:3; widescreen: the width x 4/3);
         * integer: the largest whole multiple that fits, width and height (CRT
         * shaders: even scanlines and an even mask; with the height alone a whole
         * multiple the mask beat against uneven columns: vertical bands).
         * Older values (1x-8x, integer_height) count as integer. Read each frame:
         * the settings menu changes it live. */
        int mode;                           /* 0 stretch, 1 stretch_aspect, 2 integer */
        {
            const char *s = config_str("Video", "scale");
            mode = !_stricmp(s, "stretch_aspect") ? 1
                 : (!_stricmp(s, "integer") || !_stricmp(s, "integer_height") || atoi(s) > 0) ? 2 : 0;
        }
        int bw = (int)g_bb_w, bh = (int)g_bb_h, vw, vh;
        /* the picture's shape: 4:3, or 16:9 with [Video] widescreen (not during movies) */
        int ax = picture_wide() ? 16 : 4, ay = picture_wide() ? 9 : 3;
        /* square game pixels: the frame's size (widescreen: the same height, the width
         * x 4/3, as 16:9 is 4:3 widened by 4/3) */
        /* (at the internal resolution: the native frame's size, the picture's shape) */
        int nw = g_frame_w / g_frame_scale, nh = g_frame_h / g_frame_scale;
        int fw = nw > 0 ? (ax == 16 ? (nw * 4 + 1) / 3 : nw) : 0, fh = nh;
        if (mode == 2 && fw > 0 && fh > 0) {
            int m = 64;
            while (m > 1 && (fw * m > bw || fh * m > bh)) m--;
            vw = fw * m; vh = fh * m;
        } else {
            if (mode == 1 && fw > 0 && fh > 0) { ax = fw; ay = fh; }
            if ((long long)bw * ay > (long long)bh * ax) { vh = bh; vw = (int)(((long long)bh * ax + ay / 2) / ay); }
            else { vw = bw; vh = (int)(((long long)bw * ay + ax / 2) / ax); }
        }
        D3D11_VIEWPORT vp = {(float)((bw - vw) / 2), (float)((bh - vh) / 2), (float)vw, (float)vh, 0, 1};
        g_pic_x = (bw - vw) / 2; g_pic_y = (bh - vh) / 2; g_pic_w = vw; g_pic_h = vh;
        {   /* in game.log when it changes: picture size questions (banding, scaling) */
            static int lw, lh, lfw, lfh, lbw, lbh;
            if (vw != lw || vh != lh || g_frame_w != lfw || g_frame_h != lfh || bw != lbw || bh != lbh) {
                lw = vw; lh = vh; lfw = g_frame_w; lfh = g_frame_h; lbw = bw; lbh = bh;
                ep_log("d3d", "picture: game %dx%d shown at %dx%d in a %dx%d window", g_frame_w, g_frame_h, vw, vh, bw, bh);
            }
        }
        /* [Video] shader (shaders.c): the preset draws the picture into the same area */
        /* Mega Bezel presets (shaders_whole_window) get the whole window and keep
         * the shape itself (bezel presets such as Mega Bezel draw the frame around it) */
        int whole = shaders_whole_window();
        if (whole && shaders_loaded() && shaders_enabled()) { g_pic_x = g_pic_y = 0; g_pic_w = bw; g_pic_h = bh; }
        int hdr_preset = g_hdr && shaders_hdr();     /* writes HDR10 into the back buffer itself */
        /* [Video] background around the picture (not with a window-wide shader, which
         * draws its own: Mega Bezel gets ours as its own; our TV frames leave it out, and are
         * blended over it; not with an HDR preset, which writes the back buffer directly) */
        if (!hdr_preset && !(whole && !shaders_transparent() && shaders_loaded() && shaders_enabled())) background_draw(rt, bw, bh);
        if (shaders_takes_background()) background_feed(bw, bh);    /* Mega Bezel: its own copy */
        /* the settings menu inside the picture: through a preset, and always in the game's
         * own look (overlay_menu_styled: shown like the game's own screens). Laid out at the
         * picture's native height, in the shape it is shown at (vw x vh), or in the game's own
         * native pixels (nw) for the game's look; drawn into the picture's texels */
        ID3D11ShaderResourceView *src = g_frame_srv;
        if (overlay_menu_in_picture() && ((shaders_loaded() && shaders_enabled()) || overlay_menu_styled()) &&
            vh > 0 && nh > 0) {
            int lh = nh, lw = (int)(((long long)nh * vw + vh / 2) / vh);
            ID3D11ShaderResourceView *m = menu_into_picture(g_frame_srv, g_frame_w, g_frame_h, lw, lh, nw,
                                                            (bw - vw) / 2, (bh - vh) / 2, vw, vh);
            if (m) { src = m; g_menu_in_pic = 1; }
        }
        int drawn = shaders_draw(g_dev, g_ctx, src, g_frame_w, g_frame_h, hdr_preset ? g_rtv : rt,
                                 whole ? 0 : (bw - vw) / 2, whole ? 0 : (bh - vh) / 2, whole ? bw : vw,
                                 whole ? bh : vh, hdr_preset, g_paper);
        if (drawn == 2) {
            /* a preset whose alpha is coverage (shaders.c preset_transparent): its picture
             * blended over the background, which shows outside its curved screen */
            ID3D11ShaderResourceView *ps_srv = (ID3D11ShaderResourceView *)shaders_picture_srv();
            static const float zero[4] = {0, 0, 0, 0};
            D3D11_VIEWPORT pvp = {(float)g_pic_x, (float)g_pic_y, (float)g_pic_w, (float)g_pic_h, 0, 1};
            ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rt, NULL);
            ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &pvp);
            ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
            ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_alpha ? g_ps_alpha : g_ps, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &ps_srv);
            ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_samp);
            ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend_pm, zero, 0xFFFFFFFFu);
            ID3D11DeviceContext_Draw(g_ctx, 3, 0);
            ID3D11DeviceContext_OMSetBlendState(g_ctx, NULL, zero, 0xFFFFFFFFu);
            ID3D11ShaderResourceView *none = NULL;
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &none);
        }
        if (drawn) {
            finish(hdr_preset);
            return;
        }
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rt, NULL);
        ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
        /* the picture larger than where it goes (internal resolution above the window's): the
         * area filter; else as before (point, or [Video] smooth) */
        float rx = vw > 0 ? (float)g_frame_w / (float)vw : 1, ry = vh > 0 ? (float)g_frame_h / (float)vh : 1;
        int down = g_ps_down && g_down_cb && g_samp_smooth && (rx > 1.01f || ry > 1.01f);
        if (down) {
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_down_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                float *f = (float *)m.pData;
                int n = (int)ceilf(rx > ry ? rx : ry);
                f[0] = 1.0f / (float)vw; f[1] = 1.0f / (float)vh;
                f[2] = (float)(n < 1 ? 1 : n > 8 ? 8 : n); f[3] = 0;
                ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_down_cb, 0);
            }
            ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_down_cb);
        }
        ID3D11DeviceContext_PSSetShader(g_ctx, down ? g_ps_down : g_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &src);   /* the picture, or it with the menu */
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1,
                                          (down || config_bool("Video", "smooth")) && g_samp_smooth ? &g_samp_smooth
                                                                                                    : &g_samp);
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
    }
    finish(0);
}
