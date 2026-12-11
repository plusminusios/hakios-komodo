/* fb.h — discover the bootloader framebuffer for the komodo shim.
 *
 * komodo has no framebuffer node in its static FDT and the region is CMA-
 * allocated (reserved-memory/vframe = shared-dma-pool), so there is no fixed
 * address to read offline. fb_discover() tries, in order:
 *   1. a "simple-framebuffer" node in the (live) FDT  [source FB_SRC_SIMPLEFB]
 *   2. the ABL/chosen framebuffer address, if present  [FB_SRC_CHOSEN]
 *   3. the compile-time fallback KOMODO_FB_FALLBACK     [FB_SRC_FALLBACK]
 * Geometry defaults to the known native panel (1344x2992) unless the node
 * carries width/height/stride. The chosen source is reported on screen so the
 * first hardware session can confirm the real address.
 */
#ifndef KOMODO_SHIM_FB_H
#define KOMODO_SHIM_FB_H

#include <stdint.h>

enum { FB_SRC_FALLBACK = 0, FB_SRC_SIMPLEFB = 1, FB_SRC_CHOSEN = 2, FB_SRC_DPP = 3 };

/* zumapro DPU registers. Every number below is from Google's own sources for
 * this exact SoC, not from a sibling: the bases from komodo's own DTB
 * (drmdecon@19470000 reg-names "main", drmdpp@19900000 reg-names "dma"), the
 * offsets and bit positions from kernel/google-modules/display/samsung, branch
 * android-gs-caimito-6.1-android16, cal_9865/ -- 9865 IS Tensor G4.
 *
 *   regs-dpp.h:175    RDMA_BASEADDR_P0      0x0040
 *   regs-decon.h:95   TRIG_CON              0x0030
 *   regs-decon.h:112  HW_TRIG_EN            (1 << 0)
 *   regs-decon.h:108  HW_TRIG_MASK_DECON    (1 << 4)
 *   regs-decon.h:132  SHD_REG_UP_REQ        0x0050
 *   regs-decon.h:133  SHD_REG_UP_REQ_GLOBAL (1 << 31)
 *   regs-decon.h:137  SHD_REG_UP_REQ_CMP    (1 << 20)
 *
 * DPP0 RDMA_BASEADDR_P0 holds the live bootloader framebuffer address. It is a
 * 32-bit register and the address we read is physical, because ABL runs with
 * the DPU SysMMU off; once Linux is up the same register holds an IOVA instead.
 */
#define DPP0_RDMA_BASEADDR_P0  0x19900040UL
#define DECON0_TRIG_CON        0x19470030UL
#define DECON0_SHD_REG_UP_REQ  0x19470050UL
#define HW_TRIG_EN             (1U << 0)
#define HW_TRIG_MASK_DECON     (1U << 4)
#define SHD_REG_UP_REQ_GLOBAL  (1U << 31)
#define SHD_REG_UP_REQ_CMP     (1U << 20)

struct fb_info {
    uint64_t base;
    uint32_t width, height, stride;
    int      source;   /* enum above */
};

/* Fill `out` from the FDT at `fdt` (may be NULL -> fallback only).
 * Returns out->source. */
int fb_discover(const void *fdt, struct fb_info *out);

/* Unmask the DECON0 hardware trigger so the panel refreshes from the fb.
 * Without this the Tensor DPU leaves the panel black after ABL hands off.
 * No-op on the host build. */
void fb_decon_trigger(void);

#endif
