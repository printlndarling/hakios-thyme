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
#include <errno.h>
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
#define HAKIOS_NACD_SIGN_URL          "http://127.0.0.1:19836/absinthe-sign"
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
static bool g_is_icloud_daemon;

static bool
is_auth_ui_proc(void)
{
	return g_is_akd || g_is_appstore || g_is_preferences;
}
static __thread int g_in_fetch;
static __thread int g_in_aias;
static __thread int g_in_aps_probe;
static __thread int g_in_plist;
static __thread int g_in_dd_fetch;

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
	    strcmp(prog, "itunesstored") == 0 ||
	    strcmp(prog, "cloudd") == 0 ||
	    strcmp(prog, "ind") == 0 ||
	    strcmp(prog, "familycircled") == 0 ||
	    strcmp(prog, "findmydeviced") == 0 ||
	    strcmp(prog, "remindd") == 0;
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
	if (gsaCi != nil) {
		dict_set_key_ci(mCpd, @"X-MMe-Client-Info", gsaCi);
		if (![gsaCi containsString:@"iPhone OS"]) {
			/* Apple GSA rejects iOS App Store capp/cbid under Mac ADI provisioning with ec=-29004. */
			dict_remove_key_ci(mCpd, @"capp");
			dict_remove_key_ci(mCpd, @"cbid");
		}
		dict_remove_key_ci(mCpd, @"papp");
		dict_remove_key_ci(mCpd, @"pbid");
	}
	id tz = raw[@"X-Apple-I-TimeZone"];
	if ([tz isKindOfClass:[NSString class]] && [(NSString *)tz length] > 0) {
		dict_set_key_ci(mCpd, @"X-Apple-I-TimeZone", tz);
	}
	id loc = raw[@"X-Apple-Locale"];
	if ([loc isKindOfClass:[NSString class]] && [(NSString *)loc length] > 0) {
		dict_set_key_ci(mCpd, @"X-Apple-Locale", loc);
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
fetch_kbsync_b64_ex(NSString *dsid, NSString *hwHex, NSString *__autoreleasing *guidOut)
{
	if (guidOut != NULL) {
		*guidOut = nil;
	}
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
	__block NSString *guidRes = nil;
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
				    id b64 = d[@"kbsync"];
				    if ([b64 isKindOfClass:[NSString class]] && [(NSString *)b64 length] > 0) {
					    result = [(NSString *)b64 copy];
				    }
				    id g = d[@"guid"];
				    if ([g isKindOfClass:[NSString class]] && [(NSString *)g length] > 0) {
					    guidRes = [(NSString *)g copy];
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
	if (guidOut != NULL) {
		*guidOut = guidRes;
	}
	return result;
}

static NSString *
fetch_kbsync_b64(NSString *dsid, NSString *hwHex)
{
	return fetch_kbsync_b64_ex(dsid, hwHex, NULL);
}

static NSDictionary *
fetch_md_headers_for_dsid(uint64_t dsid)
{
	if (g_in_fetch || dsid == 0ULL) {
		return nil;
	}
	char urlBuf[128];
	snprintf(urlBuf, sizeof(urlBuf), "%s/md?dsid=%llu",
	    HAKIOS_ANISETTE_BASE_URL, (unsigned long long)dsid);
	return standard_md_headers(fetch_anisette_url(urlBuf, "md_v1"));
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

static NSString *load_store_xtoken_for_dsid(NSString *dsidStr);

/* --- appstored: Variant B plaintext IPA DownloadDispatch + zero-VM auto_enroll --- */

#define RW_DD_ARMED_MARKER_PATH      "/private/var/containers/Bundle/Application/.rw_fpdec_armed"
#define RW_DD_REDOWNLOAD_URL         "https://downloaddispatch.itunes.apple.com/r/redownload"
#define RW_DD_UPDATE_PRODUCT_URL     "https://downloaddispatch.itunes.apple.com/up/updateProduct"
#define RW_DD_BUY_PRODUCT_PATH       "/WebObjects/MZBuy.woa/wa/buyProduct"
#define RW_DD_FINANCE_BUY_PATH       "/WebObjects/MZFinance.woa/wa/buyProduct"
#define RW_DD_CONFIGURATOR_UA        "Configurator/2.17 (Macintosh; OS X 15.2; 24C101) AppleWebKit/0620.1.16.11.6"
#define RW_DD_FALLBACK_IOS_UA        "appstored/1.0 iOS/16.5 model/iPhone14,2 hwp/t8110 build/20F66 (6; dt:256)"
#define RW_DD_SINF_DIR_PRIMARY       "/private/var/tmp"
#define RW_DD_SINF_MAX_BYTES         (512u * 1024u)
#define RW_DD_SINF_CACHE_MAX         16u

static pthread_mutex_t g_fp_enroll_mu = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_fp_enroll_last_ms;
static uint64_t g_fp_enroll_done_dsid;

static pthread_mutex_t g_dd_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_dd_dsid;
static NSString *g_dd_storefront;
static NSString *g_dd_xtoken;
static NSString *g_dd_buy_xtoken;
static NSString *g_dd_buy_host;
static NSMutableDictionary<NSString *, NSString *> *g_dd_cookies;
static NSMutableDictionary<NSString *, NSString *> *g_dd_buy_cookies;
static NSMutableDictionary<NSString *, NSString *> *g_dd_win_hdrs;
static NSDictionary *g_dd_win_body;
static NSString *g_dd_win_cookie_raw;
static NSString *g_dd_win_ua;
static NSString *g_dd_win_url;
static NSString *g_dd_win_guid;
static NSString *g_dd_win_guid_raw;

static pthread_mutex_t g_dd_sinf_mu = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSNumber *, NSData *> *g_dd_sinf_by_item;
static NSMutableArray<NSNumber *> *g_dd_sinf_item_lru;
static NSMutableDictionary<NSString *, NSData *> *g_dd_sinf_by_bundle;
static NSMutableArray<NSString *> *g_dd_sinf_bundle_lru;
static volatile uint32_t g_dd_sinf_tmp_seq;

static bool
dd_hdr_safe(const char *s, size_t maxLen)
{
	if (s == NULL || s[0] == '\0') return false;
	size_t n = 0;
	for (; s[n] != '\0'; n++) {
		unsigned char c = (unsigned char)s[n];
		if (c < 0x20u || c == 0x7fu) return false;
		if (n >= maxLen) return false;
	}
	return n > 0;
}

static uint64_t
dd_obj_u64(id obj)
{
	if ([obj isKindOfClass:[NSNumber class]]) {
		long long v = [(NSNumber *)obj longLongValue];
		return (v > 0) ? (uint64_t)v : 0ULL;
	}
	if ([obj isKindOfClass:[NSString class]]) {
		const char *s = [(NSString *)obj UTF8String];
		if (s != NULL && s[0] >= '0' && s[0] <= '9') {
			char *endp = NULL;
			unsigned long long v = strtoull(s, &endp, 10);
			if (endp != s && *endp == '\0') return (uint64_t)v;
		}
	}
	return 0ULL;
}

static bool
dd_is_buy_host(const char *h)
{
	if (h == NULL) return false;
	size_t n = strlen(h);
	if (strcasecmp(h, "buy.itunes.apple.com") == 0) return true;
	const char *suf = "-buy.itunes.apple.com";
	size_t sn = strlen(suf);
	return n > sn && strcasecmp(h + n - sn, suf) == 0;
}

static bool
dd_is_cookie_host_allowed(const char *h)
{
	if (h == NULL) return false;
	size_t n = strlen(h);
	const char *suf = ".itunes.apple.com";
	size_t sn = strlen(suf);
	return (n > sn && strcasecmp(h + n - sn, suf) == 0) ||
	    strcasecmp(h, "itunes.apple.com") == 0;
}

static bool
dd_is_buy_path(const char *p)
{
	if (p == NULL) return false;
	return strcmp(p, RW_DD_BUY_PRODUCT_PATH) == 0 ||
	    strcmp(p, RW_DD_FINANCE_BUY_PATH) == 0;
}

static bool
dd_is_thinning_hdr(const char *k)
{
	if (k == NULL) return false;
	return strncasecmp(k, "X-Apple-TA-", 11) == 0 ||
	    strcasecmp(k, "X-Apple-Device-Type") == 0;
}

static bool
dd_is_cloneable_hdr(const char *k)
{
	if (k == NULL || dd_is_thinning_hdr(k)) return false;
	if (strcasecmp(k, "Host") == 0 || strcasecmp(k, "Content-Length") == 0 ||
	    strcasecmp(k, "Connection") == 0 || strcasecmp(k, "Cookie") == 0 ||
	    strcasecmp(k, "User-Agent") == 0 || strcasecmp(k, "X-Apple-ActionSignature") == 0 ||
	    strcasecmp(k, "X-Apple-AMD") == 0 || strcasecmp(k, "X-Apple-AMD-M") == 0 ||
	    strcasecmp(k, "X-Apple-AMD-RINFO") == 0 || strcasecmp(k, "X-Apple-I-MD") == 0 ||
	    strcasecmp(k, "X-Apple-I-MD-M") == 0 || strcasecmp(k, "X-Apple-I-MD-RINFO") == 0 ||
	    strcasecmp(k, "X-Apple-I-MD-LU") == 0) {
		return false;
	}
	return strcasecmp(k, "X-Token") == 0 ||
	    strcasecmp(k, "X-Dsid") == 0 ||
	    strcasecmp(k, "iCloud-DSID") == 0 ||
	    strcasecmp(k, "X-Apple-GS-Token") == 0 ||
	    strcasecmp(k, "X-Apple-Store-Front") == 0 ||
	    strcasecmp(k, "X-Apple-ADSID") == 0 ||
	    strcasecmp(k, "X-Apple-Client-Versions") == 0 ||
	    strcasecmp(k, "X-Apple-Partner") == 0 ||
	    strcasecmp(k, "X-Apple-Connection-Type") == 0 ||
	    strcasecmp(k, "Accept-Language") == 0;
}

static void
dd_merge_cookie_header(NSMutableDictionary<NSString *, NSString *> *dst, NSString *hdr)
{
	if (dst == nil || hdr.length == 0) return;
	for (NSString *part in [hdr componentsSeparatedByString:@";"]) {
		NSString *tr = [part stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
		NSRange eq = [tr rangeOfString:@"="];
		if (eq.location == NSNotFound || eq.location == 0) continue;
		NSString *ck = [[tr substringToIndex:eq.location] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
		NSString *cv = [[tr substringFromIndex:eq.location + 1] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
		if (ck.length > 0 && ck.length <= 128 && dd_hdr_safe(cv.UTF8String, 8192u)) {
			dst[ck] = cv;
		}
	}
}

static void
dd_merge_cookies(NSMutableDictionary<NSString *, NSString *> *dst, NSArray<NSHTTPCookie *> *cookies)
{
	if (dst == nil || cookies == nil) return;
	for (NSHTTPCookie *c in cookies) {
		if (![c isKindOfClass:[NSHTTPCookie class]]) continue;
		if (c.name.length > 0 && c.name.length <= 128 &&
		    c.value.length > 0 && dd_hdr_safe(c.value.UTF8String, 8192u)) {
			dst[c.name] = c.value;
		}
	}
}

static void
dd_maybe_trigger_auto_enroll(uint64_t dsid, NSString *xToken, NSString *buyHost, NSString *storefront)
{
	if (!g_is_appstored || dsid == 0ULL || xToken.length == 0 || xToken.length > 4096) {
		return;
	}
	if (access(RW_DD_ARMED_MARKER_PATH, F_OK) == 0) {
		return;
	}
	int64_t nowMs = monotonic_ms();
	pthread_mutex_lock(&g_fp_enroll_mu);
	if (g_fp_enroll_done_dsid == dsid || (nowMs - g_fp_enroll_last_ms) < 60000LL) {
		pthread_mutex_unlock(&g_fp_enroll_mu);
		return;
	}
	g_fp_enroll_last_ms = nowMs;
	pthread_mutex_unlock(&g_fp_enroll_mu);

	NSString *tokCopy = [xToken copy];
	NSString *podCopy = nil;
	if (buyHost.length > 0) {
		NSRange r = [buyHost rangeOfString:@"-buy.itunes.apple.com" options:NSCaseInsensitiveSearch];
		if (r.location != NSNotFound && r.location > 0 && r.location <= 12) {
			podCopy = [[buyHost substringToIndex:r.location] copy];
		}
	}
	NSString *sfCopy = [storefront copy];

	dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
		@autoreleasepool {
			char baseBuf[256];
			configured_anisette_url(baseBuf, sizeof(baseBuf));
			if (!is_loopback_anisette_url(baseBuf)) {
				return;
			}
			NSString *baseStr = [NSString stringWithUTF8String:baseBuf];
			if ([baseStr hasSuffix:@"/"]) {
				baseStr = [baseStr substringToIndex:baseStr.length - 1];
			}
			NSURL *url = [NSURL URLWithString:[baseStr stringByAppendingString:@"/v1/fairplay/auto_enroll"]];
			if (url == nil) return;

			NSMutableDictionary *payload = [@{
				@"dsid": @(dsid),
				@"x_token": tokCopy,
			} mutableCopy];
			if (podCopy.length > 0) payload[@"pod"] = podCopy;
			if (sfCopy.length > 0) payload[@"storefront"] = sfCopy;
			NSData *body = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
			if (body.length == 0) return;

			NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
			                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
			                                               timeoutInterval:28.0];
			req.HTTPMethod = @"POST";
			req.HTTPBody = body;
			[req setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
			[req setValue:@"application/json" forHTTPHeaderField:@"Accept"];

			__block long status = 0;
			__block NSData *respData = nil;
			dispatch_semaphore_t sem = dispatch_semaphore_create(0);
			NSURLSessionDataTask *t = [anisette_session() dataTaskWithRequest:req
			    completionHandler:^(NSData *d, NSURLResponse *r, NSError *e) {
				    (void)e;
				    if ([r isKindOfClass:[NSHTTPURLResponse class]]) {
					    status = ((NSHTTPURLResponse *)r).statusCode;
				    }
				    respData = d;
				    dispatch_semaphore_signal(sem);
			    }];
			[t resume];
			if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)) != 0) {
				[t cancel];
			}
			if (status == 200 || status == 409) {
				pthread_mutex_lock(&g_fp_enroll_mu);
				g_fp_enroll_done_dsid = dsid;
				pthread_mutex_unlock(&g_fp_enroll_mu);
			}
			say("hakios: anisette[appstored]: zero-VM fp auto_enroll dsid=%llu pod=%.12s http=%ld bytes=%lu\n",
			    (unsigned long long)dsid,
			    podCopy != nil ? podCopy.UTF8String : "default",
			    status, (unsigned long)respData.length);
		}
	});
}

static bool
dd_extract_guid_clean(NSString *raw, char cleanOut[41], uint8_t tail4Out[4])
{
	if (raw.length == 0) return false;
	char buf[41];
	size_t n = 0;
	const char *s = raw.UTF8String;
	if (s == NULL) return false;
	for (size_t i = 0; s[i] != '\0'; i++) {
		char c = s[i];
		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
			if (n >= 40) return false;
			buf[n++] = (c >= 'a' && c <= 'f') ? (char)(c - ('a' - 'A')) : c;
		} else if (c != '-' && c != ':' && c != ' ') {
			return false;
		}
	}
	if (n != 12u && n != 24u && n != 32u && n != 40u) return false;
	buf[n] = '\0';
	if (cleanOut != NULL) memcpy(cleanOut, buf, n + 1u);
	if (tail4Out != NULL) {
		const char *t = buf + (n - 8u);
		for (size_t i = 0; i < 4u; i++) {
			unsigned v = 0;
			for (size_t j = 0; j < 2u; j++) {
				char ch = t[i * 2u + j];
				unsigned d = (ch >= '0' && ch <= '9') ? (unsigned)(ch - '0') : (unsigned)(ch - 'A' + 10);
				v = (v << 4) | d;
			}
			tail4Out[i] = (uint8_t)v;
		}
	}
	return true;
}

