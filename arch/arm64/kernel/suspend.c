// SPDX-License-Identifier: GPL-2.0
#include <linux/bitmap.h>
#include <linux/ftrace.h>
#include <linux/percpu.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/pgtable.h>
#include <linux/cpuidle.h>
#include <asm/alternative.h>
#include <asm/cacheflush.h>
#include <asm/cpufeature.h>
#include <asm/cpuidle.h>
#include <asm/daifflags.h>
#include <asm/debug-monitors.h>
#include <asm/exec.h>
#include <asm/fpsimd.h>
#include <asm/mte.h>
#include <asm/memory.h>
#include <asm/mmu_context.h>
#include <asm/smp_plat.h>
#include <asm/suspend.h>

/*
 * This is allocated by cpu_suspend_init(), and used to store a pointer to
 * the 'struct sleep_stack_data' the contains a particular CPUs state.
 */
unsigned long *sleep_save_stash;

/*
 * This hook is provided so that cpu_suspend code can restore HW
 * breakpoints as early as possible in the resume path, before reenabling
 * debug exceptions. Code cannot be run from a CPU PM notifier since by the
 * time the notifier runs debug exceptions might have been enabled already,
 * with HW breakpoints registers content still in an unknown state.
 */
static int (*hw_breakpoint_restore)(unsigned int);
void __init cpu_suspend_set_dbg_restorer(int (*hw_bp_restore)(unsigned int))
{
	/* Prevent multiple restore hook initializations */
	if (WARN_ON(hw_breakpoint_restore))
		return;
	hw_breakpoint_restore = hw_bp_restore;
}

void notrace __cpu_suspend_exit(void)
{
	unsigned int cpu = smp_processor_id();

	mte_suspend_exit();

	/*
	 * We are resuming from reset with the idmap active in TTBR0_EL1.
	 * We must uninstall the idmap and restore the expected MMU
	 * state before we can possibly return to userspace.
	 */
	cpu_uninstall_idmap();

	/* Restore CnP bit in TTBR1_EL1 */
	if (system_supports_cnp())
		cpu_enable_swapper_cnp();

	/*
	 * PSTATE was not saved over suspend/resume, re-enable any detected
	 * features that might not have been set correctly.
	 */
	if (alternative_has_cap_unlikely(ARM64_HAS_DIT))
		set_pstate_dit(1);
	__uaccess_enable_hw_pan();

	/*
	 * Restore HW breakpoint registers to sane values
	 * before debug exceptions are possibly reenabled
	 * by cpu_suspend()s local_daif_restore() call.
	 */
	if (hw_breakpoint_restore)
		hw_breakpoint_restore(cpu);

	/*
	 * On resume, firmware implementing dynamic mitigation will
	 * have turned the mitigation on. If the user has forcefully
	 * disabled it, make sure their wishes are obeyed.
	 */
	spectre_v4_enable_mitigation(NULL);

	sme_suspend_exit();

	/* Restore additional feature-specific configuration */
	ptrauth_suspend_exit();
}

/*
 * cpu_suspend
 *
 * arg: argument to pass to the finisher function
 * fn: finisher function pointer
 *
 */
int cpu_suspend(unsigned long arg, int (*fn)(unsigned long))
{
	int ret = 0;
	unsigned long flags;
	struct sleep_stack_data state;
	struct arm_cpuidle_irq_context context;

	/*
	 * Some portions of CPU state (e.g. PSTATE.{PAN,DIT}) are initialized
	 * before alternatives are patched, but are only restored by
	 * __cpu_suspend_exit() after alternatives are patched. To avoid
	 * accidentally losing these bits we must not attempt to suspend until
	 * after alternatives have been patched.
	 */
	WARN_ON(!system_capabilities_finalized());

	/* Report any MTE async fault before going to suspend */
	mte_suspend_enter();

	/*
	 * From this point debug exceptions are disabled to prevent
	 * updates to mdscr register (saved and restored along with
	 * general purpose registers) from kernel debuggers.
	 *
	 * Strictly speaking the trace_hardirqs_off() here is superfluous,
	 * hardirqs should be firmly off by now. This really ought to use
	 * something like raw_local_daif_save().
	 */
	flags = local_daif_save();

	/*
	 * Function graph tracer state gets inconsistent when the kernel
	 * calls functions that never return (aka suspend finishers) hence
	 * disable graph tracing during their execution.
	 */
	pause_graph_tracing();

	/*
	 * Switch to using DAIF.IF instead of PMR in order to reliably
	 * resume if we're using pseudo-NMIs.
	 */
	arm_cpuidle_save_irq_context(&context);

	ct_cpuidle_enter();

	if (__cpu_suspend_enter(&state)) {
		/* Call the suspend finisher */
		ret = fn(arg);

		/*
		 * Never gets here, unless the suspend finisher fails.
		 * Successful cpu_suspend() should return from cpu_resume(),
		 * returning through this code path is considered an error
		 * If the return value is set to 0 force ret = -EOPNOTSUPP
		 * to make sure a proper error condition is propagated
		 */
		if (!ret)
			ret = -EOPNOTSUPP;

		ct_cpuidle_exit();
	} else {
		ct_cpuidle_exit();
		__cpu_suspend_exit();
	}

	arm_cpuidle_restore_irq_context(&context);

	unpause_graph_tracing();

	/*
	 * Restore pstate flags. OS lock and mdscr have been already
	 * restored, so from this point onwards, debugging is fully
	 * reenabled if it was enabled when core started shutdown.
	 */
	local_daif_restore(flags);

	return ret;
}

