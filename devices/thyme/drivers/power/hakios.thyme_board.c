/*
 * The board's addresses (sys/hakios.board.h): board_<block>=0x... on the command line, else the address on
 * THYME. Read where a driver maps its block, so that one kernel serves every phone whose SoC has the same
 * blocks, wherever its device tree puts them.
 *
 * The names, and the drivers that ask for them (the defaults below are THYME's, SM8250):
 *   epss       cpufreq: the CPU frequency domains (qcom,cpufreq-epss "freq-domain0")      0x18591000
 *   cmd_db     cpufreq: RPMh's command database                                         0x80860000
 *   rsc        cpufreq: the apps RSC (RPMh votes)                                       0x18220000
 *   tsens0/1   thermal: the TM regions of the two TSENS blocks                         0x0c263000, 0x0c265000
 *   gcc        display: the global clock controller                                     0x00100000
 *   dispcc     display: the display clock controller                                    0x0af00000
 *   intf       display: the DSI panel's timing engine (mdp_intf_base)                   0x0ae36000
 *   ufshc      ufs: the UFS host controller ("ufs_mem")                                 0x01d84000
 *   spmi_core, spmi_cnfg, spmi_obsrvr   buttons: the PMIC arbiter                       0x0c440000 ...
 */
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.board.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern void loader_return_sync_hfs(void);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
SYSCTL_DECL(_kern_hakios);

static vm_offset_t rpmh_stats_va;

static LCK_GRP_DECLARE(hakios_scm_lock_group, "hakios-scm");
LCK_MTX_DECLARE(hakios_scm_lock, &hakios_scm_lock_group);

static int
board_sysctl_soc_sleep(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	char buf[256];
	if (rpmh_stats_va == 0) {
		rpmh_stats_va = ml_io_map(0x0c3f0000UL, 0x1000);
	}
	if (rpmh_stats_va == 0) {
		strlcpy(buf, "map_failed", sizeof(buf));
		return sysctl_handle_string(oidp, buf, sizeof(buf), req);
	}
	size_t off = 0;
	bool ascii_ok = true;
	for (unsigned i = 0; i < 2; i++) {
		volatile uint32_t *r = (volatile uint32_t *)(rpmh_stats_va + 0x48 + i * 0x30);
		uint32_t tag = r[0];
		uint32_t count = r[1];
		uint64_t acc = (uint64_t)r[6] | ((uint64_t)r[7] << 32);
		uint32_t votes = r[8];
		char t[5];
		t[0] = (char)(tag & 0xff);
		t[1] = (char)((tag >> 8) & 0xff);
		t[2] = (char)((tag >> 16) & 0xff);
		t[3] = (char)((tag >> 24) & 0xff);
		t[4] = '\0';
		if ((unsigned char)t[0] < 0x20 || (unsigned char)t[0] > 0x7e) {
			ascii_ok = false;
			break;
		}
		for (int k = 1; k < 4; k++) {
			if (t[k] == '\0') {
				for (int m = k + 1; m < 4; m++) {
					if (t[m] != '\0') {
						ascii_ok = false;
						break;
					}
				}
				break;
			}
			if ((unsigned char)t[k] < 0x20 || (unsigned char)t[k] > 0x7e) {
				ascii_ok = false;
				break;
			}
		}
		if (!ascii_ok) {
			break;
		}
		off += snprintf(buf + off, sizeof(buf) - off, "%s%s(c=%u,ms=%llu,v=0x%x)",
		    i ? " " : "", t, count, (unsigned long long)(acc / 19200ULL), votes);
	}
	if (!ascii_ok) {
		volatile uint32_t *h = (volatile uint32_t *)rpmh_stats_va;
		volatile uint32_t *r = (volatile uint32_t *)(rpmh_stats_va + 0x48);
		snprintf(buf, sizeof(buf),
		    "raw h=[%08x,%08x,%08x,%08x] r0=[%08x,%08x,%08x,%08x]",
		    h[0], h[1], h[2], h[3], r[0], r[1], r[2], r[3]);
	}
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, soc_sleep,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_soc_sleep, "A", "read-only SM8250 qcom,rpmh-stats AOP sleep counters");

static int
board_sysctl_cold_reboot(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int val = 0, error;

	error = sysctl_handle_int(oidp, &val, 0, req);
	if (error || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (val == 1) {
		printf("thyme: cold_reboot requested; syncing storage and issuing PSCI_SYSTEM_RESET\n");
		loader_return_sync_hfs();
		register uint64_t x0 __asm__("x0") = 0x84000009ULL;
		__asm__ volatile ("smc #0" : "+r" (x0) : :
		    "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	}
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, cold_reboot,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0,
    board_sysctl_cold_reboot, "I", "Sync storage and issue PSCI_SYSTEM_RESET cold reboot");

vm_offset_t
hakios_board_addr(const char *name, vm_offset_t dflt)
{
	char arg[40] = "board_";
	uint64_t value = 0;

	strlcat(arg, name, sizeof(arg));
	if (PE_parse_boot_argn(arg, &value, sizeof(value)) && value != 0) {
		return (vm_offset_t)value;
	}
	return dflt;
}

uint32_t
hakios_board_number(const char *name, uint32_t dflt)
{
	char arg[40] = "board_";
	uint32_t value = 0;

	strlcat(arg, name, sizeof(arg));
	if (PE_parse_boot_argn(arg, &value, sizeof(value))) {
		return value;
	}
	return dflt;
}

void
hakios_board_report(void)
{
	static const char *const names[] = { "epss", "cmd_db", "rsc", "tsens0", "tsens1", "gcc", "dispcc", "intf", "ufshc",
		                             "spmi_core", "spmi_cnfg", "spmi_obsrvr" };
	int given = 0;

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		vm_offset_t a = hakios_board_addr(names[i], 0);

		if (a != 0) {
			printf("board: %s at %#lx (from the command line)\n", names[i], (unsigned long)a);
			given++;
		}
	}
	if (given == 0) {
		printf("board: no board_ addresses given: the Xiaomi Mi 10S's (SM8250) for every block\n");
	}
}
