/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef COIL_LINUX_NE2K_COMPAT_H
#define COIL_LINUX_NE2K_COMPAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint16_t __le16;
typedef int irqreturn_t;
typedef int netdev_tx_t;
typedef bool spinlock_t;

#define HZ 100
#define ETH_ALEN 6
#define ETH_ZLEN 60
#define PCI_ANY_ID (~0u)
#define IORESOURCE_IO 0x100
#define IRQF_SHARED 0x80
#define IRQ_NONE 0
#define IRQ_RETVAL(value) (!!(value))
#define NETDEV_TX_OK 0
#define NETDEV_TX_BUSY 0x10
#define NET_NAME_UNKNOWN 0
#define IFF_PROMISC 0x100
#define IFF_ALLMULTI 0x200
#define ENODEV 19
#define EOPNOTSUPP 95
#define NETIF_MSG_DRV (1u << 0)
#define NETIF_MSG_PROBE (1u << 1)
#define NETIF_MSG_RX_ERR (1u << 6)
#define NETIF_MSG_TX_ERR (1u << 7)
#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0]))
#define __iomem
#define __maybe_unused __attribute__((unused))
#define __init
#define __exit
#define MODULE_AUTHOR(...)
#define MODULE_DESCRIPTION(...)
#define MODULE_VERSION(...)
#define MODULE_LICENSE(...)
#define MODULE_DEVICE_TABLE(...)
#define MODULE_PARM_DESC(...)
#define module_param(...)
#define module_param_named(...)
#define module_param_array(...)
#define module_pci_driver(...)
#define EXPORT_SYMBOL(...)
#define BUILD_BUG_ON(condition) _Static_assert(!(condition), #condition)
#define BUG_ON(condition) do { if (condition) __builtin_trap(); } while (0)
#define likely(value) (value)
#define unlikely(value) (value)

struct net_device;
struct device { void *driver_data; };
struct pci_dev {
	struct device dev;
	u32 bus, slot, function, bar0;
	int irq;
	unsigned short original_command;
};
struct pci_device_id {
	u32 vendor, device, subvendor, subdevice, class, class_mask;
	uintptr_t driver_data;
};
struct dev_pm_ops { int (*suspend)(struct device *); int (*resume)(struct device *); };
#define SIMPLE_DEV_PM_OPS(name, s, r) struct dev_pm_ops name = { s, r }
struct pci_driver {
	const char *name;
	int (*probe)(struct pci_dev *, const struct pci_device_id *);
	void (*remove)(struct pci_dev *);
	const struct pci_device_id *id_table;
	struct { const struct dev_pm_ops *pm; } driver;
};
struct sk_buff {
	u8 *data, *mac_header;
	unsigned int len, mac_length, room;
	uint16_t protocol;
};
struct ethtool_drvinfo { char driver[32], version[32], bus_info[32]; };
struct ethtool_ops {
	void (*get_drvinfo)(struct net_device *, struct ethtool_drvinfo *);
	u32 (*get_msglevel)(struct net_device *);
	void (*set_msglevel)(struct net_device *, u32);
};
struct net_device_ops {
	int (*ndo_open)(struct net_device *);
	int (*ndo_stop)(struct net_device *);
	netdev_tx_t (*ndo_start_xmit)(struct sk_buff *, struct net_device *);
	void (*ndo_tx_timeout)(struct net_device *, unsigned int);
	struct net_device_stats *(*ndo_get_stats)(struct net_device *);
	void (*ndo_set_rx_mode)(struct net_device *);
	int (*ndo_validate_addr)(struct net_device *);
	int (*ndo_set_mac_address)(struct net_device *, void *);
};
struct net_device_stats {
	unsigned long rx_packets, tx_packets, rx_bytes, tx_bytes, rx_errors, tx_errors;
	unsigned long rx_dropped, multicast, collisions, rx_length_errors, rx_over_errors;
	unsigned long rx_crc_errors, rx_frame_errors, rx_fifo_errors, rx_missed_errors;
	unsigned long tx_aborted_errors, tx_carrier_errors, tx_fifo_errors;
	unsigned long tx_heartbeat_errors, tx_window_errors;
};
struct netdev_hw_addr { u8 addr[ETH_ALEN]; };
struct net_device {
	const struct net_device_ops *netdev_ops;
	const struct ethtool_ops *ethtool_ops;
	struct device *parent;
	struct net_device_stats stats;
	unsigned long base_addr, trans_start;
	int irq, watchdog_timeo;
	unsigned int flags;
	char name[16];
	u8 dev_addr[ETH_ALEN];
	bool running, queue_stopped;
	struct netdev_hw_addr *multicast;
	size_t multicast_count;
};

