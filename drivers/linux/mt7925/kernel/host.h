/* SPDX-License-Identifier: GPL-2.0-only */
/* What Coil OS provides to the Linux Wi-Fi image, and what it gets back. */
#ifndef COIL_WIFI_HOST_H
#define COIL_WIFI_HOST_H

#include <linux/types.h>

/* Coil OS is built for UEFI and uses the Microsoft x86-64 calling convention. */
#define COIL_ABI __attribute__((ms_abi))

struct wifi_host {
	u64 memory, memory_bytes; /* identity-mapped RAM below 4 GiB */
	u64 registers, registers_bytes; /* uncached BAR 0 */
	u32 (COIL_ABI *config_read)(u32 offset);
	void (COIL_ABI *config_write)(u32 offset, u32 value);
	u64 (COIL_ABI *microseconds)(void);
	void (COIL_ABI *log)(const u8 *text, u64 length);
	const u8 *patch, *program; /* Wi-Fi firmware files */
	u64 patch_bytes, program_bytes;
};

extern struct wifi_host host;

/* Report a fault that the image cannot continue from. Never returns. */
void __noreturn linux_stop(const char *format, ...) __printf(1, 2);
void linux_log(const char *format, ...) __printf(1, 2);

void memory_start(void);
void threads_start(void);
void devices_start(void);

/* Return to Coil OS and end the image. Use linux_stop(), which says why. */
void __noreturn linux_halt(void);

/* Run Linux until everything waits or the time is up. */
void threads_run(u64 until);
u64 now_us(void);
bool in_thread(void);
void poll_interrupt(void);
bool poll_packets(void);

#endif
