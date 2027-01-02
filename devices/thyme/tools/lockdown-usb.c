/* Lockdown development endpoint on the private thyme USB profile. */
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include "hakios.thyme_usbmux.h"
#include "hdb_network.h"
#include "lockdown-tls.h"
#include "afc-ram.h"
#include "installation-inventory.h"
#include "screenshot-link.h"
#include "syslog-kmsg.h"

static SecKeyRef
create_device_key(void)
{
	const int bits = 2048;
	CFNumberRef size = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &bits);
	if (!size) {
		return NULL;
	}
	const void *keys[] = { kSecAttrKeyType, kSecAttrKeySizeInBits, kSecAttrIsPermanent };
	const void *values[] = { kSecAttrKeyTypeRSA, size, kCFBooleanFalse };
	CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 3,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFRelease(size);
	if (!attrs) {
		return NULL;
	}
	SecKeyRef key = SecKeyCreateRandomKey(attrs, NULL);
	CFRelease(attrs);
	return key;
}

static CFDataRef
export_public_key(SecKeyRef key)
{
	SecKeyRef public = key ? SecKeyCopyPublicKey(key) : NULL;
	if (!public) {
		return NULL;
	}
	CFDataRef der = SecKeyCopyExternalRepresentation(public, NULL);
	CFRelease(public);
	if (!der) {
		return NULL;
	}
	char encoded[512];
	int length = b64_ntop(CFDataGetBytePtr(der), (size_t)CFDataGetLength(der), encoded, sizeof(encoded));
	CFRelease(der);
	if (length <= 0) {
		return NULL;
	}
	CFMutableDataRef pem = CFDataCreateMutable(kCFAllocatorDefault, 0);
	if (!pem) {
		return NULL;
	}
	const UInt8 begin[] = "-----BEGIN RSA PUBLIC KEY-----\n";
	const UInt8 end[] = "-----END RSA PUBLIC KEY-----\n";
	CFDataAppendBytes(pem, begin, sizeof(begin) - 1);
	for (int at = 0; at < length; at += 64) {
		int count = length - at < 64 ? length - at : 64;
		CFDataAppendBytes(pem, (const UInt8 *)encoded + at, count);
		CFDataAppendBytes(pem, (const UInt8 *)"\n", 1);
	}
	CFDataAppendBytes(pem, end, sizeof(end) - 1);
	return pem;
}

/* Compatibility fields describe the live system image. The HakiOS and
 * Xiaomi identity is provided independently of Apple's image metadata. */
static void
read_system_version(CFMutableDictionaryRef info)
{
	FILE *file = fopen("/System/Library/CoreServices/SystemVersion.plist", "rb");
	if (!file) return;
	uint8_t buffer[4096];
	size_t length = fread(buffer, 1, sizeof(buffer), file);
	bool complete = length > 0 && feof(file) && !ferror(file);
	fclose(file);
	if (!complete) return;
	CFDataRef data = CFDataCreate(kCFAllocatorDefault, buffer, (CFIndex)length);
	if (!data) return;
	CFPropertyListRef plist = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL);
	CFRelease(data);
	if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
		CFTypeRef version = CFDictionaryGetValue(plist, CFSTR("ProductVersion"));
		CFTypeRef build = CFDictionaryGetValue(plist, CFSTR("ProductBuildVersion"));
		if (version && CFGetTypeID(version) == CFStringGetTypeID() && CFStringGetLength(version) > 0) {
			CFDictionarySetValue(info, CFSTR("ProductVersion"), version);
		}
		if (build && CFGetTypeID(build) == CFStringGetTypeID() && CFStringGetLength(build) > 0) {
			CFDictionarySetValue(info, CFSTR("BuildVersion"), build);
		}
	}
	if (plist) CFRelease(plist);
}

static void
dict_set_int64(CFMutableDictionaryRef dict, CFStringRef key, int64_t val)
{
	CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &val);
	if (num) {
		CFDictionarySetValue(dict, key, num);
		CFRelease(num);
	}
}

static CFDictionaryRef
identity(void)
{
	CFMutableDictionaryRef info = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!info) return NULL;
	CFDictionarySetValue(info, CFSTR("DeviceName"), CFSTR("Xiaomi Mi 10S"));
	CFDictionarySetValue(info, CFSTR("HardwareModel"), CFSTR("thyme"));
	CFDictionarySetValue(info, CFSTR("HardwarePlatform"), CFSTR("SM8250-AC"));
	CFDictionarySetValue(info, CFSTR("ProductName"), CFSTR("HakiOS"));
	CFDictionarySetValue(info, CFSTR("ProductType"), CFSTR("iPhone10,3"));
	CFDictionarySetValue(info, CFSTR("DeviceClass"), CFSTR("iPhone"));
	CFDictionarySetValue(info, CFSTR("UniqueDeviceID"), CFSTR("0000801500112233445566778899aabbccddeeff"));
	CFDictionarySetValue(info, CFSTR("SerialNumber"), CFSTR("F2LTHYME10S0"));
	CFDictionarySetValue(info, CFSTR("ActivationState"), CFSTR("Activated"));
	CFDictionarySetValue(info, CFSTR("ActivationStateAcknowledged"), kCFBooleanTrue);
	CFDictionarySetValue(info, CFSTR("CPUArchitecture"), CFSTR("arm64"));
	dict_set_int64(info, CFSTR("ChipID"), 0x8015);
	dict_set_int64(info, CFSTR("BoardId"), 6);
	CFDictionarySetValue(info, CFSTR("DeviceColor"), CFSTR("1"));
	CFDictionarySetValue(info, CFSTR("DeviceEnclosureColor"), CFSTR("1"));
	CFDictionarySetValue(info, CFSTR("DeviceCoverGlassColor"), CFSTR("1"));
	CFDictionarySetValue(info, CFSTR("DeviceHousingColor"), CFSTR("1"));
	CFDictionarySetValue(info, CFSTR("DeviceBackingColor"), CFSTR("1"));
	CFDictionarySetValue(info, CFSTR("EnclosureColor"), CFSTR("1"));
	CFDictionarySetValue(info, CFSTR("ModelNumber"), CFSTR("MQAC2"));
	CFDictionarySetValue(info, CFSTR("RegulatoryModelNumber"), CFSTR("A1865"));
	CFDictionarySetValue(info, CFSTR("RegionInfo"), CFSTR("CH/A"));
	CFDictionarySetValue(info, CFSTR("ProtocolVersion"), CFSTR("2"));
	CFDictionarySetValue(info, CFSTR("ActiveWirelessTechnology"), CFSTR("LTE"));
	CFDictionarySetValue(info, CFSTR("BasebandVersion"), CFSTR("1.00.00"));
	CFDictionarySetValue(info, CFSTR("InternationalMobileEquipmentIdentity"), CFSTR("350000000000000"));
	dict_set_int64(info, CFSTR("UniqueChipID"), 0x0011223344556677LL);
	CFDictionarySetValue(info, CFSTR("HostAttached"), kCFBooleanTrue);
	CFDictionarySetValue(info, CFSTR("BrickState"), kCFBooleanFalse);
	CFDictionarySetValue(info, CFSTR("PasswordProtected"), kCFBooleanFalse);
	CFDictionarySetValue(info, CFSTR("ProductionSOC"), kCFBooleanTrue);
	CFDictionarySetValue(info, CFSTR("TimeZone"), CFSTR("Asia/Shanghai"));
	dict_set_int64(info, CFSTR("TimeZoneOffsetFromUTC"), 28800);
	CFDictionarySetValue(info, CFSTR("WiFiAddress"), CFSTR("02:54:48:59:4d:45"));
	CFDictionarySetValue(info, CFSTR("BluetoothAddress"), CFSTR("02:54:48:59:4d:46"));
	read_system_version(info);
	return info;
}

