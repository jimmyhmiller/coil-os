// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define __iomem
#define IORESOURCE_MEM 0x200
#define EBUSY 16
#define ENOMEM 12
#define ENODEV 19
#define VGA_MIS_W 0x3c2
#define VGA_MIS_COLOR 1
#define VGA_IS1_RC 0x3da
#define VGA_ATT_W 0x3c0
#define DRM_FORMAT_XRGB8888 0x34325258
#define DRM_FORMAT_BGRX8888 0x34325842

struct pci_resource { u32 start, length, flags; bool claimed; };
struct pci_dev { struct pci_resource resource[3]; u8 revision; };
struct drm_device { struct bochs_device *dev_private; struct pci_dev *dev; bool attached; };
struct drm_display_mode { int hdisplay, vdisplay; };
struct drm_format_info { u32 format; };

struct bochs_device {
	void *mmio;
	int ioports;
	void *fb_map;
	unsigned long fb_base, fb_size, qext_size;
	u16 xres, yres, yres_virtual;
	u32 stride, bpp;
	struct drm_device *dev;
};

static u8 readb(const volatile void *address) { return *(const volatile u8 *)address; }
static u16 readw(const volatile void *address) { return *(const volatile u16 *)address; }
static u32 readl(const volatile void *address) { return *(const volatile u32 *)address; }
static void writeb(u8 value, volatile void *address) { *(volatile u8 *)address = value; }
static void writew(u16 value, volatile void *address) { *(volatile u16 *)address = value; }
static void writel(u32 value, volatile void *address) { *(volatile u32 *)address = value; }

