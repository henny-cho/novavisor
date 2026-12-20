# Under TF-A the distributor has two security states, so the SPIs an IOMMU needs stay firmware-owned:
# this profile proves the firmware chain on the standard tier.
set(NOVA_PROJECT_ARCH "aarch64")
set(NOVA_PROJECT_BOARD "qemu_tfa")
set(NOVA_PROJECT_TIER standard)
set(NOVA_PROJECT_REQUIRE_EMBEDDED_PAYLOAD TRUE) # BL33 travels inside the FIP
