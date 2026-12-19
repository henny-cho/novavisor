# diag_hvc — guest-reachable diagnostic hypercalls (EL2 self-fault, IRQ latency sample).
# Composed only when NOVA_DIAG is on.
nova_add_component(diag_hvc SOURCES src/diag_hvc.cpp DEPS trap_handler core_vcpu)
