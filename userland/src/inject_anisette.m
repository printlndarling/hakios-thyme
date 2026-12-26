/*
 * libhakios.anisette.dylib: routes AuthKit (akd / AKAnisetteProvisioningService /
 * AKNativeAnisetteService / AKAnisetteProvisioningController) and AppleMediaServices
 * (AMSAnisette) Anisette requests to the local loopback daemon redwood_anisetted
 * (http://127.0.0.1:6969/), aligns GSA headers + Request.cpd (AIASSession, NSURLSession,
 * ak_addClientInfoHeader, ak_addDeviceUDIDHeader), breaks infinite erase/reprovision loops,
 * guards AKAppleIDPushHelperService _publicAPSToken against 30s APNs timeout, logs sanitized
 * GSA Response.Status.ec inside akd, and rewrites accountsd POST
 * auth.itunes.apple.com/auth/v1/native -> /auth/v1/native/fast.
 *
 * Links only Foundation, libobjc, and libSystem (zero PrivateFramework hard links).
 * Never logs passwords, emails, OTPs, MIDs, tokens, or device identifiers.
 */
#import <Foundation/Foundation.h>
#include <Security/Security.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HAKIOS_ANISETTE_CFG_PATH      "/private/var/hakios_sapd/anisette_url.txt"
#define HAKIOS_ANISETTE_BASE_URL      "http://127.0.0.1:6969"
#define HAKIOS_ANISETTE_URL           "http://127.0.0.1:6969/"
#define HAKIOS_ANISETTE_REPROV_URL    "http://127.0.0.1:6969/reprovision"
#define HAKIOS_ANISETTE_STORE_URL     "http://127.0.0.1:6969/store"
#define HAKIOS_ANISETTE_STORE_REPROV_URL "http://127.0.0.1:6969/store?reprovision=1"
#define HAKIOS_ANISETTE_KBSYNC_URL    "http://127.0.0.1:6969/kbsync"
#define HAKIOS_SAPD_SIGN_URL          "http://127.0.0.1:8099/sign"
#define HAKIOS_STORE_XTOKEN_PATH      "/private/var/tmp/hakios_store_xtoken"
#define HAKIOS_ANISETTE_DEFAULT_RINFO 17106176ULL
#define HAKIOS_ANISETTE_GSA_UA        "akd/1.0 CFNetwork/811.5.4 Darwin/16.7.0"
#define HAKIOS_ANISETTE_LOG_PATH      "/private/var/tmp/hakios_anisette.log"

static bool g_is_akd;
static bool g_is_accountsd;
static bool g_is_appstore;
static bool g_is_appstored;
static bool g_is_store_auth;
static bool g_is_preferences;

static bool
is_auth_ui_proc(void)
{
	return g_is_akd || g_is_appstore || g_is_preferences;
}
static __thread int g_in_fetch;
static __thread int g_in_aias;
static __thread int g_in_aps_probe;
static __thread int g_in_plist;

static pthread_mutex_t g_reprov_mu = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_reprov_last_ms;
static int64_t g_reprov_window_start_ms;
static int g_reprov_window_count;
static pthread_mutex_t g_gsa_pace_mu = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_gsa_last_ms;
static uint32_t g_cpd_key_log_cnt;
static uint32_t g_status_log_cnt;

static int64_t
monotonic_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void
say(const char *fmt, ...)
{
	char line[384];
	va_list ap;
	int n, fd;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	if (n > (int)sizeof(line) - 1) {
		n = (int)sizeof(line) - 1;
	}
	fd = open("/dev/console", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		(void)write(fd, line, (size_t)n);
		close(fd);
	}
	fd = open(HAKIOS_ANISETTE_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (fd >= 0) {
		(void)write(fd, line, (size_t)n);
		close(fd);
	}
	(void)write(STDERR_FILENO, line, (size_t)n);
}

static bool
is_target_prog(const char *prog)
{
	if (prog == NULL) {
		return false;
	}
	return strcmp(prog, "akd") == 0 ||
	    strcmp(prog, "accountsd") == 0 ||
	    strcmp(prog, "amsaccountsd") == 0 ||
	    strcmp(prog, "AppStore") == 0 ||
	    strcmp(prog, "appstored") == 0 ||
	    strcmp(prog, "Preferences") == 0 ||
	    strcmp(prog, "itunesstored") == 0;
}

static bool
is_gsa_host(NSString *host)
{
	if (host == nil) {
		return false;
	}
	NSString *h = host.lowercaseString;
	return [h isEqualToString:@"gsa.apple.com"] ||
	    [h isEqualToString:@"gsas.apple.com"] ||
	    [h isEqualToString:@"idmsa.apple.com"] ||
	    [h isEqualToString:@"appleid.apple.com"];
}

static unsigned long long
parse_rinfo(id riObj)
{
	if ([riObj isKindOfClass:[NSString class]]) {
		unsigned long long v = strtoull([(NSString *)riObj UTF8String], NULL, 10);
		if (v != 0ULL) {
			return v;
		}
	} else if ([riObj isKindOfClass:[NSNumber class]]) {
		unsigned long long v = [(NSNumber *)riObj unsignedLongLongValue];
		if (v != 0ULL) {
			return v;
		}
	}
	return HAKIOS_ANISETTE_DEFAULT_RINFO;
}

static void
dict_set_key_ci(NSMutableDictionary *dict, NSString *key, id value)
{
	if (dict == nil || key == nil || value == nil) {
		return;
	}
	NSArray *keys = [dict allKeys];
	for (id k in keys) {
		if ([k isKindOfClass:[NSString class]] &&
		    [(NSString *)k caseInsensitiveCompare:key] == NSOrderedSame &&
		    ![(NSString *)k isEqualToString:key]) {
			[dict removeObjectForKey:k];
		}
	}
	dict[key] = value;
}

static void
dict_remove_key_ci(NSMutableDictionary *dict, NSString *key)
{
	if (dict == nil || key == nil) {
		return;
	}
	NSArray *keys = [dict allKeys];
	for (id k in keys) {
		if ([k isKindOfClass:[NSString class]] &&
		    [(NSString *)k caseInsensitiveCompare:key] == NSOrderedSame) {
			[dict removeObjectForKey:k];
		}
	}
}

static id
dict_get_key_ci(NSDictionary *dict, NSString *key)
{
	if (dict == nil || key == nil) {
		return nil;
	}
	id direct = dict[key];
	if (direct != nil) {
		return direct;
	}
	for (id k in dict) {
		if ([k isKindOfClass:[NSString class]] &&
		    [(NSString *)k caseInsensitiveCompare:key] == NSOrderedSame) {
			return dict[k];
		}
	}
	return nil;
}

static NSURLSession *
anisette_session(void)
{
	static NSURLSession *sess = nil;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
		cfg.timeoutIntervalForRequest = 20.0;
		cfg.timeoutIntervalForResource = 25.0;
		cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
		sess = [NSURLSession sessionWithConfiguration:cfg];
	});
	return sess;
}

static NSDictionary *
fetch_anisette_url(const char *urlStr, const char *label)
{
	if (g_in_fetch) {
		return nil;
	}
	g_in_fetch = 1;

	NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:urlStr]];
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
	                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	                                               timeoutInterval:20.0];
	req.HTTPMethod = @"GET";

	__block NSDictionary *result = nil;
	__block long status = 0;
	__block NSError *reqErr = nil;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);

	NSURLSessionDataTask *task = [anisette_session() dataTaskWithRequest:req
	    completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
		    if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			    status = ((NSHTTPURLResponse *)resp).statusCode;
		    }
		    reqErr = err;
		    if (status == 200 && data.length > 0) {
			    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
			    if ([obj isKindOfClass:[NSDictionary class]]) {
				    NSDictionary *d = (NSDictionary *)obj;
				    id otp = d[@"X-Apple-I-MD"];
				    id mid = d[@"X-Apple-I-MD-M"];
				    if ([otp isKindOfClass:[NSString class]] && [(NSString *)otp length] > 0 &&
				        [mid isKindOfClass:[NSString class]] && [(NSString *)mid length] > 0) {
					    result = d;
				    }
			    }
		    }
		    dispatch_semaphore_signal(sem);
	    }];
	[task resume];
	long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 22 * NSEC_PER_SEC));
	g_in_fetch = 0;

	if (waited != 0) {
		[task cancel];
		say("hakios: anisette[%s]: %s timeout\n", getprogname(), label);
		return nil;
	}
	if (result == nil) {
		say("hakios: anisette[%s]: %s failed status=%ld err=%ld\n",
		    getprogname(), label, status, reqErr ? (long)reqErr.code : 0L);
	}
	return result;
}

static void
configured_anisette_url(char *out, size_t cap)
{
	if (out == NULL || cap < 32) {
		return;
	}
	int fd = open(HAKIOS_ANISETTE_CFG_PATH, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		char buf[256];
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0) {
			buf[n] = '\0';
			char *s = buf;
			while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
				s++;
			}
			size_t len = strlen(s);
			while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
				s[--len] = '\0';
			}
			if (len > 0 && len < cap && (strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0)) {
				memcpy(out, s, len + 1);
				return;
			}
		}
	}
	strlcpy(out, HAKIOS_ANISETTE_URL, cap);
}

static bool
is_loopback_anisette_url(const char *url)
{
	return url != NULL &&
	    (strncmp(url, "http://127.0.0.1:", 17) == 0 ||
	     strncmp(url, "http://localhost:", 17) == 0 ||
	     strcmp(url, "http://127.0.0.1") == 0 ||
	     strcmp(url, "http://localhost") == 0);
}

