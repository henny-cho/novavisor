# guest_image — what each guest window holds: the boot image, its pristine copy and the restore between
# instances. Stage 2 (core_mmu) maps the windows and never looks inside.
nova_add_component(guest_image SOURCES src/guest_image.cpp)
