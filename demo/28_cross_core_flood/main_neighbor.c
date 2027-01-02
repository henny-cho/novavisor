// VM 2, alone on core 1 but for VM 0's sleeping vCPU 1: every count is time it was given.
#include "flood_shm.h"

int main(void) {
  for (;;) {
    *NEIGHBOR_COUNT = *NEIGHBOR_COUNT + 1U;
  }
}