static void
dd_capture_request(NSURLRequest *req)
{
	if (!g_is_appstored || g_in_dd_fetch > 0 || req == nil || req.URL == nil) return;
	NSString *host = req.URL.host;
	NSString *path = req.URL.path;
	if (host == nil || !dd_is_cookie_host_allowed(host.UTF8String)) return;

	bool isBuyHost = dd_is_buy_host(host.UTF8String);
	bool isBuyProd = (path != nil && dd_is_buy_path(path.UTF8String));
	bool isBuyOrDl = isBuyHost || (path != nil && (isBuyProd || [path isEqualToString:@"/contentRestore"]));

	NSDictionary *hdrs = req.allHTTPHeaderFields;
	NSDictionary *parsedBody = nil;
	NSString *parsedGuid = nil;
	NSString *parsedGuidRaw = nil;
	if (isBuyOrDl && req.HTTPBody.length > 0 && req.HTTPBody.length <= 262144) {
		g_in_plist++;
		id pl = [NSPropertyListSerialization propertyListWithData:req.HTTPBody
		                                                  options:NSPropertyListImmutable
		                                                   format:NULL
		                                                    error:nil];
		g_in_plist--;
		if ([pl isKindOfClass:[NSDictionary class]]) {
			NSDictionary *bd = (NSDictionary *)pl;
			if (bd.count <= 64) parsedBody = [bd copy];
			if ([bd[@"guid"] isKindOfClass:[NSString class]]) {
				NSString *bg = (NSString *)bd[@"guid"];
				if (dd_hdr_safe(bg.UTF8String, 64u)) parsedGuidRaw = [bg copy];
				char cg[41];
				if (dd_extract_guid_clean(bg, cg, NULL)) {
					parsedGuid = [NSString stringWithUTF8String:cg];
				}
			}
		}
	}
	if (isBuyOrDl && parsedGuidRaw.length == 0) {
		NSURLComponents *uc = [NSURLComponents componentsWithURL:req.URL resolvingAgainstBaseURL:NO];
		for (NSURLQueryItem *qi in uc.queryItems) {
			if ([qi.name isEqualToString:@"guid"] && dd_hdr_safe(qi.value.UTF8String, 64u)) {
				parsedGuidRaw = [qi.value copy];
				char cg[41];
				if (dd_extract_guid_clean(qi.value, cg, NULL)) {
					parsedGuid = [NSString stringWithUTF8String:cg];
				}
				break;
			}
		}
	}

	uint64_t snapDsid = 0ULL;
	NSString *snapXtok = nil;
	NSString *snapHost = nil;
	NSString *snapSf = nil;

	pthread_mutex_lock(&g_dd_mu);
	if (g_dd_cookies == nil) g_dd_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
	if (g_dd_buy_cookies == nil) g_dd_buy_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
	if (g_dd_win_hdrs == nil) g_dd_win_hdrs = [NSMutableDictionary dictionaryWithCapacity:16];
	if (isBuyHost) {
		g_dd_buy_host = [host lowercaseString];
	}
	if (isBuyOrDl) {
		if (isBuyProd && req.URL.absoluteString.length > 0 && req.URL.absoluteString.length <= 512) {
			g_dd_win_url = [req.URL.absoluteString copy];
		}
		if (parsedGuid.length > 0) g_dd_win_guid = parsedGuid;
		if (parsedGuidRaw.length > 0) g_dd_win_guid_raw = parsedGuidRaw;
		if (parsedBody.count > 0 && (isBuyProd || parsedBody[@"salableAdamId"] != nil)) {
			g_dd_win_body = parsedBody;
		}
	}
	for (id ko in hdrs) {
		id vo = hdrs[ko];
		if (![ko isKindOfClass:[NSString class]] || ![vo isKindOfClass:[NSString class]]) continue;
		NSString *k = (NSString *)ko;
		NSString *v = (NSString *)vo;
		if ([k caseInsensitiveCompare:@"Cookie"] == NSOrderedSame) {
			dd_merge_cookie_header(g_dd_cookies, v);
			if (isBuyHost) {
				dd_merge_cookie_header(g_dd_buy_cookies, v);
				if (isBuyOrDl && dd_hdr_safe(v.UTF8String, 65536u)) {
					g_dd_win_cookie_raw = [v copy];
				}
			}
		} else if ([k caseInsensitiveCompare:@"User-Agent"] == NSOrderedSame) {
			if (isBuyOrDl && dd_hdr_safe(v.UTF8String, 512u)) {
				g_dd_win_ua = [v copy];
			}
		} else if ([k caseInsensitiveCompare:@"X-Token"] == NSOrderedSame) {
			if (dd_hdr_safe(v.UTF8String, 4096u)) {
				g_dd_xtoken = [v copy];
				if (isBuyHost) g_dd_buy_xtoken = [v copy];
			}
		} else if ([k caseInsensitiveCompare:@"X-Apple-Store-Front"] == NSOrderedSame) {
			if (dd_hdr_safe(v.UTF8String, 64u)) g_dd_storefront = [v copy];
		} else if ([k caseInsensitiveCompare:@"X-Dsid"] == NSOrderedSame ||
		           [k caseInsensitiveCompare:@"iCloud-DSID"] == NSOrderedSame) {
			uint64_t dv = dd_obj_u64(v);
			if (dv > 0ULL) {
				if (g_dd_dsid != 0ULL && dv != g_dd_dsid) {
					[g_dd_cookies removeAllObjects];
					[g_dd_buy_cookies removeAllObjects];
					[g_dd_win_hdrs removeAllObjects];
					g_dd_win_body = nil;
					g_dd_xtoken = nil;
					g_dd_buy_xtoken = nil;
					g_dd_win_cookie_raw = nil;
				}
				g_dd_dsid = dv;
			}
		}
		if (isBuyOrDl && dd_is_cloneable_hdr(k.UTF8String) && dd_hdr_safe(v.UTF8String, 4096u)) {
			dict_set_key_ci(g_dd_win_hdrs, k, v);
		}
	}
	snapDsid = g_dd_dsid;
	snapXtok = g_dd_buy_xtoken ?: g_dd_xtoken;
	snapHost = g_dd_buy_host;
	snapSf = g_dd_storefront;
	pthread_mutex_unlock(&g_dd_mu);

	if (snapDsid > 0ULL && snapXtok.length > 0) {
		dd_maybe_trigger_auto_enroll(snapDsid, snapXtok, snapHost, snapSf);
	}
}

