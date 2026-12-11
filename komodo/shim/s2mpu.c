/*
 * s2mpu.c — open the GPU's S2MPU (s2mpu_s0_g3d@1ee70000, google,s2mpu-v9) from the
 * shim at EL2, before xnu_enter() drops to EL1, so the Mali MCU's first DMA reaches
 * RAM instead of taking the AS0 bus fault seen in run mali=5 (MMU RAWSTAT 0x00010000).
 *
 * Not a hypervisor bypass: the shim owns EL2 (start.S xnu_enter: HCR_EL2.RW, no stage-2,
 * no traps); stock pKVM never runs. The g3d S2MPU is a hardware DMA filter BL2/BL31
 * brings up fail-closed (CTRL0.ENABLE=1, empty MPT) before pKVM would fill its tables.
 * With no pKVM nothing opens it, so the GPU's first fetch is denied downstream. We clear
 * CTRL0.ENABLE from EL2 (same privilege that programs it in stock). Per Google's own pKVM
 * driver: "Enable the S2MPU, otherwise all traffic would be allowed through."
 *
 * Register map: arch/arm64/include/asm/kvm_s2mpu.h (android-common, commit 498f6cfaf999).
 * 0x1EE70000 < 2GB -> already in the shim's identity Device map (AP=EL1 RW). Output goes
 * to the framebuffer console (read from a phone photo), same channel as the rest of the shim.
 */
#include <stdint.h>
#include "console.h"

#define BIT(n)            (1u << (n))
#define GENMASK(hi, lo)   ((~0u << (lo)) & (~0u >> (31 - (hi))))

#define S2MPU_G3D_BASE    0x1EE70000UL

#define REG_NS_CTRL0              0x0000
#define REG_NS_VERSION           0x0060
#define REG_NS_STATUS            0x0068
#define REG_NS_ALL_INVALIDATION  0x1000
#define REG_NS_FAULT_STATUS      0x2000
#define REG_NS_FAULT_PA_LOW(vid)  (0x2004 + ((vid) * 0x20))
#define REG_NS_FAULT_PA_HIGH(vid) (0x2008 + ((vid) * 0x20))
#define REG_NS_FAULT_INFO(vid)    (0x2010 + ((vid) * 0x20))

#define CTRL0_ENABLE             BIT(0)
#define CTRL0_INTERRUPT_ENABLE   BIT(1)
#define CTRL0_FAULT_RESP_DECERR  BIT(2)   /* v9 fault response type */
#define STATUS_BUSY              BIT(0)
#define STATUS_ON_INVALIDATING   BIT(1)
#define INVALIDATION_INVALIDATE  BIT(0)
#define VERSION_CHECK_MASK       GENMASK(31, 16)
#define S2MPU_VERSION_9          0x90000000u
#define NR_VIDS   8

/* Memory Protection Table L1 (kvm_s2mpu.h): per (vid, 1GB-granule) entry, 0x200 bytes/vid = 64 GB.
 * A 1G "allow RW" entry needs only ATTR = PROT(RW)<<1 (GRAN=0, L2TABLE_EN=0 => L2TABLE_ADDR ignored). */
#define REG_NS_L1ENTRY_L2TABLE_ADDR(vid, gb)  (0x4000 + (vid) * 0x200 + (gb) * 0x8)
#define REG_NS_L1ENTRY_ATTR(vid, gb)          (0x4004 + (vid) * 0x200 + (gb) * 0x8)
#define L1ENTRY_ATTR_1G_RW       0x6u        /* MPT_PROT_RW(3) << 1; GRAN=0, L2TABLE_EN=0 */
/* -DS2MPU_DENY: probe build. Program PROT_NONE everywhere (what stock does on suspend,
 * initialize_with_prot(MPT_PROT_NONE)) so that, if the GPU's DMA really arrives at this S2MPU, the
 * unit latches the denied PA / VID / direction in its FAULT registers for the kernel to read. */
/* -DS2MPU_DENY_GB=n: RW everywhere except gigabyte n, which is PROT_NONE. With the kernel's
 * mali_probe48=1 (firmware pages mapped at 48 GiB, where there is no RAM) this catches the MCU's
 * first *translated* access separately from the page-table walk. */
