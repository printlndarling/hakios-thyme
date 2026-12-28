/*
 * MiniAppleKeyStore: software stand-in for Apple's AppleKeyStore with a real v2
 * keybag (HKS2) and RFC 3394 AES-256 key wrapping for keychain class keys.
 *
 * Class keys (6=ak, 7=ck, 8=dk, 9=aku, 10=cku, 11=dku, 12=akpu) are random
 * 32-byte keys wrapped with either KEK_D (device-domain key) or KEK_P (passcode
 * PBKDF2-HMAC-SHA256 derived key combined with K_dev). Legacy HKwr XOR-wrapped
 * items remain readable via kAKSUnwrapKey for backward compatibility.
 *
 * There is no Apple SEP here: K_dev currently uses a software domain constant
 * mixed with a per-bag random seed until SM8250 TrustZone/HWKM key derivation
 * is wired in.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <sys/systm.h>
#include <sys/proc.h>

extern "C" {
#include <corecrypto/cc.h>
#include <corecrypto/cchmac.h>
#include <corecrypto/ccmode.h>
#include <corecrypto/ccsha2.h>
extern const struct ccmode_ecb mc_aes_ecb_encrypt;
extern const struct ccmode_ecb mc_aes_ecb_decrypt;
extern void read_random(void * buffer, u_int numbytes);
}

#include "MiniDrivers.h"

enum {
	kAKSOpenCheck                   = 0x00,
	kAKSCreateBag                   = 0x02,
	kAKSSaveBag                     = 0x03,
	kAKSUnloadBag                   = 0x04,
	kAKSSetSystem                   = 0x05,
	kAKSLoadBag                     = 0x06,
	kAKSGetLockState                = 0x07,
	kAKSLockDevice                  = 0x08,
	kAKSUnlockDevice                = 0x09,
	kAKSWrapKey                     = 0x0a,
	kAKSUnwrapKey                   = 0x0b,
	kAKSUnlockBag                   = 0x0c,
	kAKSGetSystem                   = 0x0e,
	kAKSChangeSecretOpts            = 0x0f,
	kAKSGetDeviceState              = 0x11,
	kAKSGetBagUUID                  = 0x17,
	kAKSAssertHold                  = 0x1a,
	kAKSAssertDrop                  = 0x1b,
	kAKSSetConfiguration            = 0x1e,
	kAKSGetConfiguration            = 0x1f,
	kAKSLockDeviceNow               = 0x20,
	kAKSGetExtendedState            = 0x23,
	kAKSGeneration                  = 0x28,
	kAKSVerifyPasswordWithOpts      = 0x2a,
	kAKSSyncBag                     = 0x57,
	kAKSAssertPromote               = 0x64,
	kAKSAssertConsume               = 0x65,
	kAKSNotifyStateSet              = 0x66,
	kAKSNotifyStateIsSet            = 0x67,
	kAKSChangeSecretEpilogueWithOpts = 0x69,
	kAKSPrewarm                     = 0x73,
};

/* Lock state bits returned by kAKSGetLockState and DER "ss". */
#define kAKSFlagLocked          0x01u
#define kAKSFlagNoPasscode      0x02u
#define kAKSFlagBeenUnlocked    0x04u

/* IOGeneralInterest messages consumed by MKBEventsRegister / SBFMobileKeyBag. */
#define kAKSMsgLockStatusChange 0xe3ffd00du
#define kAKSMsgFirstUnlock      0xe3ffd00fu

/* DER "sls" lock state values. */
#define kAKSLockStateUnlocked   0u
#define kAKSLockStateLocked     1u
#define kAKSLockStateDisabled   3u

/* AppleKeyStore error codes (matching securityd expectations). */
#define kAKSErrLocked           ((IOReturn)0xe00002e2)  /* securityd -> -25308 (keep item) */
#define kAKSErrNotAvailable     ((IOReturn)0xe00002f0)  /* securityd -> -25291 (keep item) */
#define kAKSErrWrongPasscode    ((IOReturn)0xe00002bc)  /* unlock/verify only, NEVER wrap/unwrap */

/* Keybag v2 constants. */
#define AKS_BAG_VERSION         2u
#define AKS_BAG_FLAG_PASSCODE   0x01u
#define AKS_CLASS_MIN           6u
#define AKS_CLASS_MAX           12u
#define AKS_CLASS_COUNT         7u
#define AKS_CLASS_BIT(cls)      (1u << ((cls) - AKS_CLASS_MIN))
#define AKS_DEFAULT_ITERS       200000u
#define AKS_MIN_ITERS           10000u
#define AKS_MAX_ITERS           1000000u
#define AKS_MAX_PASSCODE        256u
#define AKS_MAX_BAGS            16u

static const uint8_t kBagMagic[4] = { 'H', 'K', 'S', '2' };
static const uint8_t kWrapMarkLegacy[4] = { 'H', 'K', 'w', 'r' };
static const uint8_t kRFC3394IV[8] = { 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6 };

/* Software domain key placeholder until SM8250 HWKM/SCM device key derivation is wired. */
static const uint8_t kAKSDomainSecret[32] = {
	0x48, 0x61, 0x6b, 0x69, 0x4f, 0x53, 0x2d, 0x41,
	0x4b, 0x53, 0x2d, 0x76, 0x32, 0x2d, 0x64, 0x6f,
	0x6d, 0x61, 0x69, 0x6e, 0x2d, 0x6b, 0x65, 0x79,
	0x2d, 0x74, 0x68, 0x79, 0x6d, 0x65, 0x00, 0x02,
};

struct __attribute__((packed)) aks_bag_blob {
	uint8_t  magic[4];
	uint32_t version;
	uint32_t flags;
	uint32_t generation;
	uint8_t  uuid[16];
	uint8_t  dev_seed[32];
	uint8_t  pass_salt[32];
	uint32_t pass_iters;
	uint32_t class_mask;
	uint8_t  wrapped_ck[AKS_CLASS_COUNT][40];
	uint32_t failed_attempts;
	uint32_t max_attempts;
	uint32_t grace_period;
	uint32_t backoff_delay;
	uint8_t  mac[32];
};

struct aks_bag_state {
	bool                 used;
	bool                 has_passcode;
	bool                 locked;
	bool                 been_unlocked;
	uint8_t              class_keys[AKS_CLASS_COUNT][32];
	uint32_t             runtime_mask;
	uint8_t              k_dev[32];
	uint8_t              k_mac[32];
	uint8_t              kek_d[32];
	uint64_t             backoff_until_ns;
	struct aks_bag_blob  blob;
};

static IOLock *             gAKSLock;
static uint64_t             gAKSLogged[4];
static bool                 gAKSNotifyState;
static bool                 gSystemBagPersisted;
static struct aks_bag_state gBags[AKS_MAX_BAGS];

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* Crypto helpers                                                         */

static void
aks_hmac_sha256(const void * key, size_t key_len, const void * data, size_t data_len, uint8_t out[32])
{
	cchmac(ccsha256_di(), key_len, key, data_len, data, out);
}

static void
aks_hkdf_sha256(const uint8_t * ikm, size_t ikm_len,
    const uint8_t * salt, size_t salt_len,
    const char * info, uint8_t * out, size_t out_len)
{
	static const uint8_t zero_salt[32] = { 0 };
	uint8_t prk[32];
	uint8_t okm[32];
	uint8_t one = 1;
	const struct ccdigest_info * di = ccsha256_di();
	size_t info_len = strlen(info);

	if (salt == NULL || salt_len == 0) {
		salt = zero_salt;
		salt_len = sizeof(zero_salt);
	}
	aks_hmac_sha256(salt, salt_len, ikm, ikm_len, prk);

	cchmac_di_decl(di, hc);
	cchmac_init(di, hc, sizeof(prk), prk);
	cchmac_update(di, hc, info_len, info);
	cchmac_update(di, hc, 1, &one);
	cchmac_final(di, hc, okm);
	cchmac_di_clear(di, hc);

	if (out_len > sizeof(okm)) {
		out_len = sizeof(okm);
	}
	memcpy(out, okm, out_len);
	cc_clear(sizeof(prk), prk);
	cc_clear(sizeof(okm), okm);
}

