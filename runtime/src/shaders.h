/* Post-processing shaders (RetroArch slang presets through librashader): shaders.c */
#ifndef EP_SHADERS_H
#define EP_SHADERS_H
#ifdef __cplusplus
extern "C" {
#endif

/* draws src (w x h) into dst at the viewport through the [Video] shader preset;
 * 0: no shader (not set, missing, failed, or switched off): draw it yourself.
 * Takes ID3D11Device / ID3D11DeviceContext / ShaderResourceView / RenderTargetView. */
int shaders_draw(void *dev, void *ctx, void *src_srv, int src_w, int src_h, void *dst_rtv, int x, int y, int w, int h,
                 int hdr10, float paper_white_nits);
/* the preset has its own HDR output (shaders/hdr: Sony Megatron, crt-adamant): with an HDR10
 * swap chain, shaders_draw(..., hdr10 = 1) writes HDR10 itself into the back buffer */
int shaders_hdr(void);
void shaders_toggle(void);      /* F8 */
int shaders_pending(void);        /* 1 while the [Video] shader is still compiling */
void shaders_start(void *device); /* start compiling the [Video] shader in the background (d3d_init) */
int shaders_loaded(void);         /* a [Video] shader is set and compiled (the menu's on/off button) */
int shaders_enabled(void);        /* ... and not switched off */
void shaders_reload(void);        /* [Video] shader changed (settings menu): compile it in the background,
                                   * the old one draws until the new one is ready */
int shaders_compiling(void);      /* a compile is running (the menu says so) */
int shaders_failed(void);         /* the chosen preset did not load (reason in game.log) */

#ifdef __cplusplus
}
#endif
#endif