static int32_t
sysctl_int32(const char *name, int32_t fallback)
{
	int32_t value = 0;
	size_t size = sizeof(value);
	if (sysctlbyname(name, &value, &size, NULL, 0) == 0 && size == sizeof(value)) {
		return value;
	}
	return fallback;
}

struct battery_stats {
	int32_t soc, voltage_mv, current_ma, temp_c;
	int32_t cycles, full_mah, design_mah, raw_current_mah;
	bool is_charging, external_connected, fully_charged;
};

static struct battery_stats
read_battery_stats(void)
{
	int32_t soc = sysctl_int32("kern.hakios.battery_soc", 85);
	if (soc < 0) soc = 0;
	if (soc > 100) soc = 100;
	int32_t charger_present = sysctl_int32("kern.hakios.battery_charger_present", 1);
	int32_t charging = sysctl_int32("kern.hakios.battery_charging", 0);
	int32_t full_uah = sysctl_int32("kern.hakios.battery_full_uah", 0);
	int32_t design_uah = sysctl_int32("kern.hakios.battery_design_uah", 0);
	int32_t design_mah = design_uah > 0 ? design_uah / 1000 : 4780;
	int32_t full_mah = full_uah > 0 ? full_uah / 1000 : design_mah;
	bool is_charging = (charging != 0) || (charger_present != 0 && soc < 100);
	return (struct battery_stats){
		.soc = soc,
		.voltage_mv = sysctl_int32("kern.hakios.battery_voltage_mv", 3950),
		.current_ma = sysctl_int32("kern.hakios.battery_current_ma", 0),
		.temp_c = sysctl_int32("kern.hakios.battery_temperature_c", 30),
		.cycles = sysctl_int32("kern.hakios.battery_cycles", 0),
		.full_mah = full_mah,
		.design_mah = design_mah,
		.raw_current_mah = (full_mah * soc) / 100,
		.is_charging = is_charging,
		.external_connected = (charger_present != 0) || is_charging,
		.fully_charged = soc >= 100,
	};
}

static CFDictionaryRef
battery_domain(void)
{
	CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!dict) return NULL;
	struct battery_stats b = read_battery_stats();
	dict_set_int64(dict, CFSTR("BatteryCurrentCapacity"), b.soc);
	CFDictionarySetValue(dict, CFSTR("BatteryIsCharging"), b.is_charging ? kCFBooleanTrue : kCFBooleanFalse);
	CFDictionarySetValue(dict, CFSTR("ExternalConnected"), b.external_connected ? kCFBooleanTrue : kCFBooleanFalse);
	CFDictionarySetValue(dict, CFSTR("ExternalChargeCapable"), b.external_connected ? kCFBooleanTrue : kCFBooleanFalse);
	CFDictionarySetValue(dict, CFSTR("FullyCharged"), b.fully_charged ? kCFBooleanTrue : kCFBooleanFalse);
	CFDictionarySetValue(dict, CFSTR("GasGaugeCapability"), kCFBooleanTrue);
	return dict;
}

static CFDictionaryRef
false_flags_domain(const CFStringRef *keys, size_t count)
{
	CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!dict) return NULL;
	for (size_t i = 0; i < count; i++) {
		CFDictionarySetValue(dict, keys[i], kCFBooleanFalse);
	}
	return dict;
}

static CFDictionaryRef
international_domain(void)
{
	CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!dict) return NULL;
	CFDictionarySetValue(dict, CFSTR("Locale"), CFSTR("zh_CN"));
	CFDictionarySetValue(dict, CFSTR("Language"), CFSTR("zh-Hans-CN"));
	return dict;
}

static CFDictionaryRef
disk_usage_domain(void)
{
	CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!dict) return NULL;
	int64_t total_data = 1610612736LL, avail_data = 1073741824LL;
	struct statvfs st;
	if (statvfs("/private/var", &st) == 0 && st.f_frsize > 0) {
		total_data = (int64_t)st.f_blocks * (int64_t)st.f_frsize;
		avail_data = (int64_t)st.f_bavail * (int64_t)st.f_frsize;
	}
	int64_t total_sys = 5368709120LL;
	dict_set_int64(dict, CFSTR("TotalDiskCapacity"), total_sys + total_data);
	dict_set_int64(dict, CFSTR("TotalSystemCapacity"), total_sys);
	dict_set_int64(dict, CFSTR("TotalSystemAvailable"), 0);
	dict_set_int64(dict, CFSTR("TotalDataCapacity"), total_data);
	dict_set_int64(dict, CFSTR("TotalDataAvailable"), avail_data);
	dict_set_int64(dict, CFSTR("AmountDataAvailable"), avail_data);
	dict_set_int64(dict, CFSTR("AmountDataReserved"), 0);
	return dict;
}

static CFDictionaryRef
itunes_domain(void)
{
	CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!dict) return NULL;
	CFDictionarySetValue(dict, CFSTR("MinITunesVersion"), CFSTR("12.0"));
	dict_set_int64(dict, CFSTR("FamilyID"), 10001);
	return dict;
}

static void
cf_str_or_dash(CFTypeRef value, char *buf, size_t size)
{
	strlcpy(buf, "-", size);
	if (value && CFGetTypeID(value) == CFStringGetTypeID()) {
		CFStringGetCString(value, buf, (CFIndex)size, kCFStringEncodingUTF8);
	}
}

static void
log_cf_miss(const char *kind, CFTypeRef a, CFTypeRef b)
{
	static int count;
	if (count >= 64) return;
	count++;
	char sa[96], sb[96];
	cf_str_or_dash(a, sa, sizeof(sa));
	cf_str_or_dash(b, sb, sizeof(sb));
	fprintf(stderr, "lockdown-usb: unhandled %s (%s, %s)\n", kind, sa, sb);
}

