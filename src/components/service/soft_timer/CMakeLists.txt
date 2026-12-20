# soft_timer — multiplexes the CNTHP one-shot over timers their owners hold.
nova_add_component(soft_timer SOURCES src/soft_timer.cpp PUBLIC_DEPS contracts core_gic)