static void
aks_hkdf_expand(const uint8_t prk[32], const char * info, uint8_t out[32])
{
	const struct ccdigest_info * di = ccsha256_di();
	uint8_t one = 1;

	cchmac_di_decl(di, hc);
	cchmac_init(di, hc, 32, prk);
	cchmac_update(di, hc, strlen(info), info);
	cchmac_update(di, hc, 1, &one);
	cchmac_final(di, hc, out);
	cchmac_di_clear(di, hc);
}

/* Single-block (32-byte) PBKDF2-HMAC-SHA256; call outside gAKSLock. */
static void
aks_pbkdf2_hmac_sha256(const uint8_t * pass, size_t pass_len,
    const uint8_t * salt, size_t salt_len, uint32_t iters, uint8_t out[32])
{
	const struct ccdigest_info * di = ccsha256_di();
	static const uint8_t block_idx[4] = { 0, 0, 0, 1 };
	uint8_t u[32];
	uint8_t t[32];

	if (iters == 0) {
		iters = 1;
	}
	cchmac_di_decl(di, hc);
	cchmac_init(di, hc, pass_len, pass);
	cchmac_update(di, hc, salt_len, salt);
	cchmac_update(di, hc, sizeof(block_idx), block_idx);
	cchmac_final(di, hc, u);
	memcpy(t, u, 32);

	for (uint32_t i = 1; i < iters; i++) {
		uint8_t next[32];
		cchmac_init(di, hc, pass_len, pass);
		cchmac_update(di, hc, 32, u);
		cchmac_final(di, hc, next);
		memcpy(u, next, 32);
		for (size_t j = 0; j < 32; j++) {
			t[j] ^= u[j];
		}
		cc_clear(sizeof(next), next);
	}
	cchmac_di_clear(di, hc);
	memcpy(out, t, 32);
	cc_clear(sizeof(u), u);
	cc_clear(sizeof(t), t);
}

/* RFC 3394 AES-256 Key Wrap: in_len must be multiple of 8, in [16, 64]. */
static bool
aks_aes256_kw_wrap(const uint8_t kek[32], const uint8_t * in, size_t in_len, uint8_t * out)
{
	if (in_len < 16 || in_len > 64 || (in_len & 7) != 0) {
		return false;
	}
	size_t n = in_len / 8;
	uint8_t a[8];
	uint8_t r[8][8];
	uint8_t b[16];
	uint8_t buf[16];

	memcpy(a, kRFC3394IV, 8);
	for (size_t i = 0; i < n; i++) {
		memcpy(r[i], in + i * 8, 8);
	}

	ccecb_ctx_decl(mc_aes_ecb_encrypt.size, ctx);
	ccecb_init(&mc_aes_ecb_encrypt, ctx, 32, kek);

	for (size_t j = 0; j <= 5; j++) {
		for (size_t i = 0; i < n; i++) {
			uint64_t t = (uint64_t)(n * j + i + 1);
			memcpy(buf, a, 8);
			memcpy(buf + 8, r[i], 8);
			ccecb_update(&mc_aes_ecb_encrypt, ctx, 1, buf, b);
			memcpy(a, b, 8);
			for (int k = 0; k < 8; k++) {
				a[7 - k] ^= (uint8_t)(t >> (k * 8));
			}
			memcpy(r[i], b + 8, 8);
		}
	}
	ccecb_ctx_clear(mc_aes_ecb_encrypt.size, ctx);

	memcpy(out, a, 8);
	for (size_t i = 0; i < n; i++) {
		memcpy(out + 8 + i * 8, r[i], 8);
	}
	cc_clear(sizeof(a), a);
	cc_clear(sizeof(r), r);
	cc_clear(sizeof(b), b);
	cc_clear(sizeof(buf), buf);
	return true;
}

/* RFC 3394 AES-256 Key Unwrap: in_len must be multiple of 8, in [24, 72]. */
static bool
aks_aes256_kw_unwrap(const uint8_t kek[32], const uint8_t * in, size_t in_len, uint8_t * out)
{
	if (in_len < 24 || in_len > 72 || (in_len & 7) != 0) {
		return false;
	}
	size_t n = (in_len - 8) / 8;
	uint8_t a[8];
	uint8_t r[8][8];
	uint8_t b[16];
	uint8_t buf[16];

	memcpy(a, in, 8);
	for (size_t i = 0; i < n; i++) {
		memcpy(r[i], in + 8 + i * 8, 8);
	}

	ccecb_ctx_decl(mc_aes_ecb_decrypt.size, ctx);
	ccecb_init(&mc_aes_ecb_decrypt, ctx, 32, kek);

	for (int j = 5; j >= 0; j--) {
		for (int i = (int)n - 1; i >= 0; i--) {
			uint64_t t = (uint64_t)(n * (size_t)j + (size_t)i + 1);
			memcpy(buf, a, 8);
			for (int k = 0; k < 8; k++) {
				buf[7 - k] ^= (uint8_t)(t >> (k * 8));
			}
			memcpy(buf + 8, r[i], 8);
			ccecb_update(&mc_aes_ecb_decrypt, ctx, 1, buf, b);
			memcpy(a, b, 8);
			memcpy(r[i], b + 8, 8);
		}
	}
	ccecb_ctx_clear(mc_aes_ecb_decrypt.size, ctx);

	bool ok = (cc_cmp_safe(8, a, kRFC3394IV) == 0);
	if (ok) {
		for (size_t i = 0; i < n; i++) {
			memcpy(out + i * 8, r[i], 8);
		}
	}
	cc_clear(sizeof(a), a);
	cc_clear(sizeof(r), r);
	cc_clear(sizeof(b), b);
	cc_clear(sizeof(buf), buf);
	return ok;
}

static uint64_t
aks_now_ns(void)
{
	uint64_t abs = 0, ns = 0;

	clock_get_uptime(&abs);
	absolutetime_to_nanoseconds(abs, &ns);
	return ns;
}

static uint32_t
aks_backoff_secs_for_failures(uint32_t fails)
{
	if (fails < 5) {
		return 0;
	}
	if (fails == 5) {
		return 60;
	}
	if (fails == 6) {
		return 300;
	}
	if (fails == 7) {
		return 900;
	}
	return 3600;
}

static uint32_t
aks_remaining_backoff_secs(const struct aks_bag_state * bag)
{
	uint64_t now = aks_now_ns();

	if (bag->backoff_until_ns <= now) {
		return 0;
	}
	return (uint32_t)((bag->backoff_until_ns - now + NSEC_PER_SEC - 1) / NSEC_PER_SEC);
}

static void
aks_derive_bag_keys(const uint8_t dev_seed[32], const uint8_t uuid[16],
    uint8_t k_dev[32], uint8_t k_mac[32], uint8_t kek_d[32])
{
	uint8_t salt[48];

	memcpy(salt, dev_seed, 32);
	memcpy(salt + 32, uuid, 16);
	aks_hkdf_sha256(kAKSDomainSecret, sizeof(kAKSDomainSecret), salt, sizeof(salt),
	    "hakios aks v2 device", k_dev, 32);
	aks_hkdf_expand(k_dev, "hakios aks v2 bag mac", k_mac);
	aks_hkdf_expand(k_dev, "hakios aks v2 kek device", kek_d);
	cc_clear(sizeof(salt), salt);
}

static void
aks_derive_passcode_kek(const uint8_t k_dev[32], const uint8_t p[32], uint8_t kek_p[32])
{
	aks_hkdf_sha256(p, 32, k_dev, 32, "hakios aks v2 kek passcode", kek_p, 32);
}

