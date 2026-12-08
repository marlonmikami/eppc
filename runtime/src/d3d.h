/* Direct3D 11 device and presentation (d3d.c). */
#ifndef EP_D3D_H
#define EP_D3D_H

#include <stddef.h>
#include <stdint.h>
#include <windows.h>

int d3d_init(HWND hwnd);                                  /* 0: not available (use GDI) */
void d3d_upload_frame(const uint32_t *rgba, int w, int h);
void d3d_present(void);
void d3d_present_srv(void *srv, int w, int h);            /* an ID3D11ShaderResourceView of w x h */
void d3d_device(void **device, void **context);

void d3d_screenshot(const char *path);     /* F12: the picture as shown, as a PNG (written in the background) */

#endif
