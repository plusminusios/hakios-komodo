/*
 * komodo: the GPU (Mali Immortalis-G715, Valhall with a command stream frontend, "CSF"),
 * as far as it can be seen without changing anything. Only with boot-arg mali=N.
 *
 * This is the first step of the same road the reference port took with its Adreno
 * (redwood_adreno.c, "the probe driver"): find out in small steps what the GPU block
 * looks like when this kernel starts, reads before writes, each step saying what it is
 * about to touch before it touches it, and a step that does not find what it needs ends
 * the sequence instead of going on blind.
 *
 *   1  reads   the two power domains of the GPU in the PMU (always on, safe to read):
 *              pd-g3d @ 0x15461A80 ("top": the GPU's control, its MMU, its S2MPU) and
 *              pd-embedded_g3d @ 0x15461C80 ("cores"; its STATUS bit 0 is what Google's
 *              kbase reads as gpu_pmu_status_reg_offset = 0x1c84, mask 0x1)
 *   2  reads   only if "top" is on: the GPU's identity and what it has (GPU_ID,
 *              *_FEATURES, *_PRESENT, *_READY, MCU_STATUS) and the first words of the
 *              S2MPU in front of it (s2mpu_s0_g3d @ 0x1EE70000, google,s2mpu-v9)
 *
 * Nothing is written. Turning the domains on is a later step and needs more than a PMU
 * write: the device tree gives pd-g3d need_smc = <0x1ee10204>, so Linux asks the secure
 * monitor to restore the block's security setup after power-on, and without that the
 * GPU's registers may not answer to this world at all.
 *
 * Addresses: komodo's own device tree (vendor_kernel_boot, google,zumapro):
 *   mali@1F000000 { reg = <0x00 0x1f000000 0x1000000>; interrupts JOB 0x15b, MMU 0x15c,
 *                   GPU 0x15a; power-domains = <pd-g3d pd-embedded_g3d>; s2mpus; }
 * Register offsets: Linux drivers/gpu/drm/panthor/panthor_regs.h (the CSF GPUs).
 * The CSF firmware this GPU wants is on the phone's vendor partition:
 *   /vendor/firmware/mali_csffw-r48p0.bin .. r52p0.bin (komodo/research/live/fw/).
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define PD_G3D_PA               0x15461A80UL    /* "top" */
#define PD_EMB_G3D_PA           0x15461C80UL    /* "cores" */
#define PD_SIZE                 0x20
#define GPU_PA                  0x1F000000UL
#define GPU_MAP_SIZE            0x1000          /* the GPU control page is all step 2 reads */
#define S2MPU_G3D_PA            0x1EE70000UL
#define S2MPU_MAP_SIZE          0x1000

/* panthor_regs.h */
#define GPU_ID                  0x000
#define GPU_L2_FEATURES         0x004
#define GPU_CORE_FEATURES       0x008
#define GPU_TILER_FEATURES      0x00C
#define GPU_MEM_FEATURES        0x010
#define GPU_MMU_FEATURES        0x014
#define GPU_AS_PRESENT          0x018
#define GPU_CSF_ID              0x01C
#define GPU_INT_RAWSTAT         0x020
#define GPU_STATUS              0x034
#define GPU_FAULT_STATUS        0x03C
#define GPU_SHADER_PRESENT_LO   0x100
#define GPU_SHADER_PRESENT_HI   0x104
#define GPU_TILER_PRESENT_LO    0x110
#define GPU_L2_PRESENT_LO       0x120
#define GPU_SHADER_READY_LO     0x140
#define GPU_TILER_READY_LO      0x150
#define GPU_L2_READY_LO         0x160
#define MCU_CONTROL             0x700
#define MCU_STATUS              0x704

static uint32_t mali_pause_ms = 1500;

/* one plain 32-bit load, the compiler does not get to choose the instruction */
static uint32_t __attribute__((noinline))
rd(vm_offset_t address)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (address) : "memory");
	return value;
}

/* say what is about to be touched, and give the log time to leave the phone before it is */
static void
announce(const char *what)
{
	printf("KOMODO MALI: about to read %s\n", what);
	delay_for_interval(mali_pause_ms, NSEC_PER_MSEC);
}

static void
dump_words(const char *name, vm_offset_t va, uint32_t pa, uint32_t count)
{
	for (uint32_t i = 0; i < count; i += 4) {
		printf("KOMODO MALI: %s %#x: %08x %08x %08x %08x\n", name, pa + i * 4,
		    rd(va + i * 4), rd(va + i * 4 + 4), rd(va + i * 4 + 8), rd(va + i * 4 + 12));
	}
}

static int
step1_power_domains(uint32_t *top_on, uint32_t *cores_on)
{
	vm_offset_t top, cores;

	announce("the PMU's GPU power domains (pd-g3d 0x15461a80, pd-embedded_g3d 0x15461c80)");
	top = ml_io_map(PD_G3D_PA, PD_SIZE);
	cores = ml_io_map(PD_EMB_G3D_PA, PD_SIZE);
	if (top == 0 || cores == 0) {
		printf("KOMODO MALI: step 1: could not map the PMU\n");
		return 0;
	}
	/*
	 * Only CONFIGURATION (+0), STATUS (+4) and OPTION (+8): run m42 read +0..+0x10 of pd-g3d and
	 * took a synchronous external abort at +0x14 (ESR 0x96000010) -- not every word of a
	 * domain's 0x20 bytes is backed for this world.
	 */
	printf("KOMODO MALI: pd-g3d          CONFIG %08x STATUS %08x OPTION %08x\n",
	    rd(top), rd(top + 4), rd(top + 8));
	printf("KOMODO MALI: pd-embedded_g3d CONFIG %08x STATUS %08x OPTION %08x\n",
	    rd(cores), rd(cores + 4), rd(cores + 8));
	/* exynos-pd: +0 CONFIGURATION, +4 STATUS; bit 0 of STATUS is "on" */
	*top_on = rd(top + 4) & 1;
	*cores_on = rd(cores + 4) & 1;
	printf("KOMODO MALI: step 1: top (pd-g3d) is %s, cores (pd-embedded_g3d) are %s\n",
	    *top_on ? "ON" : "off", *cores_on ? "ON" : "off");
	return 1;
}

