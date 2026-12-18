/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Linux functions that the linked code mentions but Coil OS has no reason to
 * reach. Calling one stops the Wi-Fi image with the function's name.
 */
	.macro missing name
	.section .text.missing.\name, "ax"
	.globl \name
\name:	leaq	1f(%rip), %rdi
	jmp	linux_missing
	.section .rodata.missing.\name, "a"
1:	.asciz	"\name"
	.endm

	missing __crypto_xor
	missing __dev_change_net_namespace
	missing __dev_queue_xmit
	missing __skb_gso_segment
	missing crypto_shash_digest
	missing crypto_shash_finup
	missing crypto_shash_setkey
	missing crypto_shash_update
	missing crypto_skcipher_decrypt
	missing crypto_skcipher_encrypt
	missing crypto_skcipher_setkey
	missing csum_partial
	missing dev_close
	missing device_rename
	missing dst_release
	missing fwnode_count_parents
	missing fwnode_get_name
	missing fwnode_get_name_prefix
	missing fwnode_get_nth_parent
	missing genlmsg_multicast_allns
	missing get_net_ns_by_pid
	missing gro_find_complete_by_type
	missing gro_find_receive_by_type
	missing netlink_broadcast_filtered
	missing netlink_unicast
	missing netlink_unregister_notifier
	missing platform_device_unregister
	missing simple_attr_open
	missing simple_attr_release
	missing sk_error_report
	missing sk_free
	missing skb_csum_hwoffload_help
	missing sock_edemux
	missing sock_efree
	missing time64_to_tm
	missing unregister_inetaddr_notifier
	missing unregister_netdevice_notifier
	missing unregister_netdevice_queue
	missing unregister_pernet_device
