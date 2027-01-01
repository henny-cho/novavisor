// Two vCPUs of one VM on one core, each with its own Stage 1 tables. Both use ASID 0 and map one VA to a page of
// their own, as two real cores may, so only the hypervisor can keep one from reading through the other's translation.

#include "demo_hvc.h"
#include "el1_mmu.h"
#include "guest_psci.h"

#include <stdint.h>

extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

#define VCPUS  2
#define ROUNDS 1000U

// The first 4 KiB of the GiB el1_mmu.h leaves for the alias.
#define PRIVATE_VA 0x80000000UL

#define TABLE_OR_PAGE 0x3UL
#define NOT_GLOBAL    (1UL << 11)

struct vcpu_tables {
  uint64_t l1[512];
  uint64_t l2[512];
  uint64_t l3[512];
};

static struct vcpu_tables tables[VCPUS] __attribute__((aligned(4096)));
static volatile uint64_t  pages[VCPUS][512] __attribute__((aligned(4096)));
static volatile uint32_t  vcpu1_done = 0;

static uint64_t mark_of(uint64_t vcpu) {
  return 0x5A5A0000UL + vcpu;
}

static void map_private_page(uint64_t vcpu) {
  struct vcpu_tables* t = &tables[vcpu];

  el1_mmu_enable(t->l1);
  pages[vcpu][0] = mark_of(vcpu);
  t->l3[0]       = (uint64_t)(uintptr_t)pages[vcpu] | TABLE_OR_PAGE | EL1_MMU_AF | NOT_GLOBAL | EL1_MMU_SH_INNER |
             EL1_MMU_ATTR_NORMAL;
  t->l2[0] = (uint64_t)(uintptr_t)t->l3 | TABLE_OR_PAGE;
  t->l1[2] = 0;
  __asm__ volatile("dsb ish\n\ttlbi vmalle1\n\tdsb ish\n\tisb" ::: "memory");
  t->l1[2] = (uint64_t)(uintptr_t)t->l2 | TABLE_OR_PAGE;
  __asm__ volatile("dsb ish\n\tisb" ::: "memory");
}

static int keeps_its_page(uint64_t vcpu) {
  const volatile uint64_t* page = (const volatile uint64_t*)PRIVATE_VA;
  for (uint32_t round = 0; round < ROUNDS; ++round) {
    if (*page != mark_of(vcpu)) {
      hvc_puts_lit("sibling: read through the other vcpu's translation\n");
      return 0;
    }
    hvc_yield();
  }
  return 1;
}

void secondary_main(void) {
  map_private_page(1);
  if (keeps_its_page(1)) {
    hvc_puts_lit("sibling: vcpu1 kept its own page\n");
  }
  vcpu1_done = 1;
}

int main(void) {
  map_private_page(0);
  const uint64_t stack = (uint64_t)(uintptr_t)__stack_top - 0x4000U;
  if (psci_cpu_on(1, (uint64_t)(uintptr_t)_secondary_start, stack) != PSCI_SUCCESS) {
    return 1;
  }
  const int kept = keeps_its_page(0);
  while (!vcpu1_done) {
    hvc_yield();
  }
  if (!kept) {
    return 1;
  }
  hvc_puts_lit("sibling: vcpu0 kept its own page\n");
  return 0;
}
