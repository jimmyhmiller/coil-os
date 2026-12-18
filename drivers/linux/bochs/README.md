# Linux Bochs DRM hardware adapter

`linux_hw.inc` contains the register definitions and hardware probe, mode
setting, pixel format, blanking, and scanout-base routines from Linux v6.12
[`drivers/gpu/drm/tiny/bochs.c`](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/drivers/gpu/drm/tiny/bochs.c).
The included functions are unchanged. The wrapper supplies the types and
platform functions they use. Linux's DRM userspace API, GEM/TTM management,
EDID selection, and atomic modesetting framework are outside this adapter.

Coil discovers PCI `1234:1111` and sizes and validates its two 32-bit MMIO
apertures. Coil supplies uncached virtual mappings through the driver's
`ioremap` adapter. The driver owns one display on the boot CPU. It calls the Linux hardware routines after
`ExitBootServices` to initialize the display, set a 960×540 XRGB8888 mode,
and select the scanout page. Coil draws two test frames directly into VRAM.
When desktop input is available, Notes draws into the back buffer
and presents it through the same scanout routine.

The Bochs/QEMU adapter supplies framebuffer scanout. It does not provide
accelerated rendering, GPU compute, or support for the Framework Radeon.
