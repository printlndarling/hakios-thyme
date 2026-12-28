/* Volatile Lockdown approval for the explicitly enabled USB development profile. */
#include "lockdown-pairing.h"

#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uuid/uuid.h>
#include <openssl/x509.h>

#define APPROVAL_PATH "/private/var/tmp/hakios-lockdown-approval.plist"
#define AUTOPAIR_PATH "/private/var/tmp/hakios-lockdown-autopair"
#define CERTIFICATE_MAX 8192
enum { PAIR_HOST_ID, PAIR_BUID, PAIR_ROOT, PAIR_HOST, PAIR_DEVICE, PAIR_PARTS };

static bool
auto_pair_enabled(void)
{
	const char *env = getenv("HAKIOS_LOCKDOWN_AUTO_PAIR");
	return (env && strcmp(env, "1") == 0) || access(AUTOPAIR_PATH, F_OK) == 0;
}

static CFDictionaryRef
read_approval(void)
{
	int fd = open(APPROVAL_PATH, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		return NULL;
	}
	struct stat st;
	struct statfs fs;
	uint8_t bytes[4096];
	size_t length = 0;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
	    (st.st_mode & 077) == 0 && st.st_size > 0 && st.st_size <= (off_t)sizeof(bytes) &&
	    fstatfs(fd, &fs) == 0 && (strcmp(fs.f_fstypename, "ramfs") == 0 || strcmp(fs.f_fstypename, "hfs") == 0)) {
		while (length < (size_t)st.st_size) {
			ssize_t n = read(fd, bytes + length, (size_t)st.st_size - length);
			if (n < 0 && errno == EINTR) {
				continue;
			}
			if (n <= 0) {
				length = 0;
				break;
			}
			length += (size_t)n;
		}
	}
	close(fd);
	if (!length) {
		return NULL;
	}
	CFDataRef contents = CFDataCreate(kCFAllocatorDefault, bytes, (CFIndex)length);
	if (!contents) {
		return NULL;
	}
	CFPropertyListRef list = CFPropertyListCreateWithData(kCFAllocatorDefault, contents,
	    kCFPropertyListImmutable, NULL, NULL);
	CFRelease(contents);
	if (list && CFGetTypeID(list) != CFDictionaryGetTypeID()) {
		CFRelease(list);
		return NULL;
	}
	return list;
}

static bool
uuid_matches(CFTypeRef proposed, CFTypeRef approved)
{
	char text[37], pin[37];
	uuid_t requested_uuid, approved_uuid;
	return proposed && CFGetTypeID(proposed) == CFStringGetTypeID() &&
	    CFStringGetLength(proposed) == 36 && approved && CFGetTypeID(approved) == CFStringGetTypeID() &&
	    CFStringGetLength(approved) == 36 &&
	    CFStringGetCString(proposed, text, sizeof(text), kCFStringEncodingASCII) &&
	    CFStringGetCString(approved, pin, sizeof(pin), kCFStringEncodingASCII) &&
	    uuid_parse(text, requested_uuid) == 0 && uuid_parse(pin, approved_uuid) == 0 &&
	    uuid_compare(requested_uuid, approved_uuid) == 0 && !uuid_is_null(requested_uuid);
}

static SecCertificateRef
parse_certificate(CFTypeRef value)
{
	if (!value || CFGetTypeID(value) != CFDataGetTypeID()) {
		return NULL;
	}
	CFIndex length = CFDataGetLength(value);
	if (length <= 0 || length > CERTIFICATE_MAX) {
		return NULL;
	}
	const uint8_t *bytes = CFDataGetBytePtr(value);
	if (bytes[0] == 0x30) {
		return SecCertificateCreateWithData(kCFAllocatorDefault, value);
	}
	const char begin[] = "-----BEGIN CERTIFICATE-----";
	const char end[] = "-----END CERTIFICATE-----";
	const size_t prefix = sizeof(begin) - 1;
	if ((size_t)length <= prefix || memcmp(bytes, begin, prefix) != 0 ||
	    (bytes[prefix] != '\r' && bytes[prefix] != '\n') || memchr(bytes, '\0', (size_t)length)) {
		return NULL;
	}
	char pem[CERTIFICATE_MAX + 1];
	memcpy(pem, bytes, (size_t)length);
	pem[length] = '\0';
	char *footer = strstr(pem + prefix, end);
	if (!footer) {
		return NULL;
	}
	const char *tail = footer + sizeof(end) - 1;
	if (tail[strspn(tail, " \r\n\t")] != '\0') {
		return NULL;
	}
	*footer = '\0';
	uint8_t der[CERTIFICATE_MAX * 3 / 4];
	int decoded = b64_pton(pem + prefix, der, sizeof(der));
	if (decoded <= 0) {
		return NULL;
	}
	CFDataRef data = CFDataCreate(kCFAllocatorDefault, der, decoded);
	SecCertificateRef certificate = data ? SecCertificateCreateWithData(kCFAllocatorDefault, data) : NULL;
	if (data) {
		CFRelease(data);
	}
	return certificate;
}

