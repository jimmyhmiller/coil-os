// SPDX-License-Identifier: GPL-2.0-only
/*
 * One Linux network device: the Wi-Fi interface. Received packets wait in a
 * queue for Coil OS, whose own network stack takes the place of Linux's.
 */
#include <linux/etherdevice.h>
#include <linux/jhash.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/slab.h>
#include <linux/utsname.h>
#include <net/genetlink.h>
#include <net/hotdata.h>
#include <net/net_namespace.h>
#include <net/page_pool/types.h>
#include "dev.h"
#include "host.h"
#include "station.h"

#define MAX_WAITING 256

struct net init_net;
struct user_namespace init_user_ns;
struct uts_namespace init_uts_ns;
const struct kobj_ns_type_operations net_ns_type_operations;

struct net_hotdata net_hotdata = {
	.offload_base = LIST_HEAD_INIT(net_hotdata.offload_base),
	.ptype_all = LIST_HEAD_INIT(net_hotdata.ptype_all),
	.gro_normal_batch = 8,
	.netdev_budget = 300,
	.sysctl_max_skb_frags = MAX_SKB_FRAGS,
	.sysctl_skb_defer_max = 64,
};

static DEFINE_MUTEX(rtnl);
static RAW_NOTIFIER_HEAD(notifiers);
static LIST_HEAD(scheduled);
static struct net_device *interface;
static struct sk_buff_head received;
static struct sk_buff *borrowed;
static unsigned long dropped;

struct net_device *network_interface(void)
{
	return interface;
}

/* The RTNL lock */

void rtnl_lock(void)
{
	mutex_lock(&rtnl);
}

void rtnl_unlock(void)
{
	mutex_unlock(&rtnl);
}

int rtnl_is_locked(void)
{
	return mutex_is_locked(&rtnl);
}

/* Notifiers */

int register_netdevice_notifier(struct notifier_block *block)
{
	struct notifier_block **end = (struct notifier_block **)&notifiers.head;

	if (interface)
		linux_stop("Linux registered a notifier after the Wi-Fi interface");
	while (*end)
		end = (struct notifier_block **)&(*end)->next;
	block->next = NULL;
	*end = block;
	return 0;
}

static int notify(unsigned long event, struct net_device *dev)
{
	struct netdev_notifier_info information = { .dev = dev };
	struct notifier_block *block = rcu_dereference_raw(notifiers.head);
	int result = NOTIFY_DONE;

	for (; block; block = rcu_dereference_raw(block->next)) {
		result = block->notifier_call(block, event, &information);
		if (result & NOTIFY_STOP_MASK)
			break;
	}
	return notifier_to_errno(result);
}

int register_inetaddr_notifier(struct notifier_block *block)
{
	return 0; /* Only tells the card which ARP requests to answer asleep. */
}

int register_pernet_device(struct pernet_operations *operations)
{
	return operations->init ? operations->init(&init_net) : 0;
}

/* The network device */

static void prepare_queue(struct net_device *dev, struct netdev_queue *queue, void *unused)
{
	spin_lock_init(&queue->_xmit_lock);
	queue->xmit_lock_owner = -1;
	queue->dev = dev;
}

struct net_device *alloc_netdev_mqs(int private_bytes, const char *name,
				    unsigned char name_type,
				    void (*setup)(struct net_device *),
				    unsigned int send_queues, unsigned int receive_queues)
{
	struct net_device *dev = kzalloc(struct_size(dev, priv, private_bytes), GFP_KERNEL);

	if (!dev)
		return NULL;
	dev->priv_len = private_bytes;
	refcount_set(&dev->dev_refcnt, 1);
	__hw_addr_init(&dev->mc);
	__hw_addr_init(&dev->uc);
	if (dev_addr_init(dev))
		goto fail;
	dev_net_set(dev, &init_net);
	INIT_LIST_HEAD(&dev->napi_list);
	INIT_LIST_HEAD(&dev->unreg_list);
	INIT_LIST_HEAD(&dev->close_list);
	INIT_LIST_HEAD(&dev->link_watch_list);
	INIT_LIST_HEAD(&dev->adj_list.upper);
	INIT_LIST_HEAD(&dev->adj_list.lower);
	INIT_LIST_HEAD(&dev->ptype_all);
	INIT_LIST_HEAD(&dev->ptype_specific);
	INIT_LIST_HEAD(&dev->net_notifier_list);
	dev->priv_flags = IFF_XMIT_DST_RELEASE | IFF_XMIT_DST_RELEASE_PERM;
	setup(dev);
	dev->num_tx_queues = dev->real_num_tx_queues = send_queues;
	dev->num_rx_queues = dev->real_num_rx_queues = receive_queues;
	dev->_tx = kcalloc(send_queues, sizeof(*dev->_tx), GFP_KERNEL);
	if (!dev->_tx)
		goto fail;
	netdev_for_each_tx_queue(dev, prepare_queue, NULL);
	spin_lock_init(&dev->tx_global_lock);
	strscpy(dev->name, name);
	dev->name_assign_type = name_type;
	return dev;
fail:
	kfree(dev);
	return NULL;
}

