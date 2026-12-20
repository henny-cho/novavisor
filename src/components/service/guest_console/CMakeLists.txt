# guest_console — guest console hypercalls: PUTS/PUTC into the guest's console_mux
# stream, EXIT stops the VM through vm_power.
nova_add_component(guest_console SOURCES src/guest_console.cpp
    PUBLIC_DEPS trap_handler
    DEPS console_mux core_vcpu vm_power)