#if defined(S2MPU_DENY)
#define S2MPU_L1_ATTR(gb)  0x0u
#elif defined(S2MPU_DENY_GB)
#define S2MPU_L1_ATTR(gb)  ((gb) == S2MPU_DENY_GB ? 0x0u : L1ENTRY_ATTR_1G_RW)
#else
#define S2MPU_L1_ATTR(gb)  L1ENTRY_ATTR_1G_RW
#endif
#define S2MPU_NR_GB   64                       /* 64 * 1GB covers the upper RAM bank (~34GB) */

/* readback the shim hands to XNU via boot_args (loader.c appends them to CommandLine,
 * komodo_mali.c prints them), so the captured XNU log shows whether CTRL0 stuck. */
uint32_t s2mpu_diag_ver;
uint32_t s2mpu_diag_ctrl0;      /* CTRL0 before our write */
uint32_t s2mpu_diag_ctrl0b;     /* CTRL0 after our write + invalidate */
uint32_t s2mpu_diag_mpt0;       /* L1ENTRY_ATTR(vid0,gb0) read back AFTER we wrote 0x6 to it */

extern volatile uint32_t exc_probe_armed, exc_probe_hit;
uint32_t s2mpu_diag_refused;    /* count of register accesses the bus refused (sync abort) */

/* Every access is probed: a sync external abort is skipped by the vectors.S fast path and
 * counted, and the read returns 0xdead0000|off so it is recognisable in the log. Readability
 * on this block is per-register (hsi0: CTRL0 answered, 0x4 aborted), so nothing is assumed. */
static uint32_t s2_rd(uint32_t off)
{
	uint32_t v = 0;

	exc_probe_hit = 0;
	exc_probe_armed = 1;
	__asm__ volatile ("ldr %w0, [%1]" : "+r"(v) : "r"(S2MPU_G3D_BASE + off) : "memory");
	exc_probe_armed = 0;
	if (exc_probe_hit) {
		s2mpu_diag_refused++;
		con_log("S2MPU read refused @", off, C_RED);
		return 0xdead0000u | off;
	}
	return v;
}

static void s2_wr(uint32_t off, uint32_t v)
{
	exc_probe_hit = 0;
	exc_probe_armed = 1;
	__asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(S2MPU_G3D_BASE + off) : "memory");
	__asm__ volatile ("dsb sy" ::: "memory");
	exc_probe_armed = 0;
	if (exc_probe_hit) {
		s2mpu_diag_refused++;
		if (s2mpu_diag_refused < 12)
			con_log("S2MPU write refused @", off, C_RED);
	}
}

/* SMC to EL3 (SMCCC): the shim runs at EL2, so 'smc #0' traps to EL3/BL31. x0=function id,
 * x1..x3 = args, result returned in x0. This reaches the SANCTIONED secure-monitor services the
 * stock Pixel driver uses to bring up g3d — NOT a TrustZone exploit. The DTB marks pd-g3d
 * need_smc=0x1ee10204, i.e. the g3d power / protected-path control sits behind EL3; the exact
 * function IDs are filled in from the kbase platform glue once confirmed. */