static void
aks_update_bag_mac(struct aks_bag_state * bag)
{
	aks_hmac_sha256(bag->k_mac, 32, &bag->blob,
	    offsetof(struct aks_bag_blob, mac), bag->blob.mac);
}

static bool
aks_verify_bag_blob(const struct aks_bag_blob * blob, uint8_t k_dev[32], uint8_t k_mac[32], uint8_t kek_d[32])
{
	uint8_t mac[32];

	if (memcmp(blob->magic, kBagMagic, sizeof(kBagMagic)) != 0 || blob->version != AKS_BAG_VERSION) {
		return false;
	}
	if (blob->pass_iters < AKS_MIN_ITERS || blob->pass_iters > AKS_MAX_ITERS) {
		return false;
	}
	aks_derive_bag_keys(blob->dev_seed, blob->uuid, k_dev, k_mac, kek_d);
	aks_hmac_sha256(k_mac, 32, blob, offsetof(struct aks_bag_blob, mac), mac);
	bool ok = (cc_cmp_safe(32, mac, blob->mac) == 0);
	cc_clear(sizeof(mac), mac);
	return ok;
}

static bool
aks_class_uses_passcode(uint32_t cls)
{
	return cls == 6 || cls == 7 || cls == 9 || cls == 10 || cls == 12;
}

static void
aks_init_no_passcode_bag(struct aks_bag_state * bag)
{
	memset(bag, 0, sizeof(*bag));
	bag->used = true;
	bag->has_passcode = false;
	bag->locked = false;
	bag->been_unlocked = true;

	memcpy(bag->blob.magic, kBagMagic, sizeof(kBagMagic));
	bag->blob.version = AKS_BAG_VERSION;
	bag->blob.flags = 0;
	bag->blob.generation = 0;
	read_random(bag->blob.uuid, sizeof(bag->blob.uuid));
	read_random(bag->blob.dev_seed, sizeof(bag->blob.dev_seed));
	read_random(bag->blob.pass_salt, sizeof(bag->blob.pass_salt));
	bag->blob.pass_iters = AKS_DEFAULT_ITERS;
	bag->blob.max_attempts = 10;

	aks_derive_bag_keys(bag->blob.dev_seed, bag->blob.uuid, bag->k_dev, bag->k_mac, bag->kek_d);
	for (uint32_t cls = 6; cls <= 11; cls++) {
		uint32_t idx = cls - AKS_CLASS_MIN;
		read_random(bag->class_keys[idx], 32);
		aks_aes256_kw_wrap(bag->kek_d, bag->class_keys[idx], 32, bag->blob.wrapped_ck[idx]);
		bag->blob.class_mask |= AKS_CLASS_BIT(cls);
		bag->runtime_mask |= AKS_CLASS_BIT(cls);
	}
	aks_update_bag_mac(bag);
}

static void
aks_rekey_bag_locked(struct aks_bag_state * bag, const uint8_t * kek_p, bool with_passcode)
{
	uint32_t new_mask = 0;

	bag->blob.flags = with_passcode ? AKS_BAG_FLAG_PASSCODE : 0;
	bag->has_passcode = with_passcode;
	bag->blob.failed_attempts = 0;
	bag->blob.backoff_delay = 0;
	bag->backoff_until_ns = 0;

	for (uint32_t cls = 6; cls <= 12; cls++) {
		uint32_t idx = cls - AKS_CLASS_MIN;
		if (cls == 12 && !with_passcode) {
			cc_clear(32, bag->class_keys[idx]);
			cc_clear(40, bag->blob.wrapped_ck[idx]);
			bag->runtime_mask &= ~AKS_CLASS_BIT(cls);
			continue;
		}
		if (!(bag->runtime_mask & AKS_CLASS_BIT(cls))) {
			read_random(bag->class_keys[idx], 32);
			bag->runtime_mask |= AKS_CLASS_BIT(cls);
		}
		const uint8_t * kek = (with_passcode && aks_class_uses_passcode(cls)) ? kek_p : bag->kek_d;
		aks_aes256_kw_wrap(kek, bag->class_keys[idx], 32, bag->blob.wrapped_ck[idx]);
		new_mask |= AKS_CLASS_BIT(cls);
	}
	bag->blob.class_mask = new_mask;
	aks_update_bag_mac(bag);
}

static bool
aks_unwrap_passcode_classes(const struct aks_bag_state * bag, const uint8_t kek_p[32],
    uint8_t out_keys[AKS_CLASS_COUNT][32], uint32_t * out_mask)
{
	uint32_t mask = 0;
	memset(out_keys, 0, AKS_CLASS_COUNT * 32);

	for (uint32_t cls = 6; cls <= 12; cls++) {
		if (!aks_class_uses_passcode(cls)) {
			continue;
		}
		uint32_t bit = AKS_CLASS_BIT(cls);
		if (!(bag->blob.class_mask & bit)) {
			continue;
		}
		uint32_t idx = cls - AKS_CLASS_MIN;
		if (!aks_aes256_kw_unwrap(kek_p, bag->blob.wrapped_ck[idx], 40, out_keys[idx])) {
			cc_clear(AKS_CLASS_COUNT * 32, out_keys);
			return false;
		}
		mask |= bit;
	}
	*out_mask = mask;
	return mask != 0;
}

static struct aks_bag_state *
aks_find_bag(uint64_t handle)
{
	if (handle >= AKS_MAX_BAGS || !gBags[handle].used) {
		return NULL;
	}
	return &gBags[handle];
}

static uint32_t
aks_lock_flags(const struct aks_bag_state * bag)
{
	uint32_t flags = 0;

	if (!bag->has_passcode) {
		flags |= kAKSFlagNoPasscode | kAKSFlagBeenUnlocked;
	} else {
		if (bag->locked) {
			flags |= kAKSFlagLocked;
		}
		if (bag->been_unlocked) {
			flags |= kAKSFlagBeenUnlocked;
		}
	}
	return flags;
}

static uint8_t
aks_lock_state_sls(const struct aks_bag_state * bag)
{
	if (!bag->has_passcode) {
		return kAKSLockStateDisabled;
	}
	return bag->locked ? kAKSLockStateLocked : kAKSLockStateUnlocked;
}

