/*
 * Bridge kern.hakios.thermal_pressure (0..4) to Darwin's
 * com.apple.system.thermalpressurelevel notify state (0, 10, 20, 30, 40).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <notify.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define THERMAL_NOTIFY_NAME       "com.apple.system.thermalpressurelevel"
#define HID_PAGE_APPLE_VENDOR     0xff00
#define HID_USAGE_TEMP_SENSOR     0x0005
#define HID_EVENT_TYPE_TEMP       15
#define HID_FIELD_TEMP_LEVEL      ((15u << 16) | 0u)

typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystemClient *IOHIDEventSystemClientRef;
typedef struct __IOHIDServiceClient *IOHIDServiceClientRef;

extern IOHIDEventSystemClientRef IOHIDEventSystemClientCreate(CFAllocatorRef allocator);
extern void IOHIDEventSystemClientSetMatching(IOHIDEventSystemClientRef client, CFDictionaryRef match);
extern CFArrayRef IOHIDEventSystemClientCopyServices(IOHIDEventSystemClientRef client);
extern CFTypeRef IOHIDServiceClientCopyProperty(IOHIDServiceClientRef service, CFStringRef key);
extern IOHIDEventRef IOHIDServiceClientCopyEvent(IOHIDServiceClientRef service, uint32_t type,
    IOHIDEventRef matching, uint32_t options);
extern double IOHIDEventGetFloatValue(IOHIDEventRef event, uint32_t field);

static int
check_hid_thermal(void)
{
	IOHIDEventSystemClientRef client = IOHIDEventSystemClientCreate(kCFAllocatorDefault);
	if (client == NULL) {
		printf("hid=none\n");
		return 1;
	}
	int page = HID_PAGE_APPLE_VENDOR, usage = HID_USAGE_TEMP_SENSOR;
	CFNumberRef page_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page);
	CFNumberRef usage_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &usage);
	CFMutableDictionaryRef match = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFDictionarySetValue(match, CFSTR("PrimaryUsagePage"), page_num);
	CFDictionarySetValue(match, CFSTR("PrimaryUsage"), usage_num);
	IOHIDEventSystemClientSetMatching(client, match);
	CFArrayRef services = IOHIDEventSystemClientCopyServices(client);
	CFRelease(match);
	CFRelease(page_num);
	CFRelease(usage_num);

	CFIndex count = services != NULL ? CFArrayGetCount(services) : 0;
	if (count == 0) {
		printf("hid=none\n");
		if (services != NULL) {
			CFRelease(services);
		}
		CFRelease(client);
		return 0;
	}
	for (CFIndex i = 0; i < count; i++) {
		IOHIDServiceClientRef svc = (IOHIDServiceClientRef)CFArrayGetValueAtIndex(services, i);
		CFTypeRef prod = IOHIDServiceClientCopyProperty(svc, CFSTR("Product"));
		char name[96] = "unknown";
		if (prod != NULL && CFGetTypeID(prod) == CFStringGetTypeID()) {
			CFStringGetCString((CFStringRef)prod, name, sizeof(name), kCFStringEncodingUTF8);
		}
		if (prod != NULL) {
			CFRelease(prod);
		}
		IOHIDEventRef ev = IOHIDServiceClientCopyEvent(svc, HID_EVENT_TYPE_TEMP, NULL, 0);
		if (ev != NULL) {
			double temp_c = IOHIDEventGetFloatValue(ev, HID_FIELD_TEMP_LEVEL);
			printf("hid[%s]=%.1fC\n", name, temp_c);
			CFRelease(ev);
		} else {
			printf("hid[%s]=none\n", name);
		}
	}
	CFRelease(services);
	CFRelease(client);
	return 0;
}

static uint64_t
map_pressure(int level)
{
	switch (level) {
	case 0:  return 0;
	case 1:  return 10;
	case 2:  return 20;
	case 3:  return 30;
	default: return level > 0 ? 40 : 0;
	}
}

static int
read_kernel_pressure(int *out)
{
	int val = 0;
	size_t sz = sizeof(val);

	if (sysctlbyname("kern.hakios.thermal_pressure", &val, &sz, NULL, 0) != 0) {
		return -1;
	}
	*out = val;
	return 0;
}

int
main(int argc, char **argv)
{
	int token = 0;

	if (argc > 1 && strcmp(argv[1], "--check-hid") == 0) {
		return check_hid_thermal();
	}
	if (argc > 1 && strcmp(argv[1], "--check") == 0) {
		int klevel = -1;
		uint64_t dlevel = 0;

		(void)read_kernel_pressure(&klevel);
		if (notify_register_check(THERMAL_NOTIFY_NAME, &token) == NOTIFY_STATUS_OK) {
			(void)notify_get_state(token, &dlevel);
			notify_cancel(token);
		}
		printf("kernel=%d darwin=%llu\n", klevel, (unsigned long long)dlevel);
		return 0;
	}

	if (notify_register_check(THERMAL_NOTIFY_NAME, &token) != NOTIFY_STATUS_OK) {
		fputs("thermald: notify_register_check failed\n", stderr);
		return 1;
	}

	uint64_t last_level = UINT64_MAX;
	for (;;) {
		int klevel = 0;
		if (read_kernel_pressure(&klevel) == 0) {
			uint64_t dlevel = map_pressure(klevel);
			if (dlevel != last_level) {
				if (notify_set_state(token, dlevel) == NOTIFY_STATUS_OK) {
					(void)notify_post(THERMAL_NOTIFY_NAME);
					last_level = dlevel;
				}
			}
		}
		sleep(2);
	}
}