static uint64_t
shim_smc(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3)
{
	register uint64_t x0 __asm__("x0") = fid;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;
	/* arm_smccc_smc() passes x4..x7 = 0; the EL3 SiP handler ignores them for these
	 * FIDs, but match the stock convention so a stricter monitor sees clean args. */
	register uint64_t x4 __asm__("x4") = 0;
	register uint64_t x5 __asm__("x5") = 0;
	register uint64_t x6 __asm__("x6") = 0;
	register uint64_t x7 __asm__("x7") = 0;

	__asm__ volatile ("smc #0"
		: "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
		  "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
		:
		: "x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
	return x0;
}

/* SMC function IDs (SiP fast calls, SMC32) — verbatim from google-modules/soc/gs
 * include/linux/soc/samsung/exynos-smc.h on android-gs-caimito-6.1-android15, the
 * branch komodo (Pixel 9 Pro XL = zumapro/Tensor G4) builds from. */
#define SMC_PROTECTION_SET          0x82002010u
#define SMC_DRM_G3D_PPCFW_RESTORE   0x8200211Cu
#define PROT_G3D                    12u          /* 0xC */
#define SMC_PROTECTION_ENABLE       1u

/* Returns latched into boot_args diag so the captured XNU log shows each SMC result. */
uint64_t g3d_smc_prot_ret  = ~0ull;
uint64_t g3d_smc_ppcfw_ret = ~0ull;
#define CMU_G3D_BASE 0x1EE00000UL
/* probed absolute-address access, same abort handling as s2_rd/s2_wr */
static uint32_t abs_rd(uint64_t a)
{
	uint32_t v = 0;

	exc_probe_hit = 0;
	exc_probe_armed = 1;
	__asm__ volatile ("ldr %w0, [%1]" : "+r"(v) : "r"(a) : "memory");
	exc_probe_armed = 0;
	return exc_probe_hit ? (0xdead0000u | (uint32_t)(a & 0xffff)) : v;
}
static void abs_wr(uint64_t a, uint32_t v)
{
	exc_probe_hit = 0;
	exc_probe_armed = 1;
	__asm__ volatile ("str %w0, [%1]" : : "r"(v), "r"(a) : "memory");
	__asm__ volatile ("dsb sy" ::: "memory");
	exc_probe_armed = 0;
}
uint64_t g3d_smc_tzsave_ret = ~0ull, g3d_smc_tzrest_ret = ~0ull;
#define SMC_DRM_G3D_PPCFW_OFF       0x8200211Du
void g3d_power_cycle(void);

/* Bring up the g3d protected path through EL3, exactly as the stock Pixel kbase power_on
 * callback does (pixel_gpu_power.c:gpu_pm_power_on_top_nolock): after the g3d power domains
 * are on and the S2MPU MPT is programmed, BEFORE Mali reg init / MCU boot. BL31 leaves the
 * g3d PPMU/protected-path filter (need_smc=0x1ee10204 in the DTB) in a default-deny state;
 * PPCFW_RESTORE reprograms it so the MCU's first page-table-walk read to DRAM is allowed
 * instead of the external AXI abort (run mali=5: MMU RAWSTAT 0x10000, AS0 FAULTSTATUS=0 =
 * downstream bus error). Mainline Panthor never issues these. Sanctioned secure-monitor
 * interface (SiP fast calls), NOT a TrustZone exploit. */
void g3d_secure_enable(void)
{
	con_logstr("g3d: EL3 PROTECTION_SET + PPCFW_RESTORE", C_CYAN);
	g3d_smc_prot_ret  = shim_smc(SMC_PROTECTION_SET, 0, PROT_G3D, SMC_PROTECTION_ENABLE);
	con_log(" PROTECTION_SET ret", g3d_smc_prot_ret, g3d_smc_prot_ret ? C_YELLOW : C_GREEN);
	g3d_smc_ppcfw_ret = shim_smc(SMC_DRM_G3D_PPCFW_RESTORE, 0, 0, 0);
	con_log(" PPCFW_RESTORE ret", g3d_smc_ppcfw_ret, g3d_smc_ppcfw_ret ? C_YELLOW : C_GREEN);
}

/* D-TZPC save/restore of the g3d block, verbatim from stock exynos-pd_el3.c
 * (exynos_pd_tz_save / exynos_pd_tz_restore), which cal-if issues around every pd-g3d
 * power transition with addr = the DTB's need_smc (0x1ee10204). We do not power-cycle the
 * domain, so the pair is save-then-restore of the same state; restore is only sent if
 * save succeeded. Tells whether EL3 accepts these calls from us and what it answers. */
#define SMC_CMD_PREPARE_PD_ONOFF   0x82000410u
#define EXYNOS_GET_IN_PD_DOWN      0u
#define EXYNOS_WAKEUP_PD_DOWN      1u
#define RUNTIME_PM_TZPC_GROUP      2u
#define PD_G3D_NEED_SMC            0x1ee10204u

/* ---- stock power cycle of pd-embedded_g3d + pd-g3d --------------------------------------------
 * Runs a..e: with the domains left exactly as the bootloader had them, PPCFW_RESTORE answers 3
 * (stock: 0) and the GPU's first DMA is refused. Stock never starts the GPU in that state: it
 * always comes through a power-on of pd-g3d, which is more than the PMU bit. Reproduced here from
 * the stock sources, in stock order:
 *   kbase gpu_pm_power_off_top_nolock / gpu_pm_power_on_top_nolock (pixel_gpu_power.c)
 *   cal-if pmucal_local_disable / pmucal_local_enable (save seq, TZ save, off seq / on seq,
 *   TZ restore, restore seq), sequences g3d_* and embedded_g3d_* of flexpmu_cal_local_zuma.h
 *   PMU_ALIVE (0x1546xxxx) is written through EL3: pmucal_rae.c pmucal_write_reg -> set_priv_reg
 *   = SMC_CMD_PRIV_REG 0x82000504 (reg, 1 = write, value); reads are plain MMIO.
 * Nothing is changed unless EL3 first answers a PRIV_REG *read* of the pd-g3d CONFIGURATION
 * register with the value MMIO shows. */
#define SMC_CMD_PRIV_REG     0x82000504u
#define PMU_ALIVE_BASE       0x15460000UL
#define SYSREG_G3D_BASE      0x1EE20000UL
#define PMU_G3D_CONF         0x1a80
#define PMU_G3D_STATUS       0x1a84
#define PMU_EMB_CONF         0x1c80
#define PMU_EMB_STATUS       0x1c84
#define PMU_EMB_OUT          0x1ca0
#define SMC_PROTECTION_DISABLE 0u

struct g3d_seq { char op; uint8_t base; uint16_t off; uint32_t mask, value; };
static const struct g3d_seq g3d_save_seq[] = {
#include "g3d_save_table.inc"
};
#define G3D_SAVE_N (sizeof(g3d_save_seq) / sizeof(g3d_save_seq[0]))
static uint32_t g3d_saved[G3D_SAVE_N];

uint32_t g3d_pd_result;                  /* see the bit list in g3d_power_cycle() */
uint64_t g3d_smc_protd_ret = ~0ull;      /* PROTECTION_SET(DISABLE) */
uint64_t g3d_smc_ppcoff_ret = ~0ull;     /* PPCFW_OFF */

static void shim_udelay(uint64_t us)
{
	uint64_t frq, t0, t;

	__asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(frq));
	if (frq == 0)
		frq = 24576000;                            /* this SoC's timer clock, if CNTFRQ was left unset */
	__asm__ volatile ("mrs %0, cntpct_el0" : "=r"(t0));
	do {
		__asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r"(t));
	} while ((t - t0) * 1000000ull < us * frq);
}

