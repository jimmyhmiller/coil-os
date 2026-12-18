// SPDX-License-Identifier: GPL-2.0-only
/*
 * Scanning, joining a network and installing keys through cfg80211, which is
 * what wpa_supplicant does through netlink on Linux. Each request runs on a
 * Linux thread, because cfg80211 sleeps. Coil OS does the WPA handshake.
 */
#include <linux/etherdevice.h>
#include <linux/rtnetlink.h>
#include "core.h"
#include "rdev-ops.h"
#include "ieee80211_i.h"
#include "sta_info.h"
#include "host.h"
#include "station.h"

#define WPA2_PSK BIT(1)
#define PRIVATE BIT(0)

static const u8 wpa2_element[] = {
	WLAN_EID_RSN, 20, 1, 0,
	0x00, 0x0f, 0xac, 4, /* group: CCMP */
	1, 0, 0x00, 0x0f, 0xac, 4, /* pairwise: CCMP */
	1, 0, 0x00, 0x0f, 0xac, 2, /* key management: PSK */
	0, 0,
};

struct key_request {
	struct work_struct work;
	u8 key[WLAN_KEY_LEN_CCMP], sequence[IEEE80211_CCMP_PN_LEN];
	u8 index;
	bool pairwise;
};

static struct workqueue_struct *requests;
static struct work_struct scan_work, connect_work, disconnect_work, authorize_work;
static u32 state = STATION_STARTING, error, associations, scans;
static bool scanning, joined;
static u8 ssid[IEEE80211_MAX_SSID_LEN];
static size_t ssid_bytes;

static struct wireless_dev *wireless(void)
{
	return network_interface()->ieee80211_ptr;
}

static struct cfg80211_registered_device *registered(void)
{
	return wiphy_to_rdev(wireless()->wiphy);
}

static void lock(void)
{
	rtnl_lock();
	wiphy_lock(wireless()->wiphy);
}

static void unlock(void)
{
	wiphy_unlock(wireless()->wiphy);
	rtnl_unlock();
}

void station_fail(int result)
{
	state = STATION_FAILED;
	error = -result;
}

static int start_scan(void)
{
	struct cfg80211_registered_device *rdev = registered();
	struct wiphy *wiphy = &rdev->wiphy;
	struct cfg80211_scan_request *request;
	unsigned int count = ieee80211_get_num_supported_channels(wiphy);
	int result;

	if (rdev->scan_req || rdev->scan_msg)
		return -EBUSY;
	request = kzalloc(struct_size(request, channels, count) + sizeof(*request->ssids),
			  GFP_KERNEL);
	if (!request)
		return -ENOMEM;
	/* One empty name asks every network to answer. */
	request->ssids = (void *)request + struct_size(request, channels, count);
	request->n_ssids = 1;
	for (int band = 0; band < NUM_NL80211_BANDS; band++) {
		struct ieee80211_supported_band *supported = wiphy->bands[band];

		if (!supported)
			continue;
		request->rates[band] = BIT(supported->n_bitrates) - 1;
		for (int i = 0; i < supported->n_channels; i++)
			if (!(supported->channels[i].flags & IEEE80211_CHAN_DISABLED))
				request->channels[request->n_channels++] = &supported->channels[i];
	}
	eth_broadcast_addr(request->bssid);
	request->tsf_report_link_id = -1;
	request->wdev = wireless();
	request->wiphy = wiphy;
	request->scan_start = jiffies;
	rdev->scan_req = request;
	result = cfg80211_scan(rdev);
	if (result) {
		rdev->scan_req = NULL;
		kfree(request);
		return result;
	}
	dev_hold(network_interface());
	return 0;
}

static void run_scan(struct work_struct *work)
{
	int result;

	lock();
	result = start_scan();
	unlock();
	if (result) {
		linux_log("Wi-Fi scan failed: %d", result);
		scanning = false;
		scans++;
	}
}

static void run_connect(struct work_struct *work)
{
	struct cfg80211_connect_params request = {
		.ssid = ssid,
		.ssid_len = ssid_bytes,
		.auth_type = NL80211_AUTHTYPE_OPEN_SYSTEM,
		.ie = wpa2_element,
		.ie_len = sizeof(wpa2_element),
		.privacy = true,
		.bg_scan_period = -1,
		.crypto = {
			.wpa_versions = NL80211_WPA_VERSION_2,
			.cipher_group = WLAN_CIPHER_SUITE_CCMP,
			.n_ciphers_pairwise = 1,
			.ciphers_pairwise = { WLAN_CIPHER_SUITE_CCMP },
			.n_akm_suites = 1,
			.akm_suites = { WLAN_AKM_SUITE_PSK },
			.control_port = true,
			.control_port_ethertype = cpu_to_be16(ETH_P_PAE),
		},
	};
	int result;

	lock();
	result = cfg80211_connect(registered(), network_interface(), &request, NULL, NULL);
	unlock();
	if (result) {
		linux_log("Wi-Fi could not start joining: %d", result);
		state = STATION_READY;
		error = -result;
	}
}

