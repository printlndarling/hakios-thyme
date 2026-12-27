/*
 * libhakios.installd.dylib: HFSX /private/var compatibility + FairPlay SINF bypass +
 * synchronous offline FairPlay decrypt & ldid resign inside installd (Stage A, iOS 16.5).
 *
 * Gated strictly to:
 *   - installd
 *   - com.apple.MobileInstallationHelperService
 *   - installcoordinationd
 *
 * Links only CoreFoundation, libobjc, and libSystem (zero PrivateFramework hard links).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define RW_FPDEC_BIN           "/private/var/hakios/bin/redwood_fpdec"
#define RW_FPDEC_LDID          "/var/jb/Applications/TrollStore.app/ldid"
#define RW_FPDEC_LDID_FALLBACK "/redwood/share/tsldid/ldid"
#define RW_FPDEC_CRED_DIR      "/private/var/hakios/fairplay"

static void
say(const char *fmt, ...)
{
	char buf[384];
	va_list ap;
	int n, fd;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	if (n > (int)sizeof(buf) - 1) {
		n = (int)sizeof(buf) - 1;
	}
	fd = open("/dev/console", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		(void)write(fd, buf, (size_t)n);
		close(fd);
	}
	(void)write(STDERR_FILENO, buf, (size_t)n);
}

static bool
is_target_prog(const char *prog)
{
	if (prog == NULL) {
		return false;
	}
	return strcmp(prog, "installd") == 0 ||
	    strcmp(prog, "com.apple.MobileInstallationHelperService") == 0 ||
	    strcmp(prog, "installcoordinationd") == 0;
}

static bool
is_installd_prog(void)
{
	const char *prog = getprogname();
	return prog != NULL && strcmp(prog, "installd") == 0;
}

static bool
obj_responds(id obj, SEL sel)
{
	return obj != nil && ((BOOL (*)(id, SEL, SEL))objc_msgSend)(obj, sel_registerName("respondsToSelector:"), sel) != NO;
}

static void
err_domain_and_code(id err_obj, const char **domain_out, long *code_out)
{
	if (domain_out != NULL) {
		*domain_out = NULL;
	}
	if (code_out != NULL) {
		*code_out = 0L;
	}
	if (err_obj == nil) {
		return;
	}
	SEL s_dom = sel_registerName("domain");
	SEL s_code = sel_registerName("code");
	SEL s_utf8 = sel_registerName("UTF8String");
	if (domain_out != NULL && obj_responds(err_obj, s_dom)) {
		id dom = ((id (*)(id, SEL))objc_msgSend)(err_obj, s_dom);
		if (dom != nil && obj_responds(dom, s_utf8)) {
			*domain_out = ((const char *(*)(id, SEL))objc_msgSend)(dom, s_utf8);
		}
	}
	if (code_out != NULL && obj_responds(err_obj, s_code)) {
		*code_out = ((long (*)(id, SEL))objc_msgSend)(err_obj, s_code);
	}
}

static bool
path_is_var_tree(const char *path)
{
	if (path == NULL) {
		return false;
	}
	return strncmp(path, "/private/var/", 13) == 0 ||
	    strcmp(path, "/private/var") == 0 ||
	    strncmp(path, "/var/", 5) == 0 ||
	    strcmp(path, "/var") == 0;
}

static bool
url_to_path(id url, char *out, size_t cap)
{
	if (url == nil || out == NULL || cap < 2) {
		return false;
	}
	if (CFGetTypeID((CFTypeRef)url) == CFURLGetTypeID()) {
		if (CFURLGetFileSystemRepresentation((CFURLRef)url, true, (UInt8 *)out, (CFIndex)cap)) {
			return out[0] == '/';
		}
	}
	SEL s_fs = sel_registerName("fileSystemRepresentation");
	if (obj_responds(url, s_fs)) {
		const char *p = ((const char *(*)(id, SEL))objc_msgSend)(url, s_fs);
		if (p != NULL && p[0] == '/') {
			size_t len = strlen(p);
			if (len < cap) {
				memcpy(out, p, len + 1);
				return true;
			}
		}
	}
	SEL s_path = sel_registerName("path");
	SEL s_utf8 = sel_registerName("UTF8String");
	if (obj_responds(url, s_path)) {
		id po = ((id (*)(id, SEL))objc_msgSend)(url, s_path);
		if (po != nil && obj_responds(po, s_utf8)) {
			const char *p = ((const char *(*)(id, SEL))objc_msgSend)(po, s_utf8);
			if (p != NULL && p[0] == '/') {
				size_t len = strlen(p);
				if (len < cap) {
					memcpy(out, p, len + 1);
					return true;
				}
			}
		}
	}
	return false;
}

static bool
has_app_suffix(const char *s, size_t len)
{
	return len >= 5 && strcmp(s + len - 4, ".app") == 0;
}

static bool
normalize_app_path(const char *in, char *out, size_t cap)
{
	if (in == NULL || in[0] != '/' || out == NULL || cap < 6) {
		return false;
	}
	size_t len = strlen(in);
	while (len > 1 && in[len - 1] == '/') {
		len--;
	}
	if (len >= cap || !has_app_suffix(in, len)) {
		return false;
	}
	memcpy(out, in, len);
	out[len] = '\0';
	return true;
}

static bool
find_app_in_dir(const char *dir_path, char *out, size_t cap)
{
	if (dir_path == NULL || dir_path[0] != '/') {
		return false;
	}
	DIR *d = opendir(dir_path);
	if (d == NULL) {
		return false;
	}
	bool found = false;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.') {
			continue;
		}
		if (!has_app_suffix(de->d_name, strlen(de->d_name))) {
			continue;
		}
		char cand[1024];
		int n = snprintf(cand, sizeof(cand), "%s/%s", dir_path, de->d_name);
		if (n > 0 && (size_t)n < sizeof(cand) && normalize_app_path(cand, out, cap)) {
			found = true;
			break;
		}
	}
	closedir(d);
	return found;
}

static bool
resolve_live_bundle_path(id installable, char *out, size_t cap)
{
	SEL s_bc = sel_registerName("bundleContainer");
	SEL s_bun = sel_registerName("bundle");
	SEL s_burl = sel_registerName("bundleURL");
	SEL s_curl = sel_registerName("containerURL");
	char raw[1024];

	id bc = obj_responds(installable, s_bc)
	    ? ((id (*)(id, SEL))objc_msgSend)(installable, s_bc) : nil;
	if (bc != nil && obj_responds(bc, s_bun)) {
		id b = ((id (*)(id, SEL))objc_msgSend)(bc, s_bun);
		if (b != nil && obj_responds(b, s_burl)) {
			id u = ((id (*)(id, SEL))objc_msgSend)(b, s_burl);
			if (url_to_path(u, raw, sizeof(raw)) && normalize_app_path(raw, out, cap)) {
				return true;
			}
		}
	}
	if (obj_responds(installable, s_bun)) {
		id b = ((id (*)(id, SEL))objc_msgSend)(installable, s_bun);
		if (b != nil && obj_responds(b, s_burl)) {
			id u = ((id (*)(id, SEL))objc_msgSend)(b, s_burl);
			if (url_to_path(u, raw, sizeof(raw)) && normalize_app_path(raw, out, cap)) {
				return true;
			}
		}
	}
	if (bc != nil && obj_responds(bc, s_curl)) {
		id u = ((id (*)(id, SEL))objc_msgSend)(bc, s_curl);
		if (url_to_path(u, raw, sizeof(raw)) && find_app_in_dir(raw, out, cap)) {
			return true;
		}
	}
	return false;
}

static bool
cred_dir_nonempty(const char *dir_path)
{
	DIR *d = opendir(dir_path);
	if (d == NULL) {
		return false;
	}
	bool any = false;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.') {
			continue;
		}
		any = true;
		break;
	}
	closedir(d);
	return any;
}

/* --- Hook state & originals --- */

