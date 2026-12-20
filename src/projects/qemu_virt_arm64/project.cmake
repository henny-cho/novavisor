set(NOVA_PROJECT_ARCH "aarch64")
set(NOVA_PROJECT_BOARD "qemu_virt")
set(NOVA_PROJECT_CAPABILITIES
    gicv3
    smmuv3
    dma
)

set(NOVA_COMPONENTS
    nova_panic
    trace
    contracts
    trap_handler
    boot_msg
    dtb_parser
    core_mmu
    core_gic
    vgic
    soft_timer
    core_timer
    core_vcpu
    console_mux
    guest_console
    ivc
    psci
    watchdog
    smmu
    dma_device
    dma_probe
    smp
    vm_power
    vuart
    telemetry
    command
)
if(NOVA_DIAG)
    list(APPEND NOVA_COMPONENTS diag_hvc)
endif()
