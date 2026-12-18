/* SPDX-License-Identifier: GPL-2.0-only */
/* Calls from Coil OS into the image. src/linux_wifi.coil has the same layout. */
#ifndef COIL_WIFI_STATION_H
#define COIL_WIFI_STATION_H

#include <linux/types.h>

struct net_device;

enum station_state {
	STATION_STARTING,
	STATION_READY,
	STATION_SCANNING,
	STATION_CONNECTING,
	STATION_ASSOCIATED, /* waiting for the WPA handshake */
	STATION_CONNECTED,
	STATION_FAILED, /* the card did not start */
	STATION_STOPPED, /* a Linux fault ended the image */
};

struct station_status {
	u32 state;
	u32 error; /* errno, or an 802.11 status or reason code */
	u32 association; /* counts successful associations */
	u32 scans; /* counts completed scans */
	u32 networks;
	u32 frequency; /* MHz */
	s32 signal; /* dBm, 0 when unknown */
	u8 address[6], access_point[6];
};

struct station_network {
	u8 ssid[32];
	u32 ssid_bytes;
	u32 frequency;
	s32 signal;
	u32 security; /* bit 0: private, bit 1: WPA2-PSK with CCMP */
	u8 access_point[6];
	u8 unused[2];
};

struct net_device *network_interface(void);
int network_open(void);
void network_start(void);
const u8 *network_receive(u64 *length);
void network_release(void);
bool network_send(const u8 *frame, u64 length);
void memory_report(void);

#endif
