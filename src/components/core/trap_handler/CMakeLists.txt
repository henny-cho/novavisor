# trap_handler — EL2 sync/unhandled exception routing + context dump.
# Implements el2_trap_fatal, the exception vectors' EL2-fault entry; guest entries live in core_vcpu.
nova_add_component(trap_handler SOURCES src/trap_router.cpp src/data_abort.cpp src/trap_dump.cpp
    DEPS console_mux)
