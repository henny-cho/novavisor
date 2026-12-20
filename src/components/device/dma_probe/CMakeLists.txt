nova_add_component(dma_probe
    SOURCES src/dma_probe.cpp
    PUBLIC_DEPS core_mmu dma_device trap_handler # its RuntimeInit edges and the HVC it serves (DMA_FAULT_INJECT)
    DEPS core_vcpu smmu vm_power
    REQUIRES dma)
