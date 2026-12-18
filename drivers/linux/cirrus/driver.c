// SPDX-License-Identifier: GPL-2.0-only
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef unsigned short u_short;
typedef unsigned long u_long;
typedef unsigned char u_char;

#define __iomem
#define VGA_CRTC_H_TOTAL 0x00
#define VGA_CRTC_H_DISP 0x01
#define VGA_CRTC_H_SYNC_START 0x04
#define VGA_CRTC_H_SYNC_END 0x05
#define VGA_CRTC_V_TOTAL 0x06
#define VGA_CRTC_OVERFLOW 0x07
#define VGA_CRTC_MAX_SCAN 0x09
#define VGA_CRTC_V_SYNC_END 0x11
#define VGA_CRTC_V_DISP_END 0x12
#define VGA_CRTC_OFFSET 0x13
#define VGA_CRTC_MODE 0x17
#define CL_CRT1A 0x1a
#define VGA_GFX_SR_VALUE 0x00
#define VGA_GFX_SR_ENABLE 0x01
#define VGA_GFX_MODE 0x05
#define VGA_GFX_MISC 0x06
#define CL_GR10 0x10
#define CL_GR11 0x11
#define CL_GR12 0x12
#define CL_GR13 0x13
#define CL_GR14 0x14
#define CL_GR15 0x15
#define CL_GR20 0x20
#define CL_GR21 0x21
#define CL_GR22 0x22
#define CL_GR23 0x23
#define CL_GR24 0x24
#define CL_GR25 0x25
#define CL_GR26 0x26
#define CL_GR27 0x27
#define CL_GR28 0x28
#define CL_GR29 0x29
#define CL_GR2A 0x2a
#define CL_GR2C 0x2c
#define CL_GR2D 0x2d
#define CL_GR2E 0x2e
#define CL_GR30 0x30
#define CL_GR31 0x31
#define CL_GR32 0x32
#define DRM_FORMAT_C8 0x20203843
#define DRM_FORMAT_RGB565 0x36314752
#define DRM_FORMAT_RGB888 0x34324752
#define DRM_FORMAT_XRGB8888 0x34325258

struct cirrus_device { u8 *mmio; };
struct drm_display_mode { int htotal, hsync_end, hsync_start, hdisplay, vtotal, vdisplay; };
struct drm_format_info { u32 format; };

static u8 ioread8(const volatile void *address) { return *(const volatile u8 *)address; }
static void iowrite8(u8 value, volatile void *address) { *(volatile u8 *)address = value; }
static void cpu_relax(void) { __asm__ volatile("pause"); }

#include "linux_mode.inc"

static u8 vga_rgfx(u8 *registers, u8 index)
{
	iowrite8(index, registers + GFX_INDEX);
	return ioread8(registers + GFX_DATA);
}

static void vga_wgfx(u8 *registers, u8 index, u8 value)
{
	iowrite8(index, registers + GFX_INDEX);
	iowrite8(value, registers + GFX_DATA);
}

#include "linux_blit.inc"

enum { WIDTH = 960, HEIGHT = 540, PITCH = WIDTH * 4, PAGE_BYTES = HEIGHT * PITCH };
static struct cirrus_device display;
static volatile u32 *vram;

static bool wait_for_engine(void)
{
	for (unsigned i = 0; i < 100000; ++i) {
		if (!(vga_rgfx(display.mmio, CL_GR31) & 0x0b))
			return true;
		cpu_relax();
	}
	return false;
}

bool coil_linux_cirrus_fill(u32 page, u32 x, u32 y, u32 width, u32 height, u32 color)
{
	if (!vram || page > 1 || x >= WIDTH || y >= HEIGHT ||
	    !width || !height || width > WIDTH - x || height > HEIGHT - y ||
	    !wait_for_engine())
		return false;
	cirrusfb_RectFill(display.mmio, 32, x * 4, page * HEIGHT + y,
			  width * 4, height, color, color, PITCH, 0x40);
	return wait_for_engine();
}

u32 *coil_linux_cirrus_open(u32 fb, u32 fb_size, u32 mmio, u32 mmio_size)
{
	if (!fb || !mmio || fb_size < 2 * PAGE_BYTES || mmio_size < 0x20 ||
	    (uint64_t)fb + fb_size > 0x100000000ull ||
	    (uint64_t)mmio + mmio_size > 0x100000000ull)
		return NULL;
	display.mmio = (u8 *)(uintptr_t)mmio;
	vram = (volatile u32 *)(uintptr_t)fb;

	struct drm_display_mode mode = {
		.hdisplay = WIDTH, .hsync_start = 1008, .hsync_end = 1040, .htotal = 1120,
		.vdisplay = HEIGHT, .vtotal = 562,
	};
	struct drm_format_info format = { .format = DRM_FORMAT_XRGB8888 };
	cirrus_mode_set(&display, &mode);
	cirrus_format_set(&display, &format);
	cirrus_pitch_set(&display, PITCH);

	/* Prove a write originated in the device. CPU writes only zero here. */
	size_t sample = PAGE_BYTES / 4;
	vram[sample] = 0;
	vram[sample + 1] = 0;
	if (!coil_linux_cirrus_fill(1, 0, 0, 2, 1, 0x0048d3a7) ||
	    vram[sample] != 0x0048d3a7 || vram[sample + 1] != 0x0048d3a7) {
		vram = NULL;
		return NULL;
	}
	return (u32 *)(uintptr_t)fb;
}

bool coil_linux_cirrus_show(u32 page)
{
	if (!vram || page > 1 || !wait_for_engine())
		return false;
	__asm__ volatile("sfence" ::: "memory");
	cirrus_set_start_address(&display, page * PAGE_BYTES);
	return true;
}
