/* SPDX-License-Identifier: GPL-2.0-only */
#include "upstream/ne2k-pci.c"

enum { FRAME_BYTES = 1536, RECEIVE_SLOTS = 16, PM_TICKS_HZ = 3579545 };

struct receive_slot {
	struct sk_buff skb;
	_Alignas(4) u8 buffer[FRAME_BYTES];
};

struct device_storage {
	struct net_device device;
	_Alignas(16) struct ei_device private;
};

_Static_assert(offsetof(struct device_storage, private) == COIL_NETDEV_PRIVATE_OFFSET,
	       "net_device private storage layout");

static struct {
	struct pci_dev pci;
	struct device_storage storage;
	struct receive_slot receive[RECEIVE_SLOTS], dropped;
	unsigned head, count;
	unsigned short region, timer_port;
	u32 last_tick;
	uint64_t elapsed;
	bool allocated;
	struct net_device *registered;
	irqreturn_t (*poll)(int, void *);
	void *poll_context;
} domain;

void *memset(void *destination, int value, size_t size)
{
	volatile u8 *bytes = destination;
	for (size_t i = 0; i < size; ++i)
		bytes[i] = (u8)value;
	return destination;
}

void *memcpy(void *destination, const void *source, size_t size)
{
	u8 *out = destination;
	const u8 *in = source;
	for (size_t i = 0; i < size; ++i)
		out[i] = in[i];
	return destination;
}

int strscpy(char *out, const char *in, size_t capacity)
{
	size_t i = 0;
	if (capacity == 0)
		return -1;
	while (i + 1 < capacity && in[i]) {
		out[i] = in[i];
		++i;
	}
	out[i] = 0;
	return in[i] ? -1 : (int)i;
}

static uint64_t ticks(void)
{
	u32 current = inl(domain.timer_port) & 0xffffff;
	domain.elapsed += (current - domain.last_tick) & 0xffffff;
	domain.last_tick = current;
	return domain.elapsed;
}

unsigned long compat_jiffies(void)
{
	return (unsigned long)(ticks() * HZ / PM_TICKS_HZ);
}

void mdelay(unsigned int duration)
{
	uint64_t until = ticks() + ((uint64_t)duration * PM_TICKS_HZ + 999) / 1000;
	while (ticks() < until)
		__asm__ volatile("pause");
}

void compat_log(const char *message)
{
	/* Preserve driver diagnostics on QEMU debugcon without a kernel printf. */
	while (*message)
		outb((u8)*message++, 0xe9);
}

static void select_pci(const struct pci_dev *dev, u32 reg)
{
	outl(0x80000000u | dev->bus << 16 | dev->slot << 11 | dev->function << 8 | reg, 0xcf8);
}

int pci_enable_device(struct pci_dev *dev)
{
	dev->bar0 = 0;
	select_pci(dev, 0x10);
	u32 bar = inl(0xcfc);
	if (!(bar & 1) || (bar & ~3u) == 0 || (bar & ~3u) > 0xffe0)
		return -ENODEV;
	dev->bar0 = bar;
	select_pci(dev, 4);
	dev->original_command = inw(0xcfc);
	outw(dev->original_command | 0x401, 0xcfc); /* I/O decode, no CPU INTx */
	return 0;
}

void pci_disable_device(struct pci_dev *dev)
{
	select_pci(dev, 4);
	outw(dev->original_command, 0xcfc);
}

void *request_region(unsigned long port, unsigned long length, const char *name)
{
	(void)name;
	if (domain.region || !port || length != NE_IO_EXTENT)
		return NULL;
	domain.region = (unsigned short)port;
	return &domain.region;
}

void release_region(unsigned long port, unsigned long length)
{
	BUG_ON(domain.region != port || length != NE_IO_EXTENT);
	domain.region = 0;
}

int request_irq(int irq, irqreturn_t (*handler)(int, void *), unsigned long flags,
		const char *name, void *context)
{
	(void)irq;
	(void)flags;
	(void)name;
	if (domain.poll)
		return -ENODEV;
	domain.poll = handler;
	domain.poll_context = context;
	return 0;
}

void free_irq(int irq, void *context)
{
	(void)irq;
	BUG_ON(domain.poll_context != context);
	domain.poll = NULL;
	domain.poll_context = NULL;
}

struct net_device *alloc_netdev(size_t private_size, const char *name,
			       unsigned char type, void (*setup)(struct net_device *))
{
	(void)name;
	(void)type;
	if (domain.allocated || private_size > sizeof(struct ei_device))
		return NULL;
	struct net_device *dev = &domain.storage.device;
	memset(&domain.storage, 0, sizeof(domain.storage));
	domain.allocated = true;
	strscpy(dev->name, "eth0", sizeof(dev->name));
	setup(dev);
	return dev;
}

void free_netdev(struct net_device *dev)
{
	BUG_ON(!domain.allocated || dev != &domain.storage.device);
	domain.allocated = false;
}

void ether_setup(struct net_device *dev)
{
	dev->queue_stopped = true;
}

void eth_hw_addr_set(struct net_device *dev, const u8 *address)
{
	memcpy(dev->dev_addr, address, ETH_ALEN);
}

int eth_validate_addr(struct net_device *dev)
{
	u8 any = 0;
	for (size_t i = 0; i < ETH_ALEN; ++i)
		any |= dev->dev_addr[i];
	return any && !(dev->dev_addr[0] & 1) ? 0 : -ENODEV;
}

