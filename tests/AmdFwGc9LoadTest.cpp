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

// The GC 9 direct CP/RLC microcode load of docs/Hardware/AMD/FirmwarePspSmu.md sections 5.6 and 8.7 against a register model: the exact
// register writes of the RLC stop/load/start/reset, the gfx CP and MEC loads with the jump table and the instruction-cache base, the PSP
// un-halt, RLC safe mode, and the refusal of truncated and bit-flipped images before any register is touched.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwGc9Load.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGcSeg0 = 0x2000, kGcSeg1 = 0xA000;

using Bytes = std::vector<uint8_t>;
void le32(Bytes& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void le16(Bytes& b, size_t at, uint16_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}

// A firmware file: the 32-byte common header (8.2), `extra` header bytes, then `dwords` payload dwords (value = seed + index).
Bytes image(uint16_t major, uint32_t version, uint32_t dwords, uint32_t seed, uint32_t jt_offset = 0, uint32_t jt_size = 0) {
  const uint32_t header = major == 1 && (jt_offset || jt_size) ? 44 : 32;
  Bytes b(header + dwords * 4, 0);
  le32(b, 0, static_cast<uint32_t>(b.size()));
  le32(b, 4, header);
  le16(b, 8, major);
  le16(b, 10, 0);
  le32(b, 16, version);
  le32(b, 20, dwords * 4);
  le32(b, 24, header);
  if (header == 44) {
    le32(b, 32, 0x1);   // feature version
    le32(b, 36, jt_offset);
    le32(b, 40, jt_size);
  }
  for (uint32_t i = 0; i < dwords; ++i) le32(b, header + 4 * i, seed + i);
  return b;
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

struct Hooks : IGc9RlcHooks {
  std::vector<int> gui;   // 1 on, 0 off
  int serdes_waits = 0, pg = 0;
  bool serdes_ok = true, pg_ok = true;
  void set_gui_idle_interrupt(bool enable) override { gui.push_back(enable ? 1 : 0); }
  bool wait_serdes_idle() override {
    ++serdes_waits;
    return serdes_ok;
  }
  bool init_power_gating() override {
    ++pg;
    return pg_ok;
  }
};

struct Rig {
  FakeAmdFwGpu gpu;
  drivertest::FakeDriverTime time;
  Hooks hooks;
  AmdFwGc9Load load;
  explicit Rig(bool apu = false) : load(gpu, time, hooks, apu, 500) {
    gpu.set_segment(Ip::Gc, 0, kGcSeg0);
    gpu.set_segment(Ip::Gc, 1, kGcSeg1);
  }
  uint64_t at(gc9::GcRegister r) const { return 4 * (uint64_t{r.segment == 0 ? kGcSeg0 : kGcSeg1} + r.offset); }
};

// The writes of a microcode port: ADDR = start, every payload dword to DATA, ADDR = version.
std::vector<RegisterModel::Write> port(uint64_t addr, uint64_t data, uint32_t start, uint32_t count, uint32_t seed, uint32_t version) {
  std::vector<RegisterModel::Write> w = {{addr, start}};
  for (uint32_t i = 0; i < count; ++i) w.push_back({data, seed + i});
  w.push_back({addr, version});
  return w;
}
void append(std::vector<RegisterModel::Write>& to, const std::vector<RegisterModel::Write>& more) { to.insert(to.end(), more.begin(), more.end()); }

void test_rlc() {
  Rig r;
  const uint64_t cntl = r.at(gc9::kRlcCntl);
  r.gpu.mmio.poke(cntl, 0x101);   // running, another bit set
  const Bytes rlc = image(2, 0x00000051, 6, 0xA000);

  CHECK(r.load.rlc_resume(view(rlc), true) == Gc9Status::Ok);
  std::vector<RegisterModel::Write> want = {{cntl, 0x100}, {r.at(gc9::kRlcCgcgCglsCtrl), 0}};
  append(want, port(r.at(gc9::kRlcGpmUcodeAddr), r.at(gc9::kRlcGpmUcodeData), 0x2000, 6, 0xA000, 0x51));
  want.push_back({cntl, 0x101});
  CHECK(r.gpu.mmio.wrote_exactly(want));
  // Stop: GUI-idle off and the SERDES wait; start on a dGPU: GUI-idle on; 50 us after the enable and after the interrupt.
  CHECK(r.hooks.gui == (std::vector<int>{0, 1}) && r.hooks.serdes_waits == 1 && r.hooks.pg == 1);
  CHECK(r.time.total_delay_us() == 100);

  // An APU does not touch the GUI-idle interrupt at start.
  Rig apu(true);
  CHECK(apu.load.rlc_start() == Gc9Status::Ok && apu.hooks.gui.empty() && apu.time.total_delay_us() == 50);

  // Under PSP loading the resume does not write the microcode.
  r.gpu.mmio.clear_log();
  CHECK(r.load.rlc_resume(ConstByteView(), false) == Gc9Status::Ok);
  CHECK(r.gpu.mmio.wrote_exactly({{cntl, 0x100}, {r.at(gc9::kRlcCgcgCglsCtrl), 0}, {cntl, 0x101}}));

  // Failures: the SERDES masters stay busy (no load, no start); power gating fails; a bad image touches nothing.
  r.gpu.mmio.clear_log();
  r.hooks.serdes_ok = false;
  CHECK(r.load.rlc_resume(view(rlc), true) == Gc9Status::Timeout);
  CHECK(r.gpu.mmio.wrote_exactly({{cntl, 0x100}}));
  r.hooks.serdes_ok = true;
  r.hooks.pg_ok = false;
  r.gpu.mmio.clear_log();
  CHECK(r.load.rlc_resume(view(rlc), true) == Gc9Status::HookFailed);
  CHECK(r.gpu.mmio.writes().size() == 2);
  r.hooks.pg_ok = true;
  Bytes odd = image(2, 1, 4, 0);
  le32(odd, 20, 15);   // a payload that is not whole dwords
  r.gpu.mmio.clear_log();
  CHECK(r.load.rlc_resume(view(odd), true) == Gc9Status::BadFirmware && r.gpu.mmio.writes().empty());
  // Every truncation and every bit flip of the header: refused or loaded, never out of bounds (ASan).
  for (size_t n = 0; n < rlc.size(); ++n) {
    Bytes cut(rlc.begin(), rlc.begin() + n);
    CHECK(r.load.rlc_load(view(cut)) == Gc9Status::BadFirmware);
  }
  for (size_t bit = 0; bit < 32 * 8; ++bit) {
    Bytes flipped = rlc;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const Gc9Status s = r.load.rlc_load(view(flipped));
    CHECK(s == Gc9Status::Ok || s == Gc9Status::BadFirmware);
  }

  // Reset: SOFT_RESET_RLC (bit 2) set, 50 us, cleared, 50 us; other bits kept.
  Rig reset;
  const uint64_t grbm = reset.at(gc9::kGrbmSoftReset);
  reset.gpu.mmio.poke(grbm, 0x10000);
  CHECK(reset.load.rlc_reset() == Gc9Status::Ok);
  CHECK(reset.gpu.mmio.wrote_exactly({{grbm, 0x10004}, {grbm, 0x10000}}) && reset.time.total_delay_us() == 100);

  // No GC segment: nothing works.
  FakeAmdFwGpu bare;
  drivertest::FakeDriverTime time;
  Hooks hooks;
  AmdFwGc9Load none(bare, time, hooks, false);
  CHECK(none.rlc_stop() == Gc9Status::NoRegisters && none.cp_gfx_halt(true) == Gc9Status::NoRegisters);
  CHECK(none.rlc_load(view(rlc)) == Gc9Status::NoRegisters);
}

void test_cp_gfx() {
  Rig r;
  const Bytes pfp = image(1, 0x9A, 5, 0x1000), ce = image(1, 0x9B, 3, 0x2000), me = image(1, 0x9C, 4, 0x3000);
  CHECK(r.load.cp_gfx_load(view(pfp), view(ce), view(me)) == Gc9Status::Ok);
  std::vector<RegisterModel::Write> want = {{r.at(gc9::kCpMeCntl), gc9bits::kMeHaltAll}};
  append(want, port(r.at(gc9::kCpPfpUcodeAddr), r.at(gc9::kCpPfpUcodeData), 0, 5, 0x1000, 0x9A));
  append(want, port(r.at(gc9::kCpCeUcodeAddr), r.at(gc9::kCpCeUcodeData), 0, 3, 0x2000, 0x9B));
  append(want, port(r.at(gc9::kCpMeRamWaddr), r.at(gc9::kCpMeRamData), 0, 4, 0x3000, 0x9C));
  CHECK(r.gpu.mmio.wrote_exactly(want));
  CHECK_EQ(gc9bits::kMeHaltAll, 0x153F0150u);
  CHECK(r.time.total_delay_us() == 50);
  // A bad CE image: the CP is not even halted.
  r.gpu.mmio.clear_log();
  Bytes bad = ce;
  bad.pop_back();
  CHECK(r.load.cp_gfx_load(view(pfp), view(bad), view(me)) == Gc9Status::BadFirmware && r.gpu.mmio.writes().empty());
}

void test_mec() {
  Rig r;
  // A 0x1400-byte payload (two pages in the IC buffer), jump table of 8 dwords at dword 0x100.
  const Bytes mec = image(1, 0x1D5, 0x500, 0x50000, 0x100, 8);
  const uint64_t cntl_reg = r.at(gc9::kCpCpcIcBaseCntl);
  r.gpu.mmio.poke(cntl_reg, 0x0100000F | 0x40);   // VMID 15, CACHE_POLICY 1, another bit
  CHECK(r.load.cp_compute_load(view(mec)) == Gc9Status::Ok);
  const GpuBuffer& ic = r.load.mec_image();
  CHECK(ic.valid() && ic.gpu_address % 4096 == 0 && ic.cpu.size() == 0x2000);
  CHECK(r.gpu.allocations.size() == 1 && r.gpu.allocations[0].alignment == 4096);
  CHECK(memcmp(ic.cpu.data(), mec.data() + 44, 0x1400) == 0 && r.gpu.hdp_flushes == 1);
  std::vector<RegisterModel::Write> want = {{r.at(gc9::kCpMecCntl), gc9bits::kMecHaltAll},
                                            {cntl_reg, 0x40},
                                            {r.at(gc9::kCpCpcIcBaseLo), static_cast<uint32_t>(ic.gpu_address) & 0xFFFFF000u},
                                            {r.at(gc9::kCpCpcIcBaseHi), static_cast<uint32_t>(ic.gpu_address >> 32)}};
  append(want, port(r.at(gc9::kCpMecMe1UcodeAddr), r.at(gc9::kCpMecMe1UcodeData), 0x100, 8, 0x50000 + 0x100, 0x1D5));
  CHECK(r.gpu.mmio.wrote_exactly(want));
  CHECK_EQ(gc9bits::kMecHaltAll, 0x503F0010u);
  // MEC2 has no load of its own.
  bool me2 = false;
  for (const auto& w : r.gpu.mmio.writes()) me2 |= w.offset == r.at(gc9::kCpMecMe2UcodeAddr) || w.offset == r.at(gc9::kCpMecMe2UcodeData);
  CHECK(!me2);

  // A second load replaces the buffer; destruction releases it.
  CHECK(r.load.cp_compute_load(view(mec)) == Gc9Status::Ok && r.gpu.live_buffers() == 1);
  // The allocation fails: halted, nothing else written.
  r.gpu.fail_allocations_after = 0;
  r.gpu.mmio.clear_log();
  CHECK(r.load.cp_compute_load(view(mec)) == Gc9Status::NoMemory);
  CHECK(r.gpu.mmio.wrote_exactly({{r.at(gc9::kCpMecCntl), gc9bits::kMecHaltAll}}) && r.gpu.live_buffers() == 0);
  // A jump table outside the payload, a v2 header, truncations: refused before any write.
  r.gpu.mmio.clear_log();
  CHECK(r.load.cp_compute_load(view(image(1, 1, 0x10, 0, 0x0C, 8))) == Gc9Status::BadFirmware);
  CHECK(r.load.cp_compute_load(view(image(2, 1, 0x10, 0))) == Gc9Status::BadFirmware);
  for (size_t n = 0; n < 64; ++n) {
    Bytes cut(mec.begin(), mec.begin() + n);
    CHECK(r.load.cp_compute_load(view(cut)) == Gc9Status::BadFirmware);
  }
  CHECK(r.gpu.mmio.writes().empty());
  for (size_t bit = 0; bit < 44 * 8; ++bit) {
    Bytes flipped = mec;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const Gc9Status s = r.load.cp_compute_load(view(flipped));
    CHECK(s == Gc9Status::Ok || s == Gc9Status::BadFirmware);
  }
}

void test_unhalt() {
  Rig r;
  CHECK(r.load.unhalt() == Gc9Status::Ok);
  CHECK(r.gpu.mmio.wrote_exactly({{r.at(gc9::kCpMeCntl), 0}, {r.at(gc9::kCpMecCntl), 0}}));
  CHECK(r.time.total_delay_us() == 100);
}

void test_safe_mode() {
  Rig r;
  const uint64_t cntl = r.at(gc9::kRlcCntl), safe = r.at(gc9::kRlcSafeMode);
  // The RLC acknowledges by clearing CMD.
  r.gpu.mmio.define(safe).on_write([&](uint64_t v) {
    if (v & 1) r.gpu.mmio.poke(safe, v & ~uint64_t{1});
  });
  // Not supported, or the RLC not running: nothing is written.
  CHECK(r.load.enter_safe_mode(false) == Gc9Status::Ok && !r.load.in_safe_mode());
  CHECK(r.load.enter_safe_mode(true) == Gc9Status::Ok && !r.load.in_safe_mode());
  CHECK(r.gpu.mmio.writes().empty());
  r.gpu.mmio.poke(cntl, 1);
  CHECK(r.load.enter_safe_mode(true) == Gc9Status::Ok && r.load.in_safe_mode());
  CHECK(r.gpu.mmio.wrote_exactly({{safe, 0x3}}));
  // Entering again does nothing; leaving writes CMD.
  CHECK(r.load.enter_safe_mode(true) == Gc9Status::Ok);
  CHECK(r.load.exit_safe_mode() == Gc9Status::Ok && !r.load.in_safe_mode());
  CHECK(r.gpu.mmio.wrote_exactly({{safe, 0x3}, {safe, 0x1}}));
  CHECK(r.load.exit_safe_mode() == Gc9Status::Ok && r.gpu.mmio.writes().size() == 2);

  // An RLC that never answers: Timeout after the poll budget, not in safe mode.
  Rig deaf;
  deaf.gpu.mmio.poke(deaf.at(gc9::kRlcCntl), 1);
  CHECK(deaf.load.enter_safe_mode(true) == Gc9Status::Timeout && !deaf.load.in_safe_mode());
  CHECK(deaf.time.total_delay_us() >= 500);
  CHECK(r.gpu.mmio.violations().empty() && deaf.gpu.mmio.violations().empty());
  CHECK(strcmp(gc9_status_name(Gc9Status::Timeout), "timeout") == 0);
}

}  // namespace

int main() {
  test_rlc();
  test_cp_gfx();
  test_mec();
  test_unhalt();
  test_safe_mode();
  if (g_failed) {
    printf("AmdFwGc9LoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwGc9LoadTest: all passed\n");
  return 0;
}
