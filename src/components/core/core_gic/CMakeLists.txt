# core_gic — EL2 IRQ dispatch through the IRQ route table; bringing up the GIC itself is the platform's.
nova_add_component(core_gic SOURCES src/core_gic.cpp REQUIRES gicv3)
