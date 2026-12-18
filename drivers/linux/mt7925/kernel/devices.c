// SPDX-License-Identifier: GPL-2.0-only
/* The PCI card, its firmware, logging, and the parts of the device model in use. */
#include <linux/cpuhotplug.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/panic.h>
#include <linux/pci.h>
#include <linux/platform_device.h>
#include <linux/random.h>
#include <linux/ratelimit.h>
#include <linux/slab.h>
#include <linux/static_key.h>
#include <linux/tracepoint-defs.h>
#include <asm/processor.h>
#include "host.h"

struct wifi_host host;

static struct pci_bus bus;
static struct pci_dev card;
static struct pci_driver *driver;
static void __iomem *register_table[PCI_STD_NUM_BARS];
static irq_handler_t interrupt;
static void *interrupt_data;
static u64 next_interrupt_poll;

/* Logging */

static void log_text(const char *format, va_list arguments)
{
	static char line[512];
	const char *text;
	size_t length;

	length = vscnprintf(line, sizeof(line), format, arguments);
	text = printk_skip_level(line);
	length -= text - line;
	while (length && text[length - 1] == '\n')
		length--;
	if (length)
		host.log(text, length);
}

void linux_log(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	log_text(format, arguments);
	va_end(arguments);
}

int _printk(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	log_text(format, arguments);
	va_end(arguments);
	return 0;
}

void linux_stop(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	log_text(format, arguments);
	va_end(arguments);
	linux_log("Linux Wi-Fi stopped in %s", current ? current->comm : "startup");
	linux_halt();
}

void panic(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	log_text(format, arguments);
	va_end(arguments);
	linux_stop("Linux called panic");
}

/* Called by the entries in missing.S. */
void __noreturn linux_missing(const char *name)
{
	linux_stop("Linux called %s, which Coil OS does not provide (from %px)", name,
		   __builtin_return_address(0));
}

void warn_slowpath_fmt(const char *file, int line, unsigned int taint,
		       const char *format, ...)
{
	va_list arguments;

	linux_log("Linux warning at %s:%d, from %pS", file, line, __builtin_return_address(0));
	if (!format)
		return;
	va_start(arguments, format);
	log_text(format, arguments);
	va_end(arguments);
}

void __warn_printk(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	log_text(format, arguments);
	va_end(arguments);
}

void refcount_warn_saturate(refcount_t *count, enum refcount_saturation_type type)
{
	refcount_set(count, REFCOUNT_SATURATED);
	linux_stop("Linux reference count error %d, from %px", type,
		   __builtin_return_address(0));
}

int ___ratelimit(struct ratelimit_state *state, const char *name)
{
	if (!state->interval)
		return 1;
	if (!state->begin || time_is_before_jiffies(state->begin + state->interval)) {
		state->begin = jiffies;
		state->printed = 0;
	}
	return state->printed++ < state->burst;
}

#define DEVICE_LOG(name)							\
void name(const struct device *dev, const char *format, ...)			\
{										\
	struct va_format text = { .fmt = format };				\
	va_list arguments;							\
										\
	va_start(arguments, format);						\
	text.va = &arguments;							\
	linux_log("%s: %pV", dev ? dev_name(dev) : "device", &text);		\
	va_end(arguments);							\
}
DEVICE_LOG(_dev_err)
DEVICE_LOG(_dev_warn)
DEVICE_LOG(_dev_info)

void _dev_printk(const char *level, const struct device *dev, const char *format, ...)
{
	struct va_format text = { .fmt = format };
	va_list arguments;

	va_start(arguments, format);
	text.va = &arguments;
	linux_log("%s: %pV", dev ? dev_name(dev) : "device", &text);
	va_end(arguments);
}

/* Random numbers from the processor */

static u64 random_word(void)
{
	for (int i = 0; i < 100; i++) {
		unsigned long value;
		bool ready;

		asm volatile("rdrand %0" : "=r" (value), "=@ccc" (ready));
		if (ready)
			return value;
	}
	linux_stop("The processor did not supply a random number");
}

void get_random_bytes(void *out, size_t length)
{
	while (length) {
		u64 word = random_word();
		size_t part = min(length, sizeof(word));

		memcpy(out, &word, part);
		out += part;
		length -= part;
	}
}

u16 get_random_u16(void)
{
	return random_word();
}

u32 get_random_u32(void)
{
	return random_word();
}

static void check_random(void)
{
	u32 a = 1, b, c = 0, d;

	asm volatile("cpuid" : "+a" (a), "=b" (b), "+c" (c), "=d" (d));
	if (!(c & BIT(30)))
		linux_stop("Wi-Fi needs a processor with RDRAND");
}

/* Devices. Nothing is removed, so reference counts only have to be valid. */

static void no_release(struct kobject *object)
{
	linux_stop("Linux released the device %s", kobject_name(object));
}

static const struct kobj_type device_type_ops = { .release = no_release };

