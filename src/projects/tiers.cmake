# Composition tiers over one base; a project selects one by name. Guest-reachable
# diagnostics are no tier: NOVA_DIAG adds them to whichever tier was chosen.
#
#   minimal  — single core, one guest booted once, no device models
#   standard — SMP, guest PSCI, VM lifecycle and watchdog recovery, doorbells, vUART, guest console; no IOMMU
#   full     — standard plus SMMU-backed device passthrough and the host command ring

set(NOVA_BASE_COMPONENTS
    console_mux contracts boot_msg
    trap_handler core_mmu guest_image core_gic vgic soft_timer core_timer core_vcpu telemetry)

# Who powers VMs on is the tier's choice: boot_guest or vm_power, never both. Guest PSCI routes through vm_power,
# so without it the generated guest DT carries no psci node and a guest never probes an interface nobody serves.
set(NOVA_TIER_minimal ${NOVA_BASE_COMPONENTS} boot_guest)

# VM power reaches device isolation only through DmaQuiesceService, so a board closes this tier before its SMMU.
set(NOVA_TIER_standard ${NOVA_BASE_COMPONENTS}
    smp vm_power psci ivc watchdog vuart guest_console)

set(NOVA_TIER_full ${NOVA_TIER_standard}
    smmu dma_device command)