static void
dd_capture_response(NSURLResponse *resp)
{
	if (!g_is_appstored || g_in_dd_fetch > 0 || ![resp isKindOfClass:[NSHTTPURLResponse class]]) return;
	NSHTTPURLResponse *hr = (NSHTTPURLResponse *)resp;
	NSURL *u = hr.URL;
	if (u == nil || u.host == nil || !dd_is_cookie_host_allowed(u.host.UTF8String)) return;
	NSDictionary *fields = hr.allHeaderFields;
	if (![fields isKindOfClass:[NSDictionary class]] || fields.count == 0) return;

	NSArray<NSHTTPCookie *> *cookies = [NSHTTPCookie cookiesWithResponseHeaderFields:fields forURL:u];
	bool isBuyHost = dd_is_buy_host(u.host.UTF8String);
	NSString *podHost = nil;
	NSString *respSf = nil;
	id podVal = dict_get_key_ci(fields, @"pod");
	if ([podVal isKindOfClass:[NSString class]]) {
		const char *ps = [(NSString *)podVal UTF8String];
		if (ps != NULL && ps[0] >= '0' && ps[0] <= '9' && strlen(ps) <= 8) {
			podHost = [NSString stringWithFormat:@"p%s-buy.itunes.apple.com", ps];
		}
	}
	id sfVal = dict_get_key_ci(fields, @"X-Set-Apple-Store-Front");
	if ([sfVal isKindOfClass:[NSString class]] && dd_hdr_safe([(NSString *)sfVal UTF8String], 64u)) {
		respSf = [(NSString *)sfVal copy];
	}

	pthread_mutex_lock(&g_dd_mu);
	if (g_dd_cookies == nil) g_dd_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
	if (g_dd_buy_cookies == nil) g_dd_buy_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
	dd_merge_cookies(g_dd_cookies, cookies);
	if (isBuyHost) dd_merge_cookies(g_dd_buy_cookies, cookies);
	if (podHost != nil) g_dd_buy_host = podHost;
	else if (isBuyHost) g_dd_buy_host = [u.host lowercaseString];
	if (respSf != nil) g_dd_storefront = respSf;
	pthread_mutex_unlock(&g_dd_mu);
}

static bool
dd_parse_asset_plist(NSData *data, const char *sourceTag,
    NSString *__autoreleasing *outURL, uint64_t *outFileSize,
    uint64_t *outUncompSize, NSArray<NSString *> *__autoreleasing *outChunkHashes,
    uint32_t *outChunkSize, NSData *__autoreleasing *outSinf,
    const char **outSourceTag, char *failOut, size_t failCap, size_t *dpLenOut)
{
	if (failOut != NULL && failCap > 0) strlcpy(failOut, "none", failCap);
	if (dpLenOut != NULL) *dpLenOut = 0u;
	if (data.length == 0) {
		if (failOut != NULL && failCap > 0) strlcpy(failOut, "empty", failCap);
		return false;
	}
	g_in_plist++;
	id plist = [NSPropertyListSerialization propertyListWithData:data options:0 format:NULL error:nil];
	g_in_plist--;
	if (![plist isKindOfClass:[NSDictionary class]]) {
		if (failOut != NULL && failCap > 0) strlcpy(failOut, "not_dict", failCap);
		return false;
	}
	NSDictionary *root = (NSDictionary *)plist;
	id ft = root[@"failureType"];
	if (([ft isKindOfClass:[NSString class]] && [(NSString *)ft length] > 0) ||
	    ([ft isKindOfClass:[NSNumber class]] && [(NSNumber *)ft longLongValue] != 0)) {
		if (failOut != NULL && failCap > 0) {
			snprintf(failOut, failCap, "ft_%s",
			    [ft isKindOfClass:[NSString class]] ? [(NSString *)ft UTF8String]
			    : [[(NSNumber *)ft stringValue] UTF8String]);
		}
		return false;
	}
	id stObj = root[@"status"];
	if ([stObj isKindOfClass:[NSNumber class]] && [(NSNumber *)stObj integerValue] != 0) {
		if (failOut != NULL && failCap > 0) snprintf(failOut, failCap, "st_%ld", (long)[(NSNumber *)stObj integerValue]);
		return false;
	}
	id songsObj = root[@"songList"];
	if (![songsObj isKindOfClass:[NSArray class]] || [(NSArray *)songsObj count] == 0) {
		if (failOut != NULL && failCap > 0) strlcpy(failOut, "no_songs", failCap);
		return false;
	}
	id firstObj = [(NSArray *)songsObj objectAtIndex:0];
	if (![firstObj isKindOfClass:[NSDictionary class]]) {
		if (failOut != NULL && failCap > 0) strlcpy(failOut, "bad_item", failCap);
		return false;
	}
	NSDictionary *item = (NSDictionary *)firstObj;
	NSString *urlStr = [item[@"URL"] isKindOfClass:[NSString class]] ? (NSString *)item[@"URL"] : nil;
	if (urlStr.length == 0 || ![urlStr.lowercaseString hasPrefix:@"https://"]) {
		if (failOut != NULL && failCap > 0) strlcpy(failOut, "bad_url", failCap);
		return false;
	}

	id dpObj = item[@"dpInfo"] != nil ? item[@"dpInfo"] : item[@"dp-info"];
	size_t topDpLen = [dpObj isKindOfClass:[NSData class]] ? (size_t)[(NSData *)dpObj length]
	    : ([dpObj isKindOfClass:[NSString class]] ? (size_t)[(NSString *)dpObj length] : 0u);
	NSData *sinfData = nil;
	size_t sinfDpLen = 0u;
	id sinfsObj = item[@"sinfs"];
	if ([sinfsObj isKindOfClass:[NSArray class]]) {
		for (id sEntry in (NSArray *)sinfsObj) {
			if (![sEntry isKindOfClass:[NSDictionary class]]) continue;
			NSDictionary *se = (NSDictionary *)sEntry;
			if (sinfData == nil && [se[@"sinf"] isKindOfClass:[NSData class]] && [(NSData *)se[@"sinf"] length] > 0) {
				sinfData = (NSData *)se[@"sinf"];
			}
			if (sinfDpLen == 0u) {
				id sdp = se[@"dpInfo"] != nil ? se[@"dpInfo"] : se[@"dp-info"];
				sinfDpLen = [sdp isKindOfClass:[NSData class]] ? (size_t)[(NSData *)sdp length]
				    : ([sdp isKindOfClass:[NSString class]] ? (size_t)[(NSString *)sdp length] : 0u);
			}
		}
	}
	size_t dpLen = (topDpLen > 0u) ? topDpLen : sinfDpLen;
	if (dpLenOut != NULL) *dpLenOut = dpLen;
	if (dpLen > 0u) {
		if (failOut != NULL && failCap > 0) strlcpy(failOut, "has_dpinfo", failCap);
		return false;
	}

	uint64_t fileSize = 0ULL;
	uint64_t uncompSize = 0ULL;
	if ([item[@"asset-info"] isKindOfClass:[NSDictionary class]]) {
		NSDictionary *ai = (NSDictionary *)item[@"asset-info"];
		fileSize = dd_obj_u64(ai[@"file-size"]);
		uncompSize = dd_obj_u64(ai[@"uncompressedSize"]) ?: dd_obj_u64(ai[@"uncompressed-size"]);
	}
	if (uncompSize == 0ULL) uncompSize = dd_obj_u64(item[@"uncompressedSize"]) ?: dd_obj_u64(item[@"uncompressed-size"]);
	if (uncompSize == 0ULL && [item[@"metadata"] isKindOfClass:[NSDictionary class]]) {
		NSDictionary *md = (NSDictionary *)item[@"metadata"];
		uncompSize = dd_obj_u64(md[@"uncompressedSize"]) ?: dd_obj_u64(md[@"uncompressed-size"]);
	}

	NSArray<NSString *> *chunkHashes = nil;
	uint32_t chunkSize = 0u;
	if ([item[@"chunks"] isKindOfClass:[NSDictionary class]]) {
		NSDictionary *cd = (NSDictionary *)item[@"chunks"];
		uint64_t csz = dd_obj_u64(cd[@"chunkSize"]);
		id hObj = cd[@"hashes"];
		if (csz > 0ULL && csz <= UINT32_MAX && [hObj isKindOfClass:[NSArray class]] && [(NSArray *)hObj count] > 0) {
			BOOL ok = YES;
			for (id h in (NSArray *)hObj) {
				if (![h isKindOfClass:[NSString class]] || [(NSString *)h length] < 32) {
					ok = NO;
					break;
				}
			}
			if (ok) {
				chunkHashes = (NSArray<NSString *> *)hObj;
				chunkSize = (uint32_t)csz;
			}
		}
	}

	if (outURL != NULL) *outURL = urlStr;
	if (outFileSize != NULL) *outFileSize = fileSize;
	if (outUncompSize != NULL) *outUncompSize = uncompSize;
	if (outChunkHashes != NULL) *outChunkHashes = chunkHashes;
	if (outChunkSize != NULL) *outChunkSize = chunkSize;
	if (outSinf != NULL) *outSinf = sinfData;
	if (outSourceTag != NULL) *outSourceTag = sourceTag;
	return true;
}

static NSData *
dd_post_plist(NSString *urlStr, NSDictionary<NSString *, NSString *> *headers,
    NSDictionary *bodyDict, bool signSapd, long *httpStatusOut)
{
	if (httpStatusOut != NULL) *httpStatusOut = 0;
	if (urlStr.length == 0 || bodyDict == nil) return nil;
	g_in_plist++;
	NSData *xml = [NSPropertyListSerialization dataWithPropertyList:bodyDict
	                                                          format:NSPropertyListXMLFormat_v1_0
	                                                         options:0
	                                                           error:nil];
	g_in_plist--;
	if (xml.length == 0) return nil;

	NSURL *u = [NSURL URLWithString:urlStr];
	if (u == nil) return nil;
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:u
	                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	                                               timeoutInterval:20.0];
	req.HTTPMethod = @"POST";
	req.HTTPBody = xml;
	for (NSString *k in headers) {
		if (!dd_is_thinning_hdr(k.UTF8String) && headers[k].length > 0) {
			[req setValue:headers[k] forHTTPHeaderField:k];
		}
	}
	[req setValue:@"application/x-apple-plist" forHTTPHeaderField:@"Content-Type"];
	if (signSapd) {
		NSString *sigB64 = fetch_sapd_signature_b64(xml);
		if (sigB64.length > 0) {
			[req setValue:sigB64 forHTTPHeaderField:@"X-Apple-ActionSignature"];
		}
	}

	g_in_dd_fetch++;
	__block long st = 0;
	__block NSData *respData = nil;
	dispatch_semaphore_t sem = dispatch_semaphore_create(0);
	NSURLSessionDataTask *t = [anisette_session() dataTaskWithRequest:req
	    completionHandler:^(NSData *d, NSURLResponse *r, NSError *e) {
		    (void)e;
		    if ([r isKindOfClass:[NSHTTPURLResponse class]]) {
			    st = ((NSHTTPURLResponse *)r).statusCode;
		    }
		    respData = d;
		    dispatch_semaphore_signal(sem);
	    }];
	[t resume];
	if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 22 * NSEC_PER_SEC)) != 0) {
		[t cancel];
	}
	g_in_dd_fetch--;
	if (httpStatusOut != NULL) *httpStatusOut = st;
	return respData;
}

static id
dd_find_itunes_account(uint64_t dsid)
{
	Class storeCls = objc_getClass("ACAccountStore");
	SEL sharedSel = sel_registerName("ams_sharedAccountStore");
	if (storeCls == Nil || ![(id)storeCls respondsToSelector:sharedSel]) return nil;
	id store = ((id (*)(id, SEL))objc_msgSend)((id)storeCls, sharedSel);
	if (store == nil) return nil;
	SEL allSel = sel_registerName("ams_iTunesAccounts");
	if (dsid != 0ULL && [store respondsToSelector:allSel]) {
		id accts = ((id (*)(id, SEL))objc_msgSend)(store, allSel);
		if ([accts isKindOfClass:[NSArray class]]) {
			for (id a in (NSArray *)accts) {
				if ([a respondsToSelector:sel_registerName("ams_DSID")]) {
					uint64_t ad = dd_obj_u64(((id (*)(id, SEL))objc_msgSend)(a, sel_registerName("ams_DSID")));
					if (ad == dsid) return a;
				}
			}
		}
	}
	SEL activeSel = sel_registerName("ams_activeiTunesAccount");
	return [store respondsToSelector:activeSel] ? ((id (*)(id, SEL))objc_msgSend)(store, activeSel) : nil;
}

