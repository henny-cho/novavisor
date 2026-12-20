# console_mux — per-slot guest line buffers, per-VM output tagging, host-input focus and the per-VM budget of
# guest-caused EL2 lines; drops a VM's partial lines on reset. The scheduler injects the VM-liveness probe.
nova_add_component(console_mux SOURCES src/console_mux.cpp PUBLIC_DEPS contracts)
