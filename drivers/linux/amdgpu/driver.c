// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>

enum { AMDGPU_RING_TYPE_GFX, AMDGPU_RING_TYPE_KIQ, AMDGPU_RING_TYPE_COMPUTE };
enum { EINVAL = 22, EIO = 5, ETIMEDOUT = 110 };

struct coil_gfx11_io {
	uint32_t (*read)(void *, uint32_t);
	void (*write)(void *, uint32_t, uint32_t);
	bool (*submit)(void *, const uint32_t *, uint32_t);
	void (*delay)(void *, uint32_t);
};

struct amdgpu_device {
	void *context;
	const struct coil_gfx11_io *io;
	uint32_t scratch;
	unsigned usec_timeout;
};

struct amdgpu_ring_funcs { unsigned type; };

struct amdgpu_ring {
	struct amdgpu_device *adev;
	const struct amdgpu_ring_funcs *funcs;
	uint32_t packet[5];
	unsigned count;
	bool failed;
};

/* Packet format definitions from Linux v7.0 soc15d.h. */
#define PACKET3(op, n) ((3u << 30) | ((uint32_t)(op) << 8) | ((uint32_t)(n) << 16))
#define PACKET3_WRITE_DATA 0x37
#define PACKET3_SET_UCONFIG_REG 0x79
#define PACKET3_SET_UCONFIG_REG_START 0xc000
#define WRITE_DATA_ENGINE_SEL(x) ((uint32_t)(x) << 30)
#define WR_CONFIRM (1u << 20)
#define SOC15_REG_OFFSET(block, instance, reg) (adev->scratch)
#define WREG32(reg, value) adev->io->write(adev->context, reg, value)
#define RREG32(reg) adev->io->read(adev->context, reg)
#define drm_err(...) ((void)0)
#define amdgpu_emu_mode 0
#define msleep(ms) adev->io->delay(adev->context, 1000u * (ms))
#define udelay(us) adev->io->delay(adev->context, us)

static int amdgpu_ring_alloc(struct amdgpu_ring *ring, unsigned count)
{
	if (count > sizeof(ring->packet) / sizeof(ring->packet[0]))
		return -EINVAL;
	ring->count = 0;
	return 0;
}

static void amdgpu_ring_write(struct amdgpu_ring *ring, uint32_t value)
{
	if (ring->count == sizeof(ring->packet) / sizeof(ring->packet[0])) {
		ring->failed = true;
		return;
	}
	ring->packet[ring->count++] = value;
}

static void amdgpu_ring_commit(struct amdgpu_ring *ring)
{
	struct amdgpu_device *adev = ring->adev;
	if (!ring->failed)
		ring->failed = !adev->io->submit(adev->context, ring->packet, ring->count);
}

#include "linux_gfx11_ring.inc"

int coil_linux_gfx11_ring_test(void *context, const struct coil_gfx11_io *io,
			      unsigned type, uint32_t scratch, unsigned timeout)
{
	if (type > AMDGPU_RING_TYPE_COMPUTE || !timeout ||
	    (type != AMDGPU_RING_TYPE_KIQ && scratch < PACKET3_SET_UCONFIG_REG_START))
		return -EINVAL;
	struct amdgpu_device device = {
		.context = context, .io = io, .scratch = scratch, .usec_timeout = timeout,
	};
	const struct amdgpu_ring_funcs funcs = { .type = type };
	struct amdgpu_ring ring = { .adev = &device, .funcs = &funcs };
	int result = gfx_v11_0_ring_test_ring(&ring);
	return ring.failed ? -EIO : result;
}

/*
 * Native (non-SR-IOV) mailbox sequence from Linux v7.0
 * psp_v13_0_ring_create() and psp_v13_0_ring_stop().
 * The caller owns MP0 and must supply GPU-visible ring memory.
 */
enum {
	PSP13_CMD = 0x80, PSP13_RING_LO = 0x85, PSP13_RING_HI = 0x86,
	PSP13_RING_SIZE = 0x87, PSP13_CREATE_KM = 0x20000,
	PSP13_DESTROY = 0x30000,
};