static NSString *
gsa_client_info_from_raw(NSDictionary *raw)
{
	id v = raw[@"X-Redwood-GSA-Client-Info"];
	if (![v isKindOfClass:[NSString class]] || [(NSString *)v length] == 0) {
		v = dict_get_key_ci(raw, @"X-MMe-Client-Info");
	}
	return ([v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0) ? (NSString *)v : nil;
}

static NSString *
gsa_device_id_from_raw(NSDictionary *raw)
{
	id v = raw[@"X-Redwood-GSA-Device-Id"];
	if (![v isKindOfClass:[NSString class]] || [(NSString *)v length] == 0) {
		v = dict_get_key_ci(raw, @"X-Mme-Device-Id");
	}
	if (![v isKindOfClass:[NSString class]] || [(NSString *)v length] == 0) {
		v = dict_get_key_ci(raw, @"X-MMe-Device-Id");
	}
	return ([v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0) ? (NSString *)v : nil;
}

static NSDictionary *
fetch_anisette_dict(void)
{
	char url[256];
	configured_anisette_url(url, sizeof(url));
	return fetch_anisette_url(url, is_loopback_anisette_url(url) ? "loopback" : "external");
}

static bool
trigger_anisette_reprovision(const char *reason)
{
	char url[256];
	configured_anisette_url(url, sizeof(url));
	if (!is_loopback_anisette_url(url)) {
		say("hakios: anisette[%s]: external server configured, skipping /reprovision (%s)\n",
		    getprogname(), reason);
		return false;
	}
	int64_t now = monotonic_ms();
	bool allowed = false;
	bool capped = false;
	bool cooled = false;

	pthread_mutex_lock(&g_reprov_mu);
	if (g_reprov_window_start_ms == 0 || (now - g_reprov_window_start_ms) >= 30000LL) {
		g_reprov_window_start_ms = now;
		g_reprov_window_count = 0;
	}
	if (g_reprov_window_count >= 2) {
		capped = true;
	} else if (g_reprov_last_ms != 0 && (now - g_reprov_last_ms) < 15000LL) {
		cooled = true;
	} else {
		g_reprov_last_ms = now;
		g_reprov_window_count++;
		allowed = true;
	}
	pthread_mutex_unlock(&g_reprov_mu);

	if (capped) {
		say("hakios: anisette[%s]: reprovision capped (%s), returning NO to break loop\n",
		    getprogname(), reason);
		return false;
	}
	if (cooled) {
		say("hakios: anisette[%s]: reprovision cooldown (%s), reusing current ADI\n",
		    getprogname(), reason);
		return fetch_anisette_dict() != nil;
	}
	if (!allowed) {
		return false;
	}
	NSDictionary *res = fetch_anisette_url(HAKIOS_ANISETTE_REPROV_URL, "reprovision");
	say("hakios: anisette[%s]: /reprovision (%s) -> ok=%d\n",
	    getprogname(), reason, res != nil ? 1 : 0);
	return res != nil;
}

static NSDictionary *
standard_md_headers(NSDictionary *hdrs)
{
	if (hdrs == nil) {
		return nil;
	}
	NSMutableDictionary *out = [NSMutableDictionary dictionaryWithCapacity:4];
	NSArray<NSString *> *keys = @[
		@"X-Apple-I-MD",
		@"X-Apple-I-MD-M",
		@"X-Apple-I-MD-RINFO",
		@"X-Apple-I-MD-LU",
	];
	for (NSString *k in keys) {
		id v = hdrs[k];
		if ([v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0) {
			out[k] = v;
		} else if ([v isKindOfClass:[NSNumber class]]) {
			out[k] = [(NSNumber *)v stringValue];
		}
	}
	if (out[@"X-Apple-I-MD-RINFO"] == nil) {
		out[@"X-Apple-I-MD-RINFO"] = [NSString stringWithFormat:@"%llu", HAKIOS_ANISETTE_DEFAULT_RINFO];
	}
	if (out[@"X-Apple-I-MD"] == nil || out[@"X-Apple-I-MD-M"] == nil) {
		return nil;
	}
	return out;
}

static void
align_cpd_dict(NSMutableDictionary *mCpd, NSDictionary *raw, NSDictionary *md)
{
	if (__atomic_fetch_add(&g_cpd_key_log_cnt, 1, __ATOMIC_RELAXED) < 4) {
		NSArray *origKeys = [[mCpd allKeys] sortedArrayUsingSelector:@selector(compare:)];
		NSMutableArray *names = [NSMutableArray arrayWithCapacity:origKeys.count];
		for (id k in origKeys) {
			if ([k isKindOfClass:[NSString class]]) {
				[names addObject:k];
			}
		}
		say("hakios: anisette[akd]: cpd keys=[%s]\n",
		    [[names componentsJoinedByString:@","] UTF8String]);
	}

	id srl = raw[@"X-Apple-I-SRL-NO"];
	if ([srl isKindOfClass:[NSString class]] && [(NSString *)srl length] > 0) {
		dict_set_key_ci(mCpd, @"X-Apple-I-SRL-NO", srl);
	} else {
		dict_remove_key_ci(mCpd, @"X-Apple-I-SRL-NO");
	}
	id ctime = raw[@"X-Apple-I-Client-Time"];
	if ([ctime isKindOfClass:[NSString class]] && [(NSString *)ctime length] > 0) {
		dict_set_key_ci(mCpd, @"X-Apple-I-Client-Time", ctime);
	}

	NSString *gsaCi = gsa_client_info_from_raw(raw);
	NSString *gsaDevId = gsa_device_id_from_raw(raw);
	if (gsaDevId != nil) {
		dict_set_key_ci(mCpd, @"X-Mme-Device-Id", gsaDevId);
		if (dict_get_key_ci(mCpd, @"X-Apple-I-Provisioning-Device-Id") != nil) {
			dict_set_key_ci(mCpd, @"X-Apple-I-Provisioning-Device-Id", gsaDevId);
		}
	}
	if (gsaCi != nil &&
	    dict_get_key_ci(mCpd, @"X-MMe-Client-Info") != nil) {
		dict_set_key_ci(mCpd, @"X-MMe-Client-Info", gsaCi);
	}
	NSArray<NSString *> *mdKeys = @[
		@"X-Apple-I-MD",
		@"X-Apple-I-MD-M",
		@"X-Apple-I-MD-RINFO",
		@"X-Apple-I-MD-LU",
	];
	for (NSString *k in mdKeys) {
		id v = md[k];
		if (![v isKindOfClass:[NSString class]] || [(NSString *)v length] == 0) {
			continue;
		}
		if ([k isEqualToString:@"X-Apple-I-MD-RINFO"] &&
		    [dict_get_key_ci(mCpd, k) isKindOfClass:[NSNumber class]]) {
			dict_set_key_ci(mCpd, k, @(parse_rinfo(v)));
		} else {
			dict_set_key_ci(mCpd, k, v);
		}
	}
}

static id
make_ak_anisette_data(NSDictionary *hdrs)
{
	if (hdrs == nil) {
		return nil;
	}
	NSString *mid = [hdrs[@"X-Apple-I-MD-M"] isKindOfClass:[NSString class]] ? hdrs[@"X-Apple-I-MD-M"] : nil;
	NSString *otp = [hdrs[@"X-Apple-I-MD"] isKindOfClass:[NSString class]] ? hdrs[@"X-Apple-I-MD"] : nil;
	if (mid.length == 0 || otp.length == 0) {
		return nil;
	}
	Class cls = objc_getClass("AKAnisetteData");
	if (cls == Nil) {
		return nil;
	}
	id data = [[cls alloc] init];
	if (data == nil) {
		return nil;
	}
	if ([data respondsToSelector:sel_registerName("setMachineID:")]) {
		((void (*)(id, SEL, id))objc_msgSend)(data, sel_registerName("setMachineID:"), mid);
	}
	if ([data respondsToSelector:sel_registerName("setOneTimePassword:")]) {
		((void (*)(id, SEL, id))objc_msgSend)(data, sel_registerName("setOneTimePassword:"), otp);
	}
	if ([data respondsToSelector:sel_registerName("setRoutingInfo:")]) {
		unsigned long long rinfo = parse_rinfo(hdrs[@"X-Apple-I-MD-RINFO"]);
		((void (*)(id, SEL, unsigned long long))objc_msgSend)(data, sel_registerName("setRoutingInfo:"), rinfo);
	}
	return data;
}

typedef void (^ak_data_completion_t)(id data, NSError *err);
typedef void (^ak_bool_completion_t)(BOOL ok, NSError *err);

static void
fulfill_ak_data_async(ak_data_completion_t completion, const char *label)
{
	if (completion == nil) {
		return;
	}
	ak_data_completion_t cb = [completion copy];
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		NSDictionary *hdrs = fetch_anisette_dict();
		id akd = make_ak_anisette_data(hdrs);
		if (akd != nil) {
			say("hakios: anisette[%s]: %s OK\n", getprogname(), label);
			cb(akd, nil);
		} else {
			NSError *err = [NSError errorWithDomain:@"AKAnisetteError" code:-8004 userInfo:nil];
			cb(nil, err);
		}
	});
}

static void
fulfill_ak_bool_async(ak_bool_completion_t completion, const char *label, bool is_erase)
{
	if (completion == nil) {
		return;
	}
	ak_bool_completion_t cb = [completion copy];
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		bool ok = is_erase ? trigger_anisette_reprovision(label) : (fetch_anisette_dict() != nil);
		if (ok) {
			say("hakios: anisette[%s]: %s OK\n", getprogname(), label);
			cb(YES, nil);
		} else {
			NSError *err = [NSError errorWithDomain:@"AKAnisetteError" code:-8004 userInfo:nil];
			cb(NO, err);
		}
	});
}

/* --- akd: AKAnisetteProvisioningService hooks --- */

static void (*g_orig_svc_fetch_ctx)(id, SEL, id, BOOL, ak_data_completion_t);
static void
hook_svc_fetch_ctx(id self, SEL _cmd, id ctx, BOOL provision, ak_data_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_data_async(completion, "svc_fetch_ctx");
		return;
	}
	if (g_orig_svc_fetch_ctx != NULL) {
		g_orig_svc_fetch_ctx(self, _cmd, ctx, provision, completion);
	}
}

static void (*g_orig_svc_legacy_ctx)(id, SEL, id, id, ak_data_completion_t);
static void
hook_svc_legacy_ctx(id self, SEL _cmd, id ctx, id dsid, ak_data_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_data_async(completion, "svc_legacy_ctx");
		return;
	}
	if (g_orig_svc_legacy_ctx != NULL) {
		g_orig_svc_legacy_ctx(self, _cmd, ctx, dsid, completion);
	}
}

static void (*g_orig_svc_prov_ctx)(id, SEL, id, ak_bool_completion_t);
static void
hook_svc_prov_ctx(id self, SEL _cmd, id ctx, ak_bool_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_bool_async(completion, "svc_prov_ctx", false);
		return;
	}
	if (g_orig_svc_prov_ctx != NULL) {
		g_orig_svc_prov_ctx(self, _cmd, ctx, completion);
	}
}

static void (*g_orig_svc_sync_ctx)(id, SEL, id, id, ak_bool_completion_t);
static void
hook_svc_sync_ctx(id self, SEL _cmd, id ctx, id simData, ak_bool_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_bool_async(completion, "svc_sync_ctx", false);
		return;
	}
	if (g_orig_svc_sync_ctx != NULL) {
		g_orig_svc_sync_ctx(self, _cmd, ctx, simData, completion);
	}
}

static void (*g_orig_svc_erase_ctx)(id, SEL, id, ak_bool_completion_t);
static void
hook_svc_erase_ctx(id self, SEL _cmd, id ctx, ak_bool_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_bool_async(completion, "svc_erase_ctx", true);
		return;
	}
	if (g_orig_svc_erase_ctx != NULL) {
		g_orig_svc_erase_ctx(self, _cmd, ctx, completion);
	}
}

/* --- akd: AKNativeAnisetteService hooks --- */

static void (*g_orig_nat_fetch)(id, SEL, BOOL, ak_data_completion_t);
static void
hook_nat_fetch(id self, SEL _cmd, BOOL provision, ak_data_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_data_async(completion, "nat_fetch");
		return;
	}
	if (g_orig_nat_fetch != NULL) {
		g_orig_nat_fetch(self, _cmd, provision, completion);
	}
}

static void (*g_orig_nat_legacy)(id, SEL, id, ak_data_completion_t);
static void
hook_nat_legacy(id self, SEL _cmd, id dsid, ak_data_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_data_async(completion, "nat_legacy");
		return;
	}
	if (g_orig_nat_legacy != NULL) {
		g_orig_nat_legacy(self, _cmd, dsid, completion);
	}
}

static void (*g_orig_nat_prov)(id, SEL, ak_bool_completion_t);
static void
hook_nat_prov(id self, SEL _cmd, ak_bool_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_bool_async(completion, "nat_prov", false);
		return;
	}
	if (g_orig_nat_prov != NULL) {
		g_orig_nat_prov(self, _cmd, completion);
	}
}

static void (*g_orig_nat_sync)(id, SEL, id, ak_bool_completion_t);
static void
hook_nat_sync(id self, SEL _cmd, id simData, ak_bool_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_bool_async(completion, "nat_sync", false);
		return;
	}
	if (g_orig_nat_sync != NULL) {
		g_orig_nat_sync(self, _cmd, simData, completion);
	}
}

static void (*g_orig_nat_erase)(id, SEL, ak_bool_completion_t);
static void
hook_nat_erase(id self, SEL _cmd, ak_bool_completion_t completion)
{
	if (completion != nil) {
		fulfill_ak_bool_async(completion, "nat_erase", true);
		return;
	}
	if (g_orig_nat_erase != NULL) {
		g_orig_nat_erase(self, _cmd, completion);
	}
}

/* --- akd: AKAppleIDPushHelperService _publicAPSToken fast-nil guard --- */

static NSData *(*g_orig_ak_aps_token)(id, SEL);
static NSData *
hook_ak_aps_token(id self, SEL _cmd)
{
	if (g_in_aps_probe > 0 || self == nil) {
		return g_orig_ak_aps_token != NULL ? g_orig_ak_aps_token(self, _cmd) : nil;
	}
	Class cls = object_getClass(self);
	Ivar conn_ivar = cls != Nil ? class_getInstanceVariable(cls, "_apsConnection") : NULL;
	if (conn_ivar != NULL) {
		id conn = object_getIvar(self, conn_ivar);
		if (conn != nil && [conn respondsToSelector:sel_registerName("publicToken")]) {
			g_in_aps_probe++;
			NSData *tok = ((NSData *(*)(id, SEL))objc_msgSend)(conn, sel_registerName("publicToken"));
			g_in_aps_probe--;
			if (tok == nil || tok.length == 0) {
				say("hakios: anisette[akd]: _publicAPSToken fast-nil (no APNs token)\n");
				return nil;
			}
		}
	}
	return g_orig_ak_aps_token != NULL ? g_orig_ak_aps_token(self, _cmd) : nil;
}

/* --- AuthKit client & service: AKAnisetteProvisioningController hooks --- */

static id (*g_orig_ctrl_sync)(id, SEL, NSError **);
static id
hook_ctrl_sync(id self, SEL _cmd, NSError **err)
{
	NSDictionary *hdrs = fetch_anisette_dict();
	id akd = make_ak_anisette_data(hdrs);
	if (akd != nil) {
		if (err != NULL) {
			*err = nil;
		}
		say("hakios: anisette[%s]: ctrl_sync OK\n", getprogname());
		return akd;
	}
	if (g_orig_ctrl_sync != NULL) {
		return g_orig_ctrl_sync(self, _cmd, err);
	}
	return nil;
}

