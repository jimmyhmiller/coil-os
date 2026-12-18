# Linux Cirrus display and blitter adapter

The hardware routines are from Linux v6.12 at commit
`adc218676eef25575469234709c2d87185ca223a`.

- [Cirrus DRM](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/drivers/gpu/drm/tiny/cirrus.c)
  supplies register helpers, mode setting, color format, pitch, and scanout.
- [Cirrus framebuffer driver](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/drivers/video/fbdev/cirrusfb.c)
  supplies rectangle-fill setup, register programming, and engine start.

The excerpts keep the upstream function bodies and attribution. The adapter
supplies volatile MMIO, validates the apertures and frame bounds, and invokes
these routines on QEMU's emulated Cirrus GD5446. It operates on two VRAM pages.
During initialization the CPU zeros a sample on the back page, the blitter
fills it, and the adapter reads it back to validate the engine. The desktop
uses the blitter for large solid rectangles and the CPU for glyphs and cursor
details. Linux's DRM and fbdev APIs remain outside the wrapper.

`coil run -- blit` enables this path. It is an emulated 2D engine and currently
has no physical GPU acceleration or Framework Radeon support.
