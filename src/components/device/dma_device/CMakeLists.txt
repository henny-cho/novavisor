nova_add_component(dma_device
    SOURCES src/dma_device.cpp
    PUBLIC_DEPS contracts core_gic core_vcpu smmu vgic
    REQUIRES dma)