static int
step2_identity(void)
{
	vm_offset_t gpu, s2mpu;
	uint32_t id, shader_lo, shader_hi;

	announce("the GPU's control registers (0x1f000000)");
	gpu = ml_io_map(GPU_PA, GPU_MAP_SIZE);
	if (gpu == 0) {
		printf("KOMODO MALI: step 2: could not map the GPU\n");
		return 0;
	}
	id = rd(gpu + GPU_ID);
	printf("KOMODO MALI: GPU_ID %08x: arch %u.%u.%u, product major %u, version %u.%u status %u\n",
	    id, id >> 28, (id >> 24) & 0xf, (id >> 20) & 0xf, (id >> 16) & 0xf,
	    (id >> 12) & 0xf, (id >> 4) & 0xff, id & 0xf);
	if (id == 0 || id == 0xffffffff) {
		printf("KOMODO MALI: step 2: GPU_ID reads %08x -- the block does not answer to this world "
		    "(no power, no clock, or secure only); stopping\n", id);
		return 0;
	}
	printf("KOMODO MALI: L2_FEATURES %08x CORE_FEATURES %08x TILER_FEATURES %08x MEM_FEATURES %08x\n",
	    rd(gpu + GPU_L2_FEATURES), rd(gpu + GPU_CORE_FEATURES), rd(gpu + GPU_TILER_FEATURES),
	    rd(gpu + GPU_MEM_FEATURES));
	printf("KOMODO MALI: MMU_FEATURES %08x AS_PRESENT %08x CSF_ID %08x\n",
	    rd(gpu + GPU_MMU_FEATURES), rd(gpu + GPU_AS_PRESENT), rd(gpu + GPU_CSF_ID));
	shader_lo = rd(gpu + GPU_SHADER_PRESENT_LO);
	shader_hi = rd(gpu + GPU_SHADER_PRESENT_HI);
	printf("KOMODO MALI: SHADER_PRESENT %08x%08x (%u cores) TILER_PRESENT %08x L2_PRESENT %08x\n",
	    shader_hi, shader_lo, __builtin_popcount(shader_lo) + __builtin_popcount(shader_hi),
	    rd(gpu + GPU_TILER_PRESENT_LO), rd(gpu + GPU_L2_PRESENT_LO));
	printf("KOMODO MALI: READY shader %08x tiler %08x l2 %08x; GPU_STATUS %08x FAULT %08x RAWSTAT %08x\n",
	    rd(gpu + GPU_SHADER_READY_LO), rd(gpu + GPU_TILER_READY_LO), rd(gpu + GPU_L2_READY_LO),
	    rd(gpu + GPU_STATUS), rd(gpu + GPU_FAULT_STATUS), rd(gpu + GPU_INT_RAWSTAT));
	printf("KOMODO MALI: MCU_CONTROL %08x MCU_STATUS %08x (0 disabled, 1 enabled, 2 halt, 3 fatal)\n",
	    rd(gpu + MCU_CONTROL), rd(gpu + MCU_STATUS));

	/*
	 * Not read: the S2MPU in front of the GPU (s2mpu_s0_g3d @ 0x1ee70000). Run m43 took a
	 * synchronous external abort at its +4: on Android it is pKVM's (EL2), and it is not
	 * this world's to look at. Whether it lets the GPU reach memory is for the first DMA
	 * (the MCU fetching its firmware) to say.
	 */
	(void)s2mpu;
	return 1;
}

/*
 * The probe runs on a thread of its own, mali_delay seconds (default 60) after it is started:
 * by then the USB console is up and every line reaches the PC, so a probe that stops the
 * machine still leaves its last "about to read" in the log. (Run m41 called it straight from
 * bsd_init, before the root -- and the USB console with it -- was up: the phone went back to
 * Android with an empty console and nothing said where.)
 */
static uint32_t mali_steps, mali_delay_s = 60;

static void
mali_thread(void *arg __unused, wait_result_t wr __unused)
{
	uint32_t top_on = 0, cores_on = 0;

	delay_for_interval(mali_delay_s, NSEC_PER_SEC);
	printf("KOMODO MALI: probe, steps 1..%u (read only)\n", mali_steps);
	if (!step1_power_domains(&top_on, &cores_on) || mali_steps < 2) {
		printf("KOMODO MALI: done\n");
		return;
	}
	if (!top_on) {
		printf("KOMODO MALI: step 2 skipped: the GPU's power domain is off, and reading an unpowered "
		    "block would stop the machine; switching it on is the next step to write\n");
		return;
	}
	(void)step2_identity();
	printf("KOMODO MALI: done\n");
}

void komodo_mali_start(void);

void
komodo_mali_start(void)
{
	thread_t thread;

	if (!PE_parse_boot_argn("mali", &mali_steps, sizeof(mali_steps)) || mali_steps == 0) {
		return;
	}
	(void)PE_parse_boot_argn("mali_pause", &mali_pause_ms, sizeof(mali_pause_ms));
	(void)PE_parse_boot_argn("mali_delay", &mali_delay_s, sizeof(mali_delay_s));
	printf("KOMODO MALI: probe armed: steps 1..%u in %u s\n", mali_steps, mali_delay_s);
	if (kernel_thread_start(mali_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
