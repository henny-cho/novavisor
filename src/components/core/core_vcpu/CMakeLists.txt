# core_vcpu — VCPU state, cooperative scheduler, EL1 entry via ERET.
# The C++ side of the guest entries and exits in the arch's vec.S.
nova_add_component(core_vcpu SOURCES src/sched.cpp src/lifecycle.cpp src/guest_entry.cpp
    PUBLIC_DEPS contracts trap_handler vgic
    DEPS console_mux core_gic core_mmu soft_timer)
