# watchdog — per-VM heartbeat deadline on a soft_timer slot; a missed window warm-resets the hung guest.
# Arm/cancel run on the core of the VM's boot vCPU, which owns the slot.
nova_add_component(watchdog SOURCES src/watchdog.cpp
    PUBLIC_DEPS telemetry trap_handler
    DEPS core_vcpu smp soft_timer)