typedef BOOL (*mi_copy_fn)(id, SEL, id, id, BOOL, BOOL, BOOL, id *);
typedef BOOL (*mi_set_dp_fn)(id, SEL, id, long, id, id *);
typedef BOOL (*mi_validate_sinf_fn)(id, SEL, id *);
typedef BOOL (*mi_finalize_fn)(id, SEL, id *);

static int g_copy_hooked;
static int g_set_dp_hooked;
static int g_apfs_opt_hooked;
static int g_sinf_hooked;
static int g_finalize_hooked;

static mi_copy_fn g_orig_copy;
static mi_set_dp_fn g_orig_set_dp;
static mi_validate_sinf_fn g_orig_sinf;
static mi_finalize_fn g_orig_finalize;

static BOOL
hook_mi_copy(id self, SEL _cmd, id src, id dst, BOOL fail_if_missing,
    BOOL always_clone, BOOL ignore_errors, id *err)
{
	mi_copy_fn orig = __atomic_load_n(&g_orig_copy, __ATOMIC_ACQUIRE);
	(void)always_clone;
	if (orig == NULL) {
		return NO;
	}
	return orig(self, _cmd, src, dst, fail_if_missing, NO, ignore_errors, err);
}

static BOOL
hook_mi_set_dp(id self, SEL _cmd, id url, long to_class, id predicate, id *err)
{
	mi_set_dp_fn orig = __atomic_load_n(&g_orig_set_dp, __ATOMIC_ACQUIRE);
	id local_err = nil;
	BOOL ok;

	if (orig == NULL) {
		return NO;
	}
	ok = orig(self, _cmd, url, to_class, predicate, &local_err);
	if (ok != NO) {
		if (err != NULL) {
			*err = local_err;
		}
		return ok;
	}
	if (url != nil && local_err != nil) {
		char path[1024];
		const char *dom = NULL;
		long code = 0L;
		if (url_to_path(url, path, sizeof(path)) && path_is_var_tree(path)) {
			err_domain_and_code(local_err, &dom, &code);
			if (dom != NULL && strcmp(dom, "NSPOSIXErrorDomain") == 0 && code == ENOTSUP) {
				if (err != NULL) {
					*err = nil;
				}
				return YES;
			}
		}
	}
	if (err != NULL) {
		*err = local_err;
	}
	return NO;
}

