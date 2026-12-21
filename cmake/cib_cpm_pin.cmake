# Pre-register cib's transitive dependencies so CPM stays quiet: it compares git hash prefixes as integers and
# warns about pins that are in fact newer. Invoke after get_cpm.cmake and before cib is made available.

function(nova_pin_cib_transitive_packages)
    CPMAddPackage(
        NAME cpp-baremetal-concurrency
        GITHUB_REPOSITORY intel/cpp-baremetal-concurrency
        GIT_TAG 536bdd7
        VERSION 99999
    )
    CPMAddPackage(
        NAME cpp-std-extensions
        GITHUB_REPOSITORY intel/cpp-std-extensions
        GIT_TAG c932eba
        VERSION 99999
    )
endfunction()
