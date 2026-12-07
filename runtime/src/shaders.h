/* Post-processing shaders (RetroArch slang presets through librashader): shaders.c */
#ifndef EP_SHADERS_H
#define EP_SHADERS_H

/* draws src (w x h) into dst at the viewport through the [Video] shader preset;
 * 0: no shader (not set, missing, failed, or switched off): draw it yourself.
 * Takes ID3D11Device / ID3D11DeviceContext / ShaderResourceView / RenderTargetView. */
int shaders_draw(void *dev, void *ctx, void *src_srv, int src_w, int src_h, void *dst_rtv, int x, int y, int w, int h);
void shaders_toggle(void);      /* F8 */
int shaders_pending(void);        /* 1 while the [Video] shader is still compiling */
void shaders_start(void *device); /* start compiling the [Video] shader in the background (d3d_init) */

#endif
