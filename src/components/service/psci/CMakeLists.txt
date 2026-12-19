# psci — guest-facing PSCI over the HVC conduit: SYSTEM_OFF/RESET fan out VM-wide and CPU_ON
# routes through the smp cross-call. The dispatch table (psci_model.hpp) is host-tested.
nova_add_component(psci SOURCES src/psci.cpp PUBLIC_DEPS trap_handler DEPS core_vcpu smp vgic)