#define SET_NETDEV_DEV(net, device) ((net)->parent = (device))
#define netdev_for_each_mc_addr(ha, dev) \
	for (size_t index = 0; index < (dev)->multicast_count && ((ha) = &(dev)->multicast[index]); index++)
#define netdev_mc_empty(dev) ((dev)->multicast_count == 0)
#define netif_running(dev) ((dev)->running)
#define netif_start_queue(dev) ((dev)->queue_stopped = false)
#define netif_wake_queue(dev) netif_start_queue(dev)
#define netif_stop_queue(dev) ((dev)->queue_stopped = true)
#define netif_queue_stopped(dev) ((dev)->queue_stopped)
#define netif_device_detach(dev) ((dev)->running = false)
#define netif_device_attach(dev) ((dev)->running = true)
#define netif_trans_update(dev) ((dev)->trans_start = jiffies)
#define dev_trans_start(dev) ((dev)->trans_start)
#define netdev_priv(dev) ((void *)((u8 *)(dev) + COIL_NETDEV_PRIVATE_OFFSET))
#define COIL_NETDEV_PRIVATE_OFFSET ((sizeof(struct net_device) + 15) & ~(size_t)15)

static inline void spin_lock_init(spinlock_t *lock) { *lock = false; }
static inline void spin_lock(spinlock_t *lock) { BUG_ON(*lock); *lock = true; }
static inline void spin_unlock(spinlock_t *lock) { BUG_ON(!*lock); *lock = false; }
/* The driver is entered only by the boot CPU. PCI INTx is disabled throughout. */
#define spin_lock_irqsave(lock, flags) do { (flags) = 0; spin_lock(lock); } while (0)
#define spin_unlock_irqrestore(lock, flags) do { (void)(flags); spin_unlock(lock); } while (0)
#define disable_irq_nosync_lockdep(irq) ((void)(irq))
#define enable_irq_lockdep(irq) ((void)(irq))
#define disable_irq_nosync_lockdep_irqsave(irq, flags) (*(flags) = 0)
#define enable_irq_lockdep_irqrestore(irq, flags) ((void)(flags))