static uint64_t seq_addr(const struct g3d_seq *q)
{
	return (q->base ? SYSREG_G3D_BASE : CMU_G3D_BASE) + q->off;
}

static void cmu_rmw(uint32_t off, uint32_t mask, uint32_t value)
{
	uint32_t v = abs_rd(CMU_G3D_BASE + off);

	abs_wr(CMU_G3D_BASE + off, (v & ~mask) | (value & mask));
}

/* PMU_ALIVE write through EL3 (set_priv_reg); remembers the first failure */
static void pmu_priv_wr(uint32_t off, uint32_t value)
{
	uint64_t r = shim_smc(SMC_CMD_PRIV_REG, PMU_ALIVE_BASE + off, 1, value);

	if (r != 0 && !(g3d_pd_result & 0xff00)) {
		g3d_pd_result |= ((uint32_t)r & 0x7f) << 8 | 0x8000;
		con_log("PRIV_REG write refused @", off, C_RED);
	}
}

/* wait until (PMU reg & 1) == want, as pmucal_rae_wait does (5000 x 1 us) */
static int pmu_wait(uint32_t off, uint32_t want)
{
	for (int i = 0; i < 5000; i++) {
		if ((abs_rd(PMU_ALIVE_BASE + off) & 1) == want)
			return 1;
		shim_udelay(1);
	}
	return 0;
}

