/*
 * libhakios.anisette.dylib: routes AuthKit (akd / AKAnisetteProvisioningController) and
 * AppleMediaServices (AMSAnisette) Anisette requests to the local loopback daemon
 * redwood_anisetted (http://127.0.0.1:6969/).
 *
 * Fixes "Mid is invalid" during Apple ID / App Store sign-in on hardware without SEP / fairplayd.H2.
 * Links only Foundation, libobjc, and libSystem (zero PrivateFramework hard links).
 * Never logs OTP / MID / device identifier values.
 */
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HAKIOS_ANISETTE_URL "http://127.0.0.1:6969/"
#define HAKIOS_ANISETTE_DEFAULT_RINFO 17106176ULL

static bool g_is_akd;
static __thread int g_in_fetch;

static void
say(const char *fmt, ...)
{
	char line[320];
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
fetch_anisette_dict(void)
{
	if (g_in_fetch) {
		return nil;
	}
	g_in_fetch = 1;

	NSURL *url = [NSURL URLWithString:@HAKIOS_ANISETTE_URL];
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
		say("hakios: anisette[%s]: loopback timeout\n", getprogname());
		return nil;
	}
	if (result == nil) {
		say("hakios: anisette[%s]: loopback failed status=%ld err=%ld\n",
		    getprogname(), status, reqErr ? (long)reqErr.code : 0L);
	}
	return result;
}

static NSDictionary *
standard_md_headers(NSDictionary *hdrs)
{
	if (hdrs == nil) {
		return nil;
	}
	NSMutableDictionary *out = [NSMutableDictionary dictionaryWithCapacity:5];
	NSArray<NSString *> *keys = @[
		@"X-Apple-I-MD",
		@"X-Apple-I-MD-M",
		@"X-Apple-I-MD-RINFO",
		@"X-Apple-I-MD-LU",
		@"X-Apple-I-SRL-NO",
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
	unsigned long long rinfo = HAKIOS_ANISETTE_DEFAULT_RINFO;
	id riObj = hdrs[@"X-Apple-I-MD-RINFO"];
	if ([riObj isKindOfClass:[NSString class]]) {
		unsigned long long parsed = strtoull([(NSString *)riObj UTF8String], NULL, 10);
		if (parsed != 0ULL) {
			rinfo = parsed;
		}
	} else if ([riObj isKindOfClass:[NSNumber class]]) {
		unsigned long long parsed = [(NSNumber *)riObj unsignedLongLongValue];
		if (parsed != 0ULL) {
			rinfo = parsed;
		}
	}
	if ([data respondsToSelector:sel_registerName("setRoutingInfo:")]) {
		((void (*)(id, SEL, unsigned long long))objc_msgSend)(data, sel_registerName("setRoutingInfo:"), rinfo);
	}
	return data;
}

typedef void (^ak_data_completion_t)(id data, NSError *err);

static void
fulfill_ak_data_async(ak_data_completion_t completion, const char *label)
{
	if (completion == nil) {
		return;
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		NSDictionary *hdrs = fetch_anisette_dict();
		id akd = make_ak_anisette_data(hdrs);
		if (akd != nil) {
			say("hakios: anisette[%s]: %s OK\n", getprogname(), label);
			completion(akd, nil);
		} else {
			NSError *err = [NSError errorWithDomain:@"AKAnisetteError" code:-8004 userInfo:nil];
			completion(nil, err);
		}
	});
}

/* --- akd: AKAnisetteProvisioningService hooks --- */

