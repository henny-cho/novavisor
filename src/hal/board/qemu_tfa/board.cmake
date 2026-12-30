# The qemu_virt machine booted through TF-A (-bios BL1+FIP instead of -kernel); the memory map and the core
# differ. Not a hardware board: it stands in for the N1SDP firmware handoff (EL2 entry, PSCI over BL31) on N1.
set(NOVA_BOARD_VARIANT_OF "qemu_virt")
include("${CMAKE_CURRENT_LIST_DIR}/../${NOVA_BOARD_VARIANT_OF}/board.cmake")
set(NOVA_BOARD_CAPABILITIES gicv3) # no IOMMU: TF-A keeps the SPIs one needs
set(NOVA_BOARD_BUILD_CPU_PROFILE "n1-tuned")
set(NOVA_BOARD_RUNTIME_CPU_PROFILE "n1")
set(NOVA_BOARD_FIRMWARE_CHAIN "trusted-firmware-a:qemu")
set(NOVA_BOARD_EMBEDDED_PAYLOAD TRUE) # BL33 travels inside the FIP
