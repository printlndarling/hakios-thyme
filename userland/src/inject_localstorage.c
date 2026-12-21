/*
 * libhakios.localstorage.dylib: HFS /private/var compatibility for LocalStorageFileProvider.
 *
 * On HakiOS, /private/var (/dev/ufs_darwin_data) is mounted as HFS rather than APFS.
 * LocalStorageFileProvider calls APFS-specific ffsctl codes that return ENOTTY (25):
 *   - ffsctl(fd, 0x40084a47, ...) (APFSIOC_GET_PURGEABLE_FILE_FLAGS): tolerated as ENOTSUP.
 *   - fpfs_fget_parent_syncroot(fd, &id) in FileProvider.framework calls ffsctl(0x40084a4a)
 *     via an internal shared-cache stub that __DATA,__interpose cannot intercept; patch it
 *     copy-on-write inside LocalStorageFileProvider to report no syncroot (id = 0).
 *   - fpfs_pkg_dirstat(fd, ...) issues APFSIOC_MAINTAIN_DIR_STATS which returns ENOTTY (25)
 *     on HFS, whereas fpfs_fgethandle() only tolerates ENOTSUP (45); patch it copy-on-write
 *     to return -1 with errno = ENOTSUP so subfolders (e.g. Downloads) open properly.
 */
#include <dlfcn.h>
#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int (*orig_ffsctl)(int, unsigned long, void *, unsigned int);

static int
my_ffsctl(int fd, unsigned long cmd, void *data, unsigned int options)
{
	int rc = orig_ffsctl(fd, cmd, data, options);
	int saved = errno;

	if (rc < 0 && saved == ENOTTY) {
		if (cmd == 0x40084a47UL) {		/* APFSIOC_GET_PURGEABLE_FILE_FLAGS */
			errno = ENOTSUP;
			return -1;
		} else if (cmd == 0x40084a4aUL) {	/* APFSIOC_GET_PARENT_SYNCROOT */
			if (data != NULL) {
				*(uint64_t *)data = 0;
			}
			errno = 0;
			return 0;
		} else if (cmd == 0x40044a48UL) {	/* APFSIOC_GET_SYNCROOT */
			if (data != NULL) {
				*(uint32_t *)data = 0;
			}
			errno = 0;
			return 0;
		}
	}
	errno = saved;
	return rc;
}

static void
patch_ffsctl_got(void)
{
	uint32_t cnt = _dyld_image_count();

	for (uint32_t i = 0; i < cnt; i++) {
		const char *nm = _dyld_get_image_name(i);

		if (nm != NULL && strstr(nm, "LocalStorageFileProvider.appex/LocalStorageFileProvider") != NULL) {
			uintptr_t base = (uintptr_t)_dyld_get_image_header(i);
			void **slot = (void **)(base + 0x7e2e60UL);
			uintptr_t page = (uintptr_t)slot & ~(uintptr_t)0x3fffUL;
			kern_return_t kr = vm_protect(mach_task_self(), page, 0x4000, FALSE,
			    VM_PROT_READ | VM_PROT_WRITE);
			if (kr != KERN_SUCCESS) {
				kr = vm_protect(mach_task_self(), page, 0x4000, FALSE,
				    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
			}
			if (kr == KERN_SUCCESS && *slot != NULL) {
				orig_ffsctl = (int (*)(int, unsigned long, void *, unsigned int))*slot;
				*slot = (void *)my_ffsctl;
			}
			return;
		}
	}
}

static void
patch_parent_syncroot(void)
{
	void *psr = dlsym(RTLD_DEFAULT, "fpfs_fget_parent_syncroot");
	uintptr_t page;
	uint32_t *ins;

	if (psr == NULL) {
		return;
	}
	page = (uintptr_t)psr & ~(uintptr_t)0x3fffUL;
	if (vm_protect(mach_task_self(), page, 0x4000, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) {
		return;
	}
	ins = (uint32_t *)psr;
	ins[0] = 0xb4000041U;	/* cbz x1, .+8 */
	ins[1] = 0xf900003fU;	/* str xzr, [x1] */
	ins[2] = 0x52800000U;	/* mov w0, #0 */
	ins[3] = 0xd65f03c0U;	/* ret */
	sys_icache_invalidate(psr, 16);
	(void)vm_protect(mach_task_self(), page, 0x4000, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
}

static int
my_fpfs_pkg_dirstat(void)
{
	errno = ENOTSUP;
	return -1;
}

static void
patch_pkg_dirstat(void)
{
	void *fn = dlsym(RTLD_DEFAULT, "fpfs_pkg_dirstat");
	uintptr_t page;
	uint32_t *ins;
	uint64_t target;

	if (fn == NULL) {
		return;
	}
	page = (uintptr_t)fn & ~(uintptr_t)0x3fffUL;
	if (vm_protect(mach_task_self(), page, 0x4000, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) {
		return;
	}
	target = (uint64_t)(uintptr_t)my_fpfs_pkg_dirstat;
	ins = (uint32_t *)fn;
	ins[0] = 0x58000050U;	/* ldr x16, .+8 */
	ins[1] = 0xd61f0200U;	/* br  x16 */
	ins[2] = (uint32_t)(target & 0xffffffffU);
	ins[3] = (uint32_t)(target >> 32);
	sys_icache_invalidate(fn, 16);
	(void)vm_protect(mach_task_self(), page, 0x4000, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
}

__attribute__((constructor))
static void
lsfp_init(void)
{
	const char *prog = getprogname();

	if (prog == NULL || strcmp(prog, "LocalStorageFileProvider") != 0) {
		return;
	}
	patch_ffsctl_got();
	patch_parent_syncroot();
	patch_pkg_dirstat();
}