static IOReturn
aks_check_class_available(const struct aks_bag_state * bag, uint32_t cls)
{
	if (cls < AKS_CLASS_MIN || cls > AKS_CLASS_MAX) {
		return kAKSErrNotAvailable;
	}
	if (cls == 8 || cls == 11) {
		return kIOReturnSuccess;
	}
	if (cls == 7 || cls == 10) {
		if (bag->has_passcode && !bag->been_unlocked) {
			return kAKSErrLocked;
		}
		return kIOReturnSuccess;
	}
	if (cls == 12 && !bag->has_passcode) {
		return kAKSErrNotAvailable;
	}
	if (bag->has_passcode && bag->locked) {
		return kAKSErrLocked;
	}
	return kIOReturnSuccess;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */
/* DER helpers                                                            */

/* Append SEQUENCE { UTF8String key, INTEGER value } (supports uint32_t values). */
static size_t
derPutU32(uint8_t * buf, size_t length, const char * key, uint32_t value)
{
	size_t keyLength = strlen(key);
	uint8_t valBytes[5];
	size_t valLen = 0;

	if (value == 0) {
		valBytes[valLen++] = 0;
	} else {
		uint8_t tmp[4];
		size_t n = 0;
		for (uint32_t v = value; v != 0; v >>= 8) {
			tmp[n++] = (uint8_t)(v & 0xff);
		}
		if (tmp[n - 1] & 0x80) {
			valBytes[valLen++] = 0;
		}
		while (n > 0) {
			valBytes[valLen++] = tmp[--n];
		}
	}

	buf[length++] = 0x30;
	buf[length++] = (uint8_t)(2 + keyLength + 2 + valLen);
	buf[length++] = 0x0c;
	buf[length++] = (uint8_t)keyLength;
	memcpy(buf + length, key, keyLength);
	length += keyLength;
	buf[length++] = 0x02;
	buf[length++] = (uint8_t)valLen;
	memcpy(buf + length, valBytes, valLen);
	length += valLen;
	return length;
}

static size_t
deviceState(uint8_t * buf, const struct aks_bag_state * bag)
{
	size_t length = 2;

	length = derPutU32(buf, length, "sb", aks_remaining_backoff_secs(bag));
	length = derPutU32(buf, length, "sr", 0);
	length = derPutU32(buf, length, "ss", aks_lock_flags(bag));
	length = derPutU32(buf, length, "sas", 0);
	length = derPutU32(buf, length, "sfa", bag->blob.failed_attempts);
	length = derPutU32(buf, length, "sgs", 0);
	length = derPutU32(buf, length, "sls", aks_lock_state_sls(bag));
	length = derPutU32(buf, length, "sgpe", 0);
	length = derPutU32(buf, length, "srcd", 0);
	buf[0] = 0x31;
	buf[1] = (uint8_t)(length - 2);
	return length;
}

static size_t
configuration(uint8_t * buf, const struct aks_bag_state * bag)
{
	size_t length = 2;

	length = derPutU32(buf, length, "bd", bag->blob.backoff_delay);
	length = derPutU32(buf, length, "gp", bag->blob.grace_period);
	length = derPutU32(buf, length, "mua", bag->blob.max_attempts ? bag->blob.max_attempts : 10);
	buf[0] = 0x31;
	buf[1] = (uint8_t)(length - 2);
	return length;
}

/* Read an optional passcode from structureInput or scalar pair [ptr, len]. */
static IOReturn
aks_copyin_passcode(const void * struct_in, size_t struct_len,
    uint64_t user_ptr, uint64_t user_len, uint8_t * out, size_t * out_len)
{
	*out_len = 0;
	if (struct_in != NULL && struct_len > 0) {
		if (struct_len > AKS_MAX_PASSCODE) {
			return kIOReturnBadArgument;
		}
		memcpy(out, struct_in, struct_len);
		*out_len = struct_len;
		return kIOReturnSuccess;
	}
	if (user_ptr != 0 && user_len > 0) {
		if (user_len > AKS_MAX_PASSCODE) {
			return kIOReturnBadArgument;
		}
		if (copyin((user_addr_t)user_ptr, out, (size_t)user_len) != 0) {
			return kIOReturnVMError;
		}
		*out_len = (size_t)user_len;
	}
	return kIOReturnSuccess;
}

/* Legacy HKwr XOR mix (read-only compatibility for pre-v2 keychain items). */
static void
wrapMixLegacy(uint8_t * bytes, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		bytes[i] ^= (uint8_t)(0x5a + 37 * i);
	}
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

class AppleKeyStore : public IOService
{
	OSDeclareDefaultStructors(AppleKeyStore);

public:
	virtual bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleKeyStore, IOService);

static AppleKeyStore * gAKSService = NULL;

static void
aks_notify_clients(uint64_t handle, bool lock_changed, bool first_unlock)
{
	AppleKeyStore * svc = gAKSService;
	if (svc == NULL) {
		return;
	}
	if (lock_changed) {
		svc->messageClients(kAKSMsgLockStatusChange, (void *)(uintptr_t)handle);
	}
	if (first_unlock) {
		svc->messageClients(kAKSMsgFirstUnlock, (void *)(uintptr_t)handle);
	}
}

bool
AppleKeyStore::start(IOService * provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, "AppleKeyStoreUserClient");
	setName("AppleKeyStore");
	gAKSService = this;
	registerService();
	return true;
}

class AppleKeyStoreUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(AppleKeyStoreUserClient);

	static IOReturn readInput(IOExternalMethodArguments * args, uint8_t * buf, size_t max_len, size_t * out_len);
	static IOReturn answer(IOExternalMethodArguments * args, const uint8_t * bytes, size_t length);

public:
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args,
	    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleKeyStoreUserClient, IOUserClient);

IOReturn
AppleKeyStoreUserClient::clientClose(void)
{
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

IOReturn
AppleKeyStoreUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon)
{
	(void)refCon;
	static uint32_t logged;
	if (logged < 4) {
		char procname[32] = "?";
		proc_selfname(procname, sizeof(procname));
		IOLog("MiniAppleKeyStore: %s registered notification port type=%u\n", procname, (unsigned)type);
		logged++;
	}
	releaseNotificationPort(port);
	return kIOReturnSuccess;
}

IOReturn
AppleKeyStoreUserClient::readInput(IOExternalMethodArguments * args, uint8_t * buf, size_t max_len, size_t * out_len)
{
	if (args->structureInputDescriptor != NULL) {
		IOMemoryDescriptor * in = args->structureInputDescriptor;
		size_t len = (size_t)in->getLength();
		if (len > max_len) {
			return kIOReturnBadArgument;
		}
		IOReturn ret = in->prepare();
		if (ret != kIOReturnSuccess) {
			return ret;
		}
		in->readBytes(0, buf, len);
		in->complete();
		*out_len = len;
		return kIOReturnSuccess;
	}
	if (args->structureInput != NULL && args->structureInputSize > 0) {
		if (args->structureInputSize > max_len) {
			return kIOReturnBadArgument;
		}
		memcpy(buf, args->structureInput, args->structureInputSize);
		*out_len = args->structureInputSize;
		return kIOReturnSuccess;
	}
	*out_len = 0;
	return kIOReturnSuccess;
}

IOReturn
AppleKeyStoreUserClient::answer(IOExternalMethodArguments * args, const uint8_t * bytes, size_t length)
{
	if (args->structureOutputDescriptor != NULL) {
		IOMemoryDescriptor * out = args->structureOutputDescriptor;
		IOReturn ret;

		if (out->getLength() < length) {
			return kIOReturnNoSpace;
		}
		ret = out->prepare();
		if (ret == kIOReturnSuccess) {
			out->writeBytes(0, bytes, length);
			out->complete();
			args->structureOutputDescriptorSize = (uint32_t)length;
		}
		return ret;
	}
	if (args->structureOutput == NULL || args->structureOutputSize < length) {
		return kIOReturnNoSpace;
	}
	memcpy(args->structureOutput, bytes, length);
	args->structureOutputSize = (uint32_t)length;
	return kIOReturnSuccess;
}

