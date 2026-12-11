/* fb.c — framebuffer discovery (freestanding). See fb.h. */
#include "fb.h"
#include "fdt.h"
#include "console.h"

int fb_discover(const void *fdt, struct fb_info *out)
{
    /* Default geometry: the verified native komodo panel. */
    out->base   = 0;
    out->width  = KOMODO_FB_W;
    out->height = KOMODO_FB_H;
    out->stride = KOMODO_FB_STRIDE;
    out->source = FB_SRC_FALLBACK;

    if (fdt && fdt_valid(fdt)) {
        uint64_t base = 0, size = 0;
        /* 1. simple-framebuffer (some bootloaders inject one at runtime). */
        if (fdt_find_reg_by_compatible(fdt, "simple-framebuffer", &base, &size) == 0
            && base) {
            out->base = base;
            out->source = FB_SRC_SIMPLEFB;
            /* keep native geometry unless a real driver reads the node props */
            return out->source;
        }
    }

#ifndef SHIM_HOST
    /* 2. Ask the DPU directly: DPP0 RDMA_BASEADDR_P0 holds the live fb address
     * the bootloader programmed (zuma/zumapro). This is the robust source on
     * komodo (no fb node in the FDT; the region is CMA-allocated at runtime). */
    {
        uint32_t dpp = *(volatile uint32_t *)DPP0_RDMA_BASEADDR_P0;
        if (dpp >= 0x80000000u) {   /* plausible DRAM address */
            out->base = dpp;
            out->source = FB_SRC_DPP;
            return out->source;
        }
    }
#endif

    /* 3. Fallback: best-guess address, native geometry. */
    out->base = KOMODO_FB_FALLBACK;
    out->source = FB_SRC_FALLBACK;
    return out->source;
}

/*
 * Make the panel show what we just drew.
 *
 * This phone's panel is a command-mode OLED: it keeps the last frame in its own
 * RAM, and DECON pushes a new one only when two things are true at once -- a
 * shadow-register update has been requested, and the hardware trigger (the
 * panel's TE line) is unmasked. Writing pixels into the framebuffer alone
 * changes nothing on glass, which is the single worst failure this port could
 * have: every diagnostic in the whole project is a photograph of this screen.
 *
 * So we do exactly what the vendor driver does in
 * decon_reg_update_req_and_unmask() (cal_9865/decon_reg.c:2145):
 *
 *   decon_reg_update_req_global(0): write ~0 under SHD_REG_UP_REQ_GLOBAL |
 *       SHD_REG_UP_REQ_CMP, i.e. set both bits (the CMP bit is included for
 *       every DECON id except 2, and we are id 0).
 *   decon_reg_set_trigger(..., DECON_TRIG_UNMASK) in HW-trigger mode: write
 *       HW_TRIG_EN under the mask HW_TRIG_EN | HW_TRIG_MASK_DECON, i.e. set
 *       bit 0 and clear bit 4 -- and nothing else.
 *
 * "And nothing else" is the part that matters. The earlier version of this
 * function stored the literal 0x3061 into TRIG_CON, which also forces
 * HW_TRIG_SEL (bits 25:24) to DDI0 and zeroes HW_TRIG_EDGE_POLARITY,
 * HW_TRIG_ACTIVE_VALUE, HW_TRIG_SKIP and SW_TRIG_EN. Those bits describe how
 * this particular panel's TE signal behaves, ABL has already set them to
 * something that works, and we have no business guessing at them. Read, modify,
 * write -- the same as cal_write_mask().
 */
void fb_decon_trigger(void)
{
#ifndef SHIM_HOST
    volatile uint32_t *up = (volatile uint32_t *)DECON0_SHD_REG_UP_REQ;
    volatile uint32_t *trig = (volatile uint32_t *)DECON0_TRIG_CON;

    *up = *up | (SHD_REG_UP_REQ_GLOBAL | SHD_REG_UP_REQ_CMP);
    __asm__ volatile("dsb sy" ::: "memory");
    *trig = (*trig & ~HW_TRIG_MASK_DECON) | HW_TRIG_EN;
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}