static void
log_dispatch_trace(CFDictionaryRef request, CFDictionaryRef reply, bool encrypted)
{
	static int lines;
	if (lines >= 512 || access("/private/var/tmp/hakios-lockdown-autopair", F_OK) != 0) {
		return;
	}
	lines++;
	char req[64], dom[64], key[64], svc[64], err[64];
	cf_str_or_dash(request ? CFDictionaryGetValue(request, CFSTR("Request")) : NULL, req, sizeof(req));
	cf_str_or_dash(request ? CFDictionaryGetValue(request, CFSTR("Domain")) : NULL, dom, sizeof(dom));
	cf_str_or_dash(request ? CFDictionaryGetValue(request, CFSTR("Key")) : NULL, key, sizeof(key));
	cf_str_or_dash(request ? CFDictionaryGetValue(request, CFSTR("Service")) : NULL, svc, sizeof(svc));
	cf_str_or_dash(reply ? CFDictionaryGetValue(reply, CFSTR("Error")) : NULL, err, sizeof(err));
	FILE *f = fopen("/private/var/tmp/lockdown-usb.log", "a");
	if (f) {
		fprintf(f, "req=%s dom=%s key=%s svc=%s err=%s enc=%d\n",
		    req, dom, key, svc, err, encrypted ? 1 : 0);
		fclose(f);
	}
}

/* The address is a discovery hint. Authorization belongs to OpenSSH. */
static CFStringRef
debug_address(void)
{
	struct in_addr peer;
	char peer_text[INET_ADDRSTRLEN + 2], local[INET_ADDRSTRLEN];
	if (!hdb_read_peer(&peer, peer_text, sizeof(peer_text)) ||
	    access(HDB_DIR "/authorized_keys", R_OK) != 0 ||
	    access(HDB_DIR "/host_key", R_OK) != 0 ||
	    !hdb_wifi_address(peer, local, sizeof(local))) {
		return NULL;
	}
	return CFStringCreateWithCString(kCFAllocatorDefault, local, kCFStringEncodingASCII);
}

/* Keep a separate grant for each service until it proves the same
 * pairing on its own TLS connection. */
struct service_offer {
	CFArrayRef record;
	bool root_client;
	time_t deadline;
};

enum { DIAGNOSTICS_OFFER, AFC_OFFER, INSTALLATION_OFFER, SCREENSHOT_OFFER, SYSLOG_OFFER, NP_OFFER, SBS_OFFER, HOUSE_ARREST_OFFER, SERVICE_OFFERS };

static unsigned
service_index(int port)
{
	switch (port) {
	case THYME_AFC_PORT: return AFC_OFFER;
	case THYME_INSTALLATION_PORT: return INSTALLATION_OFFER;
	case THYME_SCREENSHOT_PORT: return SCREENSHOT_OFFER;
	case THYME_SYSLOG_PORT: return SYSLOG_OFFER;
	case THYME_NP_PORT: return NP_OFFER;
	case THYME_SBS_PORT: return SBS_OFFER;
	case THYME_HOUSE_ARREST_PORT: return HOUSE_ARREST_OFFER;
	default: return DIAGNOSTICS_OFFER;
	}
}

struct daemon_stream {
	uint32_t id;
	struct lockdown_tls tls;
	struct afc_ram afc;
	enum screenshot_phase screenshot;
	struct syslog_kmsg log;
};

static void
clear_session(struct daemon_stream *stream)
{
	lockdown_tls_clear(&stream->tls);
	afc_ram_close(&stream->afc);
	stream->screenshot = SCREENSHOT_NEW;
	OPENSSL_cleanse(&stream->log, sizeof(stream->log));
}

static void
clear_offer(struct service_offer *offer)
{
	if (offer->record) CFRelease(offer->record);
	*offer = (struct service_offer){0};
}

static bool
open_service(struct service_offer *offer, struct lockdown_pairing *pairing,
    struct lockdown_tls *tls, SecKeyRef key, struct afc_ram *afc, int port)
{
	lockdown_tls_clear(tls);
	afc_ram_close(afc);
	struct timespec now;
	struct lockdown_certificates certs;
	bool allowed = offer->record && clock_gettime(CLOCK_MONOTONIC, &now) == 0 &&
	    now.tv_sec < offer->deadline && lockdown_pair_authorized(pairing, NULL, &certs) &&
	    certs.root_client == offer->root_client && CFEqual(offer->record, pairing->accepted);
	bool ready = allowed && lockdown_tls_start(tls, &certs, pairing->accepted, key, port == THYME_AFC_PORT ? AFC_REQUEST_MAX : THYME_LOCKDOWN_MESSAGE_MAX);
	clear_offer(offer);
	return ready;
}

