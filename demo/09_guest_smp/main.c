// One VM, two vCPUs on two physical cores: CPU_ON boots the sibling, each wakes its own GICR frame, and the pair
// trade IPIs through trapped ICC_SGI1R writes. Separate PING/PONG INTIDs keep each side acking only its own SGIs.

#include "demo_hvc.h"
#include "gic_el1.h"
#include "guest_psci.h"
#include "nova/abi/guest_layout.h"
#include "timer_el1.h"

#include <stdint.h>

#define SGI_PING        1 /* vCPU 0 -> vCPU 1 */
#define SGI_PONG        2 /* vCPU 1 -> vCPU 0 */
#define PPI_REMOTE_WAKE 20
#define ROUNDS          100
#define WATCHDOG_MS     300
#define STORM_LINES     8

/* More distinct SGIs than any CPU interface has list registers. A guest
 * cannot read ICH_VTR_EL2, so this exceeds the architectural 16. */
#define SGI_BURST_BASE  3
#define SGI_BURST_COUNT 7
#define SGI_BURST_ALL   ((1U << SGI_BURST_COUNT) - 1U)

// Outside the reset guest window, so it survives the pristine-image
// restore while g_ready/g_done/g_pongs below return to zero.
#define RUN_COUNT ((volatile uint64_t*)(NOVA_IVC_SHM_IPA + 0xF80))

extern char _demo_vectors[];    // common/irq_vectors.S
extern char _secondary_start[]; // common/secondary.S
extern char __stack_top[];      // linker script (boot vCPU's stack)

// Shared between the vCPUs — same Stage 2 window, MMU off (Device
// attributes), so plain volatile loads/stores are the whole protocol.
static volatile uint32_t g_ready       = 0; // vCPU 1 is IRQ-ready
static volatile uint32_t g_done        = 0; // vCPU 0 -> vCPU 1: retire
static volatile uint32_t g_remote_wake = 0;
static volatile uint64_t g_pongs       = 0; // replies seen by vCPU 0's handler
static volatile uint32_t g_burst       = 0; // vCPU 0 -> vCPU 1: hold everything pending
static volatile uint32_t g_burst_ready = 0; // vCPU 1 is masked and waiting
static volatile uint32_t g_burst_sent  = 0; // vCPU 0 has sent all of them
static volatile uint32_t g_burst_seen  = 0; // one bit per burst INTID vCPU 1 took
static volatile uint32_t g_storm       = 0; // vCPU 1 has begun its heartbeat storm
static volatile uint32_t g_storm_over  = 0; // vCPU 0 -> vCPU 1: stop the heartbeat storm
static volatile uint32_t g_handoff     = 0; // vCPU 0 -> vCPU 1: take the VM over

static inline void irq_mask(void) {
  __asm__ volatile("msr daifset, #2");
}

static inline void irq_unmask(void) {
  __asm__ volatile("msr daifclr, #2");
}

// Called with the vINTID already acked. Both vCPUs share the vector table; the INTID says which side is running.
void demo_irq(uint32_t intid) {
  if (intid == SGI_PING) {
    icc_send_sgi(1U << 0, SGI_PONG); // echo back to the boot vCPU
  } else if (intid == SGI_PONG) {
    g_pongs = g_pongs + 1;
  } else if (intid == PPI_REMOTE_WAKE) {
    g_remote_wake = 1;
  } else if (intid >= SGI_BURST_BASE && intid < SGI_BURST_BASE + SGI_BURST_COUNT) {
    g_burst_seen = g_burst_seen | (1U << (intid - SGI_BURST_BASE));
  }
}

// Block until `*flag` reaches `want`, masking IRQ around each check so
// a wake-up landing after the check still aborts the wfi (the pending
// vIRQ makes the trapped wfi a NOP).
static void wait_pongs(uint64_t want) {
  for (;;) {
    irq_mask();
    if (g_pongs >= want) {
      irq_unmask();
      return;
    }
    __asm__ volatile("wfi");
    irq_unmask(); // a pended reply is taken right here
  }
}

// Entered with IRQ masked, so the whole burst piles up with nowhere to
// go: more arrive than there are list registers, and the rest wait in
// the hypervisor's pending set. Unmasking is what drains them.
static void take_burst(void) {
  g_burst_ready = 1;
  while (!g_burst_sent) {
  }
  irq_unmask();
  while (g_burst_seen != SGI_BURST_ALL) {
  }
}

// Any vCPU may owe the VM's heartbeat: missing one while the boot vCPU is off resets the VM all the same.
__attribute__((noreturn)) static void hang_guarded(void) {
  while (psci_affinity_info(0) != PSCI_AFFINITY_OFF) {
  }
  hvc_heartbeat(WATCHDOG_MS);
  hvc_puts_lit("guest smp: hanging with the boot vcpu off\n");
  for (;;) {
  }
}

