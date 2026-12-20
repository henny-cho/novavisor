/* ESR_EL2 field positions (Arm ARM D17.2.37) behind esr.hpp, readable by non-C++ consumers such as the
 * workbench bridge (class names reach it through DWARF from esr.hpp's enum):
 *
 *   [31:26]  EC  — Exception Class
 *   [25]     IL  — Instruction Length: 1 = 32-bit, 0 = 16-bit
 *   [24:0]   ISS — Instruction-Specific Syndrome
 *
 * Plain #defines only: this header must survive the assembler and the C/C++ compilers alike. */

#ifndef NOVA_ESR_FIELDS_H
#define NOVA_ESR_FIELDS_H

/* Macros are the point here (non-C++ consumers) — the usual constexpr
 * guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_ESR_EC_SHIFT 26
#define NOVA_ESR_EC_MASK  0x3F
#define NOVA_ESR_IL_SHIFT 25
#define NOVA_ESR_ISS_MASK 0x01FFFFFF

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_ESR_FIELDS_H */