static NSString *
dd_resolve_xtoken(id acct, NSString *dsidStr, NSString *buyXtok, NSString *anyXtok)
{
	if (buyXtok.length > 0 && dd_hdr_safe(buyXtok.UTF8String, 4096u)) return buyXtok;
	if (acct != nil) {
		if ([acct respondsToSelector:sel_registerName("ams_secureToken")]) {
			id t = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_secureToken"));
			if ([t isKindOfClass:[NSString class]] && dd_hdr_safe([(NSString *)t UTF8String], 4096u)) return (NSString *)t;
		}
		Class storeCls = objc_getClass("ACAccountStore");
		SEL sharedSel = sel_registerName("ams_sharedAccountStore");
		SEL secSel = sel_registerName("ams_secureTokenForAccount:");
		if (storeCls != Nil && [(id)storeCls respondsToSelector:sharedSel]) {
			id st = ((id (*)(id, SEL))objc_msgSend)((id)storeCls, sharedSel);
			if (st != nil && [st respondsToSelector:secSel]) {
				id t = ((id (*)(id, SEL, id))objc_msgSend)(st, secSel, acct);
				if ([t isKindOfClass:[NSString class]] && dd_hdr_safe([(NSString *)t UTF8String], 4096u)) return (NSString *)t;
			}
		}
	}
	if (dsidStr.length > 0) {
		NSString *ft = load_store_xtoken_for_dsid(dsidStr);
		if (ft.length > 0) return ft;
	}
	return (anyXtok.length > 0 && dd_hdr_safe(anyXtok.UTF8String, 4096u)) ? anyXtok : nil;
}

