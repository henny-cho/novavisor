/* Facts of the QEMU virt machine, whatever memory map boots on it. novakit reads the -smp and -m values
 * here, so a run and the image agree on the machine. */
#ifndef NOVA_QEMU_VIRT_MACHINE_H
#define NOVA_QEMU_VIRT_MACHINE_H

#include "nova/arch/pci/regs.h"

// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_BOARD_PHYS_RAM_BASE 0x40000000
#define NOVA_BOARD_PHYS_RAM_SIZE 0x40000000 /* QEMU -m 1024 */
#define NOVA_BOARD_SMP_CPUS      2          /* QEMU -smp */
#define NOVA_BOARD_BOOT_MPIDR    0x0
#define NOVA_BOARD_CPU_AFFINITY  0x0, 0x1 /* MPIDR affinity per core, boot core first */

#define NOVA_BOARD_UART0_BASE  0x09000000
#define NOVA_BOARD_UART0_INTID 33

/* GICv3 (requires -machine virt,gic-version=3). */
#define NOVA_BOARD_GICD_BASE 0x08000000 /* distributor */
#define NOVA_BOARD_GICR_BASE 0x080A0000 /* redistributor frame, CPU 0 */

/* SMMUv3 (requires -machine virt,iommu=smmuv3). */
#define NOVA_BOARD_SMMU_BASE        0x09050000
#define NOVA_BOARD_SMMU_SIZE        0x00020000
#define NOVA_BOARD_SMMU_EVENT_INTID 106
#define NOVA_BOARD_SMMU_CMD_INTID   108
#define NOVA_BOARD_SMMU_ERROR_INTID 109

/* Low PCIe windows (requires -machine virt,highmem-ecam=off). INTA..INTD are four consecutive level SPIs, and a
 * slot's INTA is the line its slot number selects modulo four. */
#define NOVA_BOARD_PCIE_MMIO_BASE  0x10000000
#define NOVA_BOARD_PCIE_ECAM_BASE  0x3F000000
#define NOVA_BOARD_PCIE_INTX_INTID 35

/* The EDU on pcie.0 (bus 0), raising INTA. virt's iommu-map is the identity, so its StreamID is its requester ID. */
#define NOVA_BOARD_EDU_SLOT      2
#define NOVA_BOARD_EDU_FUNCTION  0
#define NOVA_BOARD_EDU_STREAM_ID ((NOVA_BOARD_EDU_SLOT << NOVA_PCI_RID_DEVICE_SHIFT) | NOVA_BOARD_EDU_FUNCTION)
#define NOVA_BOARD_EDU_INTID     (NOVA_BOARD_PCIE_INTX_INTID + (NOVA_BOARD_EDU_SLOT & 3))
#define NOVA_BOARD_DMA_DEVICE_ID 0 /* the one device EL2 drives for a guest: the EDU */

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_QEMU_VIRT_MACHINE_H */
