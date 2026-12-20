nova_add_component(dma_device
    SOURCES src/dma_device.cpp
    PUBLIC_DEPS contracts vgic
    DEPS core_vcpu smmu)