static void outb(u8 value, u16 port)
{
	__asm__ volatile("outb %0, %w1" :: "a"(value), "Nd"(port) : "memory");
}
static u8 inb(u16 port)
{
	u8 value;
	__asm__ volatile("inb %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
	return value;
}
static void outw(u16 value, u16 port)
{
	__asm__ volatile("outw %0, %w1" :: "a"(value), "Nd"(port) : "memory");
}
static u16 inw(u16 port)
{
	u16 value;
	__asm__ volatile("inw %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
	return value;
}
static void debug_message(const char *text)
{
	while (*text)
		outb((u8)*text++, 0xe9);
}

#define DRM_ERROR(text, ...) debug_message(text)
#define DRM_WARN(text, ...) debug_message(text)
#define DRM_INFO(...) ((void)0)
#define DRM_DEBUG(...) ((void)0)
#define DRM_DEBUG_DRIVER(...) ((void)0)
#define WARN_ON(condition) (condition)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define to_pci_dev(dev) (dev)
#define pci_resource_start(dev, index) ((dev)->resource[(index)].start)
#define pci_resource_len(dev, index) ((dev)->resource[(index)].length)

static int pci_request_region(struct pci_dev *device, unsigned index, const char *name)
{
	(void)name;
	struct pci_resource *resource = &device->resource[index];
	if (!resource->length || resource->claimed)
		return -EBUSY;
	resource->claimed = true;
	return 0;
}

/* The adapter binds only the PCI MMIO device. Legacy I/O is outside its scope. */
static void *request_region(unsigned long start, unsigned long length, const char *name)
{
	(void)start; (void)length; (void)name;
	return NULL;
}

extern void *coil_ioremap(u64 address, u64 size);
extern void coil_iounmap(void *address);

static void *ioremap(unsigned long address, unsigned long size)
{
	return coil_ioremap(address, size);
}

static bool drm_dev_enter(struct drm_device *device, void *index)
{
	*(unsigned int *)index = 0;
	return device->attached;
}

static void drm_dev_exit(unsigned index) { (void)index; }

#include "linux_hw.inc"

static struct bochs_device display;

static void release_maps(void)
{
	if (display.fb_map)
		coil_iounmap(display.fb_map);
	if (display.mmio)
		coil_iounmap(display.mmio);
	display = (struct bochs_device){0};
}

u32 *coil_linux_bochs_open(u32 fb, u32 fb_size, u32 mmio, u32 mmio_size, u8 revision)
{
	if (display.fb_map || mmio_size < 0x608)
		return NULL;
	struct pci_dev pci = {
		.resource = {
			[0] = { .start = fb, .length = fb_size, .flags = IORESOURCE_MEM },
			[2] = { .start = mmio, .length = mmio_size, .flags = IORESOURCE_MEM },
		},
		.revision = revision,
	};
	struct drm_device device = { .dev_private = &display, .dev = &pci, .attached = true };
	if (bochs_hw_init(&device)) {
		release_maps();
		return NULL;
	}

	/* These dimensions are supported by QEMU stdvga and leave room for
	 * two surfaces. Verify the programmed geometry before handing off VRAM. */
	enum { WIDTH = 960, HEIGHT = 540 };
	if (display.fb_size < 2 * WIDTH * HEIGHT * 4) {
		release_maps();
		return NULL;
	}
	static const u16 saved_registers[] = {
		VBE_DISPI_INDEX_BPP, VBE_DISPI_INDEX_XRES, VBE_DISPI_INDEX_YRES,
		VBE_DISPI_INDEX_BANK, VBE_DISPI_INDEX_VIRT_WIDTH, VBE_DISPI_INDEX_VIRT_HEIGHT,
		VBE_DISPI_INDEX_X_OFFSET, VBE_DISPI_INDEX_Y_OFFSET,
	};
	u16 saved_values[sizeof(saved_registers) / sizeof(saved_registers[0])];
	for (unsigned i = 0; i < sizeof(saved_values) / sizeof(saved_values[0]); ++i)
		saved_values[i] = bochs_dispi_read(&display, saved_registers[i]);
	u16 saved_enable = bochs_dispi_read(&display, VBE_DISPI_INDEX_ENABLE);
	struct drm_display_mode mode = { .hdisplay = WIDTH, .vdisplay = HEIGHT };
	struct drm_format_info format = { .format = DRM_FORMAT_XRGB8888 };
	display.dev = &device;
	bochs_hw_setmode(&display, &mode);
	bochs_hw_setformat(&display, &format);
	display.dev = NULL;
	if (bochs_dispi_read(&display, VBE_DISPI_INDEX_XRES) != WIDTH ||
	    bochs_dispi_read(&display, VBE_DISPI_INDEX_YRES) != HEIGHT ||
	    bochs_dispi_read(&display, VBE_DISPI_INDEX_BPP) != 32 ||
	    bochs_dispi_read(&display, VBE_DISPI_INDEX_VIRT_WIDTH) != WIDTH ||
	    bochs_dispi_read(&display, VBE_DISPI_INDEX_VIRT_HEIGHT) < 2 * HEIGHT ||
	    (bochs_dispi_read(&display, VBE_DISPI_INDEX_ENABLE) & 0x41) != 0x41)
		goto fail;
	return display.fb_map;
fail:
	bochs_dispi_write(&display, VBE_DISPI_INDEX_ENABLE, 0);
	for (unsigned i = 0; i < sizeof(saved_values) / sizeof(saved_values[0]); ++i)
		bochs_dispi_write(&display, saved_registers[i], saved_values[i]);
	bochs_dispi_write(&display, VBE_DISPI_INDEX_ENABLE, saved_enable);
	release_maps();
	return NULL;
}

bool coil_linux_bochs_show(u32 page)
{
	if (!display.fb_map || page > 1)
		return false;
	struct drm_device device = { .attached = true };
	display.dev = &device;
	__asm__ volatile("sfence" ::: "memory");
	bochs_hw_setbase(&display, 0, 0, (int)display.stride,
			 (u64)page * display.stride * display.yres);
	display.dev = NULL;
	return bochs_dispi_read(&display, VBE_DISPI_INDEX_Y_OFFSET) == page * display.yres;
}