void g3d_power_cycle(void)
{
	uint32_t conf = abs_rd(PMU_ALIVE_BASE + PMU_G3D_CONF);
	uint64_t probe = shim_smc(SMC_CMD_PRIV_REG, PMU_ALIVE_BASE + PMU_G3D_CONF, 0, 0);
	int skip = 0, ok = 1;

	con_logstr("g3d: stock power cycle", C_CYAN);
	con_log(" pd-g3d CONF (mmio)", conf, C_WHITE);
	con_log(" pd-g3d CONF (PRIV_REG)", probe, C_WHITE);
	if ((conf >> 16) == 0xdead || (uint32_t)probe != conf) {
		con_logstr(" PRIV_REG read does not match: nothing changed", C_YELLOW);
		return;                                    /* g3d_pd_result stays 0 */
	}
	g3d_pd_result |= 1;                                /* bit0: EL3 PRIV_REG usable */

	/* --- off, kbase order: PPCFW off, cores domain, protection off, top domain --- */
	g3d_smc_ppcoff_ret = shim_smc(SMC_DRM_G3D_PPCFW_OFF, 0, 0, 0);
	con_log(" PPCFW_OFF ret", g3d_smc_ppcoff_ret, C_WHITE);

	/* embedded_g3d_off[] */
	cmu_rmw(0x3044, 0x7, 0x6);
	pmu_priv_wr(PMU_EMB_CONF, abs_rd(PMU_ALIVE_BASE + PMU_EMB_CONF) & ~1u);
	if (pmu_wait(PMU_EMB_STATUS, 0))
		g3d_pd_result |= 2;                        /* bit1: cores domain went off */
	cmu_rmw(0x3044, 0x7, 0x2);
	cmu_rmw(0x0630, 0x10, 0); cmu_rmw(0x0640, 0x10, 0); cmu_rmw(0x0650, 0x10, 0); cmu_rmw(0x0660, 0x10, 0);
	cmu_rmw(0x0100, 0x10, 0); abs_wr(CMU_G3D_BASE + 0x0104, 0x18000001u);
	cmu_rmw(0x0180, 0x10, 0); abs_wr(CMU_G3D_BASE + 0x0184, 0x18000001u);

	g3d_smc_protd_ret = shim_smc(SMC_PROTECTION_SET, 0, PROT_G3D, SMC_PROTECTION_DISABLE);
	con_log(" PROTECTION_SET(off) ret", g3d_smc_protd_ret, C_WHITE);

	/* pmucal_local_disable(pd-g3d): save seq, TZ save, off seq */
	for (unsigned i = 0; i < G3D_SAVE_N; i++)
		if (g3d_save_seq[i].op == 'S')
			g3d_saved[i] = abs_rd(seq_addr(&g3d_save_seq[i])) & g3d_save_seq[i].mask;
	g3d_smc_tzsave_ret = shim_smc(SMC_CMD_PREPARE_PD_ONOFF, EXYNOS_GET_IN_PD_DOWN,
	                              PD_G3D_NEED_SMC, RUNTIME_PM_TZPC_GROUP);
	con_log(" TZ save ret", g3d_smc_tzsave_ret, g3d_smc_tzsave_ret ? C_YELLOW : C_GREEN);
	cmu_rmw(0x0800, 1u << 24, 0);                      /* g3d_off[]: CONTROLLER_OPTION bit 24 */
	pmu_priv_wr(PMU_G3D_CONF, abs_rd(PMU_ALIVE_BASE + PMU_G3D_CONF) & ~1u);
	if (pmu_wait(PMU_G3D_STATUS, 0))
		g3d_pd_result |= 4;                        /* bit2: top domain went off */
	con_log(" pd-g3d STATUS after off", abs_rd(PMU_ALIVE_BASE + PMU_G3D_STATUS), C_WHITE);

	/* --- on: pmucal_local_enable(pd-g3d): on seq, TZ restore, restore seq --- */
	pmu_priv_wr(PMU_G3D_CONF, abs_rd(PMU_ALIVE_BASE + PMU_G3D_CONF) | 1u);
	if (!pmu_wait(PMU_G3D_STATUS, 1)) {
		con_logstr(" pd-g3d did NOT come back on", C_RED);
		return;                                    /* its registers would abort: stop here */
	}
	g3d_pd_result |= 8;                                /* bit3: top domain back on */
	g3d_smc_tzrest_ret = shim_smc(SMC_CMD_PREPARE_PD_ONOFF, EXYNOS_WAKEUP_PD_DOWN,
	                              PD_G3D_NEED_SMC, RUNTIME_PM_TZPC_GROUP);
	con_log(" TZ restore ret", g3d_smc_tzrest_ret, g3d_smc_tzrest_ret ? C_YELLOW : C_GREEN);
	for (unsigned i = 0; i < G3D_SAVE_N; i++) {            /* pmucal_rae_restore_seq */
		const struct g3d_seq *q = &g3d_save_seq[i];
		uint64_t a = seq_addr(q);

		if (skip) { skip = 0; continue; }
		switch (q->op) {
		case 'S':
			if (q->mask == 0xffffffffu) abs_wr(a, g3d_saved[i]);
			else abs_wr(a, (abs_rd(a) & ~q->mask) | (g3d_saved[i] & q->mask));
			break;
		case 'W':
			abs_wr(a, (abs_rd(a) & ~q->mask) | (q->value & q->mask));
			break;
		case 'K':
			skip = ((abs_rd(a) & q->mask) == q->value);
			break;
		case 'T': {
			int done = 0;

			for (int t = 0; t < 5000 && !done; t++) {
				done = ((abs_rd(a) & q->mask) == q->value);
				if (!done) shim_udelay(1);
			}
			if (!done) { ok = 0; con_log(" PLL wait timed out @", q->off, C_YELLOW); }
			break;
		}
		}
	}
	if (ok)
		g3d_pd_result |= 0x10;                     /* bit4: restore seq without a PLL timeout */

	/* embedded_g3d_on[] */
	abs_wr(CMU_G3D_BASE + 0x0104, 0x38000003u); cmu_rmw(0x0100, 0x10, 0x10);
	abs_wr(CMU_G3D_BASE + 0x0184, 0x38000003u); cmu_rmw(0x0180, 0x10, 0x10);
	cmu_rmw(0x0630, 0x10, 0x10); cmu_rmw(0x0640, 0x10, 0x10); cmu_rmw(0x0650, 0x10, 0x10); cmu_rmw(0x0660, 0x10, 0x10);
	pmu_priv_wr(PMU_EMB_OUT | 0xc000, 0x2);            /* SET_BIT_ATOMIC: offset | 0xc000 */
	shim_udelay(0x118);
	pmu_priv_wr(PMU_EMB_CONF, abs_rd(PMU_ALIVE_BASE + PMU_EMB_CONF) | 1u);
	if (pmu_wait(PMU_EMB_STATUS, 1))
		g3d_pd_result |= 0x20;                     /* bit5: cores domain back on */
	con_log(" power cycle result", g3d_pd_result, (g3d_pd_result & 0x803f) == 0x3f ? C_GREEN : C_YELLOW);
}

