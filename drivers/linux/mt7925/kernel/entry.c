// SPDX-License-Identifier: GPL-2.0-only
/*
 * The image's entry points. Coil OS copies the image to executable memory and
 * calls its first byte (head.S), which fills in the table below.
 *
 * A Linux fault returns to the Coil OS call in progress and ends the image.
 * Coil OS keeps running without Wi-Fi.
 */
#include <linux/init.h>
#include <linux/kthread.h>
#include <linux/radix-tree.h>
#include <linux/rtnetlink.h>
#include <linux/pci_regs.h>
#include <net/cfg80211.h>
#include <asm/processor.h>
#include <asm/cpufeature.h>
#include "card.h"
#include "host.h"
#include "station.h"

struct wifi_calls {
	void (COIL_ABI *run)(u64 until);
	void (COIL_ABI *status)(struct station_status *out);
	bool (COIL_ABI *network)(u32 index, struct station_network *out);
	bool (COIL_ABI *scan)(void);
	bool (COIL_ABI *connect)(const u8 *ssid, u64 bytes);
	bool (COIL_ABI *disconnect)(void);
	bool (COIL_ABI *key)(bool pairwise, u32 index, const u8 *key, const u8 *sequence);
	bool (COIL_ABI *authorize)(void);
	bool (COIL_ABI *send)(const u8 *frame, u64 length);
	const u8 *(COIL_ABI *receive)(u64 *length);
	void (COIL_ABI *release)(void);
	void (COIL_ABI *random)(u8 *out, u64 bytes);
	u64 (COIL_ABI *element)(u8 *out, u64 capacity);
};

extern initcall_entry_t image_initcalls[], image_initcalls_end[];
struct cpuinfo_x86 boot_cpu_data __read_mostly;

bool station_scan(void);
bool station_connect(const u8 *ssid, u64 bytes);
bool station_disconnect(void);
bool station_key(bool pairwise, u32 index, const u8 *key, const u8 *sequence);
bool station_authorize(void);
bool station_can_send(void);
u64 station_element(u8 *out, u64 capacity);
bool station_network(u32 index, struct station_network *out);
void station_read(struct station_status *out);
void station_fail(int error);
int station_start(void);

static void *escape[5];
static bool stopped, inside;

/*
 * Leave the image for good. From a Linux thread this abandons its stack, as
 * escape[] holds the Coil OS stack of the call in progress.
 */
void __noreturn linux_halt(void)
{
	stopped = true;
	/* Stop the card from writing to memory. */
	host.config_write(PCI_COMMAND,
			  host.config_read(PCI_COMMAND) & 0xffff & ~PCI_COMMAND_MASTER);
	__builtin_longjmp(escape, 1);
}

/* Evaluate an expression in the image, or give the fallback once it stopped. */
#define ENTER(fallback, expression)						\
({										\
	typeof(expression) result = fallback;					\
										\
	if (!stopped && !inside) {						\
		inside = true;							\
		if (!__builtin_setjmp(escape))					\
			result = (expression);					\
		inside = false;							\
	}									\
	result;									\
})

static int start_linux(void *unused)
{
	int result;

	for (initcall_entry_t *entry = image_initcalls; entry < image_initcalls_end; entry++) {
		result = initcall_from_entry(entry)();
		if (result) {
			linux_log("Linux Wi-Fi start-up step %px failed: %d",
				  initcall_from_entry(entry), result);
			station_fail(result);
			return result;
		}
	}
	result = station_start();
	if (result) {
		linux_log("Wi-Fi did not start: %d", result);
		station_fail(result);
		return result;
	}
	card_stay_awake(network_interface()->ieee80211_ptr->wiphy);
	memory_report();
	return 0;
}

static bool start(void)
{
	struct task_struct *task;

	memory_start();
	threads_start();
	devices_start();
	radix_tree_init();
	network_start();
	task = kthread_run(start_linux, NULL, "start");
	return !IS_ERR(task);
}

static void COIL_ABI call_run(u64 until)
{
	ENTER(0, (threads_run(until), 0));
}

static void COIL_ABI call_status(struct station_status *out)
{
	ENTER(0, (station_read(out), 0));
	if (stopped)
		*out = (struct station_status){ .state = STATION_STOPPED };
}

static bool COIL_ABI call_network(u32 index, struct station_network *out)
{
	return ENTER(false, station_network(index, out));
}

static bool COIL_ABI call_scan(void)
{
	return ENTER(false, station_scan());
}

static bool COIL_ABI call_connect(const u8 *ssid, u64 bytes)
{
	return ENTER(false, station_connect(ssid, bytes));
}

static bool COIL_ABI call_disconnect(void)
{
	return ENTER(false, station_disconnect());
}

static bool COIL_ABI call_key(bool pairwise, u32 index, const u8 *key, const u8 *sequence)
{
	return ENTER(false, station_key(pairwise, index, key, sequence));
}

static bool COIL_ABI call_authorize(void)
{
	return ENTER(false, station_authorize());
}

static bool COIL_ABI call_send(const u8 *frame, u64 length)
{
	return ENTER(false, station_can_send() && network_send(frame, length));
}

static const u8 *COIL_ABI call_receive(u64 *length)
{
	return ENTER((const u8 *)NULL, network_interface() ? network_receive(length) : NULL);
}

static void COIL_ABI call_release(void)
{
	ENTER(0, (network_release(), 0));
}

static void COIL_ABI call_random(u8 *out, u64 bytes)
{
	ENTER(0, (get_random_bytes(out, bytes), 0));
}

static u64 COIL_ABI call_element(u8 *out, u64 capacity)
{
	return ENTER(0, station_element(out, capacity));
}

/* Called by head.S after it relocates the image. */
bool COIL_ABI image_start(const struct wifi_host *from, struct wifi_calls *calls)
{
	host = *from;
	*calls = (struct wifi_calls){
		.run = call_run,
		.status = call_status,
		.network = call_network,
		.scan = call_scan,
		.connect = call_connect,
		.disconnect = call_disconnect,
		.key = call_key,
		.authorize = call_authorize,
		.send = call_send,
		.receive = call_receive,
		.release = call_release,
		.random = call_random,
		.element = call_element,
	};
	return ENTER(false, start());
}