int eth_mac_addr(struct net_device *dev, void *address)
{
	(void)dev;
	(void)address;
	return -EOPNOTSUPP;
}

int register_netdev(struct net_device *dev)
{
	if (domain.registered || eth_validate_addr(dev))
		return -ENODEV;
	domain.registered = dev;
	return 0;
}

void unregister_netdev(struct net_device *dev)
{
	BUG_ON(domain.registered != dev);
	if (dev->running)
		dev->netdev_ops->ndo_stop(dev);
	dev->running = false;
	domain.registered = NULL;
}

u32 ether_crc(size_t length, const u8 *data)
{
	u32 crc = ~0u;
	while (length--) {
		u8 octet = *data++;
		for (unsigned i = 0; i < 8; ++i) {
			bool different = ((crc >> 31) ^ octet) & 1;
			crc <<= 1;
			if (different)
				crc ^= 0x04c11db7u;
			octet >>= 1;
		}
	}
	return crc;
}

struct sk_buff *netdev_alloc_skb(struct net_device *dev, unsigned int size)
{
	(void)dev;
	if (size > FRAME_BYTES - 4)
		return NULL;
	struct receive_slot *slot = domain.count == RECEIVE_SLOTS
		? &domain.dropped : &domain.receive[(domain.head + domain.count) % RECEIVE_SLOTS];
	slot->skb = (struct sk_buff){ .data = slot->buffer, .room = FRAME_BYTES };
	return &slot->skb;
}

void skb_reserve(struct sk_buff *skb, unsigned int length)
{
	BUG_ON(length > skb->room);
	skb->data += length;
	skb->room -= length;
}

void *skb_put(struct sk_buff *skb, unsigned int length)
{
	BUG_ON(length > skb->room - skb->len);
	void *end = skb->data + skb->len;
	skb->len += length;
	return end;
}

uint16_t eth_type_trans(struct sk_buff *skb, struct net_device *dev)
{
	(void)dev;
	BUG_ON(skb->len < 14);
	skb->mac_header = skb->data;
	skb->mac_length = skb->len;
	skb->data += 14;
	skb->len -= 14;
	return (uint16_t)(skb->mac_header[12] | skb->mac_header[13] << 8);
}

void dev_consume_skb_any(struct sk_buff *skb)
{
	/* TX uses a synchronous, caller-owned skb. The driver copies to card RAM. */
	(void)skb;
}

int netif_rx(struct sk_buff *skb)
{
	if (skb == &domain.dropped.skb) {
		++domain.registered->stats.rx_dropped;
		return 1;
	}
	BUG_ON(domain.count == RECEIVE_SLOTS ||
	       skb != &domain.receive[(domain.head + domain.count) % RECEIVE_SLOTS].skb);
	++domain.count;
	return 0;
}

static void service(void)
{
	if (domain.poll && (inb(domain.region + EN0_ISR) & ENISR_ALL))
		domain.poll(domain.pci.irq, domain.poll_context);
}

bool coil_linux_ne2k_open(u32 bus, u32 slot, u32 function, unsigned short timer_port)
{
	if (!timer_port || domain.registered)
		return false;
	domain.timer_port = timer_port;
	domain.last_tick = inl(timer_port) & 0xffffff;
	domain.elapsed = 0;
	domain.pci = (struct pci_dev){ .bus = bus, .slot = slot, .function = function };
	select_pci(&domain.pci, 0);
	u32 id = inl(0xcfc);
	select_pci(&domain.pci, 0x3c);
	domain.pci.irq = inb(0xcfc);
	if (id != 0x802910ec || ne2k_pci_init_one(&domain.pci, &ne2k_pci_tbl[0]))
		return false;
	struct net_device *dev = domain.registered;
	dev->running = true;
	if (dev->netdev_ops->ndo_open(dev)) {
		dev->running = false;
		ne2k_pci_remove_one(&domain.pci);
		return false;
	}
	return true;
}

bool coil_linux_ne2k_transmit(const u8 *data, int64_t length)
{
	if (!domain.registered || length < 14 || length > 1514)
		return false;
	service();
	struct net_device *dev = domain.registered;
	if (netif_queue_stopped(dev))
		return false;
	/* The upstream remote-DMA path reads the final word on odd lengths. */
	u8 padded[FRAME_BYTES];
	memcpy(padded, data, (size_t)length);
	padded[length] = 0;
	struct sk_buff skb = { .data = padded, .len = (unsigned int)length };
	return dev->netdev_ops->ndo_start_xmit(&skb, dev) == NETDEV_TX_OK;
}

u8 *coil_linux_ne2k_receive(int64_t *length)
{
	if (!domain.count)
		service();
	if (!domain.count)
		return NULL;
	struct sk_buff *skb = &domain.receive[domain.head].skb;
	*length = skb->mac_length;
	return skb->mac_header;
}

void coil_linux_ne2k_release(void)
{
	BUG_ON(!domain.count);
	domain.head = (domain.head + 1) % RECEIVE_SLOTS;
	--domain.count;
}

u8 coil_linux_ne2k_mac(int64_t index)
{
	return domain.registered && index >= 0 && index < ETH_ALEN
		? domain.registered->dev_addr[index] : 0;
}