// Secondary vCPU main (from common/secondary.S, own stack, BSS shared).
// Returning powers the vCPU off.
void secondary_main(void) {
  if (g_handoff) {
    hvc_puts_lit("guest smp: handoff ok\n");
    hang_guarded();
  }
  __asm__ volatile("msr vbar_el1, %0" ::"r"(_demo_vectors));
  gicr_wake_at(my_vcpu()); // own redistributor frame (SGIs enabled at reset)
  icc_init();

  // Each re-arm asks the boot vCPU's core to look at the VM's one deadline, and must not fill its mailbox while that
  // core is busy. The disarm that ends the storm must hold there too.
  g_storm = 1;
  while (!g_storm_over) {
    hvc_heartbeat(0);
    hvc_heartbeat(WATCHDOG_MS);
  }
  hvc_heartbeat(0);

  hvc_puts_lit("vcpu1 online\n");
  g_ready = 1;

  for (;;) {
    irq_mask();
    if (g_done) {
      irq_unmask();
      return; // secondary.S issues CPU_OFF
    }
    if (g_burst && g_burst_seen != SGI_BURST_ALL) {
      take_burst(); // stays masked until vCPU 0 has sent all of them
      continue;
    }
    __asm__ volatile("wfi");
    irq_unmask(); // echo happens in the handler on the way through
  }
}

int main(void) {
  const uint64_t run = ++RUN_COUNT[0];
  if (run == 3) {
    hvc_puts_lit("guest smp: the watchdog reset the vm\n");
    return 0;
  }

  __asm__ volatile("msr vbar_el1, %0" ::"r"(_demo_vectors));
  gicd_enable_group1();
  gicr_wake_at(my_vcpu());
  icc_init();
  irq_unmask();

  // Arm on the boot owner before the sibling starts. vCPU1 disarms it
  // above; surviving beyond the window proves there is one owner slot.
  hvc_heartbeat(WATCHDOG_MS);

  // The sibling gets its own stack, carved below the boot vCPU's.
  const uint64_t sibling_stack = (uint64_t)__stack_top - 0x10000U;
  if (psci_cpu_on(/*mpidr=*/1, (uint64_t)_secondary_start, sibling_stack) != PSCI_SUCCESS) {
    return 1;
  }
  const int64_t duplicate = psci_cpu_on(/*mpidr=*/1, (uint64_t)_secondary_start, sibling_stack);
  if (duplicate != PSCI_ON_PENDING && duplicate != PSCI_ALREADY_ON) {
    return 2; // exactly one concurrent CPU_ON may report success
  }
  // Each line keeps this core in the hypervisor, where it answers no other core, while the sibling's storm runs.
  while (!g_storm) {
  }
  for (uint32_t n = 0; n < STORM_LINES; ++n) {
    hvc_puts_lit(
        "guest smp: a long line keeps core 0 in the hypervisor while core 1 sends heartbeat after heartbeat\n");
  }
  g_storm_over = 1;
  while (!g_ready) {
    // the sibling boots in parallel on the other physical core
  }

  spin_ms(WATCHDOG_MS + 100U);
  hvc_puts_lit("guest smp: shared watchdog slot ok\n");

  // vCPU1 is parked in WFI. Pend a disabled PPI in its redistributor,
  // then enable it from vCPU0: the remote state change must trigger an
  // owner-core refill and wake without another interrupt source.
  gicr_set_pending_at(1, PPI_REMOTE_WAKE);
  gicr_enable_at(1, PPI_REMOTE_WAKE);
  while (!g_remote_wake) {
  }
  hvc_puts_lit("guest smp: remote gicr wake ok\n");

  if (run == 1) {
    hvc_puts_lit("guest smp: reset with vcpu1 active\n");
    psci_system_reset();
  }

  for (uint64_t i = 1; i <= ROUNDS; ++i) {
    icc_send_sgi(1U << 1, SGI_PING);
    wait_pongs(i);
  }

  // Make the sibling hold more interrupts at once than its interface
  // can carry: the hypervisor must queue the overflow and refill as the
  // guest drains, which is the only path here that arms the underflow
  // maintenance interrupt.
  g_burst = 1;
  icc_send_sgi(1U << 1, SGI_PING); // wake it out of wfi to notice
  while (!g_burst_ready) {
  }
  for (uint32_t n = 0; n < SGI_BURST_COUNT; ++n) {
    icc_send_sgi(1U << 1, SGI_BURST_BASE + n);
  }
  g_burst_sent = 1;
  while (g_burst_seen != SGI_BURST_ALL) {
  }
  hvc_puts_lit("guest smp: sgi burst complete\n");

  // Release the sibling and prove it retired. The
  // extra PING only wakes it to observe g_done (its echo is ignored).
  g_done = 1;
  icc_send_sgi(1U << 1, SGI_PING);
  while (psci_affinity_info(1) != PSCI_AFFINITY_OFF) {
  }

  hvc_puts_lit("guest smp: 100 ipi rounds ok\n");

  // Hand the VM to the sibling and turn off at once: an accepted CPU_ON must start the sibling even when
  // this vCPU is already off by the time the sibling's core takes the request.
  g_handoff = 1;
  if (psci_cpu_on(/*mpidr=*/1, (uint64_t)_secondary_start, sibling_stack) != PSCI_SUCCESS) {
    return 3;
  }
  psci_cpu_off();
}
