# console_mux — per-slot guest line buffers, per-VM output tagging and host-input focus. Passive: producers
# call it directly and the scheduler injects the VM-liveness predicate at init.
nova_add_component(console_mux SOURCES src/console_mux.cpp)
