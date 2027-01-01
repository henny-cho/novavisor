# diag_hvc — guest-reachable diagnostic hypercalls (EL2 self-fault, stack overflow, unbound cib service, IRQ latency sample).
# Composed onto any tier only when NOVA_DIAG is on.
nova_add_component(diag_hvc SOURCES src/diag_hvc.cpp PUBLIC_DEPS trap_handler DEPS core_vcpu)