static void
wrap_diagnostics(CFMutableDictionaryRef reply, CFStringRef section, CFTypeRef payload)
{
	if (!payload) {
		CFDictionarySetValue(reply, CFSTR("Status"), CFSTR("Failure"));
		return;
	}
	CFDictionaryRef wrapped = CFDictionaryCreate(kCFAllocatorDefault,
	    (const void **)&section, (const void **)&payload, 1,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (wrapped) {
		CFDictionarySetValue(reply, CFSTR("Status"), CFSTR("Success"));
		CFDictionarySetValue(reply, CFSTR("Diagnostics"), wrapped);
		CFRelease(wrapped);
	}
}

static bool
dispatch_diagnostics(CFDictionaryRef request, CFMutableDictionaryRef reply, CFDictionaryRef info)
{
	CFTypeRef verb = request ? CFDictionaryGetValue(request, CFSTR("Request")) : NULL;
	if (verb && CFEqual(verb, CFSTR("Goodbye"))) {
		CFDictionarySetValue(reply, CFSTR("Status"), CFSTR("Success"));
		return true;
	}
	if (!verb || CFGetTypeID(verb) != CFStringGetTypeID()) {
		CFDictionarySetValue(reply, CFSTR("Status"), CFSTR("UnknownRequest"));
		return false;
	}
	if (access("/private/var/tmp/hakios-lockdown-autopair", F_OK) == 0) {
		char vbuf[64];
		cf_str_or_dash(verb, vbuf, sizeof(vbuf));
		FILE *f = fopen("/private/var/tmp/lockdown-usb.log", "a");
		if (f) {
			fprintf(f, "diag=%s\n", vbuf);
			fclose(f);
		}
	}
	if (CFEqual(verb, CFSTR("GasGauge"))) {
		CFMutableDictionaryRef gg = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		if (gg) {
			struct battery_stats b = read_battery_stats();
			dict_set_int64(gg, CFSTR("CycleCount"), b.cycles);
			dict_set_int64(gg, CFSTR("DesignCapacity"), b.design_mah);
			dict_set_int64(gg, CFSTR("FullChargeCapacity"), b.full_mah);
			CFDictionarySetValue(gg, CFSTR("Status"), CFSTR("Success"));
			wrap_diagnostics(reply, CFSTR("GasGauge"), gg);
			CFRelease(gg);
		}
		return false;
	}
	if (CFEqual(verb, CFSTR("IORegistry"))) {
		CFMutableDictionaryRef io = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		if (io) {
			struct battery_stats b = read_battery_stats();
			dict_set_int64(io, CFSTR("CurrentCapacity"), b.soc);
			dict_set_int64(io, CFSTR("MaxCapacity"), 100);
			CFDictionarySetValue(io, CFSTR("IsCharging"), b.is_charging ? kCFBooleanTrue : kCFBooleanFalse);
			CFDictionarySetValue(io, CFSTR("ExternalConnected"), b.external_connected ? kCFBooleanTrue : kCFBooleanFalse);
			CFDictionarySetValue(io, CFSTR("ExternalChargeCapable"), b.external_connected ? kCFBooleanTrue : kCFBooleanFalse);
			CFDictionarySetValue(io, CFSTR("FullyCharged"), b.fully_charged ? kCFBooleanTrue : kCFBooleanFalse);
			CFDictionarySetValue(io, CFSTR("BatteryInstalled"), kCFBooleanTrue);
			dict_set_int64(io, CFSTR("Voltage"), b.voltage_mv);
			dict_set_int64(io, CFSTR("InstantAmperage"), b.current_ma);
			dict_set_int64(io, CFSTR("Temperature"), b.temp_c * 100);
			dict_set_int64(io, CFSTR("CycleCount"), b.cycles);
			dict_set_int64(io, CFSTR("DesignCapacity"), b.design_mah);
			dict_set_int64(io, CFSTR("NominalChargeCapacity"), b.full_mah);
			dict_set_int64(io, CFSTR("AppleRawCurrentCapacity"), b.raw_current_mah);
			dict_set_int64(io, CFSTR("AppleRawMaxCapacity"), b.full_mah);
			CFDictionarySetValue(io, CFSTR("Serial"), CFSTR("THYMEBATT001"));
			wrap_diagnostics(reply, CFSTR("IORegistry"), io);
			CFRelease(io);
		}
		return false;
	}
	if (CFEqual(verb, CFSTR("MobileGestalt"))) {
		CFMutableDictionaryRef mg = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		if (mg) {
			CFTypeRef req_keys = CFDictionaryGetValue(request, CFSTR("MobileGestaltKeys"));
			if (req_keys && CFGetTypeID(req_keys) == CFArrayGetTypeID()) {
				struct battery_stats b = read_battery_stats();
				CFIndex count = CFArrayGetCount(req_keys);
				for (CFIndex i = 0; i < count; i++) {
					CFTypeRef k = CFArrayGetValueAtIndex(req_keys, i);
					if (!k || CFGetTypeID(k) != CFStringGetTypeID()) continue;
					CFTypeRef val = CFDictionaryGetValue(info, k);
					if (val) {
						CFDictionarySetValue(mg, k, val);
					} else if (CFEqual(k, CFSTR("BatteryIsCharging"))) {
						CFDictionarySetValue(mg, k, b.is_charging ? kCFBooleanTrue : kCFBooleanFalse);
					} else if (CFEqual(k, CFSTR("BatteryCurrentCapacity"))) {
						dict_set_int64(mg, k, b.soc);
					}
				}
			}
			CFDictionarySetValue(mg, CFSTR("Status"), CFSTR("Success"));
			wrap_diagnostics(reply, CFSTR("MobileGestalt"), mg);
			CFRelease(mg);
		}
		return false;
	}
	if (!CFEqual(verb, CFSTR("All"))) {
		CFDictionarySetValue(reply, CFSTR("Status"), CFSTR("UnknownRequest"));
		return false;
	}
	CFMutableDictionaryRef usb = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!usb) return false;
	const struct { CFStringRef field; const char *sysctl; } counters[] = {
		{ CFSTR("Stage"), "kern.hakios.thyme_usb.stage" },
		{ CFSTR("Configuration"), "kern.hakios.thyme_usb.configuration" },
		{ CFSTR("BusResets"), "kern.hakios.thyme_usb.reset" },
		{ CFSTR("Reconnects"), "kern.hakios.thyme_usb.reconnects" },
		{ CFSTR("InvalidMuxFrames"), "kern.hakios.thyme_usb.mux_invalid" },
	};
	for (size_t i = 0; i < sizeof(counters) / sizeof(counters[0]); i++) {
		uint32_t value;
		size_t size = sizeof(value);
		if (!sysctlbyname(counters[i].sysctl, &value, &size, NULL, 0) && size == sizeof(value)) {
			int64_t count = value;
			CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &count);
			if (number) {
				CFDictionarySetValue(usb, counters[i].field, number);
				CFRelease(number);
			}
		}
	}
	const void *keys[] = { CFSTR("HakiOS"), CFSTR("USB") };
	const void *values[] = { info, usb };
	CFDictionaryRef snapshot = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFRelease(usb);
	if (snapshot) {
		CFDictionarySetValue(reply, CFSTR("Status"), CFSTR("Success"));
		CFDictionarySetValue(reply, CFSTR("Diagnostics"), snapshot);
		CFRelease(snapshot);
	}
	return false;
}

