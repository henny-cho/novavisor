# watchdog — per-VM heartbeat deadline on a soft timer it owns; a missed window warm-resets the hung guest.
# Arm/cancel run on the core of the VM's boot vCPU.
nova_add_component(watchdog SOURCES src/watchdog.cpp
    PUBLIC_DEPS core_vcpu telemetry trap_handler
    DEPS smp soft_timer)