static bool
dd_fetch_plaintext_asset(uint64_t itemId, uint64_t evid, uint64_t dsidHint, NSString *sfHint,
    NSString *__autoreleasing *outURL, uint64_t *outFileSize, uint64_t *outUncompSize,
    NSArray<NSString *> *__autoreleasing *outChunkHashes, uint32_t *outChunkSize,
    NSData *__autoreleasing *outSinf, const char **outSourceTag)
{
	if (itemId == 0ULL || outURL == NULL) return false;
	if (outUncompSize != NULL) *outUncompSize = 0ULL;
	int64_t t0_ms = monotonic_ms();

	id acct = dd_find_itunes_account(dsidHint);
	uint64_t dsid = dsidHint;
	if (dsid == 0ULL && acct != nil && [acct respondsToSelector:sel_registerName("ams_DSID")]) {
		dsid = dd_obj_u64(((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_DSID")));
	}

	NSString *cachedSf = nil, *anyXtok = nil, *buyXtok = nil, *buyHost = nil;
	NSDictionary *snapGenCk = nil, *snapBuyCk = nil, *winHdrs = nil, *winBody = nil;
	NSString *winCkRaw = nil, *winUA = nil, *winURL = nil, *winGuid = nil, *winGuidRaw = nil;

	pthread_mutex_lock(&g_dd_mu);
	if (dsid == 0ULL) dsid = g_dd_dsid;
	cachedSf = g_dd_storefront;
	anyXtok = g_dd_xtoken;
	buyXtok = g_dd_buy_xtoken;
	buyHost = g_dd_buy_host;
	snapGenCk = g_dd_cookies ? [g_dd_cookies copy] : nil;
	snapBuyCk = g_dd_buy_cookies ? [g_dd_buy_cookies copy] : nil;
	winHdrs = g_dd_win_hdrs ? [g_dd_win_hdrs copy] : nil;
	winBody = g_dd_win_body;
	winCkRaw = g_dd_win_cookie_raw;
	winUA = g_dd_win_ua;
	winURL = g_dd_win_url;
	winGuid = g_dd_win_guid;
	winGuidRaw = g_dd_win_guid_raw;
	pthread_mutex_unlock(&g_dd_mu);

	if (dsid == 0ULL) {
		say("hakios: anisette[appstored]: DownloadDispatch skip item=%llu (no dsid)\n", (unsigned long long)itemId);
		return false;
	}
	NSString *dsidStr = [NSString stringWithFormat:@"%llu", (unsigned long long)dsid];
	NSString *xtok = dd_resolve_xtoken(acct, dsidStr, buyXtok, anyXtok);
	NSString *storefront = (sfHint.length > 0) ? sfHint : cachedSf;
	if (buyHost.length == 0) buyHost = @"buy.itunes.apple.com";

	NSString *devGuid = nil;
	Class devCls = objc_getClass("AMSDevice");
	if (devCls != Nil && [(id)devCls respondsToSelector:sel_registerName("deviceGUID")]) {
		id g = ((id (*)(id, SEL))objc_msgSend)((id)devCls, sel_registerName("deviceGUID"));
		if ([g isKindOfClass:[NSString class]]) devGuid = (NSString *)g;
	}
	NSString *rawPrefGuid = winGuidRaw.length > 0 ? winGuidRaw : devGuid;
	char cleanPrefGuid[41] = "";
	if (rawPrefGuid.length > 0) (void)dd_extract_guid_clean(rawPrefGuid, cleanPrefGuid, NULL);
	NSString *prefGuid = (winGuid.length > 0) ? winGuid
	    : (cleanPrefGuid[0] != '\0' ? [NSString stringWithUTF8String:cleanPrefGuid] : nil);
	NSString *usedGuid = nil;
	NSString *kbSession = fetch_kbsync_b64_ex(dsidStr, prefGuid, &usedGuid);
	NSString *storeGuid = nil;
	NSString *kbStore = fetch_kbsync_b64_ex(dsidStr, nil, &storeGuid);
	if (kbSession.length == 0) kbSession = kbStore;
	if (usedGuid.length == 0) usedGuid = storeGuid;
	if (kbSession.length == 0 || usedGuid.length == 0) {
		say("hakios: anisette[appstored]: DownloadDispatch skip item=%llu (no kbsync/guid)\n", (unsigned long long)itemId);
		return false;
	}
	NSString *effGuid = (rawPrefGuid.length > 0 && prefGuid.length == usedGuid.length) ? rawPrefGuid : usedGuid;

	NSDictionary *amd = fetch_store_amd_headers(false);
	NSDictionary *md = standard_md_headers(fetch_anisette_dict());

	/* Build effective Cookie header from NSHTTPCookieStorage, ACAccount, and captured wire cookies */
	NSMutableDictionary<NSString *, NSString *> *ckMap = [NSMutableDictionary dictionaryWithCapacity:24];
	NSURL *buyRootURL = [NSURL URLWithString:@"https://buy.itunes.apple.com/"];
	NSURL *hostURL = [NSURL URLWithString:[NSString stringWithFormat:@"https://%@/", buyHost]];
	NSHTTPCookieStorage *cs = [NSHTTPCookieStorage sharedHTTPCookieStorage];
	if (cs != nil) {
		if (buyRootURL != nil) dd_merge_cookies(ckMap, [cs cookiesForURL:buyRootURL]);
		if (hostURL != nil) dd_merge_cookies(ckMap, [cs cookiesForURL:hostURL]);
	}
	if (acct != nil && [acct respondsToSelector:sel_registerName("ams_cookiesForURL:")]) {
		if (buyRootURL != nil) dd_merge_cookies(ckMap, ((id (*)(id, SEL, id))objc_msgSend)(acct, sel_registerName("ams_cookiesForURL:"), buyRootURL));
		if (hostURL != nil) dd_merge_cookies(ckMap, ((id (*)(id, SEL, id))objc_msgSend)(acct, sel_registerName("ams_cookiesForURL:"), hostURL));
	}
	for (NSString *k in snapGenCk) ckMap[k] = snapGenCk[k];
	for (NSString *k in snapBuyCk) ckMap[k] = snapBuyCk[k];
	NSMutableString *ckHdr = [NSMutableString stringWithCapacity:512];
	for (NSString *k in ckMap) {
		if (ckHdr.length > 0) [ckHdr appendString:@"; "];
		[ckHdr appendFormat:@"%@=%@", k, ckMap[k]];
	}
	NSString *effCookie = (winCkRaw.length > 0) ? winCkRaw : ckHdr;

	NSString *effUA = winUA;
	if (effUA.length == 0) {
		Class procCls = objc_getClass("AMSProcessInfo");
		Class uaCls = objc_getClass("AMSUserAgent");
		if (procCls != Nil && uaCls != Nil &&
		    [(id)procCls respondsToSelector:sel_registerName("currentProcess")] &&
		    [(id)uaCls respondsToSelector:sel_registerName("userAgentForProcessInfo:")]) {
			id pi = ((id (*)(id, SEL))objc_msgSend)((id)procCls, sel_registerName("currentProcess"));
			id ua = (pi != nil) ? ((id (*)(id, SEL, id))objc_msgSend)((id)uaCls, sel_registerName("userAgentForProcessInfo:"), pi) : nil;
			if ([ua isKindOfClass:[NSString class]] && [(NSString *)ua length] > 0) effUA = (NSString *)ua;
		}
		if (effUA.length == 0) effUA = @RW_DD_FALLBACK_IOS_UA;
	}

	NSMutableDictionary<NSString *, NSString *> *cloneHdrs = [NSMutableDictionary dictionaryWithCapacity:24];
	if (winHdrs != nil) [cloneHdrs addEntriesFromDictionary:winHdrs];
	if (effUA.length > 0) dict_set_key_ci(cloneHdrs, @"User-Agent", effUA);
	if (effCookie.length > 0) dict_set_key_ci(cloneHdrs, @"Cookie", effCookie);
	if (xtok.length > 0 && dict_get_key_ci(cloneHdrs, @"X-Token") == nil) dict_set_key_ci(cloneHdrs, @"X-Token", xtok);
	if (dict_get_key_ci(cloneHdrs, @"X-Dsid") == nil) dict_set_key_ci(cloneHdrs, @"X-Dsid", dsidStr);
	if (storefront.length > 0 && dict_get_key_ci(cloneHdrs, @"X-Apple-Store-Front") == nil) {
		dict_set_key_ci(cloneHdrs, @"X-Apple-Store-Front", storefront);
	}
	if (amd != nil) {
		for (NSString *k in amd) dict_set_key_ci(cloneHdrs, k, amd[k]);
	}
	if (md != nil) {
		for (NSString *k in md) dict_set_key_ci(cloneHdrs, k, md[k]);
	}

	NSString *itemStr = [NSString stringWithFormat:@"%llu", (unsigned long long)itemId];
	NSString *evidStr = (evid > 0ULL) ? [NSString stringWithFormat:@"%llu", (unsigned long long)evid] : nil;
	NSString *baseBuyURL = [NSString stringWithFormat:@"https://%@%s?guid=%@", buyHost, RW_DD_BUY_PRODUCT_PATH, effGuid];
	char failBuf[32] = "";
	size_t dpLen = 0u;

	say("hakios: anisette[appstored]: DownloadDispatch ctx item=%llu evid=%llu host=%s raw_g=%lu pref_g=%lu used_g=%lu win_body=%lu xtok=%d ck=%lu\n",
	    (unsigned long long)itemId, (unsigned long long)evid, buyHost.UTF8String,
	    (unsigned long)rawPrefGuid.length, (unsigned long)prefGuid.length, (unsigned long)usedGuid.length,
	    (unsigned long)winBody.count, xtok.length > 0 ? 1 : 0, (unsigned long)effCookie.length);

	void (^logRespPreview)(const char *, long, NSData *, const char *, size_t) =
	    ^(const char *stage, long st, NSData *r, const char *f, size_t dpl) {
		char prev[140];
		size_t n = r.length < 130 ? r.length : 130;
		const uint8_t *bp = (const uint8_t *)r.bytes;
		for (size_t i = 0; i < n && bp != NULL; i++) {
			uint8_t c = bp[i];
			prev[i] = (c >= 0x20 && c <= 0x7e) ? (char)c : ' ';
		}
		prev[bp != NULL ? n : 0] = '\0';
		say("hakios: anisette[appstored]: DownloadDispatch %s miss item=%llu http=%ld fail=%s dp=%zu len=%lu body=[%s]\n",
		    stage, (unsigned long long)itemId, st, f, dpl, (unsigned long)r.length, prev);
	};

	NSMutableDictionary *(^buildBody)(BOOL, NSString *, NSString *) = ^(BOOL useWarm, NSString *pricingParam, NSString *corrSuf) {
		NSMutableDictionary *b = (useWarm && winBody.count > 0)
		    ? [winBody mutableCopy]
		    : [NSMutableDictionary dictionaryWithDictionary:@{
			@"appAdamId": itemStr,
			@"buyWithoutAuthorization": @"true",
			@"creditDisplay": @"",
			@"guid": effGuid,
			@"hasAskedToFulfillPreorder": @"true",
			@"hasDoneAgeCheck": @"true",
			@"kbsync": kbSession,
			@"needDiv": @"0",
			@"pg": @"default",
			@"price": @"0",
			@"pricingParameters": pricingParam ?: @"STDRDL",
			@"productType": @"C",
			@"salableAdamId": itemStr,
		}];
		b[@"salableAdamId"] = itemStr;
		b[@"appAdamId"] = itemStr;
		b[@"guid"] = effGuid;
		b[@"kbsync"] = kbSession;
		b[@"needDiv"] = @"0";
		if (pricingParam.length > 0) b[@"pricingParameters"] = pricingParam;
		if (evidStr.length > 0) b[@"appExtVrsId"] = evidStr;
		else [b removeObjectForKey:@"appExtVrsId"];
		[b removeObjectForKey:@"serialNumber"];
		if (b[@"mtEventTime"] != nil) {
			unsigned long long nowMs = (unsigned long long)time(NULL) * 1000ULL;
			b[@"mtEventTime"] = [b[@"mtEventTime"] isKindOfClass:[NSNumber class]]
			    ? (id)@(nowMs) : (id)[NSString stringWithFormat:@"%llu", nowMs];
		}
		if (corrSuf.length > 0 && [b[@"clientCorrelationKey"] isKindOfClass:[NSString class]]) {
			NSString *ock = (NSString *)b[@"clientCorrelationKey"];
			if (ock.length > 0 && ock.length + corrSuf.length <= 128) {
				b[@"clientCorrelationKey"] = [ock stringByAppendingString:corrSuf];
			}
		}
		return b;
	};

	/* Stage 6a: ClonedAppStoreBuy / AMSEncodedBuy on MZBuy (STDRDL + needDiv=0) */
	if ((monotonic_ms() - t0_ms) < 24000LL) {
		long st = 0;
		NSDictionary *b6a = buildBody(YES, @"STDRDL", @".r1");
		NSData *r = dd_post_plist(baseBuyURL, cloneHdrs, b6a, true, &st);
		if (st == 200 && dd_parse_asset_plist(r, winBody.count > 0 ? "ClonedAppStoreBuy" : "AMSEncodedBuy",
		        outURL, outFileSize, outUncompSize, outChunkHashes, outChunkSize, outSinf, outSourceTag,
		        failBuf, sizeof(failBuf), &dpLen)) {
			return true;
		}
		logRespPreview("stage6a", st, r, failBuf, dpLen);
	}

	/* Stage 6b: Clean iOS MZBuy body (no stale winBody telemetry) */
	if ((monotonic_ms() - t0_ms) < 24000LL) {
		long st = 0;
		NSDictionary *b6b = buildBody(NO, @"STDRDL", @".r2");
		NSData *r = dd_post_plist(baseBuyURL, cloneHdrs, b6b, true, &st);
		if (st == 200 && dd_parse_asset_plist(r, "CleanMZBuy",
		        outURL, outFileSize, outUncompSize, outChunkHashes, outChunkSize, outSinf, outSourceTag,
		        failBuf, sizeof(failBuf), &dpLen)) {
			return true;
		}
		logRespPreview("stage6b", st, r, failBuf, dpLen);
	}

	/* Stage 3: DownloadDispatch /r/redownload */
	if ((monotonic_ms() - t0_ms) < 24000LL) {
		long st = 0;
		NSMutableDictionary *b3 = [NSMutableDictionary dictionaryWithDictionary:@{
			@"creditDisplay": @"",
			@"guid": effGuid,
			@"salableAdamId": @(itemId),
			@"serialNumber": @"0",
		}];
		if (evidStr.length > 0) b3[@"appExtVrsId"] = evidStr;
		NSString *u3 = [NSString stringWithFormat:@"%s?guid=%@", RW_DD_REDOWNLOAD_URL, effGuid];
		NSData *r = dd_post_plist(u3, cloneHdrs, b3, false, &st);
		if (st == 200 && dd_parse_asset_plist(r, "Redownload",
		        outURL, outFileSize, outUncompSize, outChunkHashes, outChunkSize, outSinf, outSourceTag,
		        failBuf, sizeof(failBuf), &dpLen)) {
			return true;
		}
		logRespPreview("stage3", st, r, failBuf, dpLen);
	}

	/* Stage 4: DownloadDispatch /up/updateProduct */
	if (evidStr.length > 0 && (monotonic_ms() - t0_ms) < 24000LL) {
		long st = 0;
		NSDictionary *b4 = @{
			@"creditDisplay": @"",
			@"guid": effGuid,
			@"salableAdamId": @(itemId),
			@"serialNumber": @"0",
			@"appExtVrsId": evidStr,
		};
		NSString *u4 = [NSString stringWithFormat:@"%s?guid=%@", RW_DD_UPDATE_PRODUCT_URL, effGuid];
		NSData *r = dd_post_plist(u4, cloneHdrs, b4, false, &st);
		if (st == 200 && dd_parse_asset_plist(r, "UpdateProduct",
		        outURL, outFileSize, outUncompSize, outChunkHashes, outChunkSize, outSinf, outSourceTag,
		        failBuf, sizeof(failBuf), &dpLen)) {
			return true;
		}
		logRespPreview("stage4", st, r, failBuf, dpLen);
	}

	/* Stage 6c: MZFinance.woa/wa/buyProduct with iOS session */
	if ((monotonic_ms() - t0_ms) < 24000LL) {
		long st = 0;
		NSString *u6c = [NSString stringWithFormat:@"https://%@%s?guid=%@", buyHost, RW_DD_FINANCE_BUY_PATH, effGuid];
		NSDictionary *b6c = buildBody(NO, @"STDRDL", @".r3");
		NSData *r = dd_post_plist(u6c, cloneHdrs, b6c, true, &st);
		if (st == 200 && dd_parse_asset_plist(r, "ClonedFinanceBuy",
		        outURL, outFileSize, outUncompSize, outChunkHashes, outChunkSize, outSinf, outSourceTag,
		        failBuf, sizeof(failBuf), &dpLen)) {
			return true;
		}
		logRespPreview("stage6c", st, r, failBuf, dpLen);
	}

	/* Stage 5: ConfiguratorBuy fallback on MZFinance.woa/wa/buyProduct */
	if (storeGuid.length > 0 && kbStore.length > 0 && (monotonic_ms() - t0_ms) < 24000LL) {
		uint8_t tail4[4] = { 0, 0, 0, 0 };
		char cleanStoreGuid[41] = "";
		if (dd_extract_guid_clean(storeGuid, cleanStoreGuid, tail4)) {
			uint8_t ser[9];
			ser[0] = (uint8_t)(tail4[0] ^ 0xA5u);
			ser[1] = (uint8_t)(tail4[1] ^ 0x5Au);
			ser[2] = (uint8_t)(tail4[2] ^ 0x3Cu);
			ser[3] = (uint8_t)(tail4[3] ^ 0xC3u);
			ser[4] = 0x52u; ser[5] = 0x57u; ser[6] = 0x44u; ser[7] = 0x32u; ser[8] = 0x36u;
			NSString *serB64 = [[NSData dataWithBytes:ser length:sizeof(ser)] base64EncodedStringWithOptions:0];
			NSMutableDictionary<NSString *, NSString *> *h5 = [cloneHdrs mutableCopy];
			dict_set_key_ci(h5, @"User-Agent", @RW_DD_CONFIGURATOR_UA);
			NSString *sg = [NSString stringWithUTF8String:cleanStoreGuid];
			NSMutableDictionary *b5 = [NSMutableDictionary dictionaryWithDictionary:@{
				@"buyWithoutAuthorization": @"true",
				@"creditDisplay": @"",
				@"guid": sg,
				@"hasAskedToFulfillPreorder": @"true",
				@"hasDoneAgeCheck": @"true",
				@"kbsync": kbStore,
				@"needDiv": @"0",
				@"pricingParameters": @"STDRDL",
				@"productType": @"C",
				@"salableAdamId": itemStr,
				@"serialNumber": serB64 ?: @"",
			}];
			if (evidStr.length > 0) b5[@"appExtVrsId"] = evidStr;
			long st = 0;
			NSString *u5 = [NSString stringWithFormat:@"https://%@%s?guid=%@", buyHost, RW_DD_FINANCE_BUY_PATH, sg];
			NSData *r = dd_post_plist(u5, h5, b5, true, &st);
			if (st == 200 && dd_parse_asset_plist(r, "ConfiguratorBuy",
			        outURL, outFileSize, outUncompSize, outChunkHashes, outChunkSize, outSinf, outSourceTag,
			        failBuf, sizeof(failBuf), &dpLen)) {
				return true;
			}
			say("hakios: anisette[appstored]: DownloadDispatch stage5 miss item=%llu http=%ld fail=%s dp=%zu\n",
			    (unsigned long long)itemId, st, failBuf, dpLen);
		}
	}
	return false;
}

static void
dd_sinf_cache_store(uint64_t itemId, NSString *bundleId, NSData *sinfData)
{
	if (!g_is_appstored || sinfData.length == 0 || sinfData.length > RW_DD_SINF_MAX_BYTES) return;
	NSData *cp = [sinfData copy];
	if (cp == nil) return;

	pthread_mutex_lock(&g_dd_sinf_mu);
	if (itemId > 0ULL) {
		if (g_dd_sinf_by_item == nil) {
			g_dd_sinf_by_item = [NSMutableDictionary dictionaryWithCapacity:8];
			g_dd_sinf_item_lru = [NSMutableArray arrayWithCapacity:8];
		}
		NSNumber *k = @(itemId);
		g_dd_sinf_by_item[k] = cp;
		[g_dd_sinf_item_lru removeObject:k];
		[g_dd_sinf_item_lru addObject:k];
		while (g_dd_sinf_item_lru.count > RW_DD_SINF_CACHE_MAX) {
			NSNumber *ev = g_dd_sinf_item_lru.firstObject;
			[g_dd_sinf_item_lru removeObjectAtIndex:0];
			if (ev != nil) [g_dd_sinf_by_item removeObjectForKey:ev];
		}
	}
	if (bundleId.length > 0 && bundleId.length <= 256) {
		if (g_dd_sinf_by_bundle == nil) {
			g_dd_sinf_by_bundle = [NSMutableDictionary dictionaryWithCapacity:8];
			g_dd_sinf_bundle_lru = [NSMutableArray arrayWithCapacity:8];
		}
		NSString *bk = [bundleId copy];
		g_dd_sinf_by_bundle[bk] = cp;
		[g_dd_sinf_bundle_lru removeObject:bk];
		[g_dd_sinf_bundle_lru addObject:bk];
		while (g_dd_sinf_bundle_lru.count > RW_DD_SINF_CACHE_MAX) {
			NSString *ev = g_dd_sinf_bundle_lru.firstObject;
			[g_dd_sinf_bundle_lru removeObjectAtIndex:0];
			if (ev != nil) [g_dd_sinf_by_bundle removeObjectForKey:ev];
		}
	}
	pthread_mutex_unlock(&g_dd_sinf_mu);

	if (itemId > 0ULL) {
		char path[128], tmpPath[160];
		uint32_t seq = __atomic_fetch_add(&g_dd_sinf_tmp_seq, 1u, __ATOMIC_RELAXED);
		snprintf(path, sizeof(path), "%s/rw_sinf_%llu.bin", RW_DD_SINF_DIR_PRIMARY, (unsigned long long)itemId);
		snprintf(tmpPath, sizeof(tmpPath), "%s.tmp.%ld.%u", path, (long)getpid(), (unsigned)seq);
		int fd = open(tmpPath, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd >= 0) {
			const uint8_t *p = (const uint8_t *)cp.bytes;
			size_t off = 0, len = cp.length;
			bool ok = true;
			while (off < len) {
				ssize_t nw = write(fd, p + off, len - off);
				if (nw < 0 && errno == EINTR) continue;
				if (nw <= 0) { ok = false; break; }
				off += (size_t)nw;
			}
			if (close(fd) != 0) ok = false;
			if (!ok || rename(tmpPath, path) != 0) (void)unlink(tmpPath);
		}
	}
}

static NSData *
dd_sinf_cache_load(uint64_t itemId, NSString *bundleId, const char **srcOut)
{
	if (srcOut != NULL) *srcOut = "none";
	if (!g_is_appstored) return nil;
	pthread_mutex_lock(&g_dd_sinf_mu);
	if (itemId > 0ULL && g_dd_sinf_by_item != nil) {
		NSData *f = g_dd_sinf_by_item[@(itemId)];
		if (f.length > 0 && f.length <= RW_DD_SINF_MAX_BYTES) {
			if (srcOut != NULL) *srcOut = "mem_item";
			pthread_mutex_unlock(&g_dd_sinf_mu);
			return f;
		}
	}
	pthread_mutex_unlock(&g_dd_sinf_mu);

	if (itemId > 0ULL) {
		char path[128];
		snprintf(path, sizeof(path), "%s/rw_sinf_%llu.bin", RW_DD_SINF_DIR_PRIMARY, (unsigned long long)itemId);
		struct stat st;
		if (lstat(path, &st) == 0 && S_ISREG(st.st_mode) &&
		    st.st_size > 0 && (size_t)st.st_size <= RW_DD_SINF_MAX_BYTES) {
			NSData *disk = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
			if (disk.length > 0 && disk.length <= RW_DD_SINF_MAX_BYTES) {
				if (srcOut != NULL) *srcOut = "disk_tmp";
				return disk;
			}
		}
	}

	pthread_mutex_lock(&g_dd_sinf_mu);
	if (bundleId.length > 0 && g_dd_sinf_by_bundle != nil) {
		NSData *f = g_dd_sinf_by_bundle[bundleId];
		if (f.length > 0 && f.length <= RW_DD_SINF_MAX_BYTES) {
			if (srcOut != NULL) *srcOut = "mem_bid";
			pthread_mutex_unlock(&g_dd_sinf_mu);
			return f;
		}
	}
	pthread_mutex_unlock(&g_dd_sinf_mu);
	return nil;
}

static id
dd_get_ivar(id obj, const char *name)
{
	if (obj == nil || name == NULL) return nil;
	Class cls = object_getClass(obj);
	Ivar iv = (cls != Nil) ? class_getInstanceVariable(cls, name) : NULL;
	return (iv != NULL) ? object_getIvar(obj, iv) : nil;
}

static void (*g_orig_app_dl_main)(id, SEL);
static __thread int g_in_app_dl;
static void (*g_orig_app_inst_main)(id, SEL);
static __thread int g_in_app_inst;

static void
hook_app_dl_main(id self, SEL _cmd)
{
	if (!g_is_appstored || g_in_app_dl > 0 || self == nil) {
		if (g_orig_app_dl_main != NULL) g_orig_app_dl_main(self, _cmd);
		return;
	}
	g_in_app_dl++;
	@autoreleasepool {
		id pkg = dd_get_ivar(self, "_package");
		id install = dd_get_ivar(self, "_install");
		id pkgPropsObj = dd_get_ivar(pkg, "_propertyValues");
		id instPropsObj = dd_get_ivar(install, "_propertyValues");
		if ([pkgPropsObj isKindOfClass:[NSDictionary class]] &&
		    [instPropsObj isKindOfClass:[NSDictionary class]]) {
			NSDictionary *pkgProps = (NSDictionary *)pkgPropsObj;
			NSDictionary *instProps = (NSDictionary *)instPropsObj;
			id dpObj = pkgProps[@"dp_info"];
			size_t dpLen = [dpObj isKindOfClass:[NSData class]] ? (size_t)[(NSData *)dpObj length] : 0u;
			uint64_t itemId = dd_obj_u64(instProps[@"item_id"]) ?: dd_obj_u64(instProps[@"adam_id"]);
			char cfgUrl[256];
			configured_anisette_url(cfgUrl, sizeof(cfgUrl));
			if (dpLen > 0u && itemId > 0ULL && is_loopback_anisette_url(cfgUrl)) {
				uint64_t evid = dd_obj_u64(instProps[@"evid"])
				    ?: dd_obj_u64(pkgProps[@"evid"])
				    ?: dd_obj_u64(instProps[@"store_software_version_id"])
				    ?: dd_obj_u64(instProps[@"external_version_id"]);
				uint64_t dsid = dd_obj_u64(instProps[@"account_id"]) ?: dd_obj_u64(instProps[@"dsid"]);
				NSString *sf = [instProps[@"storefront"] isKindOfClass:[NSString class]]
				    ? (NSString *)instProps[@"storefront"] : nil;
				NSString *assetURL = nil;
				uint64_t fileSize = 0ULL, uncompSize = 0ULL;
				NSArray<NSString *> *chunkHashes = nil;
				uint32_t chunkSize = 0u;
				NSData *sinfData = nil;
				const char *sourceTag = NULL;
				if (dd_fetch_plaintext_asset(itemId, evid, dsid, sf,
				        &assetURL, &fileSize, &uncompSize, &chunkHashes, &chunkSize, &sinfData, &sourceTag)) {
					NSURL *newURL = [NSURL URLWithString:assetURL];
					if (newURL != nil) {
						NSMutableDictionary *mut = [pkgPropsObj isKindOfClass:[NSMutableDictionary class]]
						    ? (NSMutableDictionary *)pkgPropsObj
						    : [pkgProps mutableCopy];
						uint64_t oldDisk = dd_obj_u64(mut[@"disk_usage"]);
						uint64_t baseDisk = (uncompSize > fileSize) ? uncompSize : fileSize;
						uint64_t newDisk = (baseDisk > oldDisk) ? baseDisk : oldDisk;
						mut[@"package_url"] = newURL;
						[mut removeObjectForKey:@"dp_info"];
						[mut removeObjectForKey:@"clear_hash_array"];
						[mut removeObjectForKey:@"data_promise_id"];
						[mut removeObjectForKey:@"variant_id"];
						[mut removeObjectForKey:@"bytes_offset"];
						[mut removeObjectForKey:@"bytes_remaining"];
						[mut removeObjectForKey:@"delta_algorithm"];
						mut[@"compression"] = @0;
						mut[@"streaming_zip"] = @0;
						if (fileSize > 0ULL) mut[@"bytes_total"] = @(fileSize);
						else [mut removeObjectForKey:@"bytes_total"];
						if (newDisk > 0ULL) mut[@"disk_usage"] = @(newDisk);
						if (chunkHashes.count > 0 && chunkSize > 0u) {
							mut[@"hash_array"] = chunkHashes;
							mut[@"hash_size"] = @(chunkSize);
							mut[@"hash_type"] = @1;
						} else {
							[mut removeObjectForKey:@"hash_array"];
							[mut removeObjectForKey:@"hash_size"];
							[mut removeObjectForKey:@"hash_type"];
						}
						if (sinfData.length > 0) {
							mut[@"sinf"] = sinfData;
							NSString *bid = [instProps[@"bundle_id"] isKindOfClass:[NSString class]]
							    ? (NSString *)instProps[@"bundle_id"] : nil;
							dd_sinf_cache_store(itemId, bid, sinfData);
						}
						if (mut != pkgPropsObj) {
							Class pkgCls = object_getClass(pkg);
							Ivar pvIv = (pkgCls != Nil) ? class_getInstanceVariable(pkgCls, "_propertyValues") : NULL;
							if (pvIv != NULL) object_setIvar(pkg, pvIv, mut);
						}
						say("hakios: anisette[appstored]: Variant B IPA rewrite OK (src=%s item=%llu bytes=%llu chunks=%lu sinf=%lu)\n",
						    sourceTag ? sourceTag : "?", (unsigned long long)itemId,
						    (unsigned long long)fileSize, (unsigned long)chunkHashes.count, (unsigned long)sinfData.length);
					}
				}
			}
		}
	}
	g_in_app_dl--;
	if (g_orig_app_dl_main != NULL) g_orig_app_dl_main(self, _cmd);
}

static void
hook_app_inst_main(id self, SEL _cmd)
{
	if (!g_is_appstored || g_in_app_inst > 0 || self == nil) {
		if (g_orig_app_inst_main != NULL) g_orig_app_inst_main(self, _cmd);
		return;
	}
	g_in_app_inst++;
	@autoreleasepool {
		id pkg = dd_get_ivar(self, "_package");
		id install = dd_get_ivar(self, "_install");
		id pkgPropsObj = dd_get_ivar(pkg, "_propertyValues");
		id instPropsObj = dd_get_ivar(install, "_propertyValues");
		if ([pkgPropsObj isKindOfClass:[NSDictionary class]] &&
		    [instPropsObj isKindOfClass:[NSDictionary class]]) {
			NSDictionary *pkgProps = (NSDictionary *)pkgPropsObj;
			NSDictionary *instProps = (NSDictionary *)instPropsObj;
			uint64_t itemId = dd_obj_u64(instProps[@"item_id"]) ?: dd_obj_u64(instProps[@"adam_id"]);
			NSString *bid = [instProps[@"bundle_id"] isKindOfClass:[NSString class]]
			    ? (NSString *)instProps[@"bundle_id"] : nil;
			const char *cacheSrc = "none";
			NSData *cachedSinf = dd_sinf_cache_load(itemId, bid, &cacheSrc);
			if (cachedSinf.length > 0) {
				NSMutableDictionary *mut = [pkgPropsObj isKindOfClass:[NSMutableDictionary class]]
				    ? (NSMutableDictionary *)pkgPropsObj
				    : [pkgProps mutableCopy];
				if (mut != nil) {
					mut[@"sinf"] = cachedSinf;
					[mut removeObjectForKey:@"dp_info"];
					if (mut != pkgPropsObj) {
						Class pkgCls = object_getClass(pkg);
						Ivar pvIv = (pkgCls != Nil) ? class_getInstanceVariable(pkgCls, "_propertyValues") : NULL;
						if (pvIv != NULL) object_setIvar(pkg, pvIv, mut);
					}
					say("hakios: anisette[appstored]: AppInstallInstallTask injected SINF (item=%llu sinf=%lu src=%s)\n",
					    (unsigned long long)itemId, (unsigned long)cachedSinf.length, cacheSrc);
				}
			}
		}
	}
	g_in_app_inst--;
	if (g_orig_app_inst_main != NULL) g_orig_app_inst_main(self, _cmd);
}

/* --- appstored: log sanitized non-200 buyProduct response bodies --- */

static id (*g_orig_ams_decode_result)(id, SEL, id, NSError **);
static id
hook_ams_decode_result(id self, SEL _cmd, id result, NSError **err)
{
	if (g_is_appstored && g_in_dd_fetch == 0 && result != nil &&
	    [result respondsToSelector:sel_registerName("response")] &&
	    [result respondsToSelector:sel_registerName("data")]) {
		if ([result respondsToSelector:sel_registerName("task")]) {
			id taskObj = ((id (*)(id, SEL))objc_msgSend)(result, sel_registerName("task"));
			if (taskObj != nil) {
				if ([taskObj respondsToSelector:sel_registerName("originalRequest")]) {
					dd_capture_request(((id (*)(id, SEL))objc_msgSend)(taskObj, sel_registerName("originalRequest")));
				}
				if ([taskObj respondsToSelector:sel_registerName("currentRequest")]) {
					dd_capture_request(((id (*)(id, SEL))objc_msgSend)(taskObj, sel_registerName("currentRequest")));
				}
			}
		}
		id resp = ((id (*)(id, SEL))objc_msgSend)(result, sel_registerName("response"));
		if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
			dd_capture_response((NSHTTPURLResponse *)resp);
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

/* --- appstored: disable APSR reverse push hang & fallback PaymentSheet PKPassKit -1 -> AMSAuthenticateTask --- */

static long (*g_orig_ams_reverse_push_enabled)(id, SEL);
static long
hook_ams_reverse_push_enabled(id self, SEL _cmd)
{
	if (g_is_store_auth) {
		return 2L; /* AMSDefaultsReversePushDisabled */
	}
	return g_orig_ams_reverse_push_enabled != NULL ? g_orig_ams_reverse_push_enabled(self, _cmd) : 0L;
}

static BOOL (*g_orig_should_enable_reverse_push)(id, SEL, id);
static BOOL
hook_should_enable_reverse_push(id self, SEL _cmd, id task)
{
	if (g_is_store_auth) {
		return NO;
	}
	return g_orig_should_enable_reverse_push != NULL ? g_orig_should_enable_reverse_push(self, _cmd, task) : NO;
}

static NSString *
extract_pet_from_auth_result(id authRes)
{
	if (authRes == nil) {
		return nil;
	}
	NSDictionary *resDict = [authRes respondsToSelector:@selector(authenticationResults)]
	    ? ((id (*)(id, SEL))objc_msgSend)(authRes, sel_registerName("authenticationResults"))
	    : nil;
	if ([resDict isKindOfClass:[NSDictionary class]]) {
		id idms = resDict[@"AKIDMSToken"];
		if ([idms isKindOfClass:[NSDictionary class]]) {
			id pet = ((NSDictionary *)idms)[@"com.apple.gs.idms.pet"];
			if ([pet isKindOfClass:[NSString class]] && [(NSString *)pet length] > 0) {
				return (NSString *)pet;
			}
		}
		for (NSString *k in @[@"AKPassword", @"AKRawPassword"]) {
			id v = resDict[k];
			if ([v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0) {
				return (NSString *)v;
			}
		}
	}
	id acct = [authRes respondsToSelector:@selector(account)]
	    ? ((id (*)(id, SEL))objc_msgSend)(authRes, sel_registerName("account"))
	    : nil;
	if (acct != nil && [acct respondsToSelector:sel_registerName("ams_PET")]) {
		id pet = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_PET"));
		if ([pet isKindOfClass:[NSString class]] && [(NSString *)pet length] > 0) {
			return (NSString *)pet;
		}
	}
	return nil;
}

static id (*g_orig_pst_perform)(id, SEL);
static id
hook_pst_perform(id self, SEL _cmd)
{
	id origProm = g_orig_pst_perform != NULL ? g_orig_pst_perform(self, _cmd) : nil;
	if (!g_is_appstored || origProm == nil || ![origProm respondsToSelector:sel_registerName("catchWithBlock:")]) {
		return origProm;
	}
	id (^catchBlk)(NSError *) = ^id(NSError *err) {
		Class promCls = objc_getClass("AMSPromise");
		if (err == nil || ![err.domain isEqualToString:@"AMSErrorDomain"] || err.code != 10) {
			return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithError:"), err);
		}
		id req = [self respondsToSelector:sel_registerName("request")]
		    ? ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("request")) : nil;
		id pInfo = [self respondsToSelector:sel_registerName("purchaseInfo")]
		    ? ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("purchaseInfo")) : nil;
		id bag = [self respondsToSelector:sel_registerName("bag")]
		    ? ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("bag")) : nil;
		id acct = (req != nil && [req respondsToSelector:sel_registerName("account")])
		    ? ((id (*)(id, SEL))objc_msgSend)(req, sel_registerName("account")) : nil;
		if (acct == nil && pInfo != nil && [pInfo respondsToSelector:sel_registerName("account")]) {
			acct = ((id (*)(id, SEL))objc_msgSend)(pInfo, sel_registerName("account"));
		}
		if (acct == nil) {
			Class acStoreCls = objc_getClass("ACAccountStore");
			if (acStoreCls != Nil && [acStoreCls respondsToSelector:sel_registerName("ams_sharedAccountStore")]) {
				id store = ((id (*)(id, SEL))objc_msgSend)((id)acStoreCls, sel_registerName("ams_sharedAccountStore"));
				if ([store respondsToSelector:sel_registerName("ams_activeiTunesAccount")]) {
					acct = ((id (*)(id, SEL))objc_msgSend)(store, sel_registerName("ams_activeiTunesAccount"));
				}
			}
		}
		Class optsCls = objc_getClass("AMSAuthenticateOptions");
		Class authCls = objc_getClass("AMSAuthenticateTask");
		Class sheetResCls = objc_getClass("AMSPaymentSheetResult");
		if (acct == nil || optsCls == Nil || authCls == Nil || sheetResCls == Nil) {
			say("hakios: anisette[appstored]: PaymentSheet auth fallback skip (acct=%p)\n", acct);
			return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithError:"), err);
		}
		id opts = [[optsCls alloc] init];
		if ([opts respondsToSelector:sel_registerName("setAuthenticationType:")]) {
			((void (*)(id, SEL, unsigned long))objc_msgSend)(opts, sel_registerName("setAuthenticationType:"), 2UL);
		}
		if ([opts respondsToSelector:sel_registerName("setAllowServerDialogs:")]) {
			((void (*)(id, SEL, BOOL))objc_msgSend)(opts, sel_registerName("setAllowServerDialogs:"), YES);
		}
		if ([opts respondsToSelector:sel_registerName("setCanMakeAccountActive:")]) {
			((void (*)(id, SEL, BOOL))objc_msgSend)(opts, sel_registerName("setCanMakeAccountActive:"), NO);
		}
		NSString *expl = (req != nil && [req respondsToSelector:sel_registerName("explanation")])
		    ? ((id (*)(id, SEL))objc_msgSend)(req, sel_registerName("explanation")) : nil;
		if (expl.length == 0 && req != nil && [req respondsToSelector:sel_registerName("message")]) {
			expl = ((id (*)(id, SEL))objc_msgSend)(req, sel_registerName("message"));
		}
		if (expl.length > 0 && [opts respondsToSelector:sel_registerName("setReason:")]) {
			((void (*)(id, SEL, id))objc_msgSend)(opts, sel_registerName("setReason:"), expl);
		}
		NSString *title = (req != nil && [req respondsToSelector:sel_registerName("title")])
		    ? ((id (*)(id, SEL))objc_msgSend)(req, sel_registerName("title")) : nil;
		if (title.length > 0 && [opts respondsToSelector:sel_registerName("setPromptTitle:")]) {
			((void (*)(id, SEL, id))objc_msgSend)(opts, sel_registerName("setPromptTitle:"), title);
		}
		id authTask = ((id (*)(id, SEL, id, id, id))objc_msgSend)([authCls alloc],
		    sel_registerName("initWithAccount:options:bag:"), acct, opts, bag);
		if (authTask == nil) {
			return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithError:"), err);
		}
		id activePT = (pInfo != nil && [pInfo respondsToSelector:sel_registerName("activePurchaseTask")])
		    ? ((id (*)(id, SEL))objc_msgSend)(pInfo, sel_registerName("activePurchaseTask")) : nil;
		if (activePT != nil && [authTask respondsToSelector:sel_registerName("setDelegate:")] &&
		    [activePT respondsToSelector:sel_registerName("authenticateTask:handleDialogRequest:completion:")]) {
			((void (*)(id, SEL, id))objc_msgSend)(authTask, sel_registerName("setDelegate:"), activePT);
		}
		say("hakios: anisette[appstored]: PaymentSheet PKPassKit fallback -> AMSAuthenticateTask (pt=%d bag=%d)\n",
		    activePT != nil ? 1 : 0, bag != nil ? 1 : 0);
		id authProm = ((id (*)(id, SEL))objc_msgSend)(authTask, sel_registerName("performAuthentication"));
		if (authProm == nil || ![authProm respondsToSelector:sel_registerName("continueWithBlock:")]) {
			return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithError:"), err);
		}
		id (^contBlk)(id, NSError *) = ^id(id authRes, NSError *authErr) {
			if (authErr != nil || authRes == nil) {
				say("hakios: anisette[appstored]: PaymentSheet auth fallback failed dom=%s code=%ld\n",
				    authErr ? authErr.domain.UTF8String : "(nil)", authErr ? (long)authErr.code : -1L);
				return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithError:"),
				    authErr ?: err);
			}
			NSString *pet = extract_pet_from_auth_result(authRes);
			NSDictionary *resDict = [authRes respondsToSelector:sel_registerName("authenticationResults")]
			    ? ((id (*)(id, SEL))objc_msgSend)(authRes, sel_registerName("authenticationResults")) : nil;
			char kbuf[128];
			kbuf[0] = '\0';
			if ([resDict isKindOfClass:[NSDictionary class]]) {
				NSArray *ks = [[resDict allKeys] sortedArrayUsingSelector:@selector(compare:)];
				strlcpy(kbuf, [[ks componentsJoinedByString:@","] UTF8String], sizeof(kbuf));
			}
			say("hakios: anisette[appstored]: PaymentSheet auth fallback OK pet_len=%lu keys=[%s]\n",
			    (unsigned long)pet.length, kbuf);
			if (pet.length == 0) {
				return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithError:"), err);
			}
			id sheetRes = [[sheetResCls alloc] init];
			if ([sheetRes respondsToSelector:sel_registerName("setPasswordEquivalentToken:")]) {
				((void (*)(id, SEL, id))objc_msgSend)(sheetRes, sel_registerName("setPasswordEquivalentToken:"), pet);
			}
			if (pInfo != nil && [pInfo respondsToSelector:sel_registerName("setHasBeenAuthedForBuy:")]) {
				((void (*)(id, SEL, BOOL))objc_msgSend)(pInfo, sel_registerName("setHasBeenAuthedForBuy:"), YES);
			}
			return ((id (*)(id, SEL, id))objc_msgSend)((id)promCls, sel_registerName("promiseWithResult:"), sheetRes);
		};
		return ((id (*)(id, SEL, id))objc_msgSend)(authProm, sel_registerName("continueWithBlock:"), contBlk);
	};
	return ((id (*)(id, SEL, id))objc_msgSend)(origProm, sel_registerName("catchWithBlock:"), catchBlk);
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

static bool
is_icloud_setup_host(NSString *host)
{
	if (host == nil) {
		return false;
	}
	NSString *lh = host.lowercaseString;
	return [lh isEqualToString:@"setup.icloud.com"] ||
	    [lh isEqualToString:@"setup.icloud.com.cn"] ||
	    [lh hasSuffix:@"-setup.icloud.com"] ||
	    [lh hasSuffix:@"-setup.icloud.com.cn"];
}

static bool
is_icloud_host(NSString *host)
{
	if (host == nil) {
		return false;
	}
	NSString *lh = host.lowercaseString;
	return [lh isEqualToString:@"icloud.com"] ||
	    [lh hasSuffix:@".icloud.com"] ||
	    [lh isEqualToString:@"icloud.com.cn"] ||
	    [lh hasSuffix:@".icloud.com.cn"];
}

static NSURLRequest *
rewrite_outbound_request(NSURLRequest *req)
{
	if (g_in_fetch || g_in_dd_fetch || req == nil || req.URL == nil) {
		return req;
	}
	if (g_is_appstored) {
		dd_capture_request(req);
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
		if (mreq != nil && g_is_appstored) {
			dd_capture_request(mreq);
		}
		return mreq != nil ? mreq : req;
	}

	if ((g_is_accountsd || g_is_preferences || g_is_icloud_daemon) && is_icloud_host(host)) {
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
			static uint32_t g_icloud_align_cnt = 0;
			if (is_icloud_setup_host(host) ||
			    __atomic_fetch_add(&g_icloud_align_cnt, 1, __ATOMIC_RELAXED) < 12) {
				say("hakios: anisette[%s]: aligned %s%s\n", getprogname(), host.UTF8String, path.UTF8String);
			}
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
	/* Preserve native iOS 16.5 akd User-Agent (Darwin/16.7.0 triggers GSA edge 503). */
	NSString *ci = gsa_client_info_from_raw(raw);
	if (g_is_akd) {
		if (ci == nil || ![ci containsString:@"iPhone OS"]) {
			/* Apple GSA rejects iOS appstored client-app headers under Mac ADI provisioning with ec=-29004. */
			[mreq setValue:nil forHTTPHeaderField:@"X-Apple-Client-App-Name"];
			[mreq setValue:nil forHTTPHeaderField:@"X-Apple-I-Client-Bundle-Id"];
		}
		[mreq setValue:nil forHTTPHeaderField:@"X-Apple-I-Proxied-Client-Info"];
	}
	id tz = raw[@"X-Apple-I-TimeZone"];
	if ([tz isKindOfClass:[NSString class]] && [(NSString *)tz length] > 0) {
		[mreq setValue:(NSString *)tz forHTTPHeaderField:@"X-Apple-I-TimeZone"];
	}
	id loc = raw[@"X-Apple-Locale"];
	if ([loc isKindOfClass:[NSString class]] && [(NSString *)loc length] > 0) {
		[mreq setValue:(NSString *)loc forHTTPHeaderField:@"X-Apple-Locale"];
	}
	id iloc = raw[@"X-Apple-I-Locale"];
	if ([iloc isKindOfClass:[NSString class]] && [(NSString *)iloc length] > 0) {
		[mreq setValue:(NSString *)iloc forHTTPHeaderField:@"X-Apple-I-Locale"];
	}
	id ctime = raw[@"X-Apple-I-Client-Time"];
	if ([ctime isKindOfClass:[NSString class]] && [(NSString *)ctime length] > 0) {
		[mreq setValue:(NSString *)ctime forHTTPHeaderField:@"X-Apple-I-Client-Time"];
	}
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
		if ((g_is_accountsd || g_is_preferences) && is_icloud_setup_host(eff.URL.host)) {
			NSString *h = eff.URL.host ?: @"?";
			NSString *path = eff.URL.path ?: @"?";
			void (^origCb)(NSData *, NSURLResponse *, NSError *) = [cb copy];
			return g_orig_dt_cb(self, _cmd, eff, ^(NSData *data, NSURLResponse *resp, NSError *err) {
				long st = [resp isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse *)resp).statusCode : 0;
				const char *edom = err && err.domain ? err.domain.UTF8String : "-";
				long ecode = err ? (long)err.code : 0L;
				char extra[256];
				extra[0] = '\0';
				if (data.length > 0 && data.length < 32768) {
					id parsed = [NSPropertyListSerialization propertyListWithData:data options:0 format:NULL error:nil];
					if (![parsed isKindOfClass:[NSDictionary class]]) {
						parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
					}
					if ([parsed isKindOfClass:[NSDictionary class]]) {
						NSDictionary *d = (NSDictionary *)parsed;
						NSArray *safeKeys = @[@"status", @"status-message", @"error", @"title", @"message"];
						size_t pos = 0;
						for (NSString *k in safeKeys) {
							id v = d[k];
							if (v == nil) continue;
							NSString *vs = [v description];
							if (vs.length == 0 || [vs containsString:@"@"]) continue;
							int n = snprintf(extra + pos, sizeof(extra) - pos, " %s=%.64s",
							    k.UTF8String, vs.UTF8String);
							if (n <= 0 || (size_t)n >= sizeof(extra) - pos) break;
							pos += (size_t)n;
						}
					}
				}
				say("hakios: anisette[%s]: icloud resp %s%s http=%ld bytes=%lu err=%s:%ld%s\n",
				    getprogname(), h.UTF8String, path.UTF8String, st,
				    (unsigned long)data.length, edom, ecode, extra);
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
		if (g_is_appstored && g_in_dd_fetch == 0 && dd_is_cookie_host_allowed(eff.URL.host.UTF8String)) {
			void (^origCb)(NSData *, NSURLResponse *, NSError *) = [cb copy];
			return g_orig_dt_cb(self, _cmd, eff, ^(NSData *data, NSURLResponse *resp, NSError *err) {
				dd_capture_response(resp);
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

static NSData *
fetch_nac_signature(NSData *body)
{
	if (g_in_fetch || body == nil || body.length == 0) {
		return nil;
	}
	g_in_fetch = 1;

	NSURL *url = [NSURL URLWithString:@HAKIOS_NACD_SIGN_URL];
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
	                                                   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
	                                               timeoutInterval:30.0];
	req.HTTPMethod = @"POST";
	[req setValue:@"application/octet-stream" forHTTPHeaderField:@"Content-Type"];
	req.HTTPBody = body;

	__block NSData *result = nil;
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
			    result = data;
		    }
		    dispatch_semaphore_signal(sem);
	    }];
	[task resume];
	long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 32 * NSEC_PER_SEC));
	g_in_fetch = 0;

	if (waited != 0) {
		[task cancel];
		say("hakios: anisette[%s]: nac-sign timeout\n", getprogname());
		return nil;
	}
	if (result == nil) {
		say("hakios: anisette[%s]: nac-sign failed status=%ld err=%ld\n",
		    getprogname(), status, reqErr ? (long)reqErr.code : 0L);
	}
	return result;
}

static void (*g_orig_aa_absinthe)(id, SEL, NSData *, void (^)(NSData *, NSError *));
static void
hook_aa_absinthe_sig(id self, SEL _cmd, NSData *data, void (^completion)(NSData *, NSError *))
{
	if ((g_is_preferences || g_is_accountsd || g_is_icloud_daemon) && completion != nil &&
	    [data isKindOfClass:[NSData class]] && data.length > 0 && data.length <= (1024u * 1024u)) {
		void (^cb)(NSData *, NSError *) = [completion copy];
		NSData *bodyCopy = [data copy];
		dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
			@autoreleasepool {
				NSData *sig = fetch_nac_signature(bodyCopy);
				if (sig != nil) {
					say("hakios: anisette[%s]: AAAbsintheSigner bridge OK (in=%lu out=%lu)\n",
					    getprogname(), (unsigned long)bodyCopy.length, (unsigned long)sig.length);
					cb(sig, nil);
					return;
				}
				say("hakios: anisette[%s]: AAAbsintheSigner bridge fallback (in=%lu)\n",
				    getprogname(), (unsigned long)bodyCopy.length);
				if (g_orig_aa_absinthe != NULL) {
					g_orig_aa_absinthe(self, _cmd, bodyCopy, cb);
				} else {
					cb(nil, nil);
				}
			}
		});
		return;
	}
	if (g_orig_aa_absinthe != NULL) {
		g_orig_aa_absinthe(self, _cmd, data, completion);
	} else if (completion != nil) {
		completion(nil, nil);
	}
}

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
static int g_hook_app_dl_main;
static int g_hook_app_inst_main;
static int g_hook_ams_rev_push;
static int g_hook_ams_should_rev_push;
static int g_hook_pst_perform;
static int g_hook_amsprom_finish;
static int g_hook_amsmprom_finish;
static int g_hook_amsmprom_cfinish_log;
static int g_hook_ak_auth_ctx;
static int g_hook_nsurl_cb;
static int g_hook_nsurl;
static int g_hook_aa_absinthe;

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

	if (g_is_akd || g_is_store_auth || g_is_preferences || g_is_icloud_daemon) {
		Class sess = objc_getClass("NSURLSession");
		swizzle_once(&g_hook_nsurl_cb, sess, "dataTaskWithRequest:completionHandler:",
		    false, (IMP)hook_dt_cb, (IMP *)&g_orig_dt_cb, "NSURLSession dataTaskWithRequest:cb:");
		swizzle_once(&g_hook_nsurl, sess, "dataTaskWithRequest:",
		    false, (IMP)hook_dt, (IMP *)&g_orig_dt, "NSURLSession dataTaskWithRequest:");
	}

	if (g_is_preferences || g_is_accountsd || g_is_icloud_daemon) {
		Class absCls = objc_getClass("AAAbsintheSigner");
		swizzle_once(&g_hook_aa_absinthe, absCls, "signatureForData:completion:",
		    false, (IMP)hook_aa_absinthe_sig, (IMP *)&g_orig_aa_absinthe, "AAAbsintheSigner.signatureForData:");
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
		Class dlTask = objc_getClass("AppInstallDownloadTask");
		swizzle_once(&g_hook_app_dl_main, dlTask, "main",
		    false, (IMP)hook_app_dl_main, (IMP *)&g_orig_app_dl_main,
		    "AppInstallDownloadTask main");
		Class instTask = objc_getClass("AppInstallInstallTask");
		swizzle_once(&g_hook_app_inst_main, instTask, "main",
		    false, (IMP)hook_app_inst_main, (IMP *)&g_orig_app_inst_main,
		    "AppInstallInstallTask main");
		Class pstCls = objc_getClass("AMSPaymentSheetTask");
		swizzle_once(&g_hook_pst_perform, pstCls, "perform",
		    false, (IMP)hook_pst_perform, (IMP *)&g_orig_pst_perform,
		    "AMSPaymentSheetTask perform");
	}
	if (g_is_store_auth) {
		Class amsDef = objc_getClass("AMSDefaults");
		swizzle_once(&g_hook_ams_rev_push, amsDef, "reversePushEnabled",
		    true, (IMP)hook_ams_reverse_push_enabled, (IMP *)&g_orig_ams_reverse_push_enabled,
		    "+AMSDefaults reversePushEnabled");
		Class amsProto = objc_getClass("AMSURLProtocolHandler");
		swizzle_once(&g_hook_ams_should_rev_push, amsProto, "_shouldEnableReversePushForTask:",
		    false, (IMP)hook_should_enable_reverse_push, (IMP *)&g_orig_should_enable_reverse_push,
		    "AMSURLProtocolHandler _shouldEnableReversePushForTask:");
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
	g_is_icloud_daemon = (strcmp(prog, "cloudd") == 0 ||
	    strcmp(prog, "ind") == 0 ||
	    strcmp(prog, "familycircled") == 0 ||
	    strcmp(prog, "findmydeviced") == 0 ||
	    strcmp(prog, "remindd") == 0);
	try_install_hooks();
	_dyld_register_func_for_add_image(on_image_added);
}
