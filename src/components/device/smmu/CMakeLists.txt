# SMMUv3 streams: which VM each device reaches, and which faults cut it off.
nova_add_component(smmu SOURCES src/smmu.cpp PUBLIC_DEPS contracts core_gic DEPS console_mux REQUIRES smmuv3)
