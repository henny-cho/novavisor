# vuart — emulated PL011 per VM: MMIO frame emulation, TX into the console mux, host RX injected as an
# SPI routed through the vGIC (IROUTER).
nova_add_component(vuart SOURCES src/vuart.cpp
    PUBLIC_DEPS contracts core_gic trap_handler
    DEPS console_mux core_vcpu vgic)