void device_initialize(struct device *dev)
{
	kref_init(&dev->kobj.kref);
	dev->kobj.ktype = &device_type_ops;
	INIT_LIST_HEAD(&dev->kobj.entry);
	INIT_LIST_HEAD(&dev->devres_head);
	spin_lock_init(&dev->devres_lock);
	mutex_init(&dev->mutex);
}

int device_add(struct device *dev)
{
	return 0;
}

void device_del(struct device *dev)
{
}

struct device *get_device(struct device *dev)
{
	if (dev)
		kref_get(&dev->kobj.kref);
	return dev;
}

static void last_reference(struct kref *count)
{
	struct device *dev = container_of(count, struct device, kobj.kref);

	if (dev->class && dev->class->dev_release)
		dev->class->dev_release(dev);
	else
		no_release(&dev->kobj);
}

void put_device(struct device *dev)
{
	if (dev)
		kref_put(&dev->kobj.kref, last_reference);
}

int dev_set_name(struct device *dev, const char *format, ...)
{
	char name[32];
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(name, sizeof(name), format, arguments);
	va_end(arguments);
	kfree(dev->kobj.name);
	dev->kobj.name = kstrdup(name, GFP_KERNEL);
	return dev->kobj.name ? 0 : -ENOMEM;
}

const char *dev_driver_string(const struct device *dev)
{
	return dev->driver ? dev->driver->name : "linux";
}

int class_register(const struct class *class)
{
	return 0;
}

void class_unregister(const struct class *class)
{
}

int kobject_uevent_env(struct kobject *object, enum kobject_action action, char *values[])
{
	return 0;
}

/* Wi-Fi regulatory data asks for this device and only needs it to exist. */
struct platform_device *
platform_device_register_full(const struct platform_device_info *information)
{
	struct platform_device *device = kzalloc(sizeof(*device), GFP_KERNEL);

	if (!device)
		return ERR_PTR(-ENOMEM);
	device_initialize(&device->dev);
	device->name = information->name;
	dev_set_name(&device->dev, "%s", information->name);
	return device;
}

/* The driver frees its own device memory only when it is removed. */

void *devm_kmalloc(struct device *dev, size_t size, gfp_t flags)
{
	return kmalloc(size, flags);
}

void *devm_kmemdup(struct device *dev, const void *source, size_t size, gfp_t flags)
{
	return kmemdup(source, size, flags);
}

void devm_kfree(struct device *dev, const void *block)
{
	kfree(block);
}

/* PCI */

int pci_read_config_word(const struct pci_dev *dev, int offset, u16 *value)
{
	*value = host.config_read(offset & ~3) >> ((offset & 2) * 8);
	return 0;
}

int pci_write_config_word(const struct pci_dev *dev, int offset, u16 value)
{
	int shift = (offset & 2) * 8;
	u32 word = host.config_read(offset & ~3);

	/* Writing status bits back as ones would clear them. */
	if (offset == PCI_COMMAND)
		word = 0;
	host.config_write(offset & ~3, (word & ~(0xffffU << shift)) | (u32)value << shift);
	return 0;
}

static u8 find_capability(u8 wanted)
{
	u8 at = host.config_read(PCI_CAPABILITY_LIST) & 0xfc;

	for (int i = 0; at && i < 48; i++) {
		u32 word = host.config_read(at);

		if ((word & 0xff) == wanted)
			return at;
		at = word >> 8 & 0xfc;
	}
	return 0;
}

int pcie_capability_read_word(struct pci_dev *dev, int position, u16 *value)
{
	*value = 0;
	if (!dev->pcie_cap)
		return -EINVAL;
	return pci_read_config_word(dev, dev->pcie_cap + position, value);
}

int pcie_capability_clear_and_set_word_locked(struct pci_dev *dev, int position,
					      u16 clear, u16 set)
{
	u16 value;
	int result = pcie_capability_read_word(dev, position, &value);

	if (result)
		return result;
	return pci_write_config_word(dev, dev->pcie_cap + position, (value & ~clear) | set);
}

int pci_disable_link_state(struct pci_dev *dev, int states)
{
	return pcie_capability_clear_and_set_word_locked(dev, PCI_EXP_LNKCTL,
							 PCI_EXP_LNKCTL_ASPMC, 0);
}

int pcim_enable_device(struct pci_dev *dev)
{
	u16 command;

	pci_read_config_word(dev, PCI_COMMAND, &command);
	return pci_write_config_word(dev, PCI_COMMAND, command | PCI_COMMAND_MEMORY);
}

void pci_set_master(struct pci_dev *dev)
{
	u16 command;

	pci_read_config_word(dev, PCI_COMMAND, &command);
	/* Coil OS polls the card, so it must not raise a legacy interrupt. */
	pci_write_config_word(dev, PCI_COMMAND,
			      command | PCI_COMMAND_MASTER | PCI_COMMAND_INTX_DISABLE);
}

int pcim_iomap_regions(struct pci_dev *dev, int mask, const char *name)
{
	if (mask != BIT(0))
		linux_stop("Linux wants PCI regions %x, but only 0 is mapped", mask);
	register_table[0] = (void __iomem *)host.registers;
	return 0;
}

