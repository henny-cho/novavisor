/* GICv3 memory-mapped register layout: offsets and bit fields fixed by the GIC architecture, shared by
 *   - the board GIC driver    (EL2, physical GIC bring-up)
 *   - the vgic component      (EL2, register emulation)
 *   - demo guest helpers      (EL1, guest programming the vGIC)
 *
 * Frame bases (board/guest platform) and advertised IDs (emulation policy) stay out. Plain #defines only: this
 * header must survive the assembler and the C/C++ compilers alike. */

#ifndef NOVA_GICV3_REGS_H
#define NOVA_GICV3_REGS_H

/* Macros are the point here (C and assembler consumers) — the usual
 * constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* Frame sizes. */
#define NOVA_GICD_FRAME_SIZE  0x10000 /* 64 KiB distributor */
#define NOVA_GICR_FRAME_SIZE  0x20000 /* GICv3 redistributor: RD + SGI frames */
#define NOVA_GICR_FRAME_SIZE4 0x40000 /* GICv4 (TYPER.VLPIS): + VLPI frames */

/* Distributor (GICD_BASE + offset). */
#define NOVA_GICD_CTLR   0x0000
#define NOVA_GICD_TYPER  0x0004
#define NOVA_GICD_IIDR   0x0008
#define NOVA_GICD_TYPER2 0x000C
#define NOVA_GICD_PIDR2  0xFFE8

/* Distributor banks. Word 0 covers private INTIDs and is the
 * redistributor's job under affinity routing. */
#define NOVA_GICD_IGROUPR    0x0080
#define NOVA_GICD_ISENABLER  0x0100
#define NOVA_GICD_ICENABLER  0x0180
#define NOVA_GICD_ISPENDR    0x0200
#define NOVA_GICD_ICPENDR    0x0280
#define NOVA_GICD_ISACTIVER  0x0300
#define NOVA_GICD_ICACTIVER  0x0380
#define NOVA_GICD_IGRPMODR   0x0D00
#define NOVA_GICD_IGROUPR1   (NOVA_GICD_IGROUPR + 4)
#define NOVA_GICD_ISENABLER1 (NOVA_GICD_ISENABLER + 4)
#define NOVA_GICD_ICENABLER1 (NOVA_GICD_ICENABLER + 4)
#define NOVA_GICD_ISPENDR1   (NOVA_GICD_ISPENDR + 4)
#define NOVA_GICD_ICPENDR1   (NOVA_GICD_ICPENDR + 4)
#define NOVA_GICD_ISACTIVER1 (NOVA_GICD_ISACTIVER + 4)
#define NOVA_GICD_ICACTIVER1 (NOVA_GICD_ICACTIVER + 4)
#define NOVA_GICD_IPRIORITYR 0x0400 /* byte-indexed by INTID */
#define NOVA_GICD_ICFGR      0x0C00
#define NOVA_GICD_ICFGR2     (NOVA_GICD_ICFGR + 8)
#define NOVA_GICD_ICFGR3     (NOVA_GICD_ICFGR + 12)
#define NOVA_GICD_IGRPMODR1  (NOVA_GICD_IGRPMODR + 4)
#define NOVA_GICD_IROUTER    0x6000 /* 64-bit, +8 per INTID */

/* GICD_CTLR bits (affinity-routing view). */
#define NOVA_GICD_CTLR_ENABLE_GRP1 (1U << 1)
#define NOVA_GICD_CTLR_ARE         (1U << 4)
#define NOVA_GICD_CTLR_DS          (1U << 6)
#define NOVA_GICD_CTLR_RWP         (1U << 31)

/* Redistributor RD_base frame (GICR_BASE + offset). */
#define NOVA_GICR_CTLR     0x0000
#define NOVA_GICR_IIDR     0x0004
#define NOVA_GICR_TYPER    0x0008 /* 64-bit */
#define NOVA_GICR_TYPER_HI 0x000C
#define NOVA_GICR_WAKER    0x0014
#define NOVA_GICR_PIDR2    0xFFE8

/* GICR_TYPER bits (low word). */
#define NOVA_GICR_TYPER_LAST  (1U << 4) /* last redistributor frame */
#define NOVA_GICR_TYPER_VLPIS (1U << 1) /* GICv4: VLPI frames follow the SGI frame */

