#ifndef NOVA_GRANULE_H
#define NOVA_GRANULE_H

/* The 4 KiB translation granule of every regime here: EL2 Stage 1, Stage 2 and the SMMU. */
// NOLINTBEGIN(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#define NOVA_PAGE_SHIFT 12
#define NOVA_PAGE_SIZE  (1 << NOVA_PAGE_SHIFT)

// NOLINTEND(cppcoreguidelines-macro-usage, cppcoreguidelines-macro-to-enum, modernize-macro-to-enum)

#endif /* NOVA_GRANULE_H */
