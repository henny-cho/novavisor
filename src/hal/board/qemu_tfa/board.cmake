# The qemu_virt machine booted through TF-A (-bios BL1+FIP instead of -kernel); only the memory map
# differs. Not a hardware board: it exercises the firmware handoff (EL2 entry state, PSCI over BL31).
set(NOVA_BOARD_VARIANT_OF "qemu_virt")
include("${CMAKE_CURRENT_LIST_DIR}/../${NOVA_BOARD_VARIANT_OF}/board.cmake")
set(NOVA_BOARD_FIRMWARE_CHAIN "trusted-firmware-a:qemu")