static void
dispatch(CFDictionaryRef request, CFMutableDictionaryRef reply, CFDictionaryRef info, CFDataRef public_key,
    struct lockdown_pairing *pairing, SecKeyRef key, struct lockdown_tls *tls, bool encrypted,
    struct service_offer *offers)
{
	CFTypeRef name = request ? CFDictionaryGetValue(request, CFSTR("Request")) : NULL;
	if (!name || CFGetTypeID(name) != CFStringGetTypeID()) {
		CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidRequest"));
		return;
	}
	if (CFEqual(name, CFSTR("QueryType"))) {
		CFDictionarySetValue(reply, CFSTR("Request"), CFSTR("QueryType"));
		CFDictionarySetValue(reply, CFSTR("Type"), CFSTR("com.apple.mobile.lockdown"));
	} else if (CFEqual(name, CFSTR("GetValue"))) {
		CFTypeRef key = CFDictionaryGetValue(request, CFSTR("Key"));
		CFTypeRef domain = CFDictionaryGetValue(request, CFSTR("Domain"));
		CFTypeRef value = NULL;
		CFTypeRef owned = NULL;
		CFDictionarySetValue(reply, CFSTR("Request"), CFSTR("GetValue"));
		if (!domain) {
			if (!key) {
				CFMutableDictionaryRef copy = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, info);
				if (copy) {
					CFDictionarySetValue(copy, CFSTR("TrustedHostAttached"),
					    encrypted ? kCFBooleanTrue : kCFBooleanFalse);
					double now_s = (double)time(NULL);
					CFNumberRef t = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &now_s);
					if (t) {
						CFDictionarySetValue(copy, CFSTR("TimeIntervalSince1970"), t);
						CFRelease(t);
					}
					owned = copy;
					value = copy;
				} else {
					value = info;
				}
			} else if (CFEqual(key, CFSTR("DevicePublicKey"))) {
				value = public_key;
			} else if (CFEqual(key, CFSTR("TrustedHostAttached"))) {
				value = encrypted ? kCFBooleanTrue : kCFBooleanFalse;
			} else if (CFEqual(key, CFSTR("TimeIntervalSince1970"))) {
				double now_s = (double)time(NULL);
				owned = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &now_s);
				value = owned;
			} else if (CFGetTypeID(key) == CFStringGetTypeID()) {
				value = CFDictionaryGetValue(info, key);
			}
		} else if (CFGetTypeID(domain) == CFStringGetTypeID()) {
			if (key && CFEqual(domain, CFSTR("com.hakios.debug")) &&
			    CFEqual(key, CFSTR("SSHAddress"))) {
				owned = debug_address();
				value = owned;
			} else {
				CFDictionaryRef dom = NULL;
				if (CFEqual(domain, CFSTR("com.apple.mobile.battery"))) {
					dom = battery_domain();
				} else if (CFEqual(domain, CFSTR("com.apple.disk_usage"))) {
					dom = disk_usage_domain();
				} else if (CFEqual(domain, CFSTR("com.apple.mobile.iTunes"))) {
					dom = itunes_domain();
				} else if (CFEqual(domain, CFSTR("com.apple.mobile.chaperone"))) {
					static const CFStringRef k[] = { CFSTR("DeviceIsChaperoned") };
					dom = false_flags_domain(k, 1);
				} else if (CFEqual(domain, CFSTR("com.apple.international"))) {
					dom = international_domain();
				} else if (CFEqual(domain, CFSTR("com.apple.fmip"))) {
					static const CFStringRef k[] = { CFSTR("IsAssociated") };
					dom = false_flags_domain(k, 1);
				} else if (CFEqual(domain, CFSTR("com.apple.mobile.backup"))) {
					static const CFStringRef k[] = { CFSTR("CloudBackupEnabled") };
					dom = false_flags_domain(k, 1);
				} else if (CFEqual(domain, CFSTR("com.apple.mobile.data_sync"))) {
					static const CFStringRef k[] = {
						CFSTR("Contacts"), CFSTR("Notes"), CFSTR("Bookmarks"), CFSTR("Calendars")
					};
					dom = false_flags_domain(k, 4);
				}
				if (dom) {
					if (!key) {
						owned = dom;
						value = dom;
					} else if (CFGetTypeID(key) == CFStringGetTypeID()) {
						CFTypeRef hit = CFDictionaryGetValue(dom, key);
						if (hit) {
							CFRetain(hit);
							owned = hit;
							value = hit;
						}
						CFRelease(dom);
					} else {
						CFRelease(dom);
					}
				}
			}
		}
		if (value) {
			CFDictionarySetValue(reply, CFSTR("Value"), value);
		} else {
			log_cf_miss("GetValue", domain, key);
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("MissingValue"));
		}
		if (owned) {
			CFRelease(owned);
		}
	} else if (!encrypted && CFEqual(name, CFSTR("StartSession"))) {
		CFDictionarySetValue(reply, CFSTR("Request"), name);
		struct lockdown_certificates certs;
		if (!lockdown_pair_authorized(pairing, request, &certs)) {
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidHostID"));
		} else if (!lockdown_tls_start(tls, &certs, pairing->accepted, key, THYME_LOCKDOWN_MESSAGE_MAX)) {
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("SessionFailed"));
		} else {
			CFDictionarySetValue(reply, CFSTR("SessionID"), tls->id);
			CFDictionarySetValue(reply, CFSTR("EnableSessionSSL"), kCFBooleanTrue);
		}
	} else if (CFEqual(name, CFSTR("StartService"))) {
		CFDictionarySetValue(reply, CFSTR("Request"), name);
		CFTypeRef service = CFDictionaryGetValue(request, CFSTR("Service"));
		const int port = service && CFEqual(service, CFSTR("com.apple.mobile.diagnostics_relay")) ? THYME_DIAGNOSTICS_PORT :
		    service && CFEqual(service, CFSTR("com.apple.afc")) ? THYME_AFC_PORT :
		    service && CFEqual(service, CFSTR("com.apple.mobile.installation_proxy")) ? THYME_INSTALLATION_PORT :
		    service && CFEqual(service, CFSTR("com.apple.mobile.screenshotr")) ? THYME_SCREENSHOT_PORT :
		    service && CFEqual(service, CFSTR("com.apple.syslog_relay")) ? THYME_SYSLOG_PORT :
		    service && CFEqual(service, CFSTR("com.apple.mobile.notification_proxy")) ? THYME_NP_PORT :
		    service && CFEqual(service, CFSTR("com.apple.springboardservices")) ? THYME_SBS_PORT :
		    service && CFEqual(service, CFSTR("com.apple.mobile.house_arrest")) ? THYME_HOUSE_ARREST_PORT : 0;
		if (!encrypted) {
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("SessionInactive"));
		} else if (!port || (port == THYME_SCREENSHOT_PORT && !screenshot_enabled()) ||
		    (port == THYME_SYSLOG_PORT && !syslog_kmsg_available())) {
			log_cf_miss("StartService", service, NULL);
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidService"));
		} else {
			CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &port);
			struct timespec now;
			if (number && clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
				struct service_offer *offer = &offers[service_index(port)];
				clear_offer(offer);
				offer->record = CFRetain(pairing->accepted);
				offer->root_client = tls->root_client;
				offer->deadline = now.tv_sec + 15;
				CFDictionarySetValue(reply, CFSTR("Port"), number);
				CFDictionarySetValue(reply, CFSTR("EnableServiceSSL"), kCFBooleanTrue);
			} else {
				CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidService"));
			}
			if (number) CFRelease(number);
		}
	} else if (encrypted && CFEqual(name, CFSTR("StopSession"))) {
		CFDictionarySetValue(reply, CFSTR("Request"), name);
		CFTypeRef id = CFDictionaryGetValue(request, CFSTR("SessionID"));
		if (!id || !CFEqual(id, tls->id)) {
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidSessionID"));
		}
	} else if (!encrypted && (CFEqual(name, CFSTR("Pair")) || CFEqual(name, CFSTR("ValidatePair")))) {
		CFDictionarySetValue(reply, CFSTR("Request"), name);
		CFStringRef error = lockdown_pair_request(pairing, request, key, CFEqual(name, CFSTR("ValidatePair")));
		if (error) {
			CFDictionarySetValue(reply, CFSTR("Error"), error);
		} else {
			CFDictionarySetValue(reply, CFSTR("Result"), CFSTR("Success"));
		}
	} else if (CFEqual(name, CFSTR("SetValue"))) {
		CFTypeRef domain = CFDictionaryGetValue(request, CFSTR("Domain"));
		CFTypeRef key_name = CFDictionaryGetValue(request, CFSTR("Key"));
		CFDictionarySetValue(reply, CFSTR("Request"), name);
		if (!domain && key_name && CFEqual(key_name, CFSTR("UntrustedHostBUID"))) {
			/* Accepted transiently in USB RAM-boot dev mode. */
		} else {
			log_cf_miss("SetValue", domain, key_name);
			CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidRequest"));
		}
	} else if (CFEqual(name, CFSTR("Goodbye"))) {
		CFDictionarySetValue(reply, CFSTR("Request"), CFSTR("Goodbye"));
	} else {
		/* Echo a bounded verb so libimobiledevice can classify the error. */
		if (CFStringGetLength(name) <= 32) {
			CFDictionarySetValue(reply, CFSTR("Request"), name);
		}
		CFDictionarySetValue(reply, CFSTR("Error"), CFSTR("InvalidRequest"));
	}
}