struct net_device *alloc_netdev_dummy(int private_bytes)
{
	return alloc_netdev_mqs(private_bytes, "dummy#", NET_NAME_UNKNOWN, init_dummy_netdev, 1, 1);
}

void init_dummy_netdev(struct net_device *dev)
{
	dev->reg_state = NETREG_DUMMY;
	set_bit(__LINK_STATE_PRESENT, &dev->state);
	set_bit(__LINK_STATE_START, &dev->state);
}

void free_netdev(struct net_device *dev)
{
	kfree(dev->_tx);
	dev_addr_flush(dev);
	kfree(dev);
}

int dev_alloc_name(struct net_device *dev, const char *name)
{
	char pattern[IFNAMSIZ];

	strscpy(pattern, name);
	snprintf(dev->name, IFNAMSIZ, pattern, 0);
	return 0;
}

int register_netdevice(struct net_device *dev)
{
	int result;

	ASSERT_RTNL();
	if (interface)
		linux_stop("Linux registered a second network device, %s", dev->name);
	spin_lock_init(&dev->addr_list_lock);
	dev_alloc_name(dev, dev->name);
	dev->ifindex = 1;
	if (dev->netdev_ops->ndo_init) {
		result = dev->netdev_ops->ndo_init(dev);
		if (result)
			return result;
	}
	if (dev->pcpu_stat_type == NETDEV_PCPU_STAT_TSTATS) {
		dev->tstats = netdev_alloc_pcpu_stats(struct pcpu_sw_netstats);
		if (!dev->tstats)
			return -ENOMEM;
	} else if (dev->pcpu_stat_type != NETDEV_PCPU_STAT_NONE) {
		linux_stop("Network statistics type %d is not provided", dev->pcpu_stat_type);
	}
	result = notify(NETDEV_POST_INIT, dev);
	if (result)
		return result;
	device_initialize(&dev->dev);
	dev_set_name(&dev->dev, "%s", dev->name);
	dev->reg_state = NETREG_REGISTERED;
	set_bit(__LINK_STATE_PRESENT, &dev->state);
	result = notify(NETDEV_REGISTER, dev);
	if (result)
		return result;
	skb_queue_head_init(&received);
	interface = dev;
	return 0;
}

int network_open(void)
{
	struct net_device *dev = interface;
	int result;

	ASSERT_RTNL();
	result = notify(NETDEV_PRE_UP, dev);
	if (result)
		return result;
	set_bit(__LINK_STATE_START, &dev->state);
	result = dev->netdev_ops->ndo_open(dev);
	if (result) {
		clear_bit(__LINK_STATE_START, &dev->state);
		return result;
	}
	dev->flags |= IFF_UP;
	if (dev->netdev_ops->ndo_set_rx_mode)
		dev->netdev_ops->ndo_set_rx_mode(dev);
	return notify(NETDEV_UP, dev);
}

struct net_device *dev_get_by_index(struct net *net, int index)
{
	struct net_device *dev = __dev_get_by_index(net, index);

	dev_hold(dev);
	return dev;
}

struct net_device *__dev_get_by_index(struct net *net, int index)
{
	return interface && interface->ifindex == index ? interface : NULL;
}