static int psp13_wait(void *context, const struct coil_gfx11_io *io,
		      uint32_t command, unsigned timeout_us)
{
	for (unsigned i = 0; i < timeout_us; ++i) {
		uint32_t message = io->read(context, command);
		if ((message & 0x80000000u) && message != UINT32_MAX)
			return (message & 0xffffu) ? -EIO : 0;
		io->delay(context, 1);
	}
	return -ETIMEDOUT;
}

int coil_linux_psp13_ring_create(void *context, const struct coil_gfx11_io *io,
				  uint32_t mp0_base, uint64_t address,
				  uint32_t bytes, unsigned timeout_us)
{
	if (!address || (address & 4095) || bytes != 4096 ||
	    mp0_base > UINT32_MAX - PSP13_RING_SIZE || !timeout_us)
		return -EINVAL;
	int status = psp13_wait(context, io, mp0_base + PSP13_CMD, timeout_us);
	if (status)
		return status;

	io->write(context, mp0_base + PSP13_RING_LO, (uint32_t)address);
	io->write(context, mp0_base + PSP13_RING_HI, (uint32_t)(address >> 32));
	io->write(context, mp0_base + PSP13_RING_SIZE, bytes);
	io->write(context, mp0_base + PSP13_CMD, PSP13_CREATE_KM);
	io->delay(context, 20000);
	return psp13_wait(context, io, mp0_base + PSP13_CMD, timeout_us);
}

int coil_linux_psp13_ring_stop(void *context, const struct coil_gfx11_io *io,
				uint32_t mp0_base, unsigned timeout_us)
{
	if (mp0_base > UINT32_MAX - PSP13_CMD || !timeout_us)
		return -EINVAL;
	io->write(context, mp0_base + PSP13_CMD, PSP13_DESTROY);
	io->delay(context, 20000);
	return psp13_wait(context, io, mp0_base + PSP13_CMD, timeout_us);
}

/* Linux v7.0 amdgpu_gfx_csb_* and gfx_v11_0_get_csb_buffer. The
 * Linux register table above the platform shim remains unmodified. */
enum { SECT_NONE, SECT_CONTEXT };

struct cs_extent_def {
	const unsigned int *extent;
	unsigned int reg_index;
	unsigned int reg_count;
};

struct cs_section_def {
	const struct cs_extent_def *section;
	int id;
};

#include "clearstate_gfx11.h"

unsigned coil_linux_gfx11_clear_state(uint32_t *out, unsigned capacity,
				     uint32_t tile_steering_register,
				     uint32_t tile_steering)
{
	const unsigned context_start = 0xa000;
	const unsigned context_end = 0xa400;
	unsigned required = 12;

	if (tile_steering_register < context_start ||
	    tile_steering_register >= context_end)
		return 0;

	for (const struct cs_section_def *sect = gfx11_cs_data; sect->section; ++sect) {
		if (sect->id != SECT_CONTEXT)
			return 0;
		for (const struct cs_extent_def *ext = sect->section; ext->extent; ++ext)
			required += 2 + ext->reg_count;
	}

	if (!out || capacity < required)
		return 0;

	unsigned count = 0;
	out[count++] = PACKET3(0x4a, 0);
	out[count++] = 2u << 28;
	out[count++] = PACKET3(0x28, 1);
	out[count++] = 0x80000000;
	out[count++] = 0x80000000;

	for (const struct cs_section_def *sect = gfx11_cs_data; sect->section; ++sect) {
		for (const struct cs_extent_def *ext = sect->section; ext->extent; ++ext) {
			out[count++] = PACKET3(0x69, ext->reg_count);
			out[count++] = ext->reg_index - context_start;
			for (unsigned i = 0; i < ext->reg_count; ++i)
				out[count++] = ext->extent[i];
		}
	}

	out[count++] = PACKET3(0x69, 1);
	out[count++] = tile_steering_register - context_start;
	out[count++] = tile_steering;
	out[count++] = PACKET3(0x4a, 0);
	out[count++] = 3u << 28;
	out[count++] = PACKET3(0x12, 0);
	out[count++] = 0;
	return count;
}