static bool
pin_matches(CFDataRef der, CFTypeRef approved)
{
	if (!der || !approved || CFGetTypeID(approved) != CFDataGetTypeID() ||
	    CFDataGetLength(approved) != CC_SHA256_DIGEST_LENGTH) {
		return false;
	}
	uint8_t digest[CC_SHA256_DIGEST_LENGTH];
	return CC_SHA256(CFDataGetBytePtr(der), (CC_LONG)CFDataGetLength(der), digest) &&
	    memcmp(digest, CFDataGetBytePtr(approved), sizeof(digest)) == 0;
}

static bool
matches_device_key(SecCertificateRef certificate, SecKeyRef key)
{
	SecKeyRef proposed = SecCertificateCopyKey(certificate);
	SecKeyRef actual = SecKeyCopyPublicKey(key);
	CFDataRef a = proposed ? SecKeyCopyExternalRepresentation(proposed, NULL) : NULL;
	CFDataRef b = actual ? SecKeyCopyExternalRepresentation(actual, NULL) : NULL;
	bool matches = a && b && CFEqual(a, b);
	if (a) CFRelease(a);
	if (b) CFRelease(b);
	if (proposed) CFRelease(proposed);
	if (actual) CFRelease(actual);
	return matches;
}

static bool
verify_x509_signature(CFDataRef leaf_der, CFDataRef root_der)
{
	if (!leaf_der || !root_der) {
		return false;
	}
	const unsigned char *lp = CFDataGetBytePtr(leaf_der);
	const unsigned char *rp = CFDataGetBytePtr(root_der);
	X509 *leaf = d2i_X509(NULL, &lp, CFDataGetLength(leaf_der));
	X509 *root = d2i_X509(NULL, &rp, CFDataGetLength(root_der));
	EVP_PKEY *root_key = root ? X509_get0_pubkey(root) : NULL;
	bool ok = leaf && root && root_key &&
	    X509_verify(root, root_key) == 1 &&
	    X509_verify(leaf, root_key) == 1;
	X509_free(leaf);
	X509_free(root);
	return ok;
}

static bool
chain_valid(SecCertificateRef leaf, SecCertificateRef root, CFDataRef leaf_der, CFDataRef root_der, bool allow_empty_subject)
{
	const void *anchors[] = { root };
	CFArrayRef pin = CFArrayCreate(kCFAllocatorDefault, anchors, 1, &kCFTypeArrayCallBacks);
	SecPolicyRef policy = SecPolicyCreateBasicX509();
	SecTrustRef trust = NULL;
	CFErrorRef failure = NULL;
	bool verified = pin && policy &&
	    SecTrustCreateWithCertificates(leaf, policy, &trust) == errSecSuccess &&
	    SecTrustSetAnchorCertificates(trust, pin) == errSecSuccess &&
	    SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess &&
	    SecTrustSetNetworkFetchAllowed(trust, false) == errSecSuccess &&
	    SecTrustEvaluateWithError(trust, &failure);
	/* libimobiledevice generates empty-Subject certs rejected by SecTrust on iOS 16.5. */
	if (!verified && allow_empty_subject && failure &&
	    CFErrorGetCode(failure) == errSecInvalidSubjectName) {
		verified = verify_x509_signature(leaf_der, root_der);
	}
	if (!verified && failure) {
		fprintf(stderr, "Lockdown certificate validation failed (%ld)\n", (long)CFErrorGetCode(failure));
	}
	if (failure) CFRelease(failure);
	if (trust) CFRelease(trust);
	if (policy) CFRelease(policy);
	if (pin) CFRelease(pin);
	return verified;
}

void
lockdown_pair_clear(struct lockdown_pairing *state)
{
	if (state->accepted) {
		CFRelease(state->accepted);
		state->accepted = NULL;
	}
}

bool
lockdown_pair_authorized(struct lockdown_pairing *state, CFDictionaryRef request, struct lockdown_certificates *certs)
{
	if (!state->accepted) {
		return false;
	}
	CFDictionaryRef approved = read_approval();
	CFArrayRef record = state->accepted;
	CFTypeRef host_id = CFArrayGetValueAtIndex(record, PAIR_HOST_ID);
	CFTypeRef buid = CFArrayGetValueAtIndex(record, PAIR_BUID);
	CFDataRef root = CFArrayGetValueAtIndex(record, PAIR_ROOT);
	CFDataRef host = CFArrayGetValueAtIndex(record, PAIR_HOST);
	bool root_client = false;
	bool permitted = false;
	if (approved) {
		CFTypeRef role = CFDictionaryGetValue(approved, CFSTR("TLSClientCertificate"));
		root_client = role && CFEqual(role, CFSTR("RootCertificate"));
		permitted = (!role || root_client || CFEqual(role, CFSTR("HostCertificate"))) &&
		    uuid_matches(host_id, CFDictionaryGetValue(approved, CFSTR("HostID"))) &&
		    uuid_matches(buid, CFDictionaryGetValue(approved, CFSTR("SystemBUID"))) &&
		    pin_matches(root, CFDictionaryGetValue(approved, CFSTR("RootCertificateSHA256"))) &&
		    pin_matches(host, CFDictionaryGetValue(approved, CFSTR("HostCertificateSHA256")));
		CFRelease(approved);
	} else if (auto_pair_enabled()) {
		/* Stock libimobiledevice/i4Tools clients authenticate TLS with RootCertificate. */
		root_client = true;
		permitted = true;
	}
	if (!permitted) {
		lockdown_pair_clear(state);
		return false;
	}
	if (request && (!uuid_matches(CFDictionaryGetValue(request, CFSTR("HostID")), host_id) ||
	    !uuid_matches(CFDictionaryGetValue(request, CFSTR("SystemBUID")), buid))) {
		return false;
	}
	if (certs) {
		*certs = (struct lockdown_certificates){
			.root = root, .client = root_client ? root : host,
			.device = CFArrayGetValueAtIndex(record, PAIR_DEVICE), .root_client = root_client,
		};
	}
	return true;
}

