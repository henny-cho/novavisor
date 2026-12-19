# command — drains the host's command ring on its own soft_timer period. What the opcodes do arrives
# through CommandService, which trap_handler declares, so it names no functional component.
nova_add_component(command SOURCES src/command.cpp PUBLIC_DEPS trap_handler DEPS soft_timer)