static void
hook_ctrl_completion(id self, SEL _cmd, ak_data_completion_t completion)
{
	(void)self; (void)_cmd;
	fulfill_ak_data_async(completion, "ctrl_completion");
}

static void
hook_ctrl_fetch_prov(id self, SEL _cmd, BOOL provision, ak_data_completion_t completion)
{
	(void)self; (void)_cmd; (void)provision;
	fulfill_ak_data_async(completion, "ctrl_fetch_prov");
}

static void
hook_ctrl_legacy(id self, SEL _cmd, id dsid, ak_data_completion_t completion)
{
	(void)self; (void)_cmd; (void)dsid;
	fulfill_ak_data_async(completion, "ctrl_legacy");
}

static NSDictionary *
fetch_store_amd_headers(bool reprov)
{
	if (g_in_fetch) {
		return nil;
	}
	g_in_fetch = 1;

	const char *urlStr = reprov ? HAKIOS_ANISETTE_STORE_REPROV_URL : HAKIOS_ANISETTE_STORE_URL;
	NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:urlStr]];
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
	                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	                                               timeoutInterval:20.0];
	req.HTTPMethod = @"GET";

	__block NSDictionary *result = nil;
	__block long status = 0;
	__block NSError *reqErr = nil;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);

	NSURLSessionDataTask *task = [anisette_session() dataTaskWithRequest:req
	    completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
		    if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			    status = ((NSHTTPURLResponse *)resp).statusCode;
		    }
		    reqErr = err;
		    if (status == 200 && data.length > 0) {
			    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
			    if ([obj isKindOfClass:[NSDictionary class]]) {
				    NSDictionary *d = (NSDictionary *)obj;
				    id otp = d[@"X-Apple-AMD"];
				    id mid = d[@"X-Apple-AMD-M"];
				    if ([otp isKindOfClass:[NSString class]] && [(NSString *)otp length] > 0 &&
				        [mid isKindOfClass:[NSString class]] && [(NSString *)mid length] > 0) {
					    NSMutableDictionary *out = [NSMutableDictionary dictionaryWithCapacity:3];
					    out[@"X-Apple-AMD"] = otp;
					    out[@"X-Apple-AMD-M"] = mid;
					    id rinfo = d[@"X-Apple-AMD-RINFO"];
					    if ([rinfo isKindOfClass:[NSString class]] && [(NSString *)rinfo length] > 0) {
						    out[@"X-Apple-AMD-RINFO"] = rinfo;
					    } else if ([rinfo isKindOfClass:[NSNumber class]]) {
						    out[@"X-Apple-AMD-RINFO"] = [(NSNumber *)rinfo stringValue];
					    } else {
						    out[@"X-Apple-AMD-RINFO"] = [NSString stringWithFormat:@"%llu", HAKIOS_ANISETTE_DEFAULT_RINFO];
					    }
					    result = [out copy];
				    }
			    }
		    }
		    dispatch_semaphore_signal(sem);
	    }];
	[task resume];
	long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 22 * NSEC_PER_SEC));
	g_in_fetch = 0;

	if (waited != 0) {
		[task cancel];
		say("hakios: anisette[%s]: store AMD timeout\n", getprogname());
		return nil;
	}
	if (result == nil) {
		say("hakios: anisette[%s]: store AMD failed status=%ld err=%ld\n",
		    getprogname(), status, reqErr ? (long)reqErr.code : 0L);
	}
	return result;
}

static void
read_kbsync_mode(bool *enableKb, bool *useHw6, bool *skipSig)
{
	*enableKb = false;
	*useHw6 = false;
	*skipSig = false;
	int fd = open("/private/var/tmp/hakios_kbsync_mode", O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return;
	}
	char buf[32];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0) {
		return;
	}
	buf[n] = '\0';
	*useHw6 = (strstr(buf, "hw6") != NULL);
	*enableKb = (strstr(buf, "on") != NULL || *useHw6);
	*skipSig = (strstr(buf, "nosig") != NULL);
}

static NSString *
fetch_kbsync_b64(NSString *dsid, NSString *hwHex)
{
	if (g_in_fetch || dsid.length == 0 || dsid.length > 20) {
		return nil;
	}
	for (NSUInteger i = 0; i < dsid.length; i++) {
		unichar c = [dsid characterAtIndex:i];
		if (c < '0' || c > '9') {
			return nil;
		}
	}
	NSMutableString *urlStr = [NSMutableString stringWithFormat:@"%s?dsid=%@",
	    HAKIOS_ANISETTE_KBSYNC_URL, dsid];
	if (hwHex.length == 12 || hwHex.length == 40) {
		bool okHex = true;
		for (NSUInteger i = 0; i < hwHex.length; i++) {
			unichar c = [hwHex characterAtIndex:i];
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
				okHex = false;
				break;
			}
		}
		if (okHex) {
			[urlStr appendFormat:@"&hw=%@", hwHex];
		}
	}

	g_in_fetch = 1;
	NSURL *url = [NSURL URLWithString:urlStr];
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
	                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	                                               timeoutInterval:14.0];
	req.HTTPMethod = @"GET";

	__block NSString *result = nil;
	__block long status = 0;
	__block NSError *reqErr = nil;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);

	NSURLSessionDataTask *task = [anisette_session() dataTaskWithRequest:req
	    completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
		    if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			    status = ((NSHTTPURLResponse *)resp).statusCode;
		    }
		    reqErr = err;
		    if (status == 200 && data.length > 0) {
			    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
			    if ([obj isKindOfClass:[NSDictionary class]]) {
				    id b64 = ((NSDictionary *)obj)[@"kbsync"];
				    if ([b64 isKindOfClass:[NSString class]] && [(NSString *)b64 length] > 0) {
					    result = [(NSString *)b64 copy];
				    }
			    }
		    }
		    dispatch_semaphore_signal(sem);
	    }];
	[task resume];
	long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC));
	g_in_fetch = 0;

	if (waited != 0) {
		[task cancel];
		say("hakios: anisette[%s]: kbsync timeout\n", getprogname());
		return nil;
	}
	if (result.length == 0) {
		say("hakios: anisette[%s]: kbsync failed status=%ld err=%ld\n",
		    getprogname(), status, reqErr ? (long)reqErr.code : 0L);
		return nil;
	}
	return result;
}

static NSString *
fetch_sapd_signature_b64(NSData *body)
{
	if (g_in_fetch || body.length == 0) {
		return nil;
	}
	g_in_fetch = 1;
	NSURL *url = [NSURL URLWithString:@HAKIOS_SAPD_SIGN_URL];
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
	                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	                                               timeoutInterval:14.0];
	req.HTTPMethod = @"POST";
	req.HTTPBody = body;
	[req setValue:@"application/octet-stream" forHTTPHeaderField:@"Content-Type"];

	__block NSData *sig = nil;
	__block long status = 0;
	__block NSError *reqErr = nil;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);

	NSURLSessionDataTask *task = [anisette_session() dataTaskWithRequest:req
	    completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
		    if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			    status = ((NSHTTPURLResponse *)resp).statusCode;
		    }
		    reqErr = err;
		    if (status == 200 && data.length > 0) {
			    sig = data;
		    }
		    dispatch_semaphore_signal(sem);
	    }];
	[task resume];
	long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC));
	g_in_fetch = 0;

	if (waited != 0) {
		[task cancel];
		say("hakios: anisette[%s]: sapd sign timeout\n", getprogname());
		return nil;
	}
	if (sig.length == 0) {
		say("hakios: anisette[%s]: sapd sign failed status=%ld err=%ld\n",
		    getprogname(), status, reqErr ? (long)reqErr.code : 0L);
		return nil;
	}
	return [sig base64EncodedStringWithOptions:0];
}

static id
ams_binary_promise_success(void)
{
	Class bpCls = objc_getClass("AMSBinaryPromise");
	if (bpCls == Nil) {
		return nil;
	}
	return ((id (*)(id, SEL))objc_msgSend)((id)bpCls, sel_registerName("promiseWithSuccess"));
}

/* --- AppleMediaServices: +[AMSAnisette headersForRequest:account:type:bag:] --- */

static id (*g_orig_ams_headers)(id, SEL, id, id, NSInteger, id);
static id
hook_ams_headers(id self, SEL _cmd, id req, id account, NSInteger type, id bag)
{
	Class promiseCls = objc_getClass("AMSPromise");
	if (type == 0 || type == 1) {
		NSDictionary *md = standard_md_headers(fetch_anisette_dict());
		NSDictionary *amd = fetch_store_amd_headers(false);
		if ((md != nil || amd != nil) && promiseCls != Nil) {
			NSMutableDictionary *merged = [NSMutableDictionary dictionaryWithCapacity:8];
			if (md != nil) {
				[merged addEntriesFromDictionary:md];
			}
			if (amd != nil) {
				[merged addEntriesFromDictionary:amd];
			}
			id p = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), [merged copy]);
			if (p != nil) {
				const char *kind = (md != nil && amd != nil) ? "MD+AMD" : (amd != nil ? "AMD" : "MD");
				say("hakios: anisette[%s]: AMSAnisette headers(type=%ld %s) OK\n", getprogname(), (long)type, kind);
				return p;
			}
		}
	} else if (type == 2) {
		NSDictionary *amd = fetch_store_amd_headers(false);
		if (amd != nil && promiseCls != Nil) {
			id p = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), amd);
			if (p != nil) {
				say("hakios: anisette[%s]: AMSAnisette headers(type=2 AMD) OK\n", getprogname());
				return p;
			}
		}
	} else {
		NSDictionary *raw = fetch_anisette_dict();
		NSDictionary *md = standard_md_headers(raw);
		if (md != nil && promiseCls != Nil) {
			id p = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), md);
			if (p != nil) {
				say("hakios: anisette[%s]: AMSAnisette headers(type=%ld MD) OK\n", getprogname(), (long)type);
				return p;
			}
		}
	}
	if (g_orig_ams_headers != NULL) {
		return g_orig_ams_headers(self, _cmd, req, account, type, bag);
	}
	return nil;
}

/* --- AppleMediaServices: AMSAnisetteProvisionTask & AMSAnisetteSyncTask --- */

static id (*g_orig_ams_prov)(id, SEL);
static id
hook_ams_provision(id self, SEL _cmd)
{
	NSInteger type = 0;
	if (self != nil && [self respondsToSelector:sel_registerName("type")]) {
		type = ((NSInteger (*)(id, SEL))objc_msgSend)(self, sel_registerName("type"));
	}
	if (type == 2) {
		static int64_t s_store_reprov_last_ms;
		int64_t now = monotonic_ms();
		int did_reprov = 0;
		NSDictionary *amd = nil;
		if (s_store_reprov_last_ms == 0 || (now - s_store_reprov_last_ms) >= 15000LL) {
			s_store_reprov_last_ms = now;
			did_reprov = 1;
			amd = fetch_store_amd_headers(true);
		}
		if (amd == nil) {
			amd = fetch_store_amd_headers(false);
		}
		if (amd != nil) {
			id p = ams_binary_promise_success();
			if (p != nil) {
				say("hakios: anisette[%s]: AMSAnisetteProvisionTask(type=2 reprov=%d) -> success\n",
				    getprogname(), did_reprov);
				return p;
			}
		}
	} else {
		id p = ams_binary_promise_success();
		if (p != nil) {
			say("hakios: anisette[%s]: AMSAnisetteProvisionTask(type=%ld) -> success\n", getprogname(), (long)type);
			return p;
		}
	}
	return g_orig_ams_prov != NULL ? g_orig_ams_prov(self, _cmd) : nil;
}

static id (*g_orig_ams_sync)(id, SEL);
static id
hook_ams_sync(id self, SEL _cmd)
{
	NSInteger type = 0;
	if (self != nil && [self respondsToSelector:sel_registerName("type")]) {
		type = ((NSInteger (*)(id, SEL))objc_msgSend)(self, sel_registerName("type"));
	}
	id p = ams_binary_promise_success();
	if (p != nil) {
		say("hakios: anisette[%s]: AMSAnisetteSyncTask(type=%ld) -> success\n", getprogname(), (long)type);
		return p;
	}
	return g_orig_ams_sync != NULL ? g_orig_ams_sync(self, _cmd) : nil;
}

/* --- appstored: bypass AMSKeybag AMSErrorDomain 505 (no FairPlay hardware info) --- */

