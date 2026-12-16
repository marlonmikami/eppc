# HDR output

The game's picture (made for SDR TVs) shown on an HDR display: whites at a set
brightness, the brightest parts stretched toward the display's peak. Same idea as
RetroArch's own HDR option (a final pass after the shader chain, whatever the
shader), written from scratch (RetroArch is GPL).

## For players

`game.ini` `[Video]`, also in the settings menu (F1), all live:

| setting | default | what |
| --- | --- | --- |
| `hdr` | `auto` | `auto`: HDR when the window's display is in HDR mode (Windows: Settings > Display > Use HDR); `off`; `on` (always, for testing; game.ini only, the menu offers AUTO and OFF) |
| `hdr_brightness` | 200 | nits for the game's white (paper white); raise it if the picture looks dim |
| `hdr_peak` | 600 | nits for the brightest highlights (about the TV's peak); equal to `hdr_brightness`: no expansion |
| `hdr_saturation` | 1 | 0.5-2 |

In the menu the two nit sliders move in steps of 5 (dragging and Left/Right).

Shader presets from the collection's `hdr` folder (Sony Megatron, crt-adamant; not in the
shipped set, a player can add them to `shaders/`) have their own HDR
output: on an HDR display they write HDR themselves (our pass is skipped);
`hdr_brightness` is handed to them as their paper white. Their other levels are
preset parameters (Megatron: set its peak/paper white parameters for the TV).

## How it works (runtime/src/d3d.c)

| step | what |
| --- | --- |
| detect | `display_is_hdr`: the DXGI output with the largest overlap with the window, `DXGI_OUTPUT_DESC1.ColorSpace == G2084_P2020`; the factory is recreated when `IsCurrent()` is false (displays changed); checked about once a second, -1 while minimized (keep the last answer) |
| switch | `hdr_switch`: `ResizeBuffers` to `R10G10B10A2_UNORM` + `SetColorSpace1(RGB_FULL_G2084_NONE_P2020)` after `CheckColorSpaceSupport`; back: `R8G8B8A8_UNORM` + `G22_NONE_P709`. Failure: stays SDR for the session |
| draw | the picture (or an SDR shader chain) goes into `g_sdr` (RGBA16F, back-buffer size) instead of the back buffer |
| HDR pass | `k_hdr_hlsl`: gamma 2.2 to linear; saturation around Rec.709 luminance y; gain `lerp(1, peak/paper, y^3)` (shadows and midtones stay, highlights stretch); Rec.709 -> Rec.2020 matrix; x paper white nits; PQ (SMPTE ST 2084) |
| HDR presets | `shaders_hdr()`: librashader's `libra_preset_color_space` is HDR10 (10-bit final pass: Megatron v1), or scRGB (float final pass) **and** a pass reads the `HDRMode` uniform (Megatron v2, crt-adamant; shaders.c scans the passes' sources and includes through `#reference`s). Float output alone is not HDR: Mega Bezel uses float framebuffers for SDR (treated as HDR it came out oversaturated, owner 2026-12-07). The chain renders straight into the back buffer with frame option `color_space = HDR10`, `brightness_nits = paper white` |
| menu | ImGui draws into `g_ui` (cleared to 0), laid over with the same pass in `ui` mode: un-premultiply, no expansion (paper white), alpha blend |
| checking | `present_shot_N.png` decodes HDR10 back (PQ inverse, 2020 -> 709, paper white = 255) and logs the peak nits and the share of pixels above paper white; `EP_HDR=on` forces HDR on an SDR display (Windows tone-maps it) |

Preset classification checked: Mega Bezel POTATO SDR (our pass, peak 412 nits, normal
colours); Megatron v1 default-hdr, v2 default, crt-adamant default: own HDR10.
Checked 2026-12-07 with `EP_HDR=on`: title peak 598 nits at peak 600, 6.4% of
pixels above paper white; midtones identical to SDR; menu at 199 nits; crt-lottes
through the pass (432 nits); Sony Megatron HDR writing HDR10 itself (784 nits).

## Reuse in another port

Game-neutral: any Direct3D 11 flip-model presenter. Needs the SDR picture in a
texture, a full-screen-triangle vertex shader, and the overlay drawn separately.