/* GICR_CTLR bits. */
#define NOVA_GICR_CTLR_RWP (1U << 3)

/* GICR_WAKER bits. */
#define NOVA_GICR_WAKER_PROCESSOR_SLEEP (1U << 1)
#define NOVA_GICR_WAKER_CHILDREN_ASLEEP (1U << 2)

/* Redistributor SGI_base frame (RD_base + 64 KiB + offset). */
#define NOVA_GICR_SGI_FRAME  0x10000
#define NOVA_GICR_IGROUPR0   (NOVA_GICR_SGI_FRAME + 0x0080)
#define NOVA_GICR_ISENABLER0 (NOVA_GICR_SGI_FRAME + 0x0100)
#define NOVA_GICR_ICENABLER0 (NOVA_GICR_SGI_FRAME + 0x0180)
#define NOVA_GICR_ISPENDR0   (NOVA_GICR_SGI_FRAME + 0x0200)
#define NOVA_GICR_ICPENDR0   (NOVA_GICR_SGI_FRAME + 0x0280)
#define NOVA_GICR_ISACTIVER0 (NOVA_GICR_SGI_FRAME + 0x0300)
#define NOVA_GICR_ICACTIVER0 (NOVA_GICR_SGI_FRAME + 0x0380)
#define NOVA_GICR_IPRIORITYR (NOVA_GICR_SGI_FRAME + 0x0400)
#define NOVA_GICR_ICFGR0     (NOVA_GICR_SGI_FRAME + 0x0C00)
#define NOVA_GICR_ICFGR1     (NOVA_GICR_SGI_FRAME + 0x0C04)
#define NOVA_GICR_IGRPMODR0  (NOVA_GICR_SGI_FRAME + 0x0D00)

/* Virtual CPU interface list registers: ICH_LR<n>_EL2 (IHI 0069 §9.4.6). The state field is the contract
 * between the delivery logic, the entry path that loads LRs and the bridge that decodes their shadow.
 * Bare hex: no ULL suffix survives the assembler, so bit positions stay in the comments. */
#define NOVA_ICH_LR_STATE_MASK     0xC000000000000000 /* bits 63:62; 00 = inactive */
#define NOVA_ICH_LR_STATE_PENDING  0x4000000000000000
#define NOVA_ICH_LR_STATE_ACTIVE   0x8000000000000000 /* acknowledged, not deactivated */
#define NOVA_ICH_LR_GROUP1         0x1000000000000000 /* bit 60 */
#define NOVA_ICH_LR_EOI            0x0000020000000000 /* bit 41: maintenance on EOI */
#define NOVA_ICH_LR_PRIORITY_SHIFT 48
#define NOVA_ICH_LR_VINTID_MASK    0xFFFFFFFF

/* ICH_VMCR_EL2: the guest's own ICC_PMR_EL1 and ICC_IGRPEN1_EL1, as the hardware keeps them (IHI 0069). */
#define NOVA_ICH_VMCR_VENG1      0x2 /* bit 1: Group 1 interrupts are signalled */
#define NOVA_ICH_VMCR_VPMR_SHIFT 24  /* only an interrupt of a lower priority value is signalled */
#define NOVA_ICH_VMCR_VPMR_MASK  0xFF

/* ICC_SGI1R_EL1 fields (IHI 0069), shared by the EL2 encoder and decoder and the guests' encoder:
 * TargetList[15:0], Aff1[23:16], INTID[27:24], Aff2[39:32], IRM[40], RS[47:44], Aff3[55:48]. */
#define NOVA_ICC_SGI1R_TARGETS_MASK 0xFFFF
#define NOVA_ICC_SGI1R_AFF1_SHIFT   16
#define NOVA_ICC_SGI1R_INTID_SHIFT  24
#define NOVA_ICC_SGI1R_INTID_MASK   0xF
#define NOVA_ICC_SGI1R_AFF2_SHIFT   32
#define NOVA_ICC_SGI1R_IRM_SHIFT    40
#define NOVA_ICC_SGI1R_RS_SHIFT     44
#define NOVA_ICC_SGI1R_RS_MASK      0xF
#define NOVA_ICC_SGI1R_AFF3_SHIFT   48
#define NOVA_ICC_SGI1R_AFF_MASK     0xFF

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_GICV3_REGS_H */