static void s2_wait_idle(void)
{
	for (int i = 0; i < 1000000; i++) {
		if (!(s2_rd(REG_NS_STATUS) & (STATUS_BUSY | STATUS_ON_INVALIDATING)))
			return;
	}
	con_logstr("S2MPU STATUS busy", C_YELLOW);
}

/* Read latched fault info per VID: denied PA + access type. Call at EL2 after a faulting
 * GPU DMA to turn "probably the S2MPU" into proof (the GPU's own FAULTSTATUS was 0). */
void s2mpu_dump_faults(void)
{
	uint32_t fs = s2_rd(REG_NS_FAULT_STATUS);

	con_log("S2MPU FSTAT", fs, fs ? C_RED : C_GREEN);
	if (fs == 0)
		return;
	for (int vid = 0; vid < NR_VIDS; vid++) {
		uint32_t info = s2_rd(REG_NS_FAULT_INFO(vid));
		uint64_t pa;

		if (info == 0)
			continue;
		pa = (uint64_t)s2_rd(REG_NS_FAULT_PA_LOW(vid)) |
		     ((uint64_t)s2_rd(REG_NS_FAULT_PA_HIGH(vid)) << 32);
		con_log("S2MPU VID", (uint64_t)vid, C_WHITE);
		con_log(" denied PA", pa, C_RED);
		con_log(" info", info, C_RED);
	}
}

