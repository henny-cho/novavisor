# trap_handler — EL2 sync/unhandled exception routing + context dump.
# Implements the extern "C" entry points the arch's exception vectors call.
nova_add_component(trap_handler SOURCES src/trap_router.cpp src/data_abort.cpp src/trap_dump.cpp)