void netif_carrier_on(struct net_device *dev)
{
	clear_bit(__LINK_STATE_NOCARRIER, &dev->state);
}

void netif_carrier_off(struct net_device *dev)
{
	set_bit(__LINK_STATE_NOCARRIER, &dev->state);
}

void netdev_set_default_ethtool_ops(struct net_device *dev, const struct ethtool_ops *ops)
{
	dev->ethtool_ops = ops;
}

u32 ethtool_op_get_link(struct net_device *dev)
{
	return netif_carrier_ok(dev);
}

int net_ratelimit(void)
{
	return 1;
}

#undef netdev_err
#undef netdev_info
#undef netdev_warn
#define NETWORK_LOG(function)							\
void function(const struct net_device *device, const char *format, ...)		\
{										\
	struct va_format text = { .fmt = format };				\
	va_list arguments;							\
										\
	va_start(arguments, format);						\
	text.va = &arguments;							\
	linux_log("%s: %pV", device->name, &text);				\
	va_end(arguments);							\
}
NETWORK_LOG(netdev_err)
NETWORK_LOG(netdev_warn)
NETWORK_LOG(netdev_info)

/* NAPI: polled receive and transmit completion */

void netif_napi_add_weight(struct net_device *dev, struct napi_struct *napi,
			   int (*poll)(struct napi_struct *, int), int weight)
{
	INIT_LIST_HEAD(&napi->poll_list);
	INIT_LIST_HEAD(&napi->rx_list);
	napi->poll = poll;
	napi->weight = weight;
	napi->dev = dev;
	napi->list_owner = -1;
	napi->state = NAPIF_STATE_LISTED | NAPIF_STATE_SCHED | NAPIF_STATE_NPSVC;
	list_add_tail(&napi->dev_list, &dev->napi_list);
}

void __netif_napi_del(struct napi_struct *napi)
{
	if (test_and_clear_bit(NAPI_STATE_LISTED, &napi->state))
		list_del(&napi->dev_list);
}

bool napi_schedule_prep(struct napi_struct *napi)
{
	if (napi->state & NAPIF_STATE_DISABLE)
		return false;
	if (napi->state & NAPIF_STATE_SCHED) {
		napi->state |= NAPIF_STATE_MISSED;
		return false;
	}
	napi->state |= NAPIF_STATE_SCHED;
	return true;
}

void __napi_schedule(struct napi_struct *napi)
{
	list_add_tail(&napi->poll_list, &scheduled);
}

bool napi_complete_done(struct napi_struct *napi, int work)
{
	bool missed = napi->state & NAPIF_STATE_MISSED;

	list_del_init(&napi->poll_list);
	napi->state &= ~(NAPIF_STATE_MISSED | NAPIF_STATE_SCHED);
	if (missed) {
		napi->state |= NAPIF_STATE_SCHED;
		__napi_schedule(napi);
	}
	return !missed;
}

void napi_enable(struct napi_struct *napi)
{
	if (!(napi->state & NAPIF_STATE_SCHED))
		linux_stop("Linux enabled packet polling twice");
	napi->state &= ~(NAPIF_STATE_SCHED | NAPIF_STATE_NPSVC);
}

void napi_disable(struct napi_struct *napi)
{
	napi->state |= NAPIF_STATE_DISABLE;
	while (napi->state & (NAPIF_STATE_SCHED | NAPIF_STATE_NPSVC))
		usleep_range(20, 200);
	napi->state |= NAPIF_STATE_SCHED | NAPIF_STATE_NPSVC;
	napi->state &= ~NAPIF_STATE_DISABLE;
}

bool poll_packets(void)
{
	LIST_HEAD(turn);
	bool ran = false;

	list_splice_init(&scheduled, &turn);
	while (!list_empty(&turn)) {
		struct napi_struct *napi = list_first_entry(&turn, struct napi_struct, poll_list);

		/* A poll that uses its whole weight stays scheduled. */
		list_move_tail(&napi->poll_list, &scheduled);
		if (napi->poll(napi, napi->weight) >= napi->weight &&
		    napi->state & NAPIF_STATE_DISABLE)
			napi_complete_done(napi, 0);
		ran = true;
	}
	return ran;
}

/* Received packets */