static BOOL
hook_mi_perform_apfs_clone(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return NO;
}

static BOOL
hook_mi_validate_sinf(id self, SEL _cmd, id *err)
{
	mi_validate_sinf_fn orig = __atomic_load_n(&g_orig_sinf, __ATOMIC_ACQUIRE);
	id local_err = nil;
	BOOL ok;

	if (orig == NULL) {
		return NO;
	}
	ok = orig(self, _cmd, &local_err);
	if (ok != NO) {
		if (err != NULL) {
			*err = local_err;
		}
		return ok;
	}
	if (local_err != nil) {
		const char *dom = NULL;
		long code = 0L;
		err_domain_and_code(local_err, &dom, &code);
		if (dom != NULL && strcmp(dom, "MIInstallerErrorDomain") == 0 &&
		    (code == 120L || code == 174L)) {
			say("hakios: installd: validateSinfWithError bypassed (MIInstallerErrorDomain %ld)\n", code);
			if (err != NULL) {
				*err = nil;
			}
			return YES;
		}
	}
	if (err != NULL) {
		*err = local_err;
	}
	return NO;
}

static void
run_fpdec_for_bundle(const char *bundle_path)
{
	char *argv[8];
	pid_t pid = -1;
	int status = 0;
	int rc;
	const char *ldid_bin = (access(RW_FPDEC_LDID, X_OK) == 0)
	    ? RW_FPDEC_LDID
	    : RW_FPDEC_LDID_FALLBACK;

	argv[0] = (char *)"redwood_fpdec";
	argv[1] = (char *)"--bundle";
	argv[2] = (char *)bundle_path;
	argv[3] = (char *)"--offline-decrypt";
	argv[4] = (char *)"--resign";
	argv[5] = (char *)ldid_bin;
	argv[6] = NULL;

	say("hakios: installd: fpdec start %s\n", bundle_path);
	rc = posix_spawn(&pid, RW_FPDEC_BIN, NULL, NULL, argv, environ);
	if (rc != 0) {
		say("hakios: installd: fpdec posix_spawn failed rc=%d (%s)\n", rc, strerror(rc));
		return;
	}
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) {
			say("hakios: installd: fpdec waitpid failed errno=%d\n", errno);
			return;
		}
	}
	if (WIFEXITED(status)) {
		say("hakios: installd: fpdec exit=%d for %s\n", WEXITSTATUS(status), bundle_path);
	} else if (WIFSIGNALED(status)) {
		say("hakios: installd: fpdec signal=%d for %s\n", WTERMSIG(status), bundle_path);
	} else {
		say("hakios: installd: fpdec status=0x%x for %s\n", status, bundle_path);
	}
}

