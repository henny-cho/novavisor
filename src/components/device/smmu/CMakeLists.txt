# SMMUv3 translation model and QEMU runtime.
nova_add_component(smmu SOURCES src/smmu.cpp PUBLIC_DEPS contracts core_gic core_mmu DEPS console_mux REQUIRES smmuv3)
