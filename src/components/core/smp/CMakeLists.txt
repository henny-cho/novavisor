# smp — physical secondary-core bring-up over the firmware PSCI SMC conduit, and the typed cross-core
# call path; per-core hardware init runs on the target core itself.
nova_add_component(smp SOURCES src/smp.cpp src/cross_call.cpp
    PUBLIC_DEPS contracts core_gic vgic
    DEPS core_mmu core_timer core_vcpu soft_timer)
