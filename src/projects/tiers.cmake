# Composition tiers, each the previous one plus what it adds; a project selects one by name. Guest-reachable
# diagnostics are no tier: NOVA_DIAG adds them to whichever tier was chosen.

# Single core, one guest, no device models. No psci: guest PSCI routes through vm_power, so the generated
# guest DT carries no psci node and a guest never probes an interface nobody serves.
set(NOVA_TIER_minimal
    console_mux contracts boot_msg
    trap_handler core_mmu core_gic vgic soft_timer core_timer core_vcpu telemetry)

# SMP, guest PSCI, VM lifecycle and watchdog recovery, doorbells, vUART, guest console; no IOMMU. VM power
# reaches device isolation only through DmaQuiesceService, so a board closes this tier before its SMMU.
set(NOVA_TIER_standard ${NOVA_TIER_minimal}
    smp vm_power psci ivc watchdog vuart guest_console)

# Standard plus SMMU-backed device passthrough and the host command ring.
set(NOVA_TIER_full ${NOVA_TIER_standard}
    smmu dma_device command)