static BOOL
bypass_kb_err505(SEL _cmd, NSData *data, NSError *localErr, NSError **err)
{
	if (localErr != nil && [localErr.domain isEqualToString:@"AMSErrorDomain"] && localErr.code == 505) {
		if (err != NULL) {
			*err = nil;
		}
		say("hakios: anisette[%s]: AMSKeybag %s bypassed AMSError 505 (len=%lu) -> YES\n",
		    getprogname(), sel_getName(_cmd), (unsigned long)data.length);
		return YES;
	}
	if (err != NULL) {
		*err = localErr;
	}
	return NO;
}

static BOOL (*g_orig_kb_import_with_data)(id, SEL, NSData *, NSError **);
static BOOL
hook_kb_import_with_data(id self, SEL _cmd, NSData *data, NSError **err)
{
	NSError *localErr = nil;
	BOOL ok = g_orig_kb_import_with_data != NULL ? g_orig_kb_import_with_data(self, _cmd, data, &localErr) : NO;
	if (!ok) {
		return bypass_kb_err505(_cmd, data, localErr, err);
	}
	if (err != NULL) {
		*err = localErr;
	}
	return ok;
}

static BOOL (*g_orig_kb_import_data_out)(id, SEL, NSData *, NSError **);
static BOOL
hook_kb_import_data_out(id self, SEL _cmd, NSData *data, NSError **err)
{
	NSError *localErr = nil;
	BOOL ok = g_orig_kb_import_data_out != NULL ? g_orig_kb_import_data_out(self, _cmd, data, &localErr) : NO;
	if (!ok) {
		return bypass_kb_err505(_cmd, data, localErr, err);
	}
	if (err != NULL) {
		*err = localErr;
	}
	return ok;
}

static BOOL (*g_orig_kb_import_div)(id, SEL, NSData *, NSError **);
static BOOL
hook_kb_import_div(id self, SEL _cmd, NSData *data, NSError **err)
{
	NSError *localErr = nil;
	BOOL ok = g_orig_kb_import_div != NULL ? g_orig_kb_import_div(self, _cmd, data, &localErr) : NO;
	if (!ok) {
		return bypass_kb_err505(_cmd, data, localErr, err);
	}
	if (err != NULL) {
		*err = localErr;
	}
	return ok;
}

/* --- appstored: log sanitized non-200 buyProduct response bodies --- */

static id (*g_orig_ams_decode_result)(id, SEL, id, NSError **);
static id
hook_ams_decode_result(id self, SEL _cmd, id result, NSError **err)
{
	if (g_is_appstored && result != nil &&
	    [result respondsToSelector:sel_registerName("response")] &&
	    [result respondsToSelector:sel_registerName("data")]) {
		id resp = ((id (*)(id, SEL))objc_msgSend)(result, sel_registerName("response"));
		if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			NSHTTPURLResponse *hresp = (NSHTTPURLResponse *)resp;
			long st = hresp.statusCode;
			NSString *path = hresp.URL.path ?: @"";
			if (st != 200 && [path hasSuffix:@"/buyProduct"]) {
				id dataObj = ((id (*)(id, SEL))objc_msgSend)(result, sel_registerName("data"));
				NSData *data = [dataObj isKindOfClass:[NSData class]] ? (NSData *)dataObj : nil;
				NSDictionary *hdrs = hresp.allHeaderFields;
				id ctObj = dict_get_key_ci(hdrs, @"Content-Type");
				const char *ct = [ctObj isKindOfClass:[NSString class]] ? [(NSString *)ctObj UTF8String] : "";
				char preview[260];
				size_t len = data.length;
				size_t n = len < 256 ? len : 256;
				const uint8_t *bytes = (const uint8_t *)data.bytes;
				int has_at = 0;
				for (size_t i = 0; i < n && bytes != NULL; i++) {
					uint8_t c = bytes[i];
					if (c == '@') {
						has_at = 1;
					}
					if (c == '\r' || c == '\n') {
						preview[i] = ' ';
					} else if (c >= 0x20 && c <= 0x7e) {
						preview[i] = (char)c;
					} else {
						preview[i] = '.';
					}
				}
				preview[bytes != NULL ? n : 0] = '\0';
				if (has_at) {
					strlcpy(preview, "<REDACTED>", sizeof(preview));
				}
				say("hakios: anisette[appstored]: buyProduct http=%ld len=%lu ct=%.40s body=[%s]\n",
				    st, (unsigned long)len, ct, preview);
			}
		}
	}
	return g_orig_ams_decode_result != NULL ? g_orig_ams_decode_result(self, _cmd, result, err) : nil;
}

static void
sanitize_ams_finish(id *resultPtr, NSError **errorPtr, const char *where)
{
	id res = resultPtr != NULL ? *resultPtr : nil;
	id errObj = errorPtr != NULL ? (id)(*errorPtr) : nil;
	if (errObj != nil && ![errObj isKindOfClass:[NSError class]]) {
		NSString *dom = [errObj isKindOfClass:[NSString class]] ? (NSString *)errObj : @"AKAuthenticationError";
		say("hakios: anisette[%s]: %s wrapped non-NSError(%s) -> NSError(%s,-7013)\n",
		    getprogname(), where, object_getClassName(errObj), dom.UTF8String);
		*errorPtr = [NSError errorWithDomain:dom code:-7013 userInfo:nil];
		if (resultPtr != NULL &&
		    (res == errObj || [res isKindOfClass:[NSString class]] || [res isKindOfClass:[NSError class]])) {
			*resultPtr = nil;
		}
		return;
	}
	if (res != nil && errObj != nil &&
	    ([res isKindOfClass:[NSError class]] || [res isKindOfClass:[NSString class]] || res == errObj)) {
		NSError *e = (NSError *)errObj;
		say("hakios: anisette[%s]: %s cleared bogus result(%s) with err=%s(%ld)\n",
		    getprogname(), where, object_getClassName(res),
		    e.domain ? e.domain.UTF8String : "?", (long)e.code);
		*resultPtr = nil;
	}
}

static BOOL (*g_orig_amsprom_finish)(id, SEL, id, NSError *);
static BOOL
hook_amsprom_finish(id self, SEL _cmd, id result, NSError *error)
{
	sanitize_ams_finish(&result, &error, "AMSPromise finishWithResult:error:");
	return g_orig_amsprom_finish != NULL ? g_orig_amsprom_finish(self, _cmd, result, error) : NO;
}

static BOOL (*g_orig_amsmprom_finish)(id, SEL, id, NSError *);
static BOOL
hook_amsmprom_finish(id self, SEL _cmd, id result, NSError *error)
{
	sanitize_ams_finish(&result, &error, "AMSMutablePromise finishWithResult:error:");
	return g_orig_amsmprom_finish != NULL ? g_orig_amsmprom_finish(self, _cmd, result, error) : NO;
}

static BOOL (*g_orig_amsmprom_cfinish_log)(id, SEL, id, id, NSError *, BOOL);
static BOOL
hook_amsmprom_cfinish_log(id self, SEL _cmd, id promise, id result, NSError *error, BOOL logDup)
{
	sanitize_ams_finish(&result, &error, "+AMSMutablePromise _finishPromise:withResult:error:logDuplicateFinishes:");
	return g_orig_amsmprom_cfinish_log != NULL
	    ? g_orig_amsmprom_cfinish_log(self, _cmd, promise, result, error, logDup)
	    : NO;
}

typedef void (^ak_auth_completion_t)(id results, NSError *err);
static void (*g_orig_ak_auth_ctx)(id, SEL, id, ak_auth_completion_t);
static void
hook_ak_auth_ctx(id self, SEL _cmd, id ctx, ak_auth_completion_t completion)
{
	if (completion == nil) {
		if (g_orig_ak_auth_ctx != NULL) {
			g_orig_ak_auth_ctx(self, _cmd, ctx, completion);
		}
		return;
	}
	ak_auth_completion_t orig = [completion copy];
	ak_auth_completion_t wrapped = ^(id results, NSError *err) {
		sanitize_ams_finish(&results, &err, "AK auth cb");
		orig(results, err);
	};
	if (g_orig_ak_auth_ctx != NULL) {
		g_orig_ak_auth_ctx(self, _cmd, ctx, wrapped);
	}
}

/* --- akd only: NSMutableURLRequest ak_addClientInfoHeader / ak_addDeviceUDIDHeader --- */

static bool
is_apple_auth_host_or_nil(NSString *host)
{
	if (host == nil) {
		return true;
	}
	return is_gsa_host(host) || [host.lowercaseString hasSuffix:@".apple.com"];
}

static void (*g_orig_ak_add_ci)(id, SEL);
static void
hook_ak_add_ci(id self, SEL _cmd)
{
	if (g_orig_ak_add_ci != NULL) {
		g_orig_ak_add_ci(self, _cmd);
	}
	if (is_auth_ui_proc() && !g_in_fetch && [self isKindOfClass:[NSMutableURLRequest class]]) {
		NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
		if (is_apple_auth_host_or_nil(mreq.URL.host)) {
			NSDictionary *raw = fetch_anisette_dict();
			NSString *ci = gsa_client_info_from_raw(raw);
			if (ci != nil) {
				[mreq setValue:ci forHTTPHeaderField:@"X-MMe-Client-Info"];
			}
		}
	}
}

static void (*g_orig_ak_add_udid)(id, SEL);
static void
hook_ak_add_udid(id self, SEL _cmd)
{
	if (g_orig_ak_add_udid != NULL) {
		g_orig_ak_add_udid(self, _cmd);
	}
	if (is_auth_ui_proc() && !g_in_fetch && [self isKindOfClass:[NSMutableURLRequest class]]) {
		NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
		if (is_apple_auth_host_or_nil(mreq.URL.host)) {
			NSDictionary *raw = fetch_anisette_dict();
			NSString *did = gsa_device_id_from_raw(raw);
			if (did != nil) {
				[mreq setValue:did forHTTPHeaderField:@"X-Mme-Device-Id"];
				[mreq setValue:did forHTTPHeaderField:@"X-Apple-I-Provisioning-Device-Id"];
			}
		}
	}
}

/* --- accountsd -> appstored: capture passwordToken (never logged) for buyProduct X-Token --- */

static void
maybe_capture_store_xtoken(id obj)
{
	if (!g_is_accountsd || ![obj isKindOfClass:[NSDictionary class]]) {
		return;
	}
	NSDictionary *dict = (NSDictionary *)obj;
	id tokObj = dict[@"passwordToken"];
	if (![tokObj isKindOfClass:[NSString class]]) {
		return;
	}
	NSString *tok = (NSString *)tokObj;
	if (tok.length < 8 || tok.length >= 2048 || [tok containsString:@"\n"] || [tok containsString:@"\r"]) {
		return;
	}
	id dsidObj = dict[@"dsPersonId"];
	if (dsidObj == nil && [dict[@"accountInfo"] isKindOfClass:[NSDictionary class]]) {
		dsidObj = ((NSDictionary *)dict[@"accountInfo"])[@"dsPersonId"];
	}
	NSString *dsidStr = nil;
	if ([dsidObj isKindOfClass:[NSString class]]) {
		dsidStr = (NSString *)dsidObj;
	} else if ([dsidObj isKindOfClass:[NSNumber class]]) {
		dsidStr = [(NSNumber *)dsidObj stringValue];
	}
	if (dsidStr.length == 0 || dsidStr.length > 20) {
		return;
	}
	for (NSUInteger i = 0; i < dsidStr.length; i++) {
		unichar c = [dsidStr characterAtIndex:i];
		if (c < '0' || c > '9') {
			return;
		}
	}
	char buf[2112];
	int n = snprintf(buf, sizeof(buf), "%s\n%s\n", dsidStr.UTF8String, tok.UTF8String);
	if (n <= 0 || n >= (int)sizeof(buf)) {
		return;
	}
	char tmpPath[128];
	snprintf(tmpPath, sizeof(tmpPath), "%s.tmp.%d", HAKIOS_STORE_XTOKEN_PATH, (int)getpid());
	int fd = open(tmpPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		return;
	}
	ssize_t wr = write(fd, buf, (size_t)n);
	int rc_chmod = fchmod(fd, 0600);
	close(fd);
	if (wr != n || rc_chmod != 0 || rename(tmpPath, HAKIOS_STORE_XTOKEN_PATH) != 0) {
		unlink(tmpPath);
		return;
	}
	NSMutableArray *topKeys = [NSMutableArray array];
	for (id k in [[dict allKeys] sortedArrayUsingSelector:@selector(compare:)]) {
		if ([k isKindOfClass:[NSString class]]) {
			[topKeys addObject:k];
		}
	}
	char keysBuf[160];
	strlcpy(keysBuf, [[topKeys componentsJoinedByString:@","] UTF8String], sizeof(keysBuf));
	say("hakios: anisette[accountsd]: captured store passwordToken (len=%lu) keys=[%.140s]\n",
	    (unsigned long)tok.length, keysBuf);
}