static IOReturn
aks_verify_against_bag(uint64_t handle, const uint8_t * pass, size_t pass_len, bool update_lock_state)
{
	uint8_t salt[32];
	uint32_t iters = AKS_DEFAULT_ITERS;
	uint8_t k_dev[32];
	bool has_passcode = false;

	IOLockLock(gAKSLock);
	struct aks_bag_state * bag = aks_find_bag(handle);
	if (bag == NULL) {
		IOLockUnlock(gAKSLock);
		return kAKSErrNotAvailable;
	}
	has_passcode = bag->has_passcode;
	if (!has_passcode) {
		bool was_locked = bag->locked;
		bool was_been_unlocked = bag->been_unlocked;
		if (update_lock_state) {
			bag->locked = false;
			bag->been_unlocked = true;
		}
		IOLockUnlock(gAKSLock);
		if (handle == 0 && update_lock_state && (was_locked || !was_been_unlocked)) {
			aks_notify_clients(0, was_locked, !was_been_unlocked);
		}
		return kIOReturnSuccess;
	}
	if (aks_remaining_backoff_secs(bag) > 0) {
		IOLockUnlock(gAKSLock);
		return kAKSErrLocked;
	}
	memcpy(salt, bag->blob.pass_salt, 32);
	iters = bag->blob.pass_iters;
	memcpy(k_dev, bag->k_dev, 32);
	IOLockUnlock(gAKSLock);

	uint8_t p[32];
	uint8_t kek_p[32];
	aks_pbkdf2_hmac_sha256(pass, pass_len, salt, 32, iters, p);
	aks_derive_passcode_kek(k_dev, p, kek_p);
	cc_clear(sizeof(p), p);
	cc_clear(sizeof(k_dev), k_dev);

	uint8_t keys[AKS_CLASS_COUNT][32];
	uint32_t mask = 0;

	IOLockLock(gAKSLock);
	bag = aks_find_bag(handle);
	if (bag == NULL) {
		IOLockUnlock(gAKSLock);
		cc_clear(sizeof(kek_p), kek_p);
		return kAKSErrNotAvailable;
	}
	bool ok = aks_unwrap_passcode_classes(bag, kek_p, keys, &mask);
	cc_clear(sizeof(kek_p), kek_p);
	if (ok) {
		bool was_locked = bag->locked;
		bool was_been_unlocked = bag->been_unlocked;
		if (update_lock_state) {
			for (uint32_t cls = 6; cls <= 12; cls++) {
				if (mask & AKS_CLASS_BIT(cls)) {
					uint32_t idx = cls - AKS_CLASS_MIN;
					memcpy(bag->class_keys[idx], keys[idx], 32);
					bag->runtime_mask |= AKS_CLASS_BIT(cls);
				}
			}
			bag->locked = false;
			bag->been_unlocked = true;
		}
		bag->blob.failed_attempts = 0;
		bag->backoff_until_ns = 0;
		aks_update_bag_mac(bag);
		IOLockUnlock(gAKSLock);
		cc_clear(sizeof(keys), keys);
		if (handle == 0 && update_lock_state && (was_locked || !was_been_unlocked)) {
			aks_notify_clients(0, was_locked, !was_been_unlocked);
		}
		return kIOReturnSuccess;
	}
	bag->blob.failed_attempts++;
	uint32_t delay = aks_backoff_secs_for_failures(bag->blob.failed_attempts);
	if (delay > 0) {
		bag->backoff_until_ns = aks_now_ns() + (uint64_t)delay * NSEC_PER_SEC;
	}
	aks_update_bag_mac(bag);
	IOLockUnlock(gAKSLock);
	cc_clear(sizeof(keys), keys);
	return kAKSErrWrongPasscode;
}