static bool
parse_size(const uint8_t *frame, size_t *size)
{
	uint32_t wire;
	memcpy(&wire, frame, sizeof(wire));
	*size = ntohl(wire);
	return *size > 0 && *size <= THYME_LOCKDOWN_MESSAGE_MAX - sizeof(wire);
}

/* Input and output can alias after CF has copied the incoming plist. */
static size_t
frame_reply(const uint8_t *payload, size_t length, uint8_t *output, size_t capacity,
    CFDictionaryRef info, CFDataRef public_key, struct lockdown_pairing *pairing,
    SecKeyRef key, struct lockdown_tls *tls, bool encrypted, int service_port,
    struct service_offer *offers, bool *stop, uint32_t *offered)
{
	CFDataRef bytes = CFDataCreate(kCFAllocatorDefault, payload, (CFIndex)length);
	if (!bytes) return 0;
	CFPropertyListRef list = CFPropertyListCreateWithData(kCFAllocatorDefault, bytes, kCFPropertyListImmutable, NULL, NULL);
	CFRelease(bytes);
	CFDictionaryRef request = list && CFGetTypeID(list) == CFDictionaryGetTypeID() ? list : NULL;
	if (service_port == THYME_INSTALLATION_PORT) {
		*stop = false;
		*offered = 0;
		/* Leave room for the two TLS record headers and authentication tags. */
		size_t written = capacity > 256 ? installation_inventory_reply(request, output, capacity - 256) : 0;
		if (list) CFRelease(list);
		return written;
	}
	CFMutableDictionaryRef reply = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (!reply) {
		if (list) CFRelease(list);
		return 0;
	}
	CFPropertyListRef reply_plist = reply;
	*offered = 0;
	bool emit_reply = true;
	if (service_port == THYME_DIAGNOSTICS_PORT) {
		*stop = dispatch_diagnostics(request, reply, info);
	} else if (service_port == THYME_NP_PORT) {
		CFTypeRef cmd = request ? CFDictionaryGetValue(request, CFSTR("Command")) : NULL;
		if (cmd && CFGetTypeID(cmd) == CFStringGetTypeID() && CFEqual(cmd, CFSTR("Shutdown"))) {
			CFDictionarySetValue(reply, CFSTR("Command"), CFSTR("ProxyDeath"));
			*stop = true;
		} else {
			*stop = false;
			emit_reply = false;
		}
	} else if (service_port == THYME_SBS_PORT) {
		*stop = false;
		CFTypeRef cmd = request ? CFDictionaryGetValue(request, CFSTR("command")) : NULL;
		if (cmd && CFGetTypeID(cmd) == CFStringGetTypeID() && CFEqual(cmd, CFSTR("getIconState"))) {
			CFArrayRef empty = CFArrayCreate(kCFAllocatorDefault, NULL, 0, &kCFTypeArrayCallBacks);
			if (empty) {
				CFRelease(reply);
				reply = NULL;
				reply_plist = empty;
			}
		} else if (cmd && CFGetTypeID(cmd) == CFStringGetTypeID() &&
		    CFEqual(cmd, CFSTR("getInterfaceOrientation"))) {
			int orient = 1;
			CFNumberRef val = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &orient);
			if (val) {
				CFDictionarySetValue(reply, CFSTR("interfaceOrientation"), val);
				CFRelease(val);
			}
		}
	} else {
		dispatch(request, reply, info, public_key, pairing, key, tls, encrypted, offers);
		log_dispatch_trace(request, reply, encrypted);
		CFTypeRef verb = CFDictionaryGetValue(reply, CFSTR("Request"));
		*stop = encrypted && verb && CFEqual(verb, CFSTR("StopSession")) &&
		    !CFDictionaryContainsKey(reply, CFSTR("Error"));
		CFNumberRef number = CFDictionaryGetValue(reply, CFSTR("Port"));
		int port;
		if (encrypted && number && CFNumberGetValue(number, kCFNumberIntType, &port)) {
			*offered = port == THYME_AFC_PORT ? THYME_LOCKDOWN_OFFER_AFC :
			    port == THYME_INSTALLATION_PORT ? THYME_LOCKDOWN_OFFER_INSTALLATION :
			    port == THYME_SCREENSHOT_PORT ? THYME_LOCKDOWN_OFFER_SCREENSHOT :
			    port == THYME_SYSLOG_PORT ? THYME_LOCKDOWN_OFFER_SYSLOG :
			    port == THYME_NP_PORT ? THYME_LOCKDOWN_OFFER_NP :
			    port == THYME_SBS_PORT ? THYME_LOCKDOWN_OFFER_SBS :
			    port == THYME_HOUSE_ARREST_PORT ? THYME_LOCKDOWN_OFFER_HOUSE_ARREST : THYME_LOCKDOWN_OFFER_DIAGNOSTICS;
		}
	}
	if (list) CFRelease(list);
	if (!emit_reply) {
		CFRelease(reply_plist);
		return 0;
	}
	CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, reply_plist, kCFPropertyListXMLFormat_v1_0, 0, NULL);
	CFRelease(reply_plist);
	size_t written = 0;
	if (data) {
		size_t encoded = (size_t)CFDataGetLength(data);
		if (capacity >= sizeof(uint32_t) && encoded <= capacity - sizeof(uint32_t)) {
			uint32_t wire = htonl((uint32_t)encoded);
			memcpy(output, &wire, sizeof(wire));
			memcpy(output + sizeof(wire), CFDataGetBytePtr(data), encoded);
			written = sizeof(wire) + encoded;
		}
		CFRelease(data);
	}
	return written;
}