static const char *
safe_short_tag(id obj, char *buf, size_t cap)
{
	if (buf == NULL || cap == 0) {
		return "";
	}
	buf[0] = '\0';
	if ([obj isKindOfClass:[NSNumber class]]) {
		snprintf(buf, cap, "%ld", [(NSNumber *)obj longValue]);
		return buf;
	}
	if ([obj isKindOfClass:[NSString class]]) {
		NSString *s = (NSString *)obj;
		if (s.length == 0 || s.length >= cap || [s containsString:@"@"] || [s containsString:@"://"]) {
			return "";
		}
		strlcpy(buf, s.UTF8String, cap);
	}
	return buf;
}

static void
maybe_log_appstored_store_resp(id obj)
{
	if (!g_is_appstored || ![obj isKindOfClass:[NSDictionary class]]) {
		return;
	}
	NSDictionary *dict = (NSDictionary *)obj;
	if (dict[@"dialog"] == nil && dict[@"failureType"] == nil &&
	    dict[@"songList"] == nil && dict[@"jingleDocType"] == nil &&
	    dict[@"action"] == nil) {
		return;
	}
	NSMutableArray *topKeys = [NSMutableArray array];
	for (id k in [[dict allKeys] sortedArrayUsingSelector:@selector(compare:)]) {
		if ([k isKindOfClass:[NSString class]]) {
			[topKeys addObject:k];
		}
	}
	char keysBuf[96];
	strlcpy(keysBuf, [[topKeys componentsJoinedByString:@","] UTF8String], sizeof(keysBuf));
	char ftBuf[24], jingleBuf[32], dlgIdBuf[48], dlgKindBuf[24], okKindBuf[24], dlgKeysBuf[80];
	dlgIdBuf[0] = '\0';
	dlgKindBuf[0] = '\0';
	okKindBuf[0] = '\0';
	dlgKeysBuf[0] = '\0';
	safe_short_tag(dict[@"failureType"], ftBuf, sizeof(ftBuf));
	safe_short_tag(dict[@"jingleDocType"], jingleBuf, sizeof(jingleBuf));
	unsigned long songs = [dict[@"songList"] isKindOfClass:[NSArray class]]
	    ? (unsigned long)[(NSArray *)dict[@"songList"] count] : 0UL;
	if ([dict[@"dialog"] isKindOfClass:[NSDictionary class]]) {
		NSDictionary *dlg = (NSDictionary *)dict[@"dialog"];
		safe_short_tag(dlg[@"dialogId"] ?: dlg[@"id"], dlgIdBuf, sizeof(dlgIdBuf));
		safe_short_tag(dlg[@"kind"], dlgKindBuf, sizeof(dlgKindBuf));
		if ([dlg[@"okButtonAction"] isKindOfClass:[NSDictionary class]]) {
			safe_short_tag(((NSDictionary *)dlg[@"okButtonAction"])[@"kind"], okKindBuf, sizeof(okKindBuf));
		}
		NSMutableArray *dk = [NSMutableArray array];
		for (id k in [[dlg allKeys] sortedArrayUsingSelector:@selector(compare:)]) {
			if ([k isKindOfClass:[NSString class]]) {
				[dk addObject:k];
			}
		}
		strlcpy(dlgKeysBuf, [[dk componentsJoinedByString:@","] UTF8String], sizeof(dlgKeysBuf));
	}
	say("hakios: anisette[appstored]: store_resp ft=%s jingle=%s songs=%lu dlg_id=%s dlg_kind=%s ok_kind=%s keys=[%.80s] dlg_keys=[%.70s]\n",
	    ftBuf, jingleBuf, songs, dlgIdBuf, dlgKindBuf, okKindBuf, keysBuf, dlgKeysBuf);
}

static NSString *
load_store_xtoken_for_dsid(NSString *dsidStr)
{
	if (dsidStr.length == 0 || dsidStr.length > 20) {
		return nil;
	}
	int fd = open(HAKIOS_STORE_XTOKEN_PATH, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return nil;
	}
	char buf[2112];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0) {
		return nil;
	}
	buf[n] = '\0';
	char *nl = strchr(buf, '\n');
	if (nl == NULL) {
		return nil;
	}
	*nl = '\0';
	if (strcmp(buf, dsidStr.UTF8String) != 0) {
		return nil;
	}
	char *tok = nl + 1;
	size_t tlen = strlen(tok);
	while (tlen > 0 && (tok[tlen - 1] == '\r' || tok[tlen - 1] == '\n')) {
		tok[--tlen] = '\0';
	}
	if (tlen < 8 || tlen >= 2048) {
		return nil;
	}
	return [NSString stringWithUTF8String:tok];
}

/* --- akd: log sanitized GSA Response.Status.ec; accountsd: capture store passwordToken --- */

static id (*g_orig_json_with_data)(id, SEL, NSData *, NSJSONReadingOptions, NSError **);
static id
hook_json_with_data(id self, SEL _cmd, NSData *data, NSJSONReadingOptions opt, NSError **err)
{
	id obj = g_orig_json_with_data != NULL ? g_orig_json_with_data(self, _cmd, data, opt, err) : nil;
	if ((g_is_accountsd || g_is_appstored) && !g_in_fetch && [obj isKindOfClass:[NSDictionary class]]) {
		if (g_is_accountsd) {
			maybe_capture_store_xtoken(obj);
		} else {
			maybe_log_appstored_store_resp(obj);
		}
	}
	return obj;
}

static id (*g_orig_plist_with_data)(id, SEL, NSData *, NSPropertyListReadOptions, NSPropertyListFormat *, NSError **);
static id
hook_plist_with_data(id self, SEL _cmd, NSData *data, NSPropertyListReadOptions opt,
    NSPropertyListFormat *fmt, NSError **err)
{
	id obj = g_orig_plist_with_data != NULL ? g_orig_plist_with_data(self, _cmd, data, opt, fmt, err) : nil;
	if ((!g_is_akd && !g_is_accountsd && !g_is_appstored) || g_in_plist || g_in_fetch || ![obj isKindOfClass:[NSDictionary class]]) {
		return obj;
	}
	if (g_is_accountsd) {
		g_in_plist = 1;
		maybe_capture_store_xtoken(obj);
		g_in_plist = 0;
		return obj;
	}
	if (g_is_appstored) {
		g_in_plist = 1;
		maybe_log_appstored_store_resp(obj);
		g_in_plist = 0;
		return obj;
	}
	g_in_plist = 1;
	NSDictionary *root = (NSDictionary *)obj;
	id resp = root[@"Response"];
	if ([resp isKindOfClass:[NSDictionary class]]) {
		id st = ((NSDictionary *)resp)[@"Status"];
		if ([st isKindOfClass:[NSDictionary class]]) {
			id ec = ((NSDictionary *)st)[@"ec"];
			if ([ec isKindOfClass:[NSNumber class]]) {
				id hsc = ((NSDictionary *)st)[@"hsc"];
				long ecVal = [(NSNumber *)ec longValue];
				long hscVal = [hsc isKindOfClass:[NSNumber class]] ? [(NSNumber *)hsc longValue] : 0L;
				id em = ((NSDictionary *)st)[@"em"];
				const char *emStr = "";
				if ([em isKindOfClass:[NSString class]]) {
					NSString *ems = (NSString *)em;
					if (ems.length > 0 && ems.length < 160 && ![ems containsString:@"@"]) {
						emStr = ems.UTF8String;
					}
				}
				if (__atomic_fetch_add(&g_status_log_cnt, 1, __ATOMIC_RELAXED) < 32) {
					say("hakios: anisette[akd]: GSA Status ec=%ld hsc=%ld em=%s\n",
					    ecVal, hscVal, emStr);
				}
			}
		}
	}
	g_in_plist = 0;
	return obj;
}

/* --- akd only: AIASSession GsService2 identity + cpd alignment --- */

static id (*g_orig_aias_req)(id, SEL, id, id, id, id, id, id, id, id);
static id
hook_aias_req(id self, SEL _cmd, id url, id data, id clientInfo,
    id proxiedClientInfo, id companionClientInfo, id teamId, id clientId, id additionalHeaders)
{
	id effData = data;
	id effCi = clientInfo;
	id effHdrs = additionalHeaders;

	if (g_in_aias == 0 && g_is_akd && [url isKindOfClass:[NSURL class]] && is_gsa_host([(NSURL *)url host])) {
		g_in_aias++;
		NSDictionary *raw = fetch_anisette_dict();
		NSDictionary *md = standard_md_headers(raw);
		if (raw != nil && md != nil) {
			NSString *gsaCi = gsa_client_info_from_raw(raw);
			NSString *gsaDevId = gsa_device_id_from_raw(raw);
			if (gsaCi != nil) {
				effCi = gsaCi;
			}
			NSMutableDictionary *mHdrs = [additionalHeaders isKindOfClass:[NSDictionary class]]
			    ? [(NSDictionary *)additionalHeaders mutableCopy]
			    : [NSMutableDictionary dictionaryWithCapacity:8];
			if (gsaCi != nil) {
				dict_set_key_ci(mHdrs, @"X-MMe-Client-Info", gsaCi);
			}
			if (gsaDevId != nil) {
				dict_set_key_ci(mHdrs, @"X-Mme-Device-Id", gsaDevId);
				dict_set_key_ci(mHdrs, @"X-Apple-I-Provisioning-Device-Id", gsaDevId);
			}
			for (NSString *k in md) {
				if ([k isEqualToString:@"X-Apple-I-SRL-NO"]) {
					continue;
				}
				dict_set_key_ci(mHdrs, k, md[k]);
			}
			id srl = raw[@"X-Apple-I-SRL-NO"];
			if ([srl isKindOfClass:[NSString class]] && [(NSString *)srl length] > 0) {
				dict_set_key_ci(mHdrs, @"X-Apple-I-SRL-NO", srl);
			} else {
				dict_remove_key_ci(mHdrs, @"X-Apple-I-SRL-NO");
			}
			dict_set_key_ci(mHdrs, @"User-Agent", @HAKIOS_ANISETTE_GSA_UA);
			id ctime = raw[@"X-Apple-I-Client-Time"];
			if ([ctime isKindOfClass:[NSString class]] && [(NSString *)ctime length] > 0) {
				dict_set_key_ci(mHdrs, @"X-Apple-I-Client-Time", ctime);
			}
			effHdrs = [mHdrs copy];

			int hasCpd = 0;
			if ([data isKindOfClass:[NSDictionary class]]) {
				NSDictionary *dd = (NSDictionary *)data;
				id cpdObj = dd[@"cpd"];
				if ([cpdObj isKindOfClass:[NSDictionary class]]) {
					hasCpd = 1;
					NSMutableDictionary *mData = [dd mutableCopy];
					NSMutableDictionary *mCpd = [(NSDictionary *)cpdObj mutableCopy];
					align_cpd_dict(mCpd, raw, md);
					mData[@"cpd"] = [mCpd copy];
					effData = [mData copy];
				}
			}
			NSString *host = [(NSURL *)url host] ?: @"?";
			NSString *path = [(NSURL *)url path] ?: @"?";
			say("hakios: anisette[akd]: AIASSession aligned %s%s has_cpd=%d\n",
			    host.UTF8String, path.UTF8String, hasCpd);
		}
		g_in_aias--;
	}
	return g_orig_aias_req != NULL
	    ? g_orig_aias_req(self, _cmd, url, effData, effCi, proxiedClientInfo,
	          companionClientInfo, teamId, clientId, effHdrs)
	    : nil;
}

