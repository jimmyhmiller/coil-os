// SPDX-License-Identifier: GPL-2.0-only
/*
 * The card encrypts and decrypts WPA2 (CCMP) packets. mac80211 still creates a
 * software cipher for every key, so accept CCMP keys here, and fail any attempt
 * to use one, which would mean the card did not take the key.
 */
#include <crypto/aead.h>
#include <crypto/utils.h>
#include <crypto/hash.h>
#include <crypto/skcipher.h>
#include <linux/ratelimit.h>
#include <linux/slab.h>
#include "host.h"

struct crypto_aead *crypto_alloc_aead(const char *name, u32 type, u32 mask)
{
	struct crypto_aead *cipher;

	if (strcmp(name, "ccm(aes)")) {
		linux_log("Wi-Fi cipher %s is not provided", name);
		return ERR_PTR(-ENOENT);
	}
	cipher = kzalloc(sizeof(*cipher), GFP_KERNEL);
	return cipher ?: ERR_PTR(-ENOMEM);
}

int crypto_aead_setkey(struct crypto_aead *cipher, const u8 *key, unsigned int length)
{
	return length == 16 ? 0 : -EINVAL;
}

int crypto_aead_setauthsize(struct crypto_aead *cipher, unsigned int size)
{
	cipher->authsize = size;
	return 0;
}

static int refuse(const char *what)
{
	static DEFINE_RATELIMIT_STATE(limit, 5 * HZ, 1);

	if (__ratelimit(&limit))
		linux_log("Wi-Fi asked for software %s; the card should do that", what);
	return -EOPNOTSUPP;
}

int crypto_aead_encrypt(struct aead_request *request)
{
	return refuse("encryption");
}

int crypto_aead_decrypt(struct aead_request *request)
{
	return refuse("decryption");
}

struct crypto_shash *crypto_alloc_shash(const char *name, u32 type, u32 mask)
{
	linux_log("Wi-Fi hash %s is not provided", name);
	return ERR_PTR(-ENOENT);
}

struct crypto_skcipher *crypto_alloc_skcipher(const char *name, u32 type, u32 mask)
{
	linux_log("Wi-Fi cipher %s is not provided", name);
	return ERR_PTR(-ENOENT);
}

void crypto_destroy_tfm(void *memory, struct crypto_tfm *cipher)
{
	kfree_sensitive(memory);
}

/* Compare without revealing where the difference is. */
unsigned long __crypto_memneq(const void *a, const void *b, size_t size)
{
	const u8 *left = a, *right = b;
	unsigned long difference = 0;

	while (size--) {
		difference |= *left++ ^ *right++;
		OPTIMIZER_HIDE_VAR(difference);
	}
	return difference;
}
