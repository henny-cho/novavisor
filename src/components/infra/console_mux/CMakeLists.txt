# console_mux — per-slot guest line buffers, per-VM output tagging, host-input focus and the per-VM budget of
# guest-caused EL2 lines. Passive: producers call it directly and the scheduler injects the VM-liveness probe.
nova_add_component(console_mux SOURCES src/console_mux.cpp)