static void (*g_orig_svc_fetch_ctx)(id, SEL, id, BOOL, ak_data_completion_t);
static void
hook_svc_fetch_ctx(id self, SEL _cmd, id ctx, BOOL provision, ak_data_completion_t completion)
{
	(void)self; (void)_cmd; (void)ctx; (void)provision;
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
	(void)self; (void)_cmd; (void)ctx; (void)dsid;
	if (completion != nil) {
		fulfill_ak_data_async(completion, "svc_legacy_ctx");
		return;
	}
	if (g_orig_svc_legacy_ctx != NULL) {
		g_orig_svc_legacy_ctx(self, _cmd, ctx, dsid, completion);
	}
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

/* --- AppleMediaServices: +[AMSAnisette headersForRequest:account:type:bag:] --- */

static id (*g_orig_ams_headers)(id, SEL, id, id, NSInteger, id);
static id
hook_ams_headers(id self, SEL _cmd, id req, id account, NSInteger type, id bag)
{
	NSDictionary *raw = fetch_anisette_dict();
	NSDictionary *md = standard_md_headers(raw);
	Class promiseCls = objc_getClass("AMSPromise");
	if (md != nil && promiseCls != Nil) {
		id p = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), md);
		if (p != nil) {
			say("hakios: anisette[%s]: AMSAnisette headers OK\n", getprogname());
			return p;
		}
	}
	if (g_orig_ams_headers != NULL) {
		return g_orig_ams_headers(self, _cmd, req, account, type, bag);
	}
	return nil;
}

/* --- akd only: align GSA 4-tuple + Client-Info + Device-Id on gsa.apple.com/grandslam --- */

static NSURLRequest *
align_gsa_request(NSURLRequest *req)
{
	if (!g_is_akd || g_in_fetch || req == nil || req.URL == nil) {
		return req;
	}
	NSString *host = req.URL.host.lowercaseString;
	NSString *path = req.URL.path;
	if (![host isEqualToString:@"gsa.apple.com"] || path == nil || ![path containsString:@"/grandslam"]) {
		return req;
	}
	NSDictionary *raw = fetch_anisette_dict();
	NSDictionary *md = standard_md_headers(raw);
	if (md == nil) {
		return req;
	}
	NSMutableURLRequest *mreq = [req mutableCopy];
	for (NSString *k in md) {
		[mreq setValue:md[k] forHTTPHeaderField:k];
	}
	id ci = raw[@"X-Redwood-GSA-Client-Info"];
	if ([ci isKindOfClass:[NSString class]] && [(NSString *)ci length] > 0) {
		[mreq setValue:(NSString *)ci forHTTPHeaderField:@"X-MMe-Client-Info"];
	}
	id did = raw[@"X-Redwood-GSA-Device-Id"];
	if ([did isKindOfClass:[NSString class]] && [(NSString *)did length] > 0) {
		[mreq setValue:(NSString *)did forHTTPHeaderField:@"X-Mme-Device-Id"];
	}
	say("hakios: anisette[akd]: aligned GSA 4-tuple for %s\n", path.UTF8String);
	return mreq;
}

static NSURLSessionDataTask *(*g_orig_dt_cb)(id, SEL, NSURLRequest *, void (^)(NSData *, NSURLResponse *, NSError *));
static NSURLSessionDataTask *
hook_dt_cb(id self, SEL _cmd, NSURLRequest *req, void (^cb)(NSData *, NSURLResponse *, NSError *))
{
	NSURLRequest *eff = align_gsa_request(req);
	return g_orig_dt_cb(self, _cmd, eff, cb);
}

static NSURLSessionDataTask *(*g_orig_dt)(id, SEL, NSURLRequest *);
static NSURLSessionDataTask *
hook_dt(id self, SEL _cmd, NSURLRequest *req)
{
	NSURLRequest *eff = align_gsa_request(req);
	return g_orig_dt(self, _cmd, eff);
}

/* --- Hook installer --- */

static int g_hook_svc_fetch;
static int g_hook_svc_legacy;
static int g_hook_svc_sync;
static int g_hook_ctrl_sync;
static int g_hook_ctrl_comp;
static int g_hook_ctrl_fetch;
static int g_hook_ctrl_legacy;
static int g_hook_ams_hdrs;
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
		swizzle_once(&g_hook_svc_sync, svc, "anisetteDataWithError:",
		    false, (IMP)hook_ctrl_sync, (IMP *)&g_orig_ctrl_sync, "AKAnisetteProvisioningService sync");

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
}

static void
on_image_added(const struct mach_header *mh, intptr_t slide)
{
	(void)mh;
	(void)slide;
	try_install_hooks();
}

__attribute__((constructor))
static void
hakios_anisette_init(void)
{
	const char *prog = getprogname();
	if (!is_target_prog(prog)) {
		return;
	}
	g_is_akd = (strcmp(prog, "akd") == 0);
	try_install_hooks();
	_dyld_register_func_for_add_image(on_image_added);
}
