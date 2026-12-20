# psci — guest-facing PSCI over the HVC conduit: SYSTEM_OFF/RESET and CPU_ON/OFF are VM power requests.
# The dispatch table (psci_model.hpp) is host-tested.
nova_add_component(psci SOURCES src/psci.cpp PUBLIC_DEPS trap_handler DEPS core_vcpu vm_power)