static void run_disconnect(struct work_struct *work)
{
	lock();
	cfg80211_disconnect(registered(), network_interface(),
			    WLAN_REASON_DEAUTH_LEAVING, true);
	unlock();
}

/* Let the last handshake message leave before its key changes how it is sent. */
static void finish_sending(const u8 *address)
{
	struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(network_interface());
	struct sta_info *sta = sta_info_get_bss(sdata, address);

	for (int wait = 0; sta && wait < 100; wait++) {
		bool waiting = false;

		for (int i = 0; i < ARRAY_SIZE(sta->sta.txq); i++)
			waiting |= sta->sta.txq[i] && txq_has_queue(sta->sta.txq[i]);
		if (!waiting)
			break;
		msleep(1);
	}
	ieee80211_flush_queues(sdata->local, sdata, false);
}

static void run_key(struct work_struct *work)
{
	struct key_request *request = container_of(work, struct key_request, work);
	struct net_device *dev = network_interface();
	struct key_params parameters = {
		.key = request->key,
		.key_len = sizeof(request->key),
		.seq = request->sequence,
		.seq_len = request->pairwise ? 0 : sizeof(request->sequence),
		.cipher = WLAN_CIPHER_SUITE_CCMP,
		.mode = NL80211_KEY_RX_TX,
	};
	int result = -ENOTCONN;

	lock();
	if (wireless()->connected) {
		const u8 *address = wireless()->u.client.connected_addr;

		if (request->pairwise)
			finish_sending(address);
		result = rdev_add_key(registered(), dev, -1, request->index, request->pairwise,
				      request->pairwise ? address : NULL, &parameters);
	}
	unlock();
	if (result) {
		linux_log("Wi-Fi %s key was not installed: %d",
			  request->pairwise ? "pairwise" : "group", result);
		error = -result;
	}
	kfree_sensitive(request);
}

static void run_authorize(struct work_struct *work)
{
	struct station_parameters parameters = {
		.sta_flags_mask = BIT(NL80211_STA_FLAG_AUTHORIZED),
		.sta_flags_set = BIT(NL80211_STA_FLAG_AUTHORIZED),
		.listen_interval = -1, /* -1 leaves a setting as it is */
		.support_p2p_ps = -1,
		.link_sta_params.link_id = -1,
	};
	int result = -ENOTCONN;

	lock();
	if (wireless()->connected && !error)
		result = rdev_change_station(registered(), network_interface(),
					     wireless()->u.client.connected_addr, &parameters);
	unlock();
	if (!result) {
		state = STATION_CONNECTED;
		return;
	}
	linux_log("Wi-Fi could not open the connection: %d", result);
	queue_work(requests, &disconnect_work);
}

/* Follow cfg80211's state. Coil OS polls this instead of receiving events. */
static void follow(void)
{
	if (state == STATION_STARTING || state == STATION_FAILED)
		return;
	if (scanning && !registered()->scan_req && !work_pending(&scan_work) &&
	    !registered()->scan_msg) {
		scanning = false;
		scans++;
	}
	if (!joined && wireless()->connected) {
		joined = true;
		associations++;
		error = 0;
		state = STATION_ASSOCIATED;
	} else if (joined && !wireless()->connected) {
		joined = false;
		state = STATION_READY;
	} else if (state == STATION_CONNECTING && !work_busy(&connect_work) &&
		   !wireless()->conn && !wireless()->connected) {
		state = STATION_READY;
		error = error ?: ECONNREFUSED;
	}
}

bool station_scan(void)
{
	if (state != STATION_READY || scanning)
		return false;
	scanning = true;
	queue_work(requests, &scan_work);
	return true;
}

bool station_connect(const u8 *name, u64 bytes)
{
	if (state != STATION_READY || !bytes || bytes > sizeof(ssid))
		return false;
	memcpy(ssid, name, bytes);
	ssid_bytes = bytes;
	error = 0;
	state = STATION_CONNECTING;
	queue_work(requests, &connect_work);
	return true;
}

bool station_disconnect(void)
{
	if (state < STATION_CONNECTING || state > STATION_CONNECTED)
		return false;
	queue_work(requests, &disconnect_work);
	return true;
}

bool station_key(bool pairwise, u32 index, const u8 *key, const u8 *sequence)
{
	struct key_request *request;

	if (state != STATION_ASSOCIATED && state != STATION_CONNECTED)
		return false;
	if (index > 3 || (pairwise && index))
		return false;
	request = kzalloc(sizeof(*request), GFP_KERNEL);
	if (!request)
		return false;
	INIT_WORK(&request->work, run_key);
	memcpy(request->key, key, sizeof(request->key));
	if (!pairwise)
		/* The handshake sends the receive counter lowest byte first. */
		memcpy(request->sequence, sequence, sizeof(request->sequence));
	request->index = index;
	request->pairwise = pairwise;
	queue_work(requests, &request->work);
	return true;
}

