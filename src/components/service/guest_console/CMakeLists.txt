# guest_console — guest console hypercalls: PUTS/PUTC into the guest's console_mux
# stream, EXIT stops the VM through its lifecycle owner.
nova_add_component(guest_console SOURCES src/guest_console.cpp DEPS trap_handler core_vcpu console_mux smp)