static bool
write_tls_plist(struct lockdown_tls *tls, CFDataRef data)
{
	if (!data) return false;
	size_t size = (size_t)CFDataGetLength(data), written = 0;
	uint32_t length = htonl((uint32_t)size);
	bool sent = size && size <= UINT32_MAX &&
	    SSL_write_ex(tls->connection, &length, sizeof(length), &written) && written == sizeof(length) &&
	    SSL_write_ex(tls->connection, CFDataGetBytePtr(data), size, &written) && written == size;
	CFRelease(data);
	return sent;
}

static int
process_tls(struct daemon_stream *stream, struct thyme_lockdown_message *message, size_t length,
    CFDictionaryRef info, CFDataRef public_key, struct lockdown_pairing *pairing, SecKeyRef key,
    struct service_offer *offers)
{
	struct lockdown_tls *tls = &stream->tls;
	struct afc_ram *afc = &stream->afc;
	bool file_service = (message->transaction & THYME_LOCKDOWN_AFC) != 0;
	bool house_arrest = (message->transaction & THYME_LOCKDOWN_HOUSE_ARREST) != 0;
	bool screen_service = (message->transaction & THYME_LOCKDOWN_SCREENSHOT) != 0;
	bool log_service = (message->transaction & THYME_LOCKDOWN_SYSLOG) != 0;
	int port = file_service ? THYME_AFC_PORT :
	    house_arrest ? THYME_HOUSE_ARREST_PORT :
	    screen_service ? THYME_SCREENSHOT_PORT :
	    log_service ? THYME_SYSLOG_PORT : message->transaction & THYME_LOCKDOWN_DIAGNOSTICS ? THYME_DIAGNOSTICS_PORT :
	    message->transaction & THYME_LOCKDOWN_INSTALLATION ? THYME_INSTALLATION_PORT :
	    message->transaction & THYME_LOCKDOWN_NP ? THYME_NP_PORT :
	    message->transaction & THYME_LOCKDOWN_SBS ? THYME_SBS_PORT : THYME_LOCKDOWN_PORT;
	if ((message->transaction & THYME_LOCKDOWN_NEW_SERVICE) && !open_service(&offers[service_index(port)], pairing, tls, key, afc, port)) {
		message->transaction |= THYME_LOCKDOWN_ABORT;
		return 0;
	}
	uint32_t publish_offers = 0;
	bool continuing = (message->transaction & THYME_LOCKDOWN_CONTINUE) != 0;
	bool keep = continuing ? length == 0 && tls->connection &&
	    (log_service || SSL_is_init_finished(tls->connection)) :
	    lockdown_tls_receive(tls, message->data, length);
	bool deferred = false;
	if (keep && SSL_is_init_finished(tls->connection)) {
		bool autopair = access("/private/var/tmp/hakios-lockdown-autopair", F_OK) == 0;
		if (!autopair) {
			struct lockdown_certificates certs;
			keep = lockdown_pair_authorized(pairing, NULL, &certs) && certs.root_client == tls->root_client &&
			    CFEqual(pairing->accepted, tls->pairing);
		} else {
			keep = tls->pairing != NULL;
		}
		if (keep && file_service && afc->root < 0) keep = afc_ram_open(afc);
		if (keep && screen_service && stream->screenshot == SCREENSHOT_NEW) {
			keep = screenshot_enabled() && write_tls_plist(tls, screenshot_announce(&stream->screenshot));
		}
		if (keep && log_service) {
			keep = tls->plaintext_length == 0;
			if (keep && !stream->log.active) {
				keep = syslog_kmsg_begin(&stream->log);
			} else if (keep && continuing) {
				int count = syslog_kmsg_read(&stream->log, message->data, sizeof(message->data));
				size_t written = 0;
				keep = count >= 0 && (!count ||
				    (SSL_write_ex(tls->connection, message->data, (size_t)count, &written) &&
				    written == (size_t)count));
			}
		}
		if (!keep) SSL_shutdown(tls->connection);
	}
	for (;;) {
		bool afc_active = file_service || (house_arrest && afc->root >= 0);
		size_t header = afc_active ? AFC_HEADER_SIZE : sizeof(uint32_t);
		if (!(keep && !log_service && tls->plaintext_length >= header)) break;
		size_t frame_size = 0;
		if (afc_active) {
			frame_size = afc_request_size(tls->plaintext);
		} else {
			size_t size;
			if (parse_size(tls->plaintext, &size)) frame_size = header + size;
		}
		if (!frame_size) {
			SSL_shutdown(tls->connection);
			keep = false;
			break;
		}
		if (tls->plaintext_length < frame_size) break;
		if ((afc_active || screen_service) && lockdown_tls_pending(tls) >= sizeof(message->data)) {
			deferred = true;
			break;
		}
		bool stop = false;
		uint32_t offered = 0;
		if (screen_service) {
			CFDataRef reply = screenshot_reply(&stream->screenshot, tls->plaintext + header,
			    frame_size - header, &stop);
			keep = stop || write_tls_plist(tls, reply);
		} else if (house_arrest && !afc_active) {
			CFDataRef xml = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, tls->plaintext + header,
			    (CFIndex)(frame_size - header), kCFAllocatorNull);
			CFPropertyListRef parsed = xml ? CFPropertyListCreateWithData(kCFAllocatorDefault, xml, 0, NULL, NULL) : NULL;
			if (xml) CFRelease(xml);
			CFMutableDictionaryRef reply_dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 2,
			    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
			bool ok = false;
			if (parsed && CFGetTypeID(parsed) == CFDictionaryGetTypeID() && reply_dict) {
				CFDictionaryRef req = (CFDictionaryRef)parsed;
				CFTypeRef cmd = CFDictionaryGetValue(req, CFSTR("Command"));
				CFTypeRef ident = CFDictionaryGetValue(req, CFSTR("Identifier"));
				char bid[256] = "", cpath[1024] = "";
				if (cmd && CFGetTypeID(cmd) == CFStringGetTypeID() &&
				    ident && CFGetTypeID(ident) == CFStringGetTypeID() &&
				    CFStringGetCString((CFStringRef)ident, bid, sizeof(bid), kCFStringEncodingUTF8)) {
					bool docs_only = CFEqual(cmd, CFSTR("VendDocuments"));
					bool container = CFEqual(cmd, CFSTR("VendContainer"));
					if ((docs_only || container) &&
					    installation_app_container(bid, docs_only, cpath, sizeof(cpath)) &&
					    afc_ram_open_dir(afc, cpath)) {
						ok = true;
					}
				}
			}
			if (parsed) CFRelease(parsed);
			if (reply_dict) {
				if (ok) {
					CFDictionarySetValue(reply_dict, CFSTR("Status"), CFSTR("Complete"));
				} else {
					CFDictionarySetValue(reply_dict, CFSTR("Error"), CFSTR("ApplicationLookupFailed"));
					stop = true;
				}
				CFDataRef out_xml = CFPropertyListCreateData(kCFAllocatorDefault, reply_dict,
				    kCFPropertyListXMLFormat_v1_0, 0, NULL);
				CFRelease(reply_dict);
				keep = out_xml && write_tls_plist(tls, out_xml);
			} else {
				keep = false;
			}
		} else {
			size_t reply_capacity = afc_active ? afc_reply_capacity(tls->plaintext, frame_size) : sizeof(message->data);
			uint8_t *output = reply_capacity > sizeof(message->data) ? malloc(reply_capacity) : message->data;
			if (!output) {
				keep = false;
				break;
			}
			size_t reply;
			if (afc_active) {
				reply = afc_ram_reply(afc, tls->plaintext, frame_size, output, reply_capacity);
			} else {
				reply = frame_reply(tls->plaintext + header, frame_size - header, output,
				    reply_capacity, info, public_key, pairing, key, tls, true, port, offers, &stop, &offered);
			}
			size_t written = 0;
			if (!reply && port == THYME_NP_PORT && !stop) {
				keep = true;
			} else {
				keep = reply && SSL_write_ex(tls->connection, output, reply, &written) && written == reply;
			}
			if (output != message->data) {
				OPENSSL_cleanse(output, reply);
				free(output);
			}
		}
		if (!keep) break;
		publish_offers |= offered;
		tls->plaintext_length -= frame_size;
		memmove(tls->plaintext, tls->plaintext + frame_size, tls->plaintext_length);
		OPENSSL_cleanse(tls->plaintext + tls->plaintext_length, frame_size);
		if (stop) {
			SSL_shutdown(tls->connection);
			keep = false;
		}
	}
	int output = 0;
	if (keep || (!continuing && lockdown_tls_pending(tls) <= sizeof(message->data))) {
		output = lockdown_tls_output(tls, message->data, sizeof(message->data));
	}
	bool more = keep && (deferred || lockdown_tls_pending(tls));
	if (output < 0 || (!keep && !output) || (continuing && (!keep || (!log_service && !output))) ||
	    (more && publish_offers)) {
		message->transaction |= THYME_LOCKDOWN_ABORT;
		output = 0;
		keep = false;
	}
	if (!keep) {
		lockdown_tls_clear(tls);
		afc_ram_close(afc);
	}
	if (output > 0) message->transaction |= more ? THYME_LOCKDOWN_MORE : publish_offers;
	return output;
}

