/* Byte offsets and size of the TrapContext frame, the single source for vec.S (frame construction) and
 * trap_context.hpp (struct layout, static_asserts). Plain #defines: the assembler and C++ alike. */

#ifndef NOVA_TRAP_CONTEXT_OFFSETS_H
#define NOVA_TRAP_CONTEXT_OFFSETS_H

/* Macros are the point here (assembler/linker-script consumers) — the
 * usual constexpr guidance does not apply. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)
#define NOVA_CTX_OFF_X30   240
#define NOVA_CTX_OFF_SP    248
#define NOVA_CTX_OFF_ELR   256
#define NOVA_CTX_OFF_SPSR  264
#define NOVA_CTX_OFF_ESR   272
#define NOVA_CTX_OFF_FAR   280
#define NOVA_TRAP_CTX_SIZE 288
// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_TRAP_CONTEXT_OFFSETS_H */
