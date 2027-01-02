# smp — physical secondary-core power-on over the firmware PSCI SMC conduit, and the typed cross-core
# call path; each core brings up its own banked state through the per-core boot phases.
nova_add_component(smp SOURCES src/smp.cpp src/cross_call.cpp
    PUBLIC_DEPS contracts core_gic vgic
    DEPS core_vcpu soft_timer)
