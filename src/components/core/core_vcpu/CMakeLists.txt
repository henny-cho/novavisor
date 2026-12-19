# core_vcpu — VCPU state, cooperative scheduler, EL1 entry via ERET.
# The C++ side of the arch's vcpu_enter.S primitive.
nova_add_component(core_vcpu SOURCES src/sched.cpp src/lifecycle.cpp
    PUBLIC_DEPS core_gic telemetry trap_handler
    DEPS console_mux core_mmu soft_timer vgic)