bool station_authorize(void)
{
	if (state != STATION_ASSOCIATED)
		return false;
	queue_work(requests, &authorize_work);
	return true;
}

bool station_can_send(void)
{
	return state == STATION_ASSOCIATED || state == STATION_CONNECTED;
}

void station_read(struct station_status *out)
{
	memset(out, 0, sizeof(*out));
	if (network_interface())
		follow();
	out->state = scanning ? STATION_SCANNING : state;
	out->error = error;
	out->association = associations;
	out->scans = scans;
	if (!network_interface())
		return;
	memcpy(out->address, network_interface()->dev_addr, ETH_ALEN);
	if (state == STATION_STARTING || state == STATION_FAILED)
		return;
	out->networks = registered()->bss_entries;
	if (wireless()->connected) {
		struct cfg80211_internal_bss *bss = wireless()->links[0].client.current_bss;

		memcpy(out->access_point, wireless()->u.client.connected_addr, ETH_ALEN);
		if (bss) {
			out->frequency = bss->pub.channel->center_freq;
			out->signal = bss->pub.signal / 100;
		}
	}
}

static u32 security_of(const struct cfg80211_bss_ies *elements, u16 capability)
{
	static const u8 ccmp[] = { 0x00, 0x0f, 0xac, 4 }, psk[] = { 0x00, 0x0f, 0xac, 2 };
	const u8 *element = cfg80211_find_ie(WLAN_EID_RSN, elements->data, elements->len);
	u32 security = capability & WLAN_CAPABILITY_PRIVACY ? PRIVATE : 0;
	bool pairwise = false, key_management = false;
	unsigned int at = 8, end, count;

	/* version, group cipher, then counted lists of ciphers and key methods */
	if (!element || element[1] < 8 || memcmp(element + 4, ccmp, 4))
		return security;
	end = element[1] + 2;
	count = element[at] | element[at + 1] << 8;
	for (at += 2; count && at + 4 <= end; count--, at += 4)
		pairwise |= !memcmp(element + at, ccmp, 4);
	if (count || at + 2 > end)
		return security;
	count = element[at] | element[at + 1] << 8;
	for (at += 2; count && at + 4 <= end; count--, at += 4)
		key_management |= !memcmp(element + at, psk, 4);
	return security | (pairwise && key_management ? WPA2_PSK : 0);
}

bool station_network(u32 index, struct station_network *out)
{
	struct cfg80211_internal_bss *bss;

	memset(out, 0, sizeof(*out));
	if (state == STATION_STARTING || state == STATION_FAILED)
		return false;
	list_for_each_entry(bss, &registered()->bss_list, list) {
		const struct cfg80211_bss_ies *elements;
		const u8 *name;

		if (index--)
			continue;
		elements = rcu_dereference_raw(bss->pub.ies);
		name = cfg80211_find_ie(WLAN_EID_SSID, elements->data, elements->len);
		if (name && name[1] <= sizeof(out->ssid)) {
			memcpy(out->ssid, name + 2, name[1]);
			out->ssid_bytes = name[1];
		}
		out->frequency = bss->pub.channel->center_freq;
		out->signal = bss->pub.signal / 100;
		out->security = security_of(elements, bss->pub.capability);
		memcpy(out->access_point, bss->pub.bssid, ETH_ALEN);
		return true;
	}
	return false;
}

/* Copy the security element that the access point advertises. */
u64 station_element(u8 *out, u64 capacity)
{
	struct cfg80211_internal_bss *bss;
	const struct cfg80211_bss_ies *elements;
	const u8 *element;

	if (!station_can_send() || !wireless()->connected)
		return 0;
	bss = wireless()->links[0].client.current_bss;
	if (!bss)
		return 0;
	elements = rcu_dereference_raw(bss->pub.ies);
	element = cfg80211_find_ie(WLAN_EID_RSN, elements->data, elements->len);
	if (!element || element[1] + 2 > capacity)
		return 0;
	memcpy(out, element, element[1] + 2);
	return element[1] + 2;
}

/* The driver registers the interface from its own work item. */
int station_start(void)
{
	int result;

	for (int wait = 0; !network_interface(); wait++) {
		if (wait == 1500)
			return -ETIMEDOUT;
		msleep(10);
	}
	requests = alloc_ordered_workqueue("station", 0);
	if (!requests)
		return -ENOMEM;
	INIT_WORK(&scan_work, run_scan);
	INIT_WORK(&connect_work, run_connect);
	INIT_WORK(&disconnect_work, run_disconnect);
	INIT_WORK(&authorize_work, run_authorize);
	rtnl_lock();
	result = network_open();
	rtnl_unlock();
	if (!result)
		state = STATION_READY;
	return result;
}