static bool
valid_uuid_string(CFTypeRef value)
{
	char text[37];
	uuid_t parsed;
	return value && CFGetTypeID(value) == CFStringGetTypeID() &&
	    CFStringGetLength(value) == 36 &&
	    CFStringGetCString(value, text, sizeof(text), kCFStringEncodingASCII) &&
	    uuid_parse(text, parsed) == 0 && !uuid_is_null(parsed);
}

CFStringRef
lockdown_pair_request(struct lockdown_pairing *state, CFDictionaryRef request, SecKeyRef key, bool validate)
{
	CFDictionaryRef approved = read_approval();
	bool autopair = !approved && auto_pair_enabled();
	if (!approved && !autopair) {
		lockdown_pair_clear(state);
		return validate ? CFSTR("InvalidHostID") : CFSTR("InvalidRequest");
	}
	CFTypeRef record = CFDictionaryGetValue(request, CFSTR("PairRecord"));
	CFStringRef error = validate ? CFSTR("InvalidHostID") : CFSTR("InvalidPairRecord");
	if (!key || !record || CFGetTypeID(record) != CFDictionaryGetTypeID()) {
		if (approved) CFRelease(approved);
		return error;
	}
	CFTypeRef host_id = CFDictionaryGetValue(record, CFSTR("HostID"));
	CFTypeRef buid = CFDictionaryGetValue(record, CFSTR("SystemBUID"));
	bool ids_ok = approved ?
	    (uuid_matches(host_id, CFDictionaryGetValue(approved, CFSTR("HostID"))) &&
	     uuid_matches(buid, CFDictionaryGetValue(approved, CFSTR("SystemBUID")))) :
	    (valid_uuid_string(host_id) && valid_uuid_string(buid));
	if (!ids_ok) {
		if (approved) CFRelease(approved);
		return CFSTR("InvalidHostID");
	}
	SecCertificateRef root = parse_certificate(CFDictionaryGetValue(record, CFSTR("RootCertificate")));
	SecCertificateRef host = parse_certificate(CFDictionaryGetValue(record, CFSTR("HostCertificate")));
	SecCertificateRef device = parse_certificate(CFDictionaryGetValue(record, CFSTR("DeviceCertificate")));
	CFDataRef root_der = root ? SecCertificateCopyData(root) : NULL;
	CFDataRef host_der = host ? SecCertificateCopyData(host) : NULL;
	CFDataRef device_der = device ? SecCertificateCopyData(device) : NULL;
	bool certs_ok = approved ?
	    (pin_matches(root_der, CFDictionaryGetValue(approved, CFSTR("RootCertificateSHA256"))) &&
	     pin_matches(host_der, CFDictionaryGetValue(approved, CFSTR("HostCertificateSHA256")))) :
	    (root_der != NULL && host_der != NULL);
	if (certs_ok && device_der && !CFEqual(host_der, root_der) && !CFEqual(device_der, root_der) &&
	    !CFEqual(device_der, host_der) && matches_device_key(device, key)) {
		const void *parts[] = { host_id, buid, root_der, host_der, device_der };
		CFArrayRef normalized = CFArrayCreate(kCFAllocatorDefault, parts, PAIR_PARTS, &kCFTypeArrayCallBacks);
		if (normalized && (!validate || (state->accepted && CFEqual(state->accepted, normalized))) &&
		    chain_valid(host, root, host_der, root_der, autopair) &&
		    chain_valid(device, root, device_der, root_der, autopair)) {
			if (!validate) {
				lockdown_pair_clear(state);
				state->accepted = CFRetain(normalized);
			}
			error = NULL;
		}
		if (normalized) CFRelease(normalized);
	}
	if (device_der) CFRelease(device_der);
	if (host_der) CFRelease(host_der);
	if (root_der) CFRelease(root_der);
	if (device) CFRelease(device);
	if (host) CFRelease(host);
	if (root) CFRelease(root);
	if (approved) CFRelease(approved);
	return error;
}