void __iomem *const *pcim_iomap_table(struct pci_dev *dev)
{
	return register_table;
}

int pci_alloc_irq_vectors(struct pci_dev *dev, unsigned int least, unsigned int most,
			  unsigned int flags)
{
	return 1;
}

void pci_free_irq_vectors(struct pci_dev *dev)
{
}

int devm_request_threaded_irq(struct device *dev, unsigned int irq, irq_handler_t handler,
			      irq_handler_t thread, unsigned long flags, const char *name,
			      void *data)
{
	if (thread || interrupt)
		linux_stop("Linux asked for an interrupt that Coil OS cannot poll");
	interrupt = handler;
	interrupt_data = data;
	return 0;
}

void devm_free_irq(struct device *dev, unsigned int irq, void *data)
{
	interrupt = NULL;
}

/*
 * Call the driver's handler as if the card had interrupted. The handler only
 * schedules work that reads the card's interrupt status, so a call with no
 * event pending is harmless.
 */
void poll_interrupt(void)
{
	u64 now = now_us();

	if (interrupt && now >= next_interrupt_poll) {
		next_interrupt_poll = now + 100;
		interrupt(card.irq, interrupt_data);
	}
}

int __pci_register_driver(struct pci_driver *registered, struct module *owner,
			  const char *name)
{
	const struct pci_device_id *id = registered->id_table;

	for (; id->vendor; id++) {
		if (id->vendor == card.vendor && id->device == card.device) {
			if (driver)
				linux_stop("Two Linux drivers match the Wi-Fi card");
			driver = registered;
			card.driver = registered;
			card.dev.driver = &registered->driver;
			registered->driver.name = registered->name;
			return registered->probe(&card, id);
		}
	}
	return -ENODEV;
}

void pci_unregister_driver(struct pci_driver *registered)
{
	linux_stop("The Linux Wi-Fi driver cannot be removed");
}

/* Firmware */

static bool ends_with(const char *text, const char *end)
{
	size_t length = strlen(text), part = strlen(end);

	return length >= part && !strcmp(text + length - part, end);
}

int request_firmware(const struct firmware **out, const char *name, struct device *dev)
{
	struct firmware *file;
	const u8 *data = NULL;
	size_t size = 0;

	*out = NULL;
	if (ends_with(name, "/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin")) {
		data = host.patch;
		size = host.patch_bytes;
	} else if (ends_with(name, "/WIFI_RAM_CODE_MT7925_1_1.bin")) {
		data = host.program;
		size = host.program_bytes;
	}
	if (!size) {
		linux_log("Firmware %s is not in this build", name);
		return -ENOENT;
	}
	file = kzalloc(sizeof(*file), GFP_KERNEL);
	if (!file)
		return -ENOMEM;
	file->data = data;
	file->size = size;
	*out = file;
	return 0;
}

void release_firmware(const struct firmware *file)
{
	kfree(file);
}

struct firmware_request {
	struct work_struct work;
	void (*done)(const struct firmware *file, void *context);
	void *context;
	char name[];
};

static void load_firmware(struct work_struct *work)
{
	struct firmware_request *request = container_of(work, struct firmware_request, work);
	const struct firmware *file;

	request_firmware(&file, request->name, NULL);
	request->done(file, request->context);
	kfree(request);
}

int request_firmware_nowait(struct module *module, bool uevent, const char *name,
			    struct device *dev, gfp_t flags, void *context,
			    void (*done)(const struct firmware *file, void *context))
{
	struct firmware_request *request = kzalloc(sizeof(*request) + strlen(name) + 1, flags);

	if (!request)
		return -ENOMEM;
	strcpy(request->name, name);
	request->done = done;
	request->context = context;
	INIT_WORK(&request->work, load_firmware);
	schedule_work(&request->work);
	return 0;
}

/* No processor comes or goes. */
int __cpuhp_setup_state(enum cpuhp_state state, const char *name, bool invoke,
			int (*startup)(unsigned int), int (*teardown)(unsigned int),
			bool multiple)
{
	return 0;
}

bool static_key_initialized = true;
DEFINE_STATIC_KEY_FALSE(memalloc_socks_key);

int execute_with_initialized_rng(struct notifier_block *block)
{
	block->notifier_call(block, 0, NULL); /* RDRAND is always ready */
	return 0;
}

/* vsnprintf() can name memory flags. No code here prints them. */
const struct trace_print_flags pageflag_names[1], gfpflag_names[1], vmaflag_names[1];

void dump_stack(void)
{
	linux_log("Linux wanted a stack trace, from %px", __builtin_return_address(0));
}

/* Module parameters keep their defaults. */
const struct kernel_param_ops param_ops_bool, param_ops_int, param_ops_charp;

void devices_start(void)
{
	u32 identity = host.config_read(PCI_VENDOR_ID);

	check_random();
	card.vendor = identity;
	card.device = identity >> 16;
	card.bus = &bus;
	card.irq = 1;
	card.pcie_cap = find_capability(PCI_CAP_ID_EXP);
	device_initialize(&card.dev);
	dev_set_name(&card.dev, "mt7925");
}
