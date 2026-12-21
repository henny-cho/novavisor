#ifndef NOVA_ARCH_PCI_REGS_H
#define NOVA_ARCH_PCI_REGS_H

// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

/* PCIe requester ID, the source tag an SMMU maps to a StreamID: bus[15:8], device[7:3], function[2:0]. ECAM
 * places a function's 4 KiB configuration frame at its requester ID << 12. */
#define NOVA_PCI_RID_BUS_SHIFT    8
#define NOVA_PCI_RID_DEVICE_SHIFT 3
#define NOVA_PCI_ECAM_FRAME_SHIFT 12

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_ARCH_PCI_REGS_H */