static int __init cpu_suspend_init(void)
{
	/* ctx_ptr is an array of physical addresses */
	sleep_save_stash = kcalloc(mpidr_hash_size(), sizeof(*sleep_save_stash),
				   GFP_KERNEL);

	if (WARN_ON(!sleep_save_stash))
		return -ENOMEM;

	return 0;
}
early_initcall(cpu_suspend_init);

/*
 * smp_build_mpidr_hash() derives the hash from cpu_logical_map(), i.e. the
 * firmware/DT CPU identifiers, but __cpu_suspend_enter() and cpu_resume() index
 * sleep_save_stash with the same hash applied to the MPIDR the CPU actually
 * reports. Those agree only while cpu_logical_map() really is the MPIDR.
 *
 * On Exynos 990, PSCI takes linear CPU numbers 0..7 so DT cpu reg cannot hold
 * the hardware MPIDR (MT=1, core number in Aff1, Aff0=0 on all cores), which
 * collapses all 8 CPUs onto slot 0. Recheck against real MPIDRs and rebuild
 * if there is a collision.
 */
static u64 *hw_mpidr __initdata;

static void __init record_hw_mpidr(void *unused)
{
	hw_mpidr[smp_processor_id()] = read_cpuid_mpidr() & MPIDR_HWID_BITMASK;
}

static u32 __init hash_mpidr(const struct mpidr_hash *h, u64 mpidr)
{
	u64 m = mpidr & h->mask;

	return (u32)(((m & 0xffULL) >> h->shift_aff[0]) |
		     ((m & 0xff00ULL) >> h->shift_aff[1]) |
		     ((m & 0xff0000ULL) >> h->shift_aff[2]) |
		     ((m & 0xff00000000ULL) >> h->shift_aff[3]));
}

static void __init build_hash_from(struct mpidr_hash *h, const u64 *mpidrs,
				   unsigned int nr)
{
	u32 i, affinity, fs[4], bits[4], ls;
	u64 mask = 0;

	for (i = 0; i < nr; i++)
		mask |= mpidrs[i] ^ mpidrs[0];

	for (i = 0; i < 4; i++) {
		affinity = MPIDR_AFFINITY_LEVEL(mask, i);
		ls = fls(affinity);
		fs[i] = affinity ? ffs(affinity) - 1 : 0;
		bits[i] = ls - fs[i];
	}
	h->shift_aff[0] = MPIDR_LEVEL_SHIFT(0) + fs[0];
	h->shift_aff[1] = MPIDR_LEVEL_SHIFT(1) + fs[1] - bits[0];
	h->shift_aff[2] = MPIDR_LEVEL_SHIFT(2) + fs[2] - (bits[1] + bits[0]);
	h->shift_aff[3] = MPIDR_LEVEL_SHIFT(3) + fs[3] -
			  (bits[2] + bits[1] + bits[0]);
	h->mask = mask;
	h->bits = bits[3] + bits[2] + bits[1] + bits[0];
}

static bool __init hash_collides(const struct mpidr_hash *h, const u64 *mpidrs,
				 unsigned int nr, unsigned long *seen)
{
	unsigned int i;

	bitmap_zero(seen, 1u << h->bits);
	for (i = 0; i < nr; i++) {
		u32 slot = hash_mpidr(h, mpidrs[i]);

		if (slot >= (1u << h->bits) || test_and_set_bit(slot, seen))
			return true;
	}
	return false;
}

static int __init cpu_suspend_verify_mpidr_hash(void)
{
	struct mpidr_hash rebuilt;
	unsigned long *seen;
	unsigned long *stash;
	unsigned int cpu, nr = 0;
	u64 *list;
	int ret = 0;

	hw_mpidr = kcalloc(nr_cpu_ids, sizeof(*hw_mpidr), GFP_KERNEL);
	list = kcalloc(nr_cpu_ids, sizeof(*list), GFP_KERNEL);
	seen = bitmap_zalloc(max(mpidr_hash_size(), 1U) * 4, GFP_KERNEL);
	if (!hw_mpidr || !list || !seen) {
		ret = -ENOMEM;
		goto out;
	}

	on_each_cpu(record_hw_mpidr, NULL, 1);
	for_each_online_cpu(cpu)
		list[nr++] = hw_mpidr[cpu];

	if (!hash_collides(&mpidr_hash, list, nr, seen))
		goto out;

	build_hash_from(&rebuilt, list, nr);
	if (hash_collides(&rebuilt, list, nr, seen)) {
		pr_err("MPIDR hash: cannot build a collision-free hash for the reported MPIDRs; cpu_suspend() is unsafe with more than one CPU\n");
		ret = -EINVAL;
		goto out;
	}

	stash = kcalloc(1u << rebuilt.bits, sizeof(*stash), GFP_KERNEL);
	if (!stash) {
		ret = -ENOMEM;
		goto out;
	}

	pr_warn("MPIDR hash built from cpu_logical_map() collides on the reported MPIDRs; rebuilding (mask %#llx -> %#llx, %u -> %u slots)\n",
		mpidr_hash.mask, rebuilt.mask,
		mpidr_hash_size(), 1u << rebuilt.bits);

	kfree(sleep_save_stash);
	sleep_save_stash = stash;
	mpidr_hash = rebuilt;
out:
	kfree(hw_mpidr);
	hw_mpidr = NULL;
	kfree(list);
	bitmap_free(seen);
	return ret;
}
core_initcall(cpu_suspend_verify_mpidr_hash);