static BOOL
hook_mi_finalize(id self, SEL _cmd, id *err)
{
	mi_finalize_fn orig = __atomic_load_n(&g_orig_finalize, __ATOMIC_ACQUIRE);
	BOOL ok;

	if (orig == NULL) {
		return NO;
	}
	ok = orig(self, _cmd, err);
	if (ok == NO || self == nil) {
		return ok;
	}
	SEL s_ph = sel_registerName("isPlaceholderInstall");
	if (obj_responds(self, s_ph) && ((BOOL (*)(id, SEL))objc_msgSend)(self, s_ph) != NO) {
		return YES;
	}
	char bundle_path[1024];
	if (!resolve_live_bundle_path(self, bundle_path, sizeof(bundle_path))) {
		return YES;
	}
	char sc_dir[1056];
	int sn = snprintf(sc_dir, sizeof(sc_dir), "%s/SC_Info", bundle_path);
	struct stat st;
	if (sn <= 0 || (size_t)sn >= sizeof(sc_dir) || stat(sc_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
		return YES;
	}
	if (!cred_dir_nonempty(RW_FPDEC_CRED_DIR)) {
		say("hakios: installd: SC_Info present on %s but no credentials in %s\n",
		    bundle_path, RW_FPDEC_CRED_DIR);
		return YES;
	}
	if (access(RW_FPDEC_BIN, X_OK) != 0) {
		say("hakios: installd: %s not executable\n", RW_FPDEC_BIN);
		return YES;
	}
	run_fpdec_for_bundle(bundle_path);
	return YES;
}

static void
try_install_hooks(void)
{
	Class fm = objc_getClass("MIFileManager");
	Class opt = objc_getClass("MIInstallOptions");

	if (fm != Nil) {
		if (__atomic_load_n(&g_copy_hooked, __ATOMIC_ACQUIRE) == 0) {
			Method m = class_getInstanceMethod(fm,
			    sel_registerName("_copyItemAtURL:toURL:failIfSrcMissing:alwaysClone:ignoreErrors:error:"));
			if (m != NULL) {
				int expect = 0;
				if (__atomic_compare_exchange_n(&g_copy_hooked, &expect, 1, false,
				    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
					__atomic_store_n(&g_orig_copy, (mi_copy_fn)method_getImplementation(m), __ATOMIC_RELEASE);
					(void)method_setImplementation(m, (IMP)hook_mi_copy);
					say("hakios: installd: hooked MIFileManager _copyItemAtURL:...\n");
				}
			}
		}
		if (__atomic_load_n(&g_set_dp_hooked, __ATOMIC_ACQUIRE) == 0) {
			Method m = class_getInstanceMethod(fm,
			    sel_registerName("setDataProtectionClassOfItemAtURL:toClass:ifPredicate:error:"));
			if (m != NULL) {
				int expect = 0;
				if (__atomic_compare_exchange_n(&g_set_dp_hooked, &expect, 1, false,
				    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
					__atomic_store_n(&g_orig_set_dp, (mi_set_dp_fn)method_getImplementation(m), __ATOMIC_RELEASE);
					(void)method_setImplementation(m, (IMP)hook_mi_set_dp);
					say("hakios: installd: hooked MIFileManager setDataProtectionClassOfItemAtURL:...\n");
				}
			}
		}
	}
	if (opt != Nil && __atomic_load_n(&g_apfs_opt_hooked, __ATOMIC_ACQUIRE) == 0) {
		Method m = class_getInstanceMethod(opt, sel_registerName("performAPFSClone"));
		if (m != NULL) {
			int expect = 0;
			if (__atomic_compare_exchange_n(&g_apfs_opt_hooked, &expect, 1, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
				(void)method_setImplementation(m, (IMP)hook_mi_perform_apfs_clone);
				say("hakios: installd: hooked MIInstallOptions performAPFSClone\n");
			}
		}
	}
	if (!is_installd_prog()) {
		return;
	}
	if (__atomic_load_n(&g_sinf_hooked, __ATOMIC_ACQUIRE) == 0) {
		Class eb = objc_getClass("MIExecutableBundle");
		Method m = (eb != Nil) ? class_getInstanceMethod(eb, sel_registerName("validateSinfWithError:")) : NULL;
		if (m != NULL) {
			int expect = 0;
			if (__atomic_compare_exchange_n(&g_sinf_hooked, &expect, 1, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
				__atomic_store_n(&g_orig_sinf, (mi_validate_sinf_fn)method_getImplementation(m), __ATOMIC_RELEASE);
				(void)method_setImplementation(m, (IMP)hook_mi_validate_sinf);
				say("hakios: installd: hooked MIExecutableBundle validateSinfWithError:\n");
			}
		}
	}
	if (__atomic_load_n(&g_finalize_hooked, __ATOMIC_ACQUIRE) == 0) {
		Class ib = objc_getClass("MIInstallableBundle");
		Method m = (ib != Nil) ? class_getInstanceMethod(ib, sel_registerName("finalizeInstallationWithError:")) : NULL;
		if (m != NULL) {
			int expect = 0;
			if (__atomic_compare_exchange_n(&g_finalize_hooked, &expect, 1, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
				__atomic_store_n(&g_orig_finalize, (mi_finalize_fn)method_getImplementation(m), __ATOMIC_RELEASE);
				(void)method_setImplementation(m, (IMP)hook_mi_finalize);
				say("hakios: installd: hooked MIInstallableBundle finalizeInstallationWithError:\n");
			}
		}
	}
}

static void
on_image_added(const struct mach_header *mh, intptr_t vmaddr_slide)
{
	(void)mh;
	(void)vmaddr_slide;
	try_install_hooks();
}

__attribute__((constructor))
static void
hakios_installd_init(void)
{
	if (!is_target_prog(getprogname())) {
		return;
	}
	try_install_hooks();
	_dyld_register_func_for_add_image(on_image_added);
}
