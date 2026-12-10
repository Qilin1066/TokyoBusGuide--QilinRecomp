// Out-of-line parts of the EE's runtime contract (runtime/include/qilin/rt/ee.hpp).
#include "qilin/rt/ee.hpp"

namespace qilin::rt::ee {

void misaligned(Cpu& c, uint32_t pc, uint32_t address, unsigned size) {
    (void)c;
    rt::fatal("ee: misaligned %u-byte access to 0x%08x at 0x%08x", size, address, pc);
}

}  // namespace qilin::rt::ee
