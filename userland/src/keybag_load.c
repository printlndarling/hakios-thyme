/*
 * keybag_load: restore persisted /private/var/keybags/systembag.kb into
 * AppleKeyStore before launchd starts SpringBoard/keybagd/securityd.
 *
 * Always exits 0 so a missing or incompatible keybag never blocks boot or
 * triggers keybagd --init's forced reboot into recovery.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SYSTEM_BAG_PATH "/private/var/keybags/systembag.kb"

enum {
	kAKSUnloadBag = 0x04,
	kAKSSetSystem = 0x05,
	kAKSLoadBag   = 0x06,
};

int
main(void)
{
	int fd = open(SYSTEM_BAG_PATH, O_RDONLY);
	if (fd < 0) {
		if (errno != ENOENT) {
			fprintf(stderr, "keybag_load: open %s: %s\n", SYSTEM_BAG_PATH, strerror(errno));
		}
		return 0;
	}

	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 65536) {
		fprintf(stderr, "keybag_load: bad size %lld for %s\n",
		    (long long)st.st_size, SYSTEM_BAG_PATH);
		close(fd);
		return 0;
	}

	size_t file_len = (size_t)st.st_size;
	uint8_t *buf = malloc(file_len);
	if (buf == NULL) {
		close(fd);
		return 0;
	}

	size_t got = 0;
	while (got < file_len) {
		ssize_t n = read(fd, buf + got, file_len - got);
		if (n <= 0) {
			fprintf(stderr, "keybag_load: short read (%zu/%zu)\n", got, file_len);
			free(buf);
			close(fd);
			return 0;
		}
		got += (size_t)n;
	}
	close(fd);

	CFDataRef plist_data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, buf, (CFIndex)file_len, kCFAllocatorNull);
	if (plist_data == NULL) {
		free(buf);
		return 0;
	}

	CFErrorRef err = NULL;
	CFPropertyListRef plist = CFPropertyListCreateWithData(kCFAllocatorDefault, plist_data, kCFPropertyListImmutable, NULL, &err);
	CFRelease(plist_data);
	if (plist == NULL || CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
		fprintf(stderr, "keybag_load: %s is not a valid plist dictionary\n", SYSTEM_BAG_PATH);
		if (err != NULL) {
			CFRelease(err);
		}
		if (plist != NULL) {
			CFRelease(plist);
		}
		free(buf);
		return 0;
	}

	CFTypeRef keys_obj = CFDictionaryGetValue((CFDictionaryRef)plist, CFSTR("KeyBagKeys"));
	if (keys_obj == NULL || CFGetTypeID(keys_obj) != CFDataGetTypeID()) {
		fprintf(stderr, "keybag_load: missing KeyBagKeys in %s\n", SYSTEM_BAG_PATH);
		CFRelease(plist);
		free(buf);
		return 0;
	}

	const uint8_t *blob = CFDataGetBytePtr((CFDataRef)keys_obj);
	size_t blob_len = (size_t)CFDataGetLength((CFDataRef)keys_obj);

	io_service_t svc = IOServiceGetMatchingService(0, IOServiceMatching("AppleKeyStore"));
	if (svc == IO_OBJECT_NULL) {
		fprintf(stderr, "keybag_load: AppleKeyStore service not found\n");
		CFRelease(plist);
		free(buf);
		return 0;
	}

	io_connect_t conn = IO_OBJECT_NULL;
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
	IOObjectRelease(svc);
	if (kr != KERN_SUCCESS || conn == IO_OBJECT_NULL) {
		fprintf(stderr, "keybag_load: IOServiceOpen failed: 0x%x\n", (unsigned)kr);
		CFRelease(plist);
		free(buf);
		return 0;
	}

	uint64_t handle = 0;
	uint32_t out_cnt = 1;
	kr = IOConnectCallMethod(conn, kAKSLoadBag, NULL, 0, blob, blob_len, &handle, &out_cnt, NULL, NULL);
	if (kr != KERN_SUCCESS || out_cnt < 1) {
		fprintf(stderr, "keybag_load: load_bag(%zu B) failed: 0x%x\n", blob_len, (unsigned)kr);
		IOServiceClose(conn);
		CFRelease(plist);
		free(buf);
		return 0;
	}

	kr = IOConnectCallScalarMethod(conn, kAKSSetSystem, &handle, 1, NULL, NULL);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "keybag_load: set_system(handle=%llu) failed: 0x%x\n",
		    (unsigned long long)handle, (unsigned)kr);
	} else {
		fprintf(stderr, "keybag_load: loaded %s (%zu B) -> handle=%llu\n",
		    SYSTEM_BAG_PATH, blob_len, (unsigned long long)handle);
	}

	(void)IOConnectCallScalarMethod(conn, kAKSUnloadBag, &handle, 1, NULL, NULL);
	IOServiceClose(conn);
	CFRelease(plist);
	free(buf);
	return 0;
}