static inline u8 inb(unsigned short port) {
	u8 value;
	__asm__ volatile("inb %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
	return value;
}
static inline uint16_t inw(unsigned short port) {
	uint16_t value;
	__asm__ volatile("inw %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
	return value;
}
static inline u32 inl(unsigned short port) {
	u32 value;
	__asm__ volatile("inl %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
	return value;
}
static inline void outb(u8 value, unsigned short port) {
	__asm__ volatile("outb %0, %w1" :: "a"(value), "Nd"(port) : "memory");
}
static inline void outw(uint16_t value, unsigned short port) {
	__asm__ volatile("outw %0, %w1" :: "a"(value), "Nd"(port) : "memory");
}
static inline void outl(u32 value, unsigned short port) {
	__asm__ volatile("outl %0, %w1" :: "a"(value), "Nd"(port) : "memory");
}
static inline void insw(unsigned short port, void *out, size_t count) {
	__asm__ volatile("cld; rep insw" : "+D"(out), "+c"(count) : "d"(port) : "memory", "cc");
}
static inline void insl(unsigned short port, void *out, size_t count) {
	__asm__ volatile("cld; rep insl" : "+D"(out), "+c"(count) : "d"(port) : "memory", "cc");
}
static inline void outsw(unsigned short port, const void *in, size_t count) {
	__asm__ volatile("cld; rep outsw" : "+S"(in), "+c"(count) : "d"(port) : "memory", "cc");
}
static inline void outsl(unsigned short port, const void *in, size_t count) {
	__asm__ volatile("cld; rep outsl" : "+S"(in), "+c"(count) : "d"(port) : "memory", "cc");
}
#define le32_to_cpu(value) (value)
#define le16_to_cpu(value) (value)
#define cpu_to_le16(value) (value)
#define le16_to_cpus(address) ((void)(address))

void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
int strscpy(char *, const char *, size_t);
unsigned long compat_jiffies(void);
#define jiffies compat_jiffies()
void mdelay(unsigned int);
void compat_log(const char *);
#define netdev_err(dev, text, ...) compat_log(text)
#define netdev_warn(dev, text, ...) compat_log(text)
#define netdev_notice(dev, text, ...) compat_log(text)
#define dev_err(dev, text, ...) compat_log(text)
#define netdev_info(dev, ...) ((void)(dev))
#define netdev_dbg(dev, ...) ((void)(dev))
#define netif_err(local, type, dev, text, ...) compat_log(text)
#define netif_dbg(local, type, dev, ...) ((void)(dev))
#define pr_err(text, ...) compat_log(text)
#define pr_info(...) ((void)0)

static inline u32 netif_msg_init(int level, u32 defaults) {
	return (level <= 0 || level > 31) ? defaults : (1u << level) - 1;
}
#define netif_msg_probe(local) ((local)->msg_enable & NETIF_MSG_PROBE)
#define netif_msg_drv(local) ((local)->msg_enable & NETIF_MSG_DRV)
#define netif_msg_intr(local) ((local)->msg_enable & (1u << 9))
#define netif_msg_hw(local) ((local)->msg_enable & (1u << 5))
#define netif_msg_tx_queued(local) ((local)->msg_enable & (1u << 13))
#define netif_msg_tx_done(local) ((local)->msg_enable & (1u << 11))
#define netif_msg_rx_status(local) ((local)->msg_enable & (1u << 12))

int pci_enable_device(struct pci_dev *);
void pci_disable_device(struct pci_dev *);
#define pci_resource_start(dev, bar) ((dev)->bar0 & ~3u)
#define pci_resource_flags(dev, bar) (((dev)->bar0 & 1) ? IORESOURCE_IO : 0)
#define pci_set_drvdata(pci, data) ((pci)->dev.driver_data = (data))
#define pci_get_drvdata(pdev) ((pdev)->dev.driver_data)
#define dev_get_drvdata(dev) ((dev)->driver_data)
#define pci_name(dev) ("PCI NE2000")
void *request_region(unsigned long, unsigned long, const char *);
void release_region(unsigned long, unsigned long);
int request_irq(int, irqreturn_t (*)(int, void *), unsigned long, const char *, void *);
void free_irq(int, void *);

struct net_device *alloc_netdev(size_t, const char *, unsigned char, void (*)(struct net_device *));
void free_netdev(struct net_device *);
void ether_setup(struct net_device *);
void eth_hw_addr_set(struct net_device *, const u8 *);
int eth_validate_addr(struct net_device *);
int eth_mac_addr(struct net_device *, void *);
int register_netdev(struct net_device *);
void unregister_netdev(struct net_device *);
u32 ether_crc(size_t, const u8 *);

struct sk_buff *netdev_alloc_skb(struct net_device *, unsigned int);
void skb_reserve(struct sk_buff *, unsigned int);
void *skb_put(struct sk_buff *, unsigned int);
uint16_t eth_type_trans(struct sk_buff *, struct net_device *);
#define skb_defer_rx_timestamp(skb) false
#define skb_tx_timestamp(skb) ((void)(skb))
void dev_consume_skb_any(struct sk_buff *);
int netif_rx(struct sk_buff *);

#endif
