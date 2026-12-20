nova_add_component(dma_probe
    SOURCES src/dma_probe.cpp
    PUBLIC_DEPS trap_handler # dma_probe.hpp subscribes the HVC it serves (DMA_FAULT_INJECT)
    DEPS core_vcpu dma_device smmu vm_power)
