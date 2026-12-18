// SPDX-License-Identifier: GPL-2.0+
// Minimal built-in PSCI provider for MT6765 when U-Boot runs at EL3.

#include <asm/psci.h>
#include <asm/secure.h>
#include <linux/kernel.h>
#include <linux/psci.h>

extern void reset_cpu(void);
extern int mtk_pm_poweroff(void);

__secure u32 psci_version(void)
{
	return 0x00010000; /* PSCI 1.0 */
}

__secure s32 psci_features(u32 function_id, u32 psci_fid)
{
	switch (psci_fid) {
	case ARM_PSCI_0_2_FN_SYSTEM_OFF:
	case ARM_PSCI_0_2_FN_SYSTEM_RESET:
		return 0;
	default:
		return ARM_PSCI_RET_NI;
	}
}

__secure s32 psci_cpu_on(u32 function_id, u32 mpidr, u32 entry_point_address,
			 u32 context_id)
{
	return ARM_PSCI_RET_NI;
}

__secure s32 psci_cpu_on_64(u32 function_id, u64 mpidr, u64 entry_point_address,
			    u64 context_id)
{
	return ARM_PSCI_RET_NI;
}

__secure s32 psci_affinity_info(u32 function_id, u32 target_affinity,
				u32 lowest_affinity_level)
{
	return (target_affinity & 0xff) == 0 ? 0 : 1; /* ON / OFF */
}

__secure s32 psci_affinity_info_64(u32 function_id, u64 target_affinity,
				   u32 lowest_affinity_level)
{
	return (target_affinity & 0xff) == 0 ? 0 : 1;
}

__secure void psci_system_reset(void)
{
	reset_cpu();
}

__secure void psci_system_off(void)
{
	mtk_pm_poweroff();
	while (1)
		;
}

int psci_update_dt(void *fdt)
{
	return 0;
}
