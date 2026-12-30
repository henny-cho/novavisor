// Parses /memory and /cpus from the DTB passed in x0 and reports them for the harness to check against the
// hypervisor's config. A granted second vCPU is booted via PSCI, so the value is live, not just advertised.

#include "demo_hvc.h"
#include "fdt_el1.h"
#include "guest_psci.h"
#include "guest_smccc.h"

#include <stdint.h>

extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

// Whether the SMC conduit gives the same version. EL2 steps over a trapped SMC itself, so the instruction after it must
// run, and run once.
static int smc_answers(uint64_t expected) {
  register uint64_t x0 __asm__("x0") = SMCCC_FN_VERSION;
  register uint64_t x1 __asm__("x1") = 0;
  register uint64_t x2 __asm__("x2") = 0;
  register uint64_t x3 __asm__("x3") = 0;
  uint64_t          ran              = 0;
  __asm__ volatile("smc #0\n"
                   "add %[ran], %[ran], #1"
                   : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), [ran] "+r"(ran)::"memory");
  return x0 == expected && ran == 1;
}

// The firmware interface a guest discovers before it trusts anything to
// it. Version and the two discovery answers are contracts, not readings
// of this silicon, so the harness pins them: guest Linux gates all of
// SMCCC 1.1 on PSCI_FEATURES(SMCCC_VERSION).
static void report_firmware(void) {
  const uint64_t version = (uint64_t)smccc_call(SMCCC_FN_VERSION, 0, 0, 0);
  hvc_puts_lit("smccc: version ");
  hvc_put_dec((uint32_t)(version >> 16));
  hvc_putc('.');
  hvc_put_dec((uint32_t)(version & 0xFFFFU));
  // hvc_puts_lit takes sizeof of its argument, and a ternary between two
  // literals is a pointer — so these pass the length themselves.
  hvc_puts_lit(" psci_features ");
  hvc_puts(psci_features(SMCCC_FN_VERSION) == SMCCC_SUCCESS ? "ok" : "no", 2);
  hvc_puts_lit(" arch_features ");
  hvc_puts(smccc_call(SMCCC_FN_ARCH_FEATURES, SMCCC_FN_VERSION, 0, 0) == SMCCC_SUCCESS ? "ok" : "no", 2);
  hvc_puts_lit(" smc ");
  hvc_puts(smc_answers(version) ? "ok" : "no", 2);
  hvc_putc('\n');
  // What these answer is the part's business, so nothing pins it. Asked
  // anyway: an unclaimed ID reaches the console as an unknown HVC, and
  // the manifest forbids that.
  static const uint32_t kWorkarounds[] = {SMCCC_FN_WORKAROUND_1, SMCCC_FN_WORKAROUND_2, SMCCC_FN_WORKAROUND_3};
  for (unsigned i = 0; i < sizeof kWorkarounds / sizeof kWorkarounds[0]; ++i) {
    (void)smccc_call(kWorkarounds[i], 0, 0, 0);
  }
}

// Shared between the vCPUs — same window, MMU off, so a plain
// volatile store/load is the whole protocol (demo 09 pattern).
static volatile uint32_t g_cpu1_done;

// Secondary vCPU (from common/secondary.S, own stack, BSS shared).
// Reporting is the whole job; returning powers it off.
void secondary_main(void) {
  hvc_puts_lit("cpu1 up\n");
  g_cpu1_done = 1;
}

int main(unsigned long dtb) {
  struct fdt_guest_info cfg = fdt_parse_guest(dtb);
  if (!cfg.ok) {
    hvc_puts_lit("cfg: bad dtb\n");
    return 1;
  }

  report_firmware();

  hvc_puts_lit("cfg: memory ");
  hvc_put_dec((uint32_t)(cfg.mem_size >> 20));
  hvc_puts_lit(" MiB, cpus ");
  hvc_put_dec(cfg.cpus);
  hvc_putc('\n');

  if (cfg.cpus == 2U) {
    const uint64_t sibling_stack = (uint64_t)__stack_top - 0x10000U;
    if (psci_cpu_on(/*mpidr=*/1, (uint64_t)_secondary_start, sibling_stack) != PSCI_SUCCESS) {
      return 1;
    }
    // CPU_ON is queued cross-core: wait for the sibling's own signal
    // first (AFFINITY_INFO alone races the start request), then for
    // its retirement so the exit below is the last event.
    while (!g_cpu1_done) {
    }
    while (psci_affinity_info(1) != PSCI_AFFINITY_OFF) {
    }
  }
  return 0;
}
