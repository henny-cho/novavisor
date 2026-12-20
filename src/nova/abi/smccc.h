/* SMCCC Arch service IDs and return codes (Arm DEN0028): version, feature discovery, SoC identity and the
 * speculation workarounds. EL2 answers them because guest Linux gates SMCCC 1.1 on PSCI_FEATURES, and its 1.0
 * fallback has no workaround conduit, so Spectre-v2/BHB firmware mitigations would silently do nothing.
 * Plain #defines only: this header must survive the assembler and the C/C++ compilers alike. */

#ifndef NOVA_SMCCC_H
#define NOVA_SMCCC_H

// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define SMCCC_FN_VERSION       0x80000000
#define SMCCC_FN_ARCH_FEATURES 0x80000001
#define SMCCC_FN_ARCH_SOC_ID   0x80000002
#define SMCCC_FN_WORKAROUND_3  0x80003FFF
#define SMCCC_FN_WORKAROUND_2  0x80007FFF
#define SMCCC_FN_WORKAROUND_1  0x80008000

/* Version 1.1: the minimum that carries the workaround calls. */
#define SMCCC_VERSION_1_1 0x00010001

/* Return codes shared with PSCI's, plus NOT_REQUIRED — the answer that
 * tells a guest "this CPU is not affected, stop calling". */
#define SMCCC_SUCCESS       0
#define SMCCC_NOT_SUPPORTED (-1)
#define SMCCC_NOT_REQUIRED  (-2)

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_SMCCC_H */