int
main(void)
{
	CFDictionaryRef info = identity();
	if (!info) {
		return 1;
	}
	/* The key stays in this process and is regenerated before exposing USB. */
	SecKeyRef key = create_device_key();
	CFDataRef public_key = export_public_key(key);
	if (!public_key) {
		fputs("Lockdown device public key unavailable\n", stderr);
	}
	int fd = open(THYME_LOCKDOWN_NODE, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(THYME_LOCKDOWN_NODE);
		if (public_key) CFRelease(public_key);
		if (key) CFRelease(key);
		CFRelease(info);
		return 1;
	}
	struct lockdown_pairing pairing = {0};
	struct daemon_stream streams[THYME_USBMUX_STREAMS] = {0};
	struct service_offer offers[SERVICE_OFFERS] = {0};
	struct afc_volume volume = {0};
	for (unsigned i = 0; i < THYME_USBMUX_STREAMS; i++) {
		streams[i].afc.root = -1;
		streams[i].afc.volume = &volume;
	}
	struct thyme_lockdown_message message;
	const size_t header = THYME_LOCKDOWN_HEADER_SIZE;
	int status = 0;
	for (;;) {
		ssize_t n = read(fd, &message, sizeof(message));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0 && errno == ENXIO) {
			break;
		}
		unsigned slot = n >= (ssize_t)header ? message.connection & THYME_USBMUX_SLOT_MASK : THYME_USBMUX_STREAMS;
		if (slot >= THYME_USBMUX_STREAMS) {
			fputs("cannot read a framed Lockdown request\n", stderr);
			status = 1;
			break;
		}
		struct daemon_stream *stream = &streams[slot];
		size_t length = (size_t)n - header;
		if (length == 0 && message.transaction == THYME_LOCKDOWN_CLOSED) {
			if (stream->id == message.connection) {
				clear_session(stream);
				stream->id = 0;
			}
			continue;
		}
		if (stream->id != message.connection) {
			clear_session(stream);
			stream->id = message.connection;
		}
		if (message.transaction & THYME_LOCKDOWN_TLS_RECORD) {
			length = (size_t)process_tls(stream, &message, length, info, public_key, &pairing, key, offers);
		} else {
			size_t size;
			if (length <= sizeof(uint32_t) || !parse_size(message.data, &size) || length != sizeof(uint32_t) + size) {
				length = 0;
			} else {
				bool stop;
				uint32_t offered;
				length = frame_reply(message.data + sizeof(uint32_t), size, message.data, sizeof(message.data),
				    info, public_key, &pairing, key, &stream->tls, false, THYME_LOCKDOWN_PORT, offers, &stop, &offered);
			}
			if (!length) {
				clear_session(stream);
				message.transaction |= THYME_LOCKDOWN_ABORT;
			} else if (stream->tls.connection) {
				message.transaction |= THYME_LOCKDOWN_START_TLS;
			}
		}
		do {
			n = write(fd, &message, header + length);
		} while (n < 0 && errno == EINTR);
		if (n < 0 && errno == ESTALE) {
			clear_session(stream);
			continue; /* USB disconnected during the user-space request. */
		}
		if (n != (ssize_t)(header + length)) {
			perror("cannot send Lockdown reply");
			status = 1;
			break;
		}
	}
	for (unsigned i = 0; i < THYME_USBMUX_STREAMS; i++) clear_session(&streams[i]);
	for (unsigned i = 0; i < SERVICE_OFFERS; i++) clear_offer(&offers[i]);
	lockdown_pair_clear(&pairing);
	if (public_key) {
		CFRelease(public_key);
	}
	if (key) {
		CFRelease(key);
	}
	CFRelease(info);
	close(fd);
	return status;
}
