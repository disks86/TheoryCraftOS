/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Host test of the PSP register programming of a Navi 12 virtual function (Navi1x.md 6.8, 14.2; FirmwarePspSmu.Enums.md sections 1 and 9)
// with the firmware unit's PSP (MP0 11.0.9 as a VF, the SR-IOV ring forms) and its PSP model (tests/FakeAmdFwPsp.hpp, used read-only):
// the PROG_REG command (0xB) and its body (value, then id) for IH_RB_CNTL and MC_VM_MX_L1_TLB_CNTL, an id out of range sending nothing,
// a refused command, a PSP whose fence never arrives, and a PSP without its ring. (AmdNavi1xIhTest checks that the IH bring-up of 14.2 sends
// every IH_RB_CNTL write through this interface.)
#include <stdio.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPsp.hpp"

using namespace hardware::amd_navi1x;
namespace fw = hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Section 5.1's MP segment bases (the generated table's).
struct Gpu : FakeAmdFwGpu {
  Gpu() {
    for (uint8_t s = 0; s < 4; ++s) set_segment(fw::Ip::Mp0, s, reg::mp::kSegmentBases[s]);
  }
};

uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

constexpr fw::IpVersion kNavi12Mp0{11, 0, 9};

void test_program() {
  Gpu gpu;
  FakeDriverTime time;
  fw::AmdFwPsp psp(gpu, time);
  CHECK(psp.init(kNavi12Mp0, true) == fw::PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), true);
  CHECK(psp.ring_create() == fw::PspStatus::Ok && fake.ring_alive);
  AmdNavi1xPspRegisterWrite writer(psp);
  CHECK(writer.write_ih_rb_cntl(0x80410001u));
  CHECK(fake.commands.size() == 1 && fake.commands[0].id == 0xB);
  CHECK(le32(fake.commands[0].body, 0) == 0x80410001u && le32(fake.commands[0].body, 4) == 0);   // value, then PSP_REG_IH_RB_CNTL
  CHECK(writer.write_mmhub_l1_tlb_cntl(0x1859));
  CHECK(le32(fake.commands[1].body, 0) == 0x1859 && le32(fake.commands[1].body, 4) == 0x19);
  CHECK(writer.program(AmdNavi1xPspRegisterWrite::kIdIhRbCntlRing2, 7) == PspResult::kOk && le32(fake.commands[2].body, 4) == 2);
  // An id at PSP_REG_LAST or above: refused, nothing sent.
  CHECK(writer.program(AmdNavi1xPspRegisterWrite::kIdLast, 1) == PspResult::kFailed && fake.commands.size() == 3);
  CHECK(writer.program(0xFFFFFFFFu, 1) == PspResult::kFailed && fake.commands.size() == 3);
  // The PSP refuses the command (a non-zero response status).
  fake.response_status = 0x13;
  CHECK(!writer.write_ih_rb_cntl(1) && fake.commands.size() == 4);
  fake.response_status = 0;
  // The fence never arrives.
  fake.drop_fences = true;
  CHECK(writer.program(AmdNavi1xPspRegisterWrite::kIdIhRbCntl, 2) == PspResult::kTimeout);
}

void test_no_ring() {
  Gpu gpu;
  FakeDriverTime time;
  fw::AmdFwPsp psp(gpu, time);
  CHECK(psp.init(kNavi12Mp0, true) == fw::PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), true);
  AmdNavi1xPspRegisterWrite writer(psp);
  CHECK(writer.program(AmdNavi1xPspRegisterWrite::kIdIhRbCntl, 1) == PspResult::kNoRing && fake.commands.empty());
  CHECK(!writer.write_ih_rb_cntl(1));
}

}  // namespace

int main() {
  test_program();
  test_no_ring();
  if (g_failed != 0) {
    printf("AmdNavi1xPspRegisterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPspRegisterTest: all passed\n");
  return 0;
}
