#ifndef NOVA_PL011_REGS_H
#define NOVA_PL011_REGS_H

/* PL011 register layout (Arm DDI 0183). Plain #defines: the assembler, C guests and C++ share it. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_PL011_DR        0x000
#define NOVA_PL011_RSR       0x004
#define NOVA_PL011_FR        0x018
#define NOVA_PL011_IBRD      0x024
#define NOVA_PL011_FBRD      0x028
#define NOVA_PL011_LCR_H     0x02C
#define NOVA_PL011_CR        0x030
#define NOVA_PL011_IFLS      0x034
#define NOVA_PL011_IMSC      0x038
#define NOVA_PL011_RIS       0x03C
#define NOVA_PL011_MIS       0x040
#define NOVA_PL011_ICR       0x044
#define NOVA_PL011_DMACR     0x048
#define NOVA_PL011_PERIPHID0 0xFE0 /* PeriphID0..CellID3, 4 bytes apart */

#define NOVA_PL011_FR_RXFE     0x10
#define NOVA_PL011_FR_TXFF_BIT 5 /* bit index, for tbz */
#define NOVA_PL011_FR_TXFF     (1 << NOVA_PL011_FR_TXFF_BIT)
#define NOVA_PL011_FR_TXFE     0x80

#define NOVA_PL011_CR_UARTEN 0x001
#define NOVA_PL011_CR_TXE    0x100
#define NOVA_PL011_CR_RXE    0x200

#define NOVA_PL011_INT_RX  0x010 /* IMSC/RIS/MIS/ICR share this layout */
#define NOVA_PL011_INT_ALL 0x7FF /* bits [10:0] */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_PL011_REGS_H */
