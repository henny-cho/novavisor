# guest_image — the first contents of guest memory: each window at boot and between instances, and the IVC page.
# Stage 2 (core_mmu) maps them and never looks inside.
nova_add_component(guest_image SOURCES src/guest_image.cpp)
