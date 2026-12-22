# boot_guest — boots VM 0 once, for a tier without VM power: nothing here restarts it or starts another.
nova_add_component(boot_guest PUBLIC_DEPS contracts core_vcpu)
