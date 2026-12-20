# SMMUv3 translation model and QEMU runtime.
nova_add_component(smmu SOURCES src/smmu.cpp PUBLIC_DEPS core_gic core_mmu telemetry trap_handler DEPS console_mux)