static void (*g_orig_aias_did_data)(id, SEL, id, id, NSData *);
static void
hook_aias_did_data(id self, SEL _cmd, id session, id dataTask, NSData *data)
{
	if (g_is_akd && dataTask != nil && [dataTask respondsToSelector:@selector(response)]) {
		id resp = ((id (*)(id, SEL))objc_msgSend)(dataTask, @selector(response));
		if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			NSHTTPURLResponse *hresp = (NSHTTPURLResponse *)resp;
			long st = hresp.statusCode;
			if (st != 200) {
				NSDictionary *hdrs = hresp.allHeaderFields;
				id ctObj = dict_get_key_ci(hdrs, @"Content-Type");
				id srvObj = dict_get_key_ci(hdrs, @"Server");
				id raObj = dict_get_key_ci(hdrs, @"Retry-After");
				const char *ct = [ctObj isKindOfClass:[NSString class]] ? [(NSString *)ctObj UTF8String] : "";
				const char *srv = [srvObj isKindOfClass:[NSString class]] ? [(NSString *)srvObj UTF8String] : "";
				const char *ra = [raObj isKindOfClass:[NSString class]] ? [(NSString *)raObj UTF8String] : "";
				char preview[184];
				size_t len = data.length;
				size_t n = len < 180 ? len : 180;
				const uint8_t *bytes = (const uint8_t *)data.bytes;
				int has_at = 0;
				for (size_t i = 0; i < n && bytes != NULL; i++) {
					uint8_t c = bytes[i];
					if (c == '@') {
						has_at = 1;
					}
					if (c == '\r' || c == '\n') {
						preview[i] = ' ';
					} else if (c >= 0x20 && c <= 0x7e) {
						preview[i] = (char)c;
					} else {
						preview[i] = '.';
					}
				}
				preview[bytes != NULL ? n : 0] = '\0';
				if (has_at) {
					strlcpy(preview, "<REDACTED>", sizeof(preview));
				}
				say("hakios: anisette[akd]: AIASSession http=%ld len=%lu ct=%.40s srv=%.32s ra=%.16s body=[%s]\n",
				    st, (unsigned long)len, ct, srv, ra, preview);
			}
		}
	}
	if (g_orig_aias_did_data != NULL) {
		g_orig_aias_did_data(self, _cmd, session, dataTask, data);
	}
}

/* --- akd GSA header+cpd alignment & accountsd /auth/v1/native/fast rewrite --- */

static NSURLRequest *
rewrite_outbound_request(NSURLRequest *req)
{
	if (g_in_fetch || req == nil || req.URL == nil) {
		return req;
	}
	NSString *host = req.URL.host;
	NSString *path = req.URL.path;
	if (host == nil || path == nil) {
		return req;
	}

	if (g_is_store_auth &&
	    [host.lowercaseString isEqualToString:@"auth.itunes.apple.com"] &&
	    [req.HTTPMethod.uppercaseString isEqualToString:@"POST"] &&
	    [path isEqualToString:@"/auth/v1/native"]) {
		NSURLComponents *comps = [NSURLComponents componentsWithURL:req.URL resolvingAgainstBaseURL:NO];
		if (comps != nil) {
			comps.path = @"/auth/v1/native/fast";
			NSURL *newURL = comps.URL;
			if (newURL != nil) {
				NSMutableURLRequest *mreq = [req mutableCopy];
				mreq.URL = newURL;
				int has_sig = ([mreq valueForHTTPHeaderField:@"X-Apple-ActionSignature"].length > 0) ? 1 : 0;
				int has_gs = ([mreq valueForHTTPHeaderField:@"X-Apple-GS-Token"].length > 0) ? 1 : 0;
				int has_amd = ([mreq valueForHTTPHeaderField:@"X-Apple-AMD"].length > 0 &&
				    [mreq valueForHTTPHeaderField:@"X-Apple-AMD-M"].length > 0) ? 1 : 0;
				int has_md = ([mreq valueForHTTPHeaderField:@"X-Apple-I-MD"].length > 0 &&
				    [mreq valueForHTTPHeaderField:@"X-Apple-I-MD-M"].length > 0) ? 1 : 0;
				say("hakios: anisette[%s]: rewrite /auth/v1/native -> /auth/v1/native/fast has_sig=%d has_gs=%d has_amd=%d has_md=%d\n",
				    getprogname(), has_sig, has_gs, has_amd, has_md);
				return mreq;
			}
		}
		return req;
	}

	if (g_is_store_auth &&
	    [req.HTTPMethod.uppercaseString isEqualToString:@"POST"] &&
	    [path hasSuffix:@"/buyProduct"]) {
		NSDictionary *hdrs = req.allHTTPHeaderFields;
		id xtObj = dict_get_key_ci(hdrs, @"X-Token");
		id xdObj = dict_get_key_ci(hdrs, @"X-Dsid");
		int has_xtoken = ([xtObj isKindOfClass:[NSString class]] && [(NSString *)xtObj length] > 0) ? 1 : 0;
		unsigned long xt_len = [xtObj isKindOfClass:[NSString class]] ? (unsigned long)[(NSString *)xtObj length] : 0UL;
		int has_xdsid = ([xdObj isKindOfClass:[NSString class]] && [(NSString *)xdObj length] > 0) ? 1 : 0;
		int has_cookie = ([dict_get_key_ci(hdrs, @"Cookie") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"Cookie") length] > 0) ? 1 : 0;
		int has_sf = ([dict_get_key_ci(hdrs, @"X-Apple-Store-Front") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"X-Apple-Store-Front") length] > 0) ? 1 : 0;
		char qkeysBuf[84];
		qkeysBuf[0] = '\0';
		NSURLComponents *urlComps = [NSURLComponents componentsWithURL:req.URL resolvingAgainstBaseURL:NO];
		if (urlComps.queryItems.count > 0) {
			NSMutableArray *qnames = [NSMutableArray arrayWithCapacity:urlComps.queryItems.count];
			for (NSURLQueryItem *qi in urlComps.queryItems) {
				if (qi.name.length > 0) {
					[qnames addObject:qi.name];
				}
			}
			[qnames sortUsingSelector:@selector(compare:)];
			strlcpy(qkeysBuf, [[qnames componentsJoinedByString:@","] UTF8String], sizeof(qkeysBuf));
		}
		int has_sig = ([dict_get_key_ci(hdrs, @"X-Apple-ActionSignature") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"X-Apple-ActionSignature") length] > 0) ? 1 : 0;
		int has_amd = ([dict_get_key_ci(hdrs, @"X-Apple-AMD") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"X-Apple-AMD") length] > 0 &&
		    [dict_get_key_ci(hdrs, @"X-Apple-AMD-M") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"X-Apple-AMD-M") length] > 0) ? 1 : 0;
		int has_md = ([dict_get_key_ci(hdrs, @"X-Apple-I-MD") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"X-Apple-I-MD") length] > 0 &&
		    [dict_get_key_ci(hdrs, @"X-Apple-I-MD-M") isKindOfClass:[NSString class]] &&
		    [(NSString *)dict_get_key_ci(hdrs, @"X-Apple-I-MD-M") length] > 0) ? 1 : 0;
		NSString *dsidStr = [xdObj isKindOfClass:[NSString class]] ? (NSString *)xdObj : nil;
		bool enableKb = false, useHw6 = false, skipSig = false;
		read_kbsync_mode(&enableKb, &useHw6, &skipSig);
		int inj_xtoken = 0;
		int had_kbsync = 0;
		int inj_kbsync = 0;
		char keysBuf[160];
		keysBuf[0] = '\0';
		NSMutableURLRequest *mreq = nil;
		if (!has_xtoken && dsidStr.length > 0) {
			NSString *xt = load_store_xtoken_for_dsid(dsidStr);
			if (xt.length > 0) {
				mreq = [req mutableCopy];
				[mreq setValue:xt forHTTPHeaderField:@"X-Token"];
				inj_xtoken = 1;
			}
		}
		NSData *body = req.HTTPBody;
		if (body.length > 0 && body.length < 65536) {
			g_in_plist = 1;
			id pl = [NSPropertyListSerialization propertyListWithData:body
			                                                  options:NSPropertyListMutableContainersAndLeaves
			                                                   format:NULL
			                                                    error:nil];
			g_in_plist = 0;
			if ([pl isKindOfClass:[NSMutableDictionary class]]) {
				NSMutableDictionary *root = (NSMutableDictionary *)pl;
				NSArray *rk = [[root allKeys] sortedArrayUsingSelector:@selector(compare:)];
				NSMutableArray *knames = [NSMutableArray arrayWithCapacity:rk.count];
				for (id k in rk) {
					if ([k isKindOfClass:[NSString class]]) {
						[knames addObject:k];
					}
				}
				strlcpy(keysBuf, [[knames componentsJoinedByString:@","] UTF8String], sizeof(keysBuf));
				had_kbsync = (root[@"kbsync"] != nil) ? 1 : 0;
				NSString *guid = [root[@"guid"] isKindOfClass:[NSString class]] ? (NSString *)root[@"guid"] : nil;
				if (guid.length == 0) {
					NSURLComponents *comps = [NSURLComponents componentsWithURL:req.URL resolvingAgainstBaseURL:NO];
					for (NSURLQueryItem *qi in comps.queryItems) {
						if ([qi.name isEqualToString:@"guid"] && qi.value.length > 0) {
							guid = qi.value;
							break;
						}
					}
				}
				if (enableKb && !had_kbsync && dsidStr.length > 0) {
					NSString *kbB64 = fetch_kbsync_b64(dsidStr, useHw6 ? nil : guid);
					if (kbB64.length > 0) {
						root[@"kbsync"] = kbB64;
						NSData *newBody = [NSPropertyListSerialization dataWithPropertyList:root
						                                                             format:NSPropertyListXMLFormat_v1_0
						                                                            options:0
						                                                              error:nil];
						if (newBody.length > 0) {
							if (mreq == nil) {
								mreq = [req mutableCopy];
							}
							mreq.HTTPBody = newBody;
							[mreq setValue:[NSString stringWithFormat:@"%lu", (unsigned long)newBody.length]
							    forHTTPHeaderField:@"Content-Length"];
							inj_kbsync = 1;
						}
					}
				}
			}
		}
		NSData *finalBody = (mreq != nil && mreq.HTTPBody != nil) ? mreq.HTTPBody : body;
		int inj_sig = 0;
		if (!skipSig && finalBody.length > 0) {
			NSString *sigB64 = fetch_sapd_signature_b64(finalBody);
			if (sigB64.length > 0) {
				if (mreq == nil) {
					mreq = [req mutableCopy];
				}
				[mreq setValue:sigB64 forHTTPHeaderField:@"X-Apple-ActionSignature"];
				inj_sig = 1;
			}
		}
		unsigned long bodyLen = (unsigned long)finalBody.length;
		say("hakios: anisette[%s]: buyProduct has_xtoken=%d inj_xtoken=%d xt_len=%lu has_xdsid=%d has_sig=%d inj_sig=%d has_amd=%d has_md=%d had_kbsync=%d inj_kbsync=%d has_cookie=%d has_sf=%d qkeys=[%.80s] keys=[%.80s] body=%lu\n",
		    getprogname(), has_xtoken, inj_xtoken, xt_len, has_xdsid, has_sig, inj_sig, has_amd, has_md, had_kbsync, inj_kbsync, has_cookie, has_sf, qkeysBuf, keysBuf, bodyLen);
		return mreq != nil ? mreq : req;
	}

	if ((g_is_accountsd || g_is_preferences) &&
	    [host.lowercaseString isEqualToString:@"setup.icloud.com"] &&
	    ([path isEqualToString:@"/setup/iosbuddy/loginDelegates"] ||
	     [path isEqualToString:@"/setup/signin/v2/login"])) {
		NSDictionary *raw = fetch_anisette_dict();
		NSDictionary *md = standard_md_headers(raw);
		NSString *ci = gsa_client_info_from_raw(raw);
		NSString *did = gsa_device_id_from_raw(raw);
		if (raw != nil && md != nil && ci != nil && did != nil) {
			NSMutableURLRequest *mreq = [req mutableCopy];
			[mreq setValue:ci forHTTPHeaderField:@"X-MMe-Client-Info"];
			[mreq setValue:did forHTTPHeaderField:@"X-Mme-Device-Id"];
			[mreq setValue:did forHTTPHeaderField:@"Device-UDID"];
			[mreq setValue:did forHTTPHeaderField:@"X-Apple-I-Provisioning-Device-Id"];
			if (md[@"X-Apple-I-MD-LU"] != nil) {
				[mreq setValue:md[@"X-Apple-I-MD-LU"] forHTTPHeaderField:@"X-Apple-I-MD-LU"];
			}
			[mreq setValue:md[@"X-Apple-I-MD"] forHTTPHeaderField:@"X-Apple-MD"];
			[mreq setValue:md[@"X-Apple-I-MD-M"] forHTTPHeaderField:@"X-Apple-MD-M"];
			[mreq setValue:md[@"X-Apple-I-MD"] forHTTPHeaderField:@"X-Apple-I-MD"];
			[mreq setValue:md[@"X-Apple-I-MD-M"] forHTTPHeaderField:@"X-Apple-I-MD-M"];
			[mreq setValue:md[@"X-Apple-I-MD-RINFO"] forHTTPHeaderField:@"X-Apple-I-MD-RINFO"];
			say("hakios: anisette[%s]: aligned setup.icloud.com%s\n", getprogname(), path.UTF8String);
			return mreq;
		}
		return req;
	}

	if (!is_auth_ui_proc() || !is_gsa_host(host)) {
		return req;
	}

	NSMutableDictionary *root = nil;
	NSMutableDictionary *reqDict = nil;
	int hasCpd = 0;
	const char *opStr = "?";
	char reqKeysBuf[192];
	reqKeysBuf[0] = '\0';
	bool is_complete = false;
	NSData *body = req.HTTPBody;
	if (body.length > 0 && body.length < 65536) {
		g_in_plist = 1;
		id pl = [NSPropertyListSerialization propertyListWithData:body
		                                                  options:NSPropertyListMutableContainersAndLeaves
		                                                   format:NULL
		                                                    error:nil];
		g_in_plist = 0;
		if ([pl isKindOfClass:[NSMutableDictionary class]]) {
			root = (NSMutableDictionary *)pl;
			reqDict = [root[@"Request"] isKindOfClass:[NSMutableDictionary class]]
			    ? (NSMutableDictionary *)root[@"Request"] : nil;
			if (g_is_akd && reqDict != nil) {
				id opObj = reqDict[@"o"];
				if ([opObj isKindOfClass:[NSString class]]) {
					NSString *op = (NSString *)opObj;
					if ([op isEqualToString:@"complete"]) {
						is_complete = true;
					}
					if (op.length > 0 && op.length < 48 && ![op containsString:@"@"]) {
						opStr = op.UTF8String;
					}
				}
				NSArray *rk = [[reqDict allKeys] sortedArrayUsingSelector:@selector(compare:)];
				NSMutableArray *knames = [NSMutableArray arrayWithCapacity:rk.count];
				for (id k in rk) {
					if ([k isKindOfClass:[NSString class]]) {
						[knames addObject:k];
					}
				}
				strlcpy(reqKeysBuf, [[knames componentsJoinedByString:@","] UTF8String], sizeof(reqKeysBuf));
			}
		}
	}

	if (g_is_akd) {
		int64_t sleep_ms = 0;
		pthread_mutex_lock(&g_gsa_pace_mu);
		int64_t now = monotonic_ms();
		if (is_complete && g_gsa_last_ms != 0) {
			int64_t elapsed = now - g_gsa_last_ms;
			if (elapsed < 4000LL) {
				sleep_ms = 4000LL - elapsed;
			}
		}
		pthread_mutex_unlock(&g_gsa_pace_mu);
		if (sleep_ms > 0) {
			say("hakios: anisette[akd]: pacing op=complete sleep=%lldms\n", (long long)sleep_ms);
			usleep((useconds_t)(sleep_ms * 1000LL));
		}
		pthread_mutex_lock(&g_gsa_pace_mu);
		g_gsa_last_ms = monotonic_ms();
		pthread_mutex_unlock(&g_gsa_pace_mu);
	}

	NSDictionary *raw = fetch_anisette_dict();
	NSDictionary *md = standard_md_headers(raw);
	if (raw == nil || md == nil) {
		return req;
	}
	NSMutableURLRequest *mreq = [req mutableCopy];
	for (NSString *k in md) {
		if ([k isEqualToString:@"X-Apple-I-SRL-NO"]) {
			continue;
		}
		[mreq setValue:md[k] forHTTPHeaderField:k];
	}
	id srl = raw[@"X-Apple-I-SRL-NO"];
	if ([srl isKindOfClass:[NSString class]] && [(NSString *)srl length] > 0) {
		[mreq setValue:(NSString *)srl forHTTPHeaderField:@"X-Apple-I-SRL-NO"];
	} else {
		[mreq setValue:nil forHTTPHeaderField:@"X-Apple-I-SRL-NO"];
	}
	if (g_is_akd) {
		[mreq setValue:@HAKIOS_ANISETTE_GSA_UA forHTTPHeaderField:@"User-Agent"];
	}
	id ctime = raw[@"X-Apple-I-Client-Time"];
	if ([ctime isKindOfClass:[NSString class]] && [(NSString *)ctime length] > 0) {
		[mreq setValue:(NSString *)ctime forHTTPHeaderField:@"X-Apple-I-Client-Time"];
	}
	NSString *ci = gsa_client_info_from_raw(raw);
	if (ci != nil) {
		[mreq setValue:ci forHTTPHeaderField:@"X-MMe-Client-Info"];
	}
	NSString *did = gsa_device_id_from_raw(raw);
	if (did != nil) {
		[mreq setValue:did forHTTPHeaderField:@"X-Mme-Device-Id"];
		[mreq setValue:did forHTTPHeaderField:@"X-Apple-I-Provisioning-Device-Id"];
	}

	if (root != nil) {
		NSMutableDictionary *cpd = nil;
		if (reqDict != nil && [reqDict[@"cpd"] isKindOfClass:[NSMutableDictionary class]]) {
			cpd = (NSMutableDictionary *)reqDict[@"cpd"];
		} else if ([root[@"cpd"] isKindOfClass:[NSMutableDictionary class]]) {
			cpd = (NSMutableDictionary *)root[@"cpd"];
		}
		if (cpd != nil) {
			hasCpd = 1;
			align_cpd_dict(cpd, raw, md);
			NSData *newBody = [NSPropertyListSerialization dataWithPropertyList:root
			                                                             format:NSPropertyListXMLFormat_v1_0
			                                                            options:0
			                                                              error:nil];
			if (newBody.length > 0) {
				mreq.HTTPBody = newBody;
				[mreq setValue:[NSString stringWithFormat:@"%lu", (unsigned long)newBody.length]
				    forHTTPHeaderField:@"Content-Length"];
			}
		}
	}

	if (g_is_akd) {
		say("hakios: anisette[akd]: aligned %s%s has_cpd=%d op=%s req_keys=[%s] body=%lu\n",
		    host.UTF8String, path.UTF8String, hasCpd, opStr, reqKeysBuf, (unsigned long)mreq.HTTPBody.length);
	} else {
		say("hakios: anisette[%s]: aligned %s%s has_cpd=%d\n", getprogname(), host.UTF8String, path.UTF8String, hasCpd);
	}
	return mreq;
}

