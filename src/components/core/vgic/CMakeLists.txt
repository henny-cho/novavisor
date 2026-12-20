nova_add_component(vgic SOURCES src/vgic.cpp PUBLIC_DEPS contracts core_gic trap_handler DEPS console_mux REQUIRES gicv3)
