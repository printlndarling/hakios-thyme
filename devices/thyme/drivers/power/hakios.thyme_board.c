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
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.board.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern void loader_return_sync_hfs(void);
SYSCTL_DECL(_kern_hakios);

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