static NSURLSessionDataTask *(*g_orig_dt_cb)(id, SEL, NSURLRequest *, void (^)(NSData *, NSURLResponse *, NSError *));
static NSURLSessionDataTask *
hook_dt_cb(id self, SEL _cmd, NSURLRequest *req, void (^cb)(NSData *, NSURLResponse *, NSError *))
{
	NSURLRequest *eff = rewrite_outbound_request(req);
	if (cb != nil && eff.URL != nil && eff.URL.host != nil) {
		if (is_auth_ui_proc() && is_gsa_host(eff.URL.host)) {
			NSString *path = eff.URL.path ?: @"?";
			void (^origCb)(NSData *, NSURLResponse *, NSError *) = [cb copy];
			return g_orig_dt_cb(self, _cmd, eff, ^(NSData *data, NSURLResponse *resp, NSError *err) {
				long st = [resp isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse *)resp).statusCode : 0;
				say("hakios: anisette[%s]: GSA resp %s http=%ld bytes=%lu err=%ld\n",
				    getprogname(), path.UTF8String, st, (unsigned long)data.length, err ? (long)err.code : 0L);
				origCb(data, resp, err);
			});
		}
		if (g_is_store_auth && [eff.URL.host.lowercaseString isEqualToString:@"auth.itunes.apple.com"]) {
			NSString *path = eff.URL.path ?: @"?";
			void (^origCb)(NSData *, NSURLResponse *, NSError *) = [cb copy];
			return g_orig_dt_cb(self, _cmd, eff, ^(NSData *data, NSURLResponse *resp, NSError *err) {
				long st = [resp isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse *)resp).statusCode : 0;
				say("hakios: anisette[%s]: auth.itunes resp %s http=%ld bytes=%lu err=%ld\n",
				    getprogname(), path.UTF8String, st, (unsigned long)data.length, err ? (long)err.code : 0L);
				origCb(data, resp, err);
			});
		}
	}
	return g_orig_dt_cb(self, _cmd, eff, cb);
}

static NSURLSessionDataTask *(*g_orig_dt)(id, SEL, NSURLRequest *);
static NSURLSessionDataTask *
hook_dt(id self, SEL _cmd, NSURLRequest *req)
{
	NSURLRequest *eff = rewrite_outbound_request(req);
	return g_orig_dt(self, _cmd, eff);
}

/* --- Hook installer --- */

static int g_hook_svc_fetch;
static int g_hook_svc_legacy;
static int g_hook_svc_prov;
static int g_hook_svc_sync;
static int g_hook_svc_erase;
static int g_hook_svc_sync_call;
static int g_hook_nat_fetch;
static int g_hook_nat_legacy;
static int g_hook_nat_prov;
static int g_hook_nat_sync;
static int g_hook_nat_erase;
static int g_hook_ak_aps;
static int g_hook_ak_ci;
static int g_hook_ak_udid;
static int g_hook_plist;
static int g_hook_json;
static int g_hook_aias;
static int g_hook_aias_data;
static int g_hook_ctrl_sync;
static int g_hook_ctrl_comp;
static int g_hook_ctrl_fetch;
static int g_hook_ctrl_legacy;
static int g_hook_ams_hdrs;
static int g_hook_ams_prov;
static int g_hook_ams_sync;
static int g_hook_ams_decode;
static int g_hook_kb_import1;
static int g_hook_kb_import2;
static int g_hook_kb_import3;
static int g_hook_amsprom_finish;
static int g_hook_amsmprom_finish;
static int g_hook_amsmprom_cfinish_log;
static int g_hook_ak_auth_ctx;
static int g_hook_nsurl_cb;
static int g_hook_nsurl;