/* mac80211 queues packets by connection so that one cannot hold up the others. */
void __skb_get_hash_net(const struct net *net, struct sk_buff *skb)
{
	/* Addresses and ports follow the first 12 bytes of an IPv4 header. */
	u32 length = min(skb_headlen(skb), (u32)ETH_HLEN + 24);

	__skb_set_sw_hash(skb, jhash(skb->data, length, 0), false);
}

void dev_kfree_skb_any_reason(struct sk_buff *skb, enum skb_drop_reason reason)
{
	kfree_skb_reason(skb, reason);
}

/* Merging received packets is not used. */
void dev_add_offload(struct packet_offload *offload)
{
}

int netif_receive_skb(struct sk_buff *skb)
{
	if (skb_queue_len(&received) >= MAX_WAITING) {
		if (!(dropped++ % 1000))
			linux_log("Wi-Fi dropped %lu received packets", dropped);
		kfree_skb(skb);
		return NET_RX_DROP;
	}
	skb_queue_tail(&received, skb);
	return NET_RX_SUCCESS;
}

int netif_rx(struct sk_buff *skb)
{
	return netif_receive_skb(skb);
}

void netif_receive_skb_list(struct list_head *list)
{
	struct sk_buff *skb, *next;

	list_for_each_entry_safe(skb, next, list, list) {
		skb_list_del_init(skb);
		netif_receive_skb(skb);
	}
}

gro_result_t napi_gro_receive(struct napi_struct *napi, struct sk_buff *skb)
{
	netif_receive_skb(skb);
	return GRO_NORMAL;
}

/* The frame is valid until network_release(). */
const u8 *network_receive(u64 *length)
{
	while (!borrowed) {
		borrowed = skb_dequeue(&received);
		if (!borrowed)
			return NULL;
		skb_push(borrowed, ETH_HLEN); /* eth_type_trans() moved past it */
		if (skb_linearize(borrowed)) {
			kfree_skb(borrowed);
			borrowed = NULL;
		}
	}
	*length = borrowed->len;
	return borrowed->data;
}

void network_release(void)
{
	consume_skb(borrowed);
	borrowed = NULL;
}

bool network_send(const u8 *frame, u64 length)
{
	struct net_device *dev = interface;
	struct sk_buff *skb;
	u16 queue = 0;

	if (length < ETH_HLEN || length > dev->mtu + ETH_HLEN)
		return false;
	skb = alloc_skb(dev->needed_headroom + length + dev->needed_tailroom, GFP_ATOMIC);
	if (!skb)
		return false;
	skb_reserve(skb, dev->needed_headroom);
	skb_put_data(skb, frame, length);
	skb->dev = dev;
	skb_reset_mac_header(skb);
	skb->protocol = eth_hdr(skb)->h_proto;
	skb_set_network_header(skb, ETH_HLEN);
	local_bh_disable();
	if (dev->netdev_ops->ndo_select_queue)
		queue = dev->netdev_ops->ndo_select_queue(dev, skb, NULL);
	skb_set_queue_mapping(skb, queue);
	dev->netdev_ops->ndo_start_xmit(skb, dev);
	local_bh_enable();
	return true;
}

/*
 * cfg80211's netlink interface has no listeners: Coil OS calls cfg80211
 * directly. Returning NULL from genlmsg_put() makes it drop each message.
 */

int genl_register_family(struct genl_family *family)
{
	return 0;
}

int genl_unregister_family(const struct genl_family *family)
{
	return 0;
}

void *genlmsg_put(struct sk_buff *skb, u32 port, u32 sequence,
		  const struct genl_family *family, int flags, u8 command)
{
	return NULL;
}

int netlink_register_notifier(struct notifier_block *block)
{
	return 0;
}

void do_trace_netlink_extack(const char *message)
{
	linux_log("%s", message);
}

/* page_pool's list of pools is for netlink too. */

int page_pool_list(struct page_pool *pool)
{
	return 0;
}

void page_pool_unlist(struct page_pool *pool)
{
}

void page_pool_detached(struct page_pool *pool)
{
}

void network_start(void)
{
	INIT_LIST_HEAD(&init_net.dev_base_head);
	refcount_set(&init_net.ns.count, 1);
	skb_init();
}
