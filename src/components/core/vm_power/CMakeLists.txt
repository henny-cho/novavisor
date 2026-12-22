# vm_power — VM start, stop and reset and the quiesce coordinator; per-vCPU primitives stay in core_vcpu,
# the cross-core transport in smp.
nova_add_component(vm_power SOURCES src/vm_power.cpp
    PUBLIC_DEPS contracts trap_handler
    DEPS core_vcpu guest_image smp soft_timer)