IOReturn
AppleKeyStoreUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args,
    IOExternalMethodDispatch * dispatch, OSObject * target, void * reference)
{
	(void)dispatch;
	(void)target;
	(void)reference;
	uint8_t der[256];
	uint64_t * out = args->scalarOutput;
	char procname[32] = "?";
	proc_selfname(procname, sizeof(procname));

	switch (selector) {
	case kAKSOpenCheck:
	case kAKSAssertDrop:
	case kAKSSyncBag:
	case kAKSPrewarm:
		return kIOReturnSuccess;

	case kAKSAssertHold:
	case kAKSAssertPromote:
	case kAKSAssertConsume: {
		IOLockLock(gAKSLock);
		bool locked = gBags[0].has_passcode && gBags[0].locked;
		IOLockUnlock(gAKSLock);
		return locked ? kAKSErrLocked : kIOReturnSuccess;
	}

	case kAKSChangeSecretEpilogueWithOpts:
		aks_notify_clients(0, true, false);
		IOLog("MiniAppleKeyStore: %s sel=0x69 epilogue sc=%u [%#llx %#llx %#llx %#llx] st=%u -> 0\n",
		    procname, args->scalarInputCount,
		    args->scalarInputCount > 0 ? args->scalarInput[0] : 0ULL,
		    args->scalarInputCount > 1 ? args->scalarInput[1] : 0ULL,
		    args->scalarInputCount > 2 ? args->scalarInput[2] : 0ULL,
		    args->scalarInputCount > 3 ? args->scalarInput[3] : 0ULL,
		    args->structureInputSize);
		return kIOReturnSuccess;

	case kAKSCreateBag: {
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		IOLockLock(gAKSLock);
		uint64_t handle = 0;
		for (uint64_t i = 1; i < AKS_MAX_BAGS; i++) {
			if (!gBags[i].used) {
				handle = i;
				break;
			}
		}
		if (handle == 0) {
			IOLockUnlock(gAKSLock);
			IOLog("MiniAppleKeyStore: %s sel=0x02 create_bag sc=%u st=%u -> no space\n",
			    procname, args->scalarInputCount, args->structureInputSize);
			return kIOReturnNoSpace;
		}
		aks_init_no_passcode_bag(&gBags[handle]);
		IOLockUnlock(gAKSLock);
		out[0] = handle;
		args->scalarOutputCount = 1;
		IOLog("MiniAppleKeyStore: %s sel=0x02 create_bag sc=%u st=%u -> handle=%llu\n",
		    procname, args->scalarInputCount, args->structureInputSize, handle);
		return kIOReturnSuccess;
	}

	case kAKSSaveBag: {
		if (args->scalarInputCount < 1) {
			return kIOReturnBadArgument;
		}
		struct aks_bag_blob copy;
		IOLockLock(gAKSLock);
		struct aks_bag_state * bag = aks_find_bag(args->scalarInput[0]);
		if (bag == NULL) {
			IOLockUnlock(gAKSLock);
			IOLog("MiniAppleKeyStore: %s sel=0x03 save_bag handle=%llu -> not found\n",
			    procname, args->scalarInput[0]);
			return kAKSErrNotAvailable;
		}
		aks_update_bag_mac(bag);
		memcpy(&copy, &bag->blob, sizeof(copy));
		if (args->scalarInput[0] == 0) {
			gSystemBagPersisted = true;
		}
		IOLockUnlock(gAKSLock);
		IOReturn ret = answer(args, (const uint8_t *)&copy, sizeof(copy));
		cc_clear(sizeof(copy), &copy);
		IOLog("MiniAppleKeyStore: %s sel=0x03 save_bag handle=%llu sc=%u st=%u -> %#x\n",
		    procname, args->scalarInput[0], args->scalarInputCount, args->structureInputSize, (unsigned)ret);
		return ret;
	}

	case kAKSUnloadBag: {
		if (args->scalarInputCount < 1) {
			return kIOReturnBadArgument;
		}
		uint64_t handle = args->scalarInput[0];
		if (handle == 0 || handle >= AKS_MAX_BAGS) {
			return kIOReturnSuccess;
		}
		IOLockLock(gAKSLock);
		cc_clear(sizeof(gBags[handle]), &gBags[handle]);
		IOLockUnlock(gAKSLock);
		return kIOReturnSuccess;
	}

	case kAKSLoadBag: {
		uint8_t inbuf[sizeof(struct aks_bag_blob)];
		size_t inlen = 0;
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		IOReturn ret = readInput(args, inbuf, sizeof(inbuf), &inlen);
		if (ret != kIOReturnSuccess) {
			return ret;
		}
		if (inlen != sizeof(struct aks_bag_blob)) {
			IOLog("MiniAppleKeyStore: load_bag rejected size %zu (expected %zu)\n",
			    inlen, sizeof(struct aks_bag_blob));
			return kAKSErrNotAvailable;
		}
		struct aks_bag_blob blob;
		memcpy(&blob, inbuf, sizeof(blob));
		uint8_t k_dev[32], k_mac[32], kek_d[32];
		if (!aks_verify_bag_blob(&blob, k_dev, k_mac, kek_d)) {
			cc_clear(sizeof(k_dev), k_dev);
			cc_clear(sizeof(k_mac), k_mac);
			cc_clear(sizeof(kek_d), kek_d);
			IOLog("MiniAppleKeyStore: load_bag failed HMAC/header check\n");
			return kAKSErrNotAvailable;
		}
		IOLockLock(gAKSLock);
		uint64_t handle = 0;
		for (uint64_t i = 1; i < AKS_MAX_BAGS; i++) {
			if (!gBags[i].used) {
				handle = i;
				break;
			}
		}
		if (handle == 0) {
			IOLockUnlock(gAKSLock);
			cc_clear(sizeof(k_dev), k_dev);
			cc_clear(sizeof(k_mac), k_mac);
			cc_clear(sizeof(kek_d), kek_d);
			return kIOReturnNoSpace;
		}
		struct aks_bag_state * bag = &gBags[handle];
		memset(bag, 0, sizeof(*bag));
		bag->used = true;
		memcpy(&bag->blob, &blob, sizeof(blob));
		memcpy(bag->k_dev, k_dev, 32);
		memcpy(bag->k_mac, k_mac, 32);
		memcpy(bag->kek_d, kek_d, 32);
		bag->has_passcode = (blob.flags & AKS_BAG_FLAG_PASSCODE) != 0;
		bag->locked = bag->has_passcode;
		bag->been_unlocked = !bag->has_passcode;
		for (uint32_t cls = 6; cls <= 11; cls++) {
			if (bag->has_passcode && aks_class_uses_passcode(cls)) {
				continue;
			}
			uint32_t idx = cls - AKS_CLASS_MIN;
			if ((blob.class_mask & AKS_CLASS_BIT(cls)) &&
			    aks_aes256_kw_unwrap(kek_d, blob.wrapped_ck[idx], 40, bag->class_keys[idx])) {
				bag->runtime_mask |= AKS_CLASS_BIT(cls);
			}
		}
		if (bag->has_passcode) {
			uint32_t delay = aks_backoff_secs_for_failures(bag->blob.failed_attempts);
			if (delay > 0) {
				bag->backoff_until_ns = aks_now_ns() + (uint64_t)delay * NSEC_PER_SEC;
			}
		}
		IOLockUnlock(gAKSLock);
		cc_clear(sizeof(k_dev), k_dev);
		cc_clear(sizeof(k_mac), k_mac);
		cc_clear(sizeof(kek_d), kek_d);
		out[0] = handle;
		args->scalarOutputCount = 1;
		IOLog("MiniAppleKeyStore: %s sel=0x06 load_bag st=%zu -> handle=%llu passcode=%d\n",
		    procname, inlen, handle, bag->has_passcode ? 1 : 0);
		return kIOReturnSuccess;
	}

	case kAKSSetSystem: {
		if (args->scalarInputCount < 1) {
			return kIOReturnBadArgument;
		}
		uint64_t handle = args->scalarInput[0];
		uint8_t pass[AKS_MAX_PASSCODE];
		size_t pass_len = 0;
		if (args->scalarInputCount >= 4 && args->scalarInput[2] != 0 && args->scalarInput[3] > 0) {
			IOReturn ret = aks_copyin_passcode(NULL, 0, args->scalarInput[2], args->scalarInput[3], pass, &pass_len);
			if (ret != kIOReturnSuccess) {
				IOLog("MiniAppleKeyStore: %s sel=0x05 set_system handle=%llu copyin -> %#x\n",
				    procname, handle, (unsigned)ret);
				return ret;
			}
		}
		IOLockLock(gAKSLock);
		struct aks_bag_state * src = aks_find_bag(handle);
		if (src == NULL) {
			IOLockUnlock(gAKSLock);
			cc_clear(sizeof(pass), pass);
			IOLog("MiniAppleKeyStore: %s sel=0x05 set_system handle=%llu -> not found\n", procname, handle);
			return kAKSErrNotAvailable;
		}
		bool old_been_unlocked = gBags[0].been_unlocked;
		if (handle != 0) {
			memcpy(&gBags[0], src, sizeof(gBags[0]));
			gBags[0].used = true;
		}
		gSystemBagPersisted = true;
		bool new_been_unlocked = gBags[0].been_unlocked;
		bool new_has_passcode = gBags[0].has_passcode;
		bool new_locked = gBags[0].locked;
		IOLockUnlock(gAKSLock);
		if (pass_len > 0) {
			aks_verify_against_bag(0, pass, pass_len, true);
			cc_clear(sizeof(pass), pass);
		}
		aks_notify_clients(0, true, !old_been_unlocked && new_been_unlocked);
		IOLog("MiniAppleKeyStore: %s sel=0x05 set_system handle=%llu sc=%u [%#llx %#llx %#llx %#llx] st=%u -> 0 (passcode=%d locked=%d)\n",
		    procname, handle, args->scalarInputCount,
		    args->scalarInputCount > 0 ? args->scalarInput[0] : 0ULL,
		    args->scalarInputCount > 1 ? args->scalarInput[1] : 0ULL,
		    args->scalarInputCount > 2 ? args->scalarInput[2] : 0ULL,
		    args->scalarInputCount > 3 ? args->scalarInput[3] : 0ULL,
		    args->structureInputSize, new_has_passcode ? 1 : 0, new_locked ? 1 : 0);
		return kIOReturnSuccess;
	}

	case kAKSGetSystem: {
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = 0;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;
	}

	case kAKSLockDevice:
	case kAKSLockDeviceNow: {
		IOLockLock(gAKSLock);
		struct aks_bag_state * bag = &gBags[0];
		bool changed = false;
		if (bag->has_passcode) {
			changed = !bag->locked;
			bag->locked = true;
			cc_clear(32, bag->class_keys[6 - AKS_CLASS_MIN]);
			cc_clear(32, bag->class_keys[9 - AKS_CLASS_MIN]);
			cc_clear(32, bag->class_keys[12 - AKS_CLASS_MIN]);
			bag->runtime_mask &= ~(AKS_CLASS_BIT(6) | AKS_CLASS_BIT(9) | AKS_CLASS_BIT(12));
		}
		bool has_passcode = bag->has_passcode;
		bool locked = bag->locked;
		IOLockUnlock(gAKSLock);
		if (changed) {
			aks_notify_clients(0, true, false);
		}
		IOLog("MiniAppleKeyStore: %s sel=%#x lock sc=%u st=%u -> 0 (passcode=%d locked=%d changed=%d)\n",
		    procname, selector, args->scalarInputCount, args->structureInputSize,
		    has_passcode ? 1 : 0, locked ? 1 : 0, changed ? 1 : 0);
		return kIOReturnSuccess;
	}

	case kAKSUnlockDevice:
	case kAKSUnlockBag: {
		uint64_t handle = args->scalarInputCount >= 1 ? args->scalarInput[0] : 0;
		uint8_t pass[AKS_MAX_PASSCODE];
		size_t pass_len = 0;
		IOReturn ret = aks_copyin_passcode(args->structureInput, args->structureInputSize,
		    args->scalarInputCount >= 3 ? args->scalarInput[1] : 0,
		    args->scalarInputCount >= 3 ? args->scalarInput[2] : 0,
		    pass, &pass_len);
		if (ret != kIOReturnSuccess) {
			IOLog("MiniAppleKeyStore: %s sel=%#x unlock handle=%llu copyin -> %#x\n",
			    procname, selector, handle, (unsigned)ret);
			return ret;
		}
		ret = aks_verify_against_bag(handle, pass, pass_len, true);
		cc_clear(sizeof(pass), pass);
		IOLog("MiniAppleKeyStore: %s sel=%#x unlock handle=%llu sc=%u [%#llx %#llx %#llx %#llx %#llx %#llx] st=%u pass_len=%zu -> %#x\n",
		    procname, selector, handle, args->scalarInputCount,
		    args->scalarInputCount > 0 ? args->scalarInput[0] : 0ULL,
		    args->scalarInputCount > 1 ? args->scalarInput[1] : 0ULL,
		    args->scalarInputCount > 2 ? args->scalarInput[2] : 0ULL,
		    args->scalarInputCount > 3 ? args->scalarInput[3] : 0ULL,
		    args->scalarInputCount > 4 ? args->scalarInput[4] : 0ULL,
		    args->scalarInputCount > 5 ? args->scalarInput[5] : 0ULL,
		    args->structureInputSize, pass_len, (unsigned)ret);
		return ret;
	}

	case kAKSChangeSecretOpts: {
		IOLog("MiniAppleKeyStore: %s sel=0x0f change_secret sc=%u out_sc=%u out_st=%u [%#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx] st=%u\n",
		    procname, args->scalarInputCount, args->scalarOutputCount, args->structureOutputSize,
		    args->scalarInputCount > 0 ? args->scalarInput[0] : 0ULL,
		    args->scalarInputCount > 1 ? args->scalarInput[1] : 0ULL,
		    args->scalarInputCount > 2 ? args->scalarInput[2] : 0ULL,
		    args->scalarInputCount > 3 ? args->scalarInput[3] : 0ULL,
		    args->scalarInputCount > 4 ? args->scalarInput[4] : 0ULL,
		    args->scalarInputCount > 5 ? args->scalarInput[5] : 0ULL,
		    args->scalarInputCount > 6 ? args->scalarInput[6] : 0ULL,
		    args->scalarInputCount > 7 ? args->scalarInput[7] : 0ULL,
		    args->scalarInputCount > 8 ? args->scalarInput[8] : 0ULL,
		    args->scalarInputCount > 9 ? args->scalarInput[9] : 0ULL,
		    args->scalarInputCount > 10 ? args->scalarInput[10] : 0ULL,
		    args->structureInputSize);
		if (args->scalarInputCount < 7) {
			return kIOReturnBadArgument;
		}
		uint64_t handle = args->scalarInput[0];
		uint8_t oldp[AKS_MAX_PASSCODE], newp[AKS_MAX_PASSCODE];
		size_t old_len = 0, new_len = 0;
		IOReturn ret = aks_copyin_passcode(NULL, 0, args->scalarInput[3], args->scalarInput[4], oldp, &old_len);
		if (ret == kIOReturnSuccess) {
			ret = aks_copyin_passcode(NULL, 0, args->scalarInput[5], args->scalarInput[6], newp, &new_len);
		}
		if (ret != kIOReturnSuccess) {
			cc_clear(sizeof(oldp), oldp);
			cc_clear(sizeof(newp), newp);
			IOLog("MiniAppleKeyStore: %s sel=0x0f copyin -> %#x\n", procname, (unsigned)ret);
			return ret;
		}
		ret = aks_verify_against_bag(handle, oldp, old_len, true);
		cc_clear(sizeof(oldp), oldp);
		if (ret != kIOReturnSuccess) {
			cc_clear(sizeof(newp), newp);
			IOLog("MiniAppleKeyStore: %s sel=0x0f verify old -> %#x\n", procname, (unsigned)ret);
			return ret;
		}
		uint8_t new_salt[32], k_dev[32], kek_p[32];
		uint32_t iters = AKS_DEFAULT_ITERS;
		read_random(new_salt, sizeof(new_salt));

		IOLockLock(gAKSLock);
		struct aks_bag_state * bag = aks_find_bag(handle);
		if (bag == NULL) {
			IOLockUnlock(gAKSLock);
			cc_clear(sizeof(newp), newp);
			return kAKSErrNotAvailable;
		}
		memcpy(k_dev, bag->k_dev, 32);
		IOLockUnlock(gAKSLock);

		if (new_len > 0) {
			uint8_t p[32];
			aks_pbkdf2_hmac_sha256(newp, new_len, new_salt, sizeof(new_salt), iters, p);
			aks_derive_passcode_kek(k_dev, p, kek_p);
			cc_clear(sizeof(p), p);
		}
		cc_clear(sizeof(newp), newp);
		cc_clear(sizeof(k_dev), k_dev);

		IOLockLock(gAKSLock);
		bag = aks_find_bag(handle);
		if (bag == NULL) {
			IOLockUnlock(gAKSLock);
			cc_clear(sizeof(kek_p), kek_p);
			return kAKSErrNotAvailable;
		}
		if (args->scalarOutputCount >= 1) {
			uint64_t tmp = 0;
			for (uint64_t i = 1; i < AKS_MAX_BAGS; i++) {
				if (!gBags[i].used) {
					tmp = i;
					break;
				}
			}
			if (tmp == 0) {
				IOLockUnlock(gAKSLock);
				cc_clear(sizeof(kek_p), kek_p);
				return kIOReturnNoSpace;
			}
			memcpy(&gBags[tmp], bag, sizeof(gBags[tmp]));
			gBags[tmp].used = true;
			memcpy(gBags[tmp].blob.pass_salt, new_salt, sizeof(new_salt));
			gBags[tmp].blob.pass_iters = iters;
			aks_rekey_bag_locked(&gBags[tmp], kek_p, new_len > 0);
			IOLockUnlock(gAKSLock);
			cc_clear(sizeof(kek_p), kek_p);
			out[0] = tmp;
			args->scalarOutputCount = 1;
			IOLog("MiniAppleKeyStore: %s sel=0x0f -> tmp=%llu passcode=%d\n", procname, tmp, new_len > 0 ? 1 : 0);
			return kIOReturnSuccess;
		}
		memcpy(bag->blob.pass_salt, new_salt, sizeof(new_salt));
		bag->blob.pass_iters = iters;
		aks_rekey_bag_locked(bag, kek_p, new_len > 0);
		IOLockUnlock(gAKSLock);
		cc_clear(sizeof(kek_p), kek_p);
		if (handle == 0) {
			aks_notify_clients(0, true, false);
		}
		IOLog("MiniAppleKeyStore: %s sel=0x0f -> in-place handle=%llu passcode=%d\n",
		    procname, handle, new_len > 0 ? 1 : 0);
		return kIOReturnSuccess;
	}

	case kAKSVerifyPasswordWithOpts: {
		if (args->scalarInputCount < 4) {
			return kIOReturnBadArgument;
		}
		uint64_t handle = args->scalarInput[0];
		uint8_t packed[520];
		size_t packed_len = (size_t)args->scalarInput[3];
		if (args->scalarInput[2] == 0 || packed_len < 12 || packed_len > sizeof(packed)) {
			return kIOReturnBadArgument;
		}
		if (copyin((user_addr_t)args->scalarInput[2], packed, packed_len) != 0) {
			return kIOReturnVMError;
		}
		uint32_t count = 0, len0 = 0;
		memcpy(&count, packed, 4);
		memcpy(&len0, packed + 4, 4);
		if (count < 1 || len0 > AKS_MAX_PASSCODE || 8 + len0 > packed_len) {
			cc_clear(sizeof(packed), packed);
			return kIOReturnBadArgument;
		}
		IOReturn ret = aks_verify_against_bag(handle, packed + 8, len0, false);
		cc_clear(sizeof(packed), packed);
		IOLog("MiniAppleKeyStore: %s sel=0x2a verify handle=%llu sc=%u len0=%u -> %#x\n",
		    procname, handle, args->scalarInputCount, len0, (unsigned)ret);
		return ret;
	}

	case kAKSGetLockState:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		IOLockLock(gAKSLock);
		out[0] = aks_lock_flags(&gBags[0]);
		IOLockUnlock(gAKSLock);
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kAKSGeneration:
		if (args->scalarOutputCount >= 1) {
			out[0] = 0;
			args->scalarOutputCount = 1;
		}
		return kIOReturnSuccess;

	case kAKSGetDeviceState:
	case kAKSGetExtendedState: {
		size_t len;
		IOLockLock(gAKSLock);
		len = deviceState(der, &gBags[0]);
		IOLockUnlock(gAKSLock);
		return answer(args, der, len);
	}

	case kAKSGetConfiguration: {
		size_t len;
		IOLockLock(gAKSLock);
		len = configuration(der, &gBags[0]);
		IOLockUnlock(gAKSLock);
		return answer(args, der, len);
	}

	case kAKSSetConfiguration:
		return kIOReturnSuccess;

	case kAKSGetBagUUID: {
		uint8_t uuid[16];
		IOLockLock(gAKSLock);
		memcpy(uuid, gBags[0].blob.uuid, 16);
		IOLockUnlock(gAKSLock);
		return answer(args, uuid, sizeof(uuid));
	}

	case kAKSNotifyStateSet:
		gAKSNotifyState = true;
		return kIOReturnSuccess;

	case kAKSNotifyStateIsSet:
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		out[0] = gAKSNotifyState;
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;

	case kAKSWrapKey: {
		size_t length = args->structureInputSize;
		if (args->structureInput == NULL || length == 0 || length > 64 || args->scalarInputCount < 2) {
			return kIOReturnBadArgument;
		}
		uint32_t cls = (uint32_t)(args->scalarInput[1] & 0x1f);
		uint8_t wrapped[8 + 64 + 8];
		size_t out_len = 0;

		IOLockLock(gAKSLock);
		struct aks_bag_state * bag = aks_find_bag(args->scalarInput[0]);
		if (bag == NULL) {
			bag = &gBags[0];
		}
		IOReturn avail = aks_check_class_available(bag, cls);
		if (avail != kIOReturnSuccess) {
			IOLockUnlock(gAKSLock);
			return avail;
		}
		if (!gSystemBagPersisted) {
			/* Before keybagd loads/creates systembag.kb, emit legacy HKwr so nothing gets orphaned. */
			memcpy(wrapped, kWrapMarkLegacy, sizeof(kWrapMarkLegacy));
			wrapped[4] = (uint8_t)cls;
			wrapped[5] = wrapped[6] = wrapped[7] = 0;
			memcpy(wrapped + 8, args->structureInput, length);
			wrapMixLegacy(wrapped + 8, length);
			out_len = 8 + length;
		} else {
			uint32_t idx = cls - AKS_CLASS_MIN;
			if (length < 16 || (length & 7) != 0 || !(bag->runtime_mask & AKS_CLASS_BIT(cls))) {
				uint32_t rmask = bag->runtime_mask;
				IOLockUnlock(gAKSLock);
				static bool logged_wrap_unavail;
				if (!logged_wrap_unavail) {
					logged_wrap_unavail = true;
					IOLog("MiniAppleKeyStore: %s wrap_key unavailable cls=%u len=%zu rmask=%#x\n",
					    procname, cls, length, rmask);
				}
				return kAKSErrNotAvailable;
			}
			uint8_t ck[32];
			memcpy(ck, bag->class_keys[idx], 32);
			IOLockUnlock(gAKSLock);

			bool ok = aks_aes256_kw_wrap(ck, (const uint8_t *)args->structureInput, length, wrapped);
			cc_clear(sizeof(ck), ck);
			if (!ok) {
				return kAKSErrNotAvailable;
			}
			out_len = length + 8;
			if (args->scalarOutputCount >= 1) {
				out[0] = cls;
				args->scalarOutputCount = 1;
			}
			IOReturn ret = answer(args, wrapped, out_len);
			if (ret != kIOReturnSuccess) {
				static bool logged_wrap_err;
				if (!logged_wrap_err) {
					logged_wrap_err = true;
					IOLog("MiniAppleKeyStore: %s wrap_key answer failed len=%zu out=%zu buf=%u ret=%#x\n",
					    procname, length, out_len, args->structureOutputSize, (unsigned)ret);
				}
			}
			return ret;
		}
		IOLockUnlock(gAKSLock);
		if (args->scalarOutputCount >= 1) {
			out[0] = cls;
			args->scalarOutputCount = 1;
		}
		return answer(args, wrapped, out_len);
	}

	case kAKSUnwrapKey: {
		const uint8_t * wrapped = (const uint8_t *)args->structureInput;
		size_t length = args->structureInputSize;
		uint8_t key[64];

		if (wrapped == NULL || length <= 8 || length > 8 + 72) {
			return kAKSErrNotAvailable;
		}
		if (memcmp(wrapped, kWrapMarkLegacy, sizeof(kWrapMarkLegacy)) == 0) {
			size_t plain_len = length - 8;
			if (plain_len > sizeof(key)) {
				return kAKSErrNotAvailable;
			}
			uint32_t cls = wrapped[4] & 0x1f;
			if (cls >= AKS_CLASS_MIN && cls <= AKS_CLASS_MAX) {
				IOLockLock(gAKSLock);
				IOReturn avail = aks_check_class_available(&gBags[0], cls);
				IOLockUnlock(gAKSLock);
				if (avail != kIOReturnSuccess) {
					return avail;
				}
			}
			memcpy(key, wrapped + 8, plain_len);
			wrapMixLegacy(key, plain_len);
			IOReturn ret = answer(args, key, plain_len);
			cc_clear(sizeof(key), key);
			return ret;
		}
		if (length >= 24 && length <= 72 && (length & 7) == 0 && args->scalarInputCount >= 2) {
			uint32_t cls = (uint32_t)(args->scalarInput[1] & 0x1f);
			uint8_t ck[32];
			IOLockLock(gAKSLock);
			struct aks_bag_state * bag = aks_find_bag(args->scalarInput[0]);
			if (bag == NULL) {
				bag = &gBags[0];
			}
			IOReturn avail = aks_check_class_available(bag, cls);
			if (avail != kIOReturnSuccess) {
				IOLockUnlock(gAKSLock);
				return avail;
			}
			uint32_t idx = cls - AKS_CLASS_MIN;
			if (!(bag->runtime_mask & AKS_CLASS_BIT(cls))) {
				IOLockUnlock(gAKSLock);
				return kAKSErrNotAvailable;
			}
			memcpy(ck, bag->class_keys[idx], 32);
			IOLockUnlock(gAKSLock);

			bool ok = aks_aes256_kw_unwrap(ck, wrapped, length, key);
			cc_clear(sizeof(ck), ck);
			if (!ok) {
				cc_clear(sizeof(key), key);
				return kAKSErrNotAvailable;
			}
			IOReturn ret = answer(args, key, length - 8);
			cc_clear(sizeof(key), key);
			return ret;
		}
		return kAKSErrNotAvailable;
	}

	default:
		break;
	}

	if (selector < 256 && !(gAKSLogged[selector / 64] & (1ULL << (selector % 64)))) {
		gAKSLogged[selector / 64] |= 1ULL << (selector % 64);
		proc_selfname(procname, sizeof(procname));
		IOLog("MiniAppleKeyStore: %s[%d] selector 0x%x not implemented (scalars %u in, %u out; structure %u in, %u out)\n",
		    procname, proc_selfpid(), selector, args->scalarInputCount, args->scalarOutputCount,
		    args->structureInputSize, args->structureOutputSize);
	}
	return kIOReturnUnsupported;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

void
MiniAppleKeyStoreStart(void)
{
	/* user space looks for it by class, and by the path IOService:/IOResources/AppleKeyStore */
	IOService * resources = IOService::getResourceService();
	AppleKeyStore * store = OSTypeAlloc(AppleKeyStore);

	if (gAKSLock == NULL) {
		gAKSLock = IOLockAlloc();
		if (gAKSLock != NULL) {
			aks_init_no_passcode_bag(&gBags[0]);
		}
	}
	if (resources == NULL || store == NULL || !store->init() || !store->attach(resources)) {
		OSSafeReleaseNULL(store);
		IOLog("MiniAppleKeyStore: cannot create the service\n");
		return;
	}
	if (!store->start(resources)) {
		store->detach(resources);
	}
	store->release();
}