/* V9 register additions — verbatim from the real Pixel 9 driver, google-modules/soc/gs
 * drivers/soc/google/pkvm-s2mpu/common/kvm_s2mpu.h (android-gs-caimito-6.1-android15).
 * On V9 CTRL0 bit0 is DIS_CHK_S1L1PTW, NOT enable: protection is enabled per VID at 0x50. */
#define REG_NS_V9_CFG_MPTW_ATTRIBUTE          0x0010
#define REG_NS_INTERRUPT_ENABLE_PER_VID_SET   0x0020
#define REG_NS_V9_CTRL_PROT_EN_PER_VID_SET    0x0050
#define REG_NS_V9_CTRL_ERR_RESP_T_PER_VID_SET 0x0070
#define REG_NS_NUM_CONTEXT                    0x0100
#define REG_NS_CONTEXT_CFG_VALID_VID          0x0104
#define REG_NS_V9_INVALIDATION_BARRIER_CMD    0x102C
#define REG_NS_V9_INVALIDATION_BARRIER_COMP   0x1030
#define ALL_VIDS_BITMAP                       0xFFu

uint32_t s2mpu_diag_nctx;       /* NUM_CONTEXT & 0xf */
uint32_t s2mpu_diag_ctxcfg;     /* CONTEXT_CFG_VALID_VID read back */
uint32_t s2mpu_diag_proten;     /* PROT_EN_PER_VID read back */
uint32_t s2mpu_diag_pe0, s2mpu_diag_ctx0, s2mpu_diag_mpt00;  /* same three as ABL left them, before any write */

/* Open the g3d S2MPU exactly as the stock V9 hypervisor driver does (hyp/s2mpu.c:
 * initialize_with_prot(MPT_PROT_RW)): __initialize_ctx -> L1 entries -> __all_invalidation
 * -> __set_control_regs_v9. The earlier attempts skipped CONTEXT_CFG_VALID_VID (so the L1ENTRY
 * writes were ignored) and wrote V1/V2 CTRL0 bits, so they never opened anything. */
