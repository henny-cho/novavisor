set(NOVA_PROJECT_ARCH "aarch64")
set(NOVA_PROJECT_BOARD "qemu_virt")
set(NOVA_PROJECT_CAPABILITIES
    gicv3
)

set(NOVA_COMPONENTS
    console_mux
    contracts
    boot_msg
    trap_handler
    core_mmu
    core_gic
    vgic
    soft_timer
    core_timer
    core_vcpu
    telemetry
)