static void
swizzle_once(int *flag, Class cls, const char *selName, bool isClass, IMP repl, IMP *origOut, const char *tag)
{
	if (cls == Nil || __atomic_load_n(flag, __ATOMIC_ACQUIRE) != 0) {
		return;
	}
	SEL sel = sel_registerName(selName);
	Method m = isClass ? class_getClassMethod(cls, sel) : class_getInstanceMethod(cls, sel);
	if (m == NULL) {
		return;
	}
	int expect = 0;
	if (__atomic_compare_exchange_n(flag, &expect, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		IMP prev = method_getImplementation(m);
		if (origOut != NULL) {
			__atomic_store_n(origOut, prev, __ATOMIC_RELEASE);
		}
		method_setImplementation(m, repl);
		say("hakios: anisette[%s]: hooked %s\n", getprogname(), tag);
	}
}

static void
try_install_hooks(void)
{
	if (g_is_akd) {
		Class svc = objc_getClass("AKAnisetteProvisioningService");
		swizzle_once(&g_hook_svc_fetch, svc, "fetchAnisetteDataForContext:provisionIfNecessary:withCompletion:",
		    false, (IMP)hook_svc_fetch_ctx, (IMP *)&g_orig_svc_fetch_ctx, "AKAnisetteProvisioningService fetch");
		swizzle_once(&g_hook_svc_legacy, svc, "legacyAnisetteDataForContext:DSID:withCompletion:",
		    false, (IMP)hook_svc_legacy_ctx, (IMP *)&g_orig_svc_legacy_ctx, "AKAnisetteProvisioningService legacy");
		swizzle_once(&g_hook_svc_prov, svc, "provisionAnisetteForContext:withCompletion:",
		    false, (IMP)hook_svc_prov_ctx, (IMP *)&g_orig_svc_prov_ctx, "AKAnisetteProvisioningService prov");
		swizzle_once(&g_hook_svc_sync, svc, "syncAnisetteForContext:withSIMData:completion:",
		    false, (IMP)hook_svc_sync_ctx, (IMP *)&g_orig_svc_sync_ctx, "AKAnisetteProvisioningService syncSim");
		swizzle_once(&g_hook_svc_erase, svc, "eraseAnisetteForContext:withCompletion:",
		    false, (IMP)hook_svc_erase_ctx, (IMP *)&g_orig_svc_erase_ctx, "AKAnisetteProvisioningService erase");
		swizzle_once(&g_hook_svc_sync_call, svc, "anisetteDataWithError:",
		    false, (IMP)hook_ctrl_sync, (IMP *)&g_orig_ctrl_sync, "AKAnisetteProvisioningService sync");

		Class nat = objc_getClass("AKNativeAnisetteService");
		swizzle_once(&g_hook_nat_fetch, nat, "fetchAnisetteDataAndProvisionIfNecessary:withCompletion:",
		    false, (IMP)hook_nat_fetch, (IMP *)&g_orig_nat_fetch, "AKNativeAnisetteService fetch");
		swizzle_once(&g_hook_nat_legacy, nat, "legacyAnisetteDataForDSID:withCompletion:",
		    false, (IMP)hook_nat_legacy, (IMP *)&g_orig_nat_legacy, "AKNativeAnisetteService legacy");
		swizzle_once(&g_hook_nat_prov, nat, "provisionAnisetteWithCompletion:",
		    false, (IMP)hook_nat_prov, (IMP *)&g_orig_nat_prov, "AKNativeAnisetteService prov");
		swizzle_once(&g_hook_nat_sync, nat, "syncAnisetteWithSIMData:completion:",
		    false, (IMP)hook_nat_sync, (IMP *)&g_orig_nat_sync, "AKNativeAnisetteService sync");
		swizzle_once(&g_hook_nat_erase, nat, "eraseAnisetteWithCompletion:",
		    false, (IMP)hook_nat_erase, (IMP *)&g_orig_nat_erase, "AKNativeAnisetteService erase");

		Class pushSvc = objc_getClass("AKAppleIDPushHelperService");
		swizzle_once(&g_hook_ak_aps, pushSvc, "_publicAPSToken",
		    false, (IMP)hook_ak_aps_token, (IMP *)&g_orig_ak_aps_token, "AKAppleIDPushHelperService _publicAPSToken");

		Class plistCls = objc_getClass("NSPropertyListSerialization");
		swizzle_once(&g_hook_plist, plistCls, "propertyListWithData:options:format:error:",
		    true, (IMP)hook_plist_with_data, (IMP *)&g_orig_plist_with_data, "NSPropertyListSerialization propertyListWithData:");

		Class aias = objc_getClass("AIASSession");
		swizzle_once(&g_hook_aias, aias, "requestWithURL:data:clientInfo:proxiedClientInfo:companionClientInfo:teamId:clientId:additionalHeaders:",
		    false, (IMP)hook_aias_req, (IMP *)&g_orig_aias_req, "AIASSession requestWithURL:");
		swizzle_once(&g_hook_aias_data, aias, "URLSession:dataTask:didReceiveData:",
		    false, (IMP)hook_aias_did_data, (IMP *)&g_orig_aias_did_data, "AIASSession didReceiveData:");
	}

	if (g_is_accountsd || g_is_appstored) {
		Class plistCls = objc_getClass("NSPropertyListSerialization");
		swizzle_once(&g_hook_plist, plistCls, "propertyListWithData:options:format:error:",
		    true, (IMP)hook_plist_with_data, (IMP *)&g_orig_plist_with_data, "NSPropertyListSerialization propertyListWithData:");
		Class jsonCls = objc_getClass("NSJSONSerialization");
		swizzle_once(&g_hook_json, jsonCls, "JSONObjectWithData:options:error:",
		    true, (IMP)hook_json_with_data, (IMP *)&g_orig_json_with_data, "NSJSONSerialization JSONObjectWithData:");
	}

	if (is_auth_ui_proc()) {
		Class mreqCls = objc_getClass("NSMutableURLRequest");
		swizzle_once(&g_hook_ak_ci, mreqCls, "ak_addClientInfoHeader",
		    false, (IMP)hook_ak_add_ci, (IMP *)&g_orig_ak_add_ci, "NSMutableURLRequest ak_addClientInfoHeader");
		swizzle_once(&g_hook_ak_udid, mreqCls, "ak_addDeviceUDIDHeader",
		    false, (IMP)hook_ak_add_udid, (IMP *)&g_orig_ak_add_udid, "NSMutableURLRequest ak_addDeviceUDIDHeader");
	}

	if (g_is_akd || g_is_store_auth || g_is_preferences) {
		Class sess = objc_getClass("NSURLSession");
		swizzle_once(&g_hook_nsurl_cb, sess, "dataTaskWithRequest:completionHandler:",
		    false, (IMP)hook_dt_cb, (IMP *)&g_orig_dt_cb, "NSURLSession dataTaskWithRequest:cb:");
		swizzle_once(&g_hook_nsurl, sess, "dataTaskWithRequest:",
		    false, (IMP)hook_dt, (IMP *)&g_orig_dt, "NSURLSession dataTaskWithRequest:");
	}

	Class ctrl = objc_getClass("AKAnisetteProvisioningController");
	swizzle_once(&g_hook_ctrl_sync, ctrl, "anisetteDataWithError:",
	    false, (IMP)hook_ctrl_sync, (IMP *)&g_orig_ctrl_sync, "AKAnisetteProvisioningController sync");
	swizzle_once(&g_hook_ctrl_comp, ctrl, "anisetteDataWithCompletion:",
	    false, (IMP)hook_ctrl_completion, NULL, "AKAnisetteProvisioningController completion");
	swizzle_once(&g_hook_ctrl_fetch, ctrl, "fetchAnisetteDataAndProvisionIfNecessary:withCompletion:",
	    false, (IMP)hook_ctrl_fetch_prov, NULL, "AKAnisetteProvisioningController fetch");
	swizzle_once(&g_hook_ctrl_legacy, ctrl, "legacyAnisetteDataForDSID:withCompletion:",
	    false, (IMP)hook_ctrl_legacy, NULL, "AKAnisetteProvisioningController legacy");

	Class ams = objc_getClass("AMSAnisette");
	swizzle_once(&g_hook_ams_hdrs, ams, "headersForRequest:account:type:bag:",
	    true, (IMP)hook_ams_headers, (IMP *)&g_orig_ams_headers, "AMSAnisette headersForRequest:");
	Class amsProv = objc_getClass("AMSAnisetteProvisionTask");
	swizzle_once(&g_hook_ams_prov, amsProv, "performProvisioning",
	    false, (IMP)hook_ams_provision, (IMP *)&g_orig_ams_prov, "AMSAnisetteProvisionTask performProvisioning");
	Class amsSync = objc_getClass("AMSAnisetteSyncTask");
	swizzle_once(&g_hook_ams_sync, amsSync, "performSync",
	    false, (IMP)hook_ams_sync, (IMP *)&g_orig_ams_sync, "AMSAnisetteSyncTask performSync");
	if (g_is_appstored) {
		Class amsDec = objc_getClass("AMSURLResponseDecoder");
		swizzle_once(&g_hook_ams_decode, amsDec, "resultFromResult:error:",
		    false, (IMP)hook_ams_decode_result, (IMP *)&g_orig_ams_decode_result,
		    "AMSURLResponseDecoder resultFromResult:error:");
		Class amsKb = objc_getClass("AMSKeybag");
		swizzle_once(&g_hook_kb_import1, amsKb, "importKeybagWithData:error:",
		    false, (IMP)hook_kb_import_with_data, (IMP *)&g_orig_kb_import_with_data,
		    "AMSKeybag importKeybagWithData:error:");
		swizzle_once(&g_hook_kb_import2, amsKb, "importKeybagData:outError:",
		    false, (IMP)hook_kb_import_data_out, (IMP *)&g_orig_kb_import_data_out,
		    "AMSKeybag importKeybagData:outError:");
		swizzle_once(&g_hook_kb_import3, amsKb, "importDiversityBagWithData:error:",
		    false, (IMP)hook_kb_import_div, (IMP *)&g_orig_kb_import_div,
		    "AMSKeybag importDiversityBagWithData:error:");
	}
	if (g_is_store_auth) {
		Class amsProm = objc_getClass("AMSPromise");
		swizzle_once(&g_hook_amsprom_finish, amsProm, "finishWithResult:error:",
		    false, (IMP)hook_amsprom_finish, (IMP *)&g_orig_amsprom_finish,
		    "AMSPromise finishWithResult:error:");
		Class amsMProm = objc_getClass("AMSMutablePromise");
		swizzle_once(&g_hook_amsmprom_finish, amsMProm, "finishWithResult:error:",
		    false, (IMP)hook_amsmprom_finish, (IMP *)&g_orig_amsmprom_finish,
		    "AMSMutablePromise finishWithResult:error:");
		swizzle_once(&g_hook_amsmprom_cfinish_log, amsMProm,
		    "_finishPromise:withResult:error:logDuplicateFinishes:",
		    true, (IMP)hook_amsmprom_cfinish_log, (IMP *)&g_orig_amsmprom_cfinish_log,
		    "+AMSMutablePromise _finishPromise:withResult:error:logDuplicateFinishes:");
		Class akAuth = objc_getClass("AKAppleIDAuthenticationController");
		swizzle_once(&g_hook_ak_auth_ctx, akAuth, "authenticateWithContext:completion:",
		    false, (IMP)hook_ak_auth_ctx, (IMP *)&g_orig_ak_auth_ctx,
		    "AKAppleIDAuthenticationController authenticateWithContext:completion:");
	}
}

static void
on_image_added(const struct mach_header *mh, intptr_t slide)
{
	(void)mh;
	(void)slide;
	try_install_hooks();
}

/* --- Keychain access-control fallback without SEP/ACM --- */

static CFMutableDictionaryRef
strip_sep_access_control(CFDictionaryRef dict, bool addDefaultAccessible)
{
	if (dict == NULL) {
		return NULL;
	}
	CFMutableDictionaryRef m = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, dict);
	if (m == NULL) {
		return NULL;
	}
	CFDictionaryRemoveValue(m, kSecAttrAccessControl);
	CFDictionaryRemoveValue(m, kSecUseAuthenticationContext);
	CFTypeRef acc = CFDictionaryGetValue(m, kSecAttrAccessible);
	if (acc != NULL && CFEqual(acc, kSecAttrAccessibleWhenPasscodeSetThisDeviceOnly)) {
		CFDictionarySetValue(m, kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
	} else if (addDefaultAccessible && acc == NULL) {
		CFDictionarySetValue(m, kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
	}
	return m;
}

static OSStatus
hook_SecItemAdd(CFDictionaryRef attributes, CFTypeRef *result)
{
	OSStatus rc = SecItemAdd(attributes, result);
	if ((rc == errSecAuthFailed || rc == errSecInteractionNotAllowed) && attributes != NULL) {
		CFMutableDictionaryRef m = strip_sep_access_control(attributes, true);
		if (m != NULL) {
			OSStatus rc2 = SecItemAdd(m, result);
			CFRelease(m);
			say("hakios: anisette[%s]: SecItemAdd rc=%d -> retry(strip_acl) rc=%d\n",
			    getprogname(), (int)rc, (int)rc2);
			return rc2;
		}
	}
	return rc;
}

static OSStatus
hook_SecItemUpdate(CFDictionaryRef query, CFDictionaryRef attributesToUpdate)
{
	OSStatus rc = SecItemUpdate(query, attributesToUpdate);
	if ((rc == errSecAuthFailed || rc == errSecInteractionNotAllowed) &&
	    (query != NULL || attributesToUpdate != NULL)) {
		CFMutableDictionaryRef mq = strip_sep_access_control(query, false);
		CFMutableDictionaryRef ma = strip_sep_access_control(attributesToUpdate, false);
		OSStatus rc2 = SecItemUpdate(mq != NULL ? mq : query, ma != NULL ? ma : attributesToUpdate);
		if (mq != NULL) {
			CFRelease(mq);
		}
		if (ma != NULL) {
			CFRelease(ma);
		}
		say("hakios: anisette[%s]: SecItemUpdate rc=%d -> retry(strip_acl) rc=%d\n",
		    getprogname(), (int)rc, (int)rc2);
		return rc2;
	}
	return rc;
}

static const struct {
	const void *replacement;
	const void *replacee;
} g_secitem_interpose[] __attribute__((used, section("__DATA,__interpose"))) = {
	{ (const void *)hook_SecItemAdd, (const void *)SecItemAdd },
	{ (const void *)hook_SecItemUpdate, (const void *)SecItemUpdate },
};

__attribute__((constructor))
static void
hakios_anisette_init(void)
{
	const char *prog = getprogname();
	if (!is_target_prog(prog)) {
		return;
	}
	g_is_akd = (strcmp(prog, "akd") == 0);
	g_is_accountsd = (strcmp(prog, "accountsd") == 0);
	g_is_appstore = (strcmp(prog, "AppStore") == 0);
	g_is_appstored = (strcmp(prog, "appstored") == 0);
	g_is_store_auth = g_is_accountsd ||
	    strcmp(prog, "amsaccountsd") == 0 ||
	    strcmp(prog, "AppStore") == 0 ||
	    strcmp(prog, "appstored") == 0 ||
	    strcmp(prog, "itunesstored") == 0;
	g_is_preferences = (strcmp(prog, "Preferences") == 0);
	try_install_hooks();
	_dyld_register_func_for_add_image(on_image_added);
}