void s2mpu_program_allow_all(void)
{
	uint32_t nctx, cfg = 0;

	con_logstr("S2MPU g3d: V9 ctx + RW MPT + PROT_EN", C_CYAN);

	/* How ABL left the unit, before we write anything: tells whether it was blocking at all. */
	s2mpu_diag_pe0   = s2_rd(REG_NS_V9_CTRL_PROT_EN_PER_VID_SET);
	s2mpu_diag_ctx0  = s2_rd(REG_NS_CONTEXT_CFG_VALID_VID);
	s2mpu_diag_mpt00 = s2_rd(REG_NS_L1ENTRY_ATTR(0, 0));
	con_log("S2MPU reset PROT_EN", s2mpu_diag_pe0, C_WHITE);
	con_log("S2MPU reset CTX_CFG", s2mpu_diag_ctx0, C_WHITE);
	con_log("S2MPU reset MPT[0,0]", s2mpu_diag_mpt00, C_WHITE);

	/* __context_cfg_valid_vid: ctx i <- vid i, for i < num_ctx; VALID = bit 4i+3 */
	nctx = s2_rd(REG_NS_NUM_CONTEXT) & 0xF;
	s2mpu_diag_nctx = nctx;
	for (uint32_t ctx = 0; ctx < NR_VIDS && ctx < nctx; ctx++)
		cfg |= (ctx << (4 * ctx)) | BIT(4 * ctx + 3);
	con_log("S2MPU NUM_CONTEXT", nctx, nctx ? C_GREEN : C_RED);
	s2_wr(REG_NS_CONTEXT_CFG_VALID_VID, cfg);
	s2mpu_diag_ctxcfg = s2_rd(REG_NS_CONTEXT_CFG_VALID_VID);
	con_log("S2MPU CTX_CFG", s2mpu_diag_ctxcfg, (s2mpu_diag_ctxcfg == cfg) ? C_GREEN : C_RED);

	for (int gb = 0; gb < S2MPU_NR_GB; gb++)
		for (int vid = 0; vid < NR_VIDS; vid++)
			s2_wr(REG_NS_L1ENTRY_ATTR(vid, gb), S2MPU_L1_ATTR(gb));

	s2mpu_diag_mpt0 = s2_rd(REG_NS_L1ENTRY_ATTR(0, 0));
	con_log("S2MPU MPT[0,0] readback", s2mpu_diag_mpt0,
	        (s2mpu_diag_mpt0 == L1ENTRY_ATTR_1G_RW) ? C_GREEN : C_RED);

	/* __all_invalidation: invalidate, barrier (SYNC at 0x102C, COMP bit0 at 0x1030,
	 * 5 tries with growing bounded polls), then wait while busy. */
	s2_wr(REG_NS_ALL_INVALIDATION, INVALIDATION_INVALIDATE);
	/* no barrier: stock issues it only with built-in-sync or sysmmu_syncs children, g3d has neither */
	s2_wait_idle();

	/* __set_control_regs_v9 */
	s2_wr(REG_NS_V9_CTRL_ERR_RESP_T_PER_VID_SET, ALL_VIDS_BITMAP);
	s2_wr(REG_NS_INTERRUPT_ENABLE_PER_VID_SET, ALL_VIDS_BITMAP);
	s2_wr(REG_NS_CTRL0, 0);
	s2_wr(REG_NS_V9_CTRL_PROT_EN_PER_VID_SET, ALL_VIDS_BITMAP);
	s2_wr(REG_NS_V9_CFG_MPTW_ATTRIBUTE, 0);

	s2mpu_diag_ctrl0b = s2_rd(REG_NS_CTRL0);
	s2mpu_diag_proten = s2_rd(REG_NS_V9_CTRL_PROT_EN_PER_VID_SET);
	con_log("S2MPU CTRL0 (after)", s2mpu_diag_ctrl0b, C_WHITE);
	con_log("S2MPU PROT_EN", s2mpu_diag_proten, C_WHITE);
}

/* Open the g3d S2MPU for all GPU DMA with the stock V9 sequence, then the EL3 calls. EL2, MMU on. */
void s2mpu_open_g3d(void)
{
	uint32_t ver = s2_rd(REG_NS_VERSION);
	uint32_t ctrl0 = s2_rd(REG_NS_CTRL0);

	s2mpu_diag_ver = ver;
	s2mpu_diag_ctrl0 = ctrl0;
	con_log("S2MPU VER", ver, ((ver & VERSION_CHECK_MASK) == S2MPU_VERSION_9) ? C_GREEN : C_YELLOW);
	con_log("S2MPU CTRL0 (before)", ctrl0, C_WHITE);

#ifdef G3D_PD_CYCLE
	g3d_power_cycle();       /* stock power-off + power-on of both g3d domains, EL3 hooks included */
#endif
	s2mpu_program_allow_all();
	{
		/* SErrors are masked in the shim: an asynchronous abort from one of the writes above
		 * would stay pending and fire the moment XNU unmasks. Report it here (ISR_EL1.A). */
		uint64_t isr;

		__asm__ volatile ("mrs %0, isr_el1" : "=r"(isr));
		if (isr & BIT(8)) {
			s2mpu_diag_refused |= 0x80000000u;
			con_logstr("S2MPU: SError PENDING after writes", C_RED);
		}
	}

	/* Then the EL3 secure-path bring-up the stock driver does right after the S2MPU resume,
	 * before any Mali reg write: enable g3d protection + restore PPCFW. Top suspect for the
	 * AS0 bus abort alongside the S2MPU itself. Skipped when built with -DNO_G3D_SMC (bisection). */
#ifndef NO_G3D_SMC
	g3d_secure_enable();
#endif
}
