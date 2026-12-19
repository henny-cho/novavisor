# smp — physical secondary-core bring-up over the firmware PSCI SMC
# conduit; per-core hardware init runs on the target core itself.
nova_add_component(smp SOURCES src/smp.cpp src/cross_call.cpp src/vm_lifecycle.cpp
    PUBLIC_DEPS core_gic core_vcpu telemetry trap_handler vgic
    DEPS core_mmu core_timer soft_timer)
