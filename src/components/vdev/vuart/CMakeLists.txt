# vuart — emulated PL011 per VM: MMIO frame emulation, TX into the console mux, host RX injected as an
# SPI routed through the vGIC (IROUTER).
nova_add_component(vuart SOURCES src/vuart.cpp
    PUBLIC_DEPS core_gic core_vcpu telemetry trap_handler
    DEPS console_mux vgic)
