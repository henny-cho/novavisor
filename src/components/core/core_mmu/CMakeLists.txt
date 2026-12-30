# core_mmu — each VM's Stage 2 tables, built once at boot and activated on every core.
nova_add_component(core_mmu SOURCES src/core_mmu.cpp PUBLIC_DEPS contracts)
