# Composition tiers, each the previous one plus what it adds; a project selects one by name. Guest-reachable
# diagnostics are no tier: NOVA_DIAG adds them to whichever tier was chosen.
#
#   minimal  — single core, one guest, no device models
#   standard — SMP, guest PSCI, VM lifecycle and watchdog recovery, doorbells, vUART, guest console; no IOMMU
#   full     — standard plus SMMU-backed device passthrough and the host command ring

# No psci: guest PSCI routes through vm_power, so the generated guest DT carries no psci node and a guest
# never probes an interface nobody serves.
set(NOVA_TIER_minimal
    console_mux contracts boot_msg
    trap_handler core_mmu guest_image core_gic vgic soft_timer core_timer core_vcpu telemetry)

# VM power reaches device isolation only through DmaQuiesceService, so a board closes this tier before its SMMU.
set(NOVA_TIER_standard ${NOVA_TIER_minimal}
    smp vm_power psci ivc watchdog vuart guest_console)

set(NOVA_TIER_full ${NOVA_TIER_standard}
    smmu dma_device command)
