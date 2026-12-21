# Shared executable pipeline for every guest-hosting project; the project contributes only its tier.

# The assembly root every image shares: the entry points, the guest-table builder, the panic hooks and the
# nexus template the composition is generated into.
set(NOVA_PROJECT_COMMON_DIR ${CMAKE_CURRENT_LIST_DIR}/../src/projects/common)

# nova_generate_nexus(<out-dir-var>)
#
# Writes nexus.hpp for NOVA_COMPONENTS: each component's <name>/<name>.hpp, sorted as a formatted header
# would be, and its <name>_component registration in manifest order after the assembly root's boot_component.
function(nova_generate_nexus out_var)
    set(headers ${NOVA_COMPONENTS})
    list(SORT headers)
    list(TRANSFORM headers REPLACE "^(.+)$" "#include \"\\1/\\1.hpp\"")
    list(JOIN headers "\n" NOVA_NEXUS_INCLUDES)
    set(registrations ${NOVA_COMPONENTS})
    list(TRANSFORM registrations APPEND _component)
    list(PREPEND registrations boot_component)
    list(JOIN registrations ", " NOVA_NEXUS_COMPONENTS)
    set(dir ${CMAKE_BINARY_DIR}/generated)
    configure_file(${NOVA_PROJECT_COMMON_DIR}/nexus.hpp.in ${dir}/nexus.hpp @ONLY)
    set(${out_var} ${dir} PARENT_SCOPE)
endfunction()

function(nova_add_guest_project)
    nova_generate_nexus(nexus_dir)
    set(guest_config_file ${CMAKE_BINARY_DIR}/active_config.yml)
    if(NOT EXISTS ${guest_config_file})
        file(COPY_FILE ${CMAKE_SOURCE_DIR}/configs/default.yml ${guest_config_file})
    endif()
    set(guest_payload_file ${CMAKE_BINARY_DIR}/active_payloads.yml)
    if(NOT EXISTS ${guest_payload_file})
        file(COPY_FILE ${CMAKE_SOURCE_DIR}/configs/payloads.yml ${guest_payload_file})
    endif()
    set(guest_dtb_dir ${CMAKE_BINARY_DIR}/guest_dtb)
    # The DT may only promise what the composition serves: a composition without psci gets a DT with no
    # psci node and no psci enable-method.
    if("psci" IN_LIST NOVA_COMPONENTS)
        set(nova_dtb_psci_flag "")
    else()
        set(nova_dtb_psci_flag "--no-psci")
    endif()
    nova_cpu_profile_field(runtime "${NOVA_CPU_RUNTIME_PROFILE}" presented_identity
                           nova_cpu_presented_identity)
    nova_python_module(nova_dtb_command image.dtb)
    add_custom_command(
        OUTPUT ${guest_dtb_dir}/guest_dtbs.S
               ${guest_dtb_dir}/device_policy.hpp
        COMMAND ${nova_dtb_command}
                ${guest_config_file}
                -o ${guest_dtb_dir}
                --board-layout ${NOVA_BOARD_INCLUDE_DIR}/hal/board/active/board_layout.h
                --cpu-compatible ${nova_cpu_presented_identity}
                --inventory ${NOVA_BOARD_MACHINE_DIR}/device_inventory.yml
                --payloads ${guest_payload_file}
                --depfile ${guest_dtb_dir}/guest_dtbs.S.d
                ${nova_dtb_psci_flag}
        DEPFILE ${guest_dtb_dir}/guest_dtbs.S.d
        COMMENT "Generating guest payload bundle"
    )

    add_executable(novavisor.elf
        ${NOVA_PROJECT_COMMON_DIR}/main.cpp
        ${NOVA_PROJECT_COMMON_DIR}/guest_config.cpp
        ${guest_dtb_dir}/guest_dtbs.S
        ${guest_dtb_dir}/device_policy.hpp
        ${NOVA_PROJECT_COMMON_DIR}/nova_panic.cpp
    )
    set_target_properties(novavisor.elf PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    target_include_directories(novavisor.elf PRIVATE
        ${NOVA_PROJECT_COMMON_DIR}/include
        ${nexus_dir}
        ${guest_dtb_dir}
    )
    target_link_libraries(novavisor.elf PRIVATE
        nova_arch
        nova_platform
        ${NOVA_COMPONENTS}
        nova_cib
        nova_warnings
        -Wl,--start-group -lgcc -lc -Wl,--end-group
    )
    target_link_options(novavisor.elf PRIVATE
        -T ${NOVA_LINKER_SCRIPT}
        -nostartfiles
        -nostdlib
        -Wl,--gc-sections
    )
    add_dependencies(novavisor.elf nova_arch_linker_script)
    set_target_properties(novavisor.elf PROPERTIES
        LINK_DEPENDS ${NOVA_LINKER_SCRIPT})

    add_custom_command(TARGET novavisor.elf POST_BUILD
        COMMAND ${CMAKE_SOURCE_DIR}/novakit/image/fp_free.sh ${CMAKE_OBJDUMP}
                $<TARGET_FILE:novavisor.elf>
        COMMENT "Checking novavisor.elf is FP/SIMD-free"
    )
    set(image_layout_args)
    if(NOVA_PROJECT_REQUIRE_EMBEDDED_PAYLOAD)
        list(APPEND image_layout_args --require-payload)
    endif()
    nova_python_module(nova_layout_command image.layout)
    add_custom_command(TARGET novavisor.elf POST_BUILD
        COMMAND ${nova_layout_command}
                --elf $<TARGET_FILE:novavisor.elf>
                --board-layout ${NOVA_BOARD_INCLUDE_DIR}/hal/board/active/board_layout.h
                --readelf ${CMAKE_READELF}
                --nm ${CMAKE_NM}
                ${image_layout_args}
        COMMENT "Checking linked image layout"
    )
    add_custom_command(TARGET novavisor.elf POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary
                $<TARGET_FILE:novavisor.elf> ${CMAKE_BINARY_DIR}/novavisor.bin
        BYPRODUCTS ${CMAKE_BINARY_DIR}/novavisor.bin
        COMMENT "Generating flat binary novavisor.bin"
    )

    # The observation view: the manifest resolved against this image, so
    # whoever observes the machine reads an answer instead of walking the
    # debug section for it. Every profile gets one; a name a composition
    # does not carry is simply not in it.
    #
    # An OUTPUT rule and not a POST_BUILD step: this produces something,
    # and POST_BUILD declares no inputs — the manifest is the second
    # input and moves without relinking. The generator reports it.
    nova_python_module(nova_observe_command image.observe)
    set(observe_view ${CMAKE_BINARY_DIR}/novavisor.observe.json)
    add_custom_command(
        OUTPUT ${observe_view}
        COMMAND ${nova_observe_command}
                --elf $<TARGET_FILE:novavisor.elf>
                --out ${observe_view}
                --build-cpu ${NOVA_CPU_BUILD_PROFILE}
                --runtime-cpu ${NOVA_CPU_RUNTIME_PROFILE}
                --depfile ${observe_view}.d
        DEPENDS novavisor.elf
        DEPFILE ${observe_view}.d
        COMMENT "Resolving the observation view"
    )
    add_custom_target(nova_observe ALL DEPENDS ${observe_view})
endfunction()
