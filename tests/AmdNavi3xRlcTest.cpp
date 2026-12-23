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

// Host test of the RLC parts of GC 11 (Navi3x.md 7.4, 11.2, 15.2) against a register model of the GC block: the clear-state buffer word by
// word, its publication and its submission on the gfx rings, safe mode with an RLC that acknowledges late or never, the RLC stop / start /
// reset with their delays, and the RLC resume for each load type with the failure paths that must write nothing.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xTables.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
namespace amd_core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
uint64_t at(hardware::amd_navi3x::reg::Reg r) { return hardware::amd_navi3x::reg::gc_byte(r); }

void test_clear_state() {
  CHECK(clear_state_words() == 960);
  std::vector<uint32_t> csb(clear_state_words(), 0xDEADBEEF);
  CHECK(build_clear_state(ArrayView<uint32_t>(csb.data(), csb.size())));
  CHECK(csb[0] == 0xC0004A00 && csb[1] == 0x20000000);                       // PREAMBLE_CNTL, begin clear state
  CHECK(csb[2] == 0xC0012800 && csb[3] == 0x80000000 && csb[4] == 0x80000000);   // CONTEXT_CONTROL
  // First extent: DB_RENDER_CONTROL (0x28000), 215 registers.
  CHECK(csb[5] == (0xC0006900u | 215u << 16) && csb[6] == 0);
  // PA_SC_SCREEN_SCISSOR_BR (0x28034, register 13 of the extent) = 0x40004000; its neighbours 0.
  CHECK(csb[7 + 13] == 0x40004000 && csb[7 + 12] == 0 && csb[7 + 14] == 0);
  // Every default lands where its address says, and every other register is 0.
  uint32_t pos = 5, defaults_seen = 0, registers = 0;
  for (const tables::ContextExtent& e : tables::kContextExtents) {
    CHECK(csb[pos] == (0xC0006900u | uint32_t{e.count} << 16) && csb[pos + 1] == e.first_byte / 4 - 0xA000);
    for (uint32_t i = 0; i < e.count; ++i) {
      uint32_t expected = 0;
      for (const tables::ContextDefault& d : tables::kContextDefaults) {
        if (d.byte == e.first_byte + 4 * i) expected = d.value, ++defaults_seen;
      }
      CHECK(csb[pos + 2 + i] == expected);
    }
    registers += e.count;
    pos += 2 + e.count;
  }
  CHECK(defaults_seen == sizeof(tables::kContextDefaults) / sizeof(tables::kContextDefaults[0]) && registers == tables::kContextRegisterCount);
  // Tile steering, preamble end, CLEAR_STATE.
  CHECK(csb[pos] == 0xC0016900 && csb[pos + 1] == 0xD7 && csb[pos + 2] == 0);
  CHECK(csb[pos + 3] == 0xC0004A00 && csb[pos + 4] == 0x30000000 && csb[pos + 5] == 0xC0001200 && csb[pos + 6] == 0);
  CHECK(pos + 7 == csb.size());
  CHECK(build_clear_state(ArrayView<uint32_t>(csb.data(), csb.size()), 0x5) && csb[pos + 2] == 5);
  // A short buffer is not touched.
  std::vector<uint32_t> small(clear_state_words() - 1, 0x11);
  CHECK(!build_clear_state(ArrayView<uint32_t>(small.data(), small.size())) && small[0] == 0x11);

  // Ring 0 gets the same words; ring 1 only CLEAR_STATE 0; ring 2 or a short ring is refused.
  std::vector<uint32_t> ring(1024);
  amd_core::AmdCorePm4Writer w0(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  CHECK(emit_clear_state(w0, 0) && w0.written() == 960);
  CHECK(build_clear_state(ArrayView<uint32_t>(csb.data(), csb.size())));
  bool same = true;
  for (uint32_t i = 0; i < 960; ++i) same &= ring[i] == csb[i];
  CHECK(same);
  amd_core::AmdCorePm4Writer w1(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  CHECK(emit_clear_state(w1, 1) && w1.written() == 2 && ring[0] == 0xC0001200 && ring[1] == 0);
  amd_core::AmdCorePm4Writer w2(ArrayView<uint32_t>(ring.data(), ring.size()), amd_core::CpGeneration::kGfx11);
  CHECK(!emit_clear_state(w2, 2) && !w2.ok());
  amd_core::AmdCorePm4Writer short_writer(ArrayView<uint32_t>(ring.data(), 512), amd_core::CpGeneration::kGfx11);
  CHECK(!emit_clear_state(short_writer, 0) && short_writer.written() == 0);

  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  CHECK(publish_clear_state(g, 0x0000801234567000ull, 960 * 4));
  CHECK(mmio.peek(at(gc::RlcCsibAddrHi::kRegister)) == 0x8012 && mmio.peek(at(gc::RlcCsibAddrLo::kRegister)) == 0x34567000 &&
        mmio.peek(at(gc::RlcCsibLength::kRegister)) == 3840);
  const uint64_t before = mmio.write_count();
  CHECK(!publish_clear_state(g, 1ull << 48, 16) && !publish_clear_state(g, 0x1002, 16) && !publish_clear_state(g, 0x1000, 0));
  CHECK(mmio.write_count() == before);
  program_gfx_context_limits(g);
  CHECK(mmio.peek(at(gc::CpMaxContext::kRegister)) == 7 && mmio.peek(at(gc::CpDeviceId::kRegister)) == 1);
}

void test_safe_mode() {
  RegisterModel mmio("gc", kBarBytes);
  FakeDriverTime time;
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1150);
  const uint64_t safe = at(gc::RlcSafeMode::kRegister);
  // The RLC takes 30 us to clear CMD.
  mmio.define(safe).on_write([&](uint64_t v) {
    if (v & 1) time.at(30, [&] { mmio.poke_bits(safe, 0, 1); });
  });
  const uint64_t t0 = time.now_us();
  {
    RlcSafeMode scope(g, time);
    CHECK(scope.entered() && mmio.writes_to(safe).size() == 1 && mmio.writes_to(safe)[0] == 0x3);
    CHECK(time.now_us() - t0 >= 30 && time.now_us() - t0 < 40);
  }
  CHECK(mmio.writes_to(safe).size() == 2 && mmio.writes_to(safe)[1] == 0x1);   // left on scope exit, without a wait
  // An RLC that never answers: false after the usec timeout, and the exit request is written.
  RegisterModel dead("gc", kBarBytes);
  FakeDriverTime t2;
  AmdNavi3xGc d(dead, reg::GcHeader::Gc1100);
  const uint64_t t1 = t2.now_us();
  {
    RlcSafeMode scope(d, t2);
    CHECK(!scope.entered() && t2.now_us() - t1 >= kUsecTimeoutUs);
  }
  const std::vector<uint64_t> w = dead.writes_to(at(gc::RlcSafeMode::kRegister));
  CHECK(w.size() == 2 && w[0] == 0x3 && w[1] == 0x1);   // no second exit from the scope
}

void test_stop_start_reset() {
  RegisterModel mmio("gc", kBarBytes);
  FakeDriverTime time;
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  mmio.poke(at(gc::RlcCntl::kRegister), 0x5);
  rlc_stop(g);
  CHECK(mmio.peek(at(gc::RlcCntl::kRegister)) == 0x4);
  mmio.poke(at(gc::CpIntCntlRing0::kRegister), 0xFFFFFFFF);
  set_gui_idle_interrupt(g, false);
  CHECK(mmio.peek(at(gc::CpIntCntlRing0::kRegister)) == ~(0xFu << 18));
  set_gui_idle_interrupt(g, true);
  CHECK(mmio.peek(at(gc::CpIntCntlRing0::kRegister)) == 0xFFFFFFFF);
  rlc_start(g, time, true);
  CHECK(mmio.peek(at(gc::RlcCntl::kRegister)) == 0x5 && mmio.peek(at(gc::RlcPgCntl::kRegister)) == 0 && time.total_delay_us() == 50);
  rlc_start(g, time, false);
  CHECK(mmio.peek(at(gc::RlcPgCntl::kRegister)) == (1u << 23));
  const uint64_t t0 = time.now_us();
  rlc_reset(g, time);
  const std::vector<uint64_t> resets = mmio.writes_to(at(gc::GrbmSoftReset::kRegister));
  CHECK(resets.size() == 2 && resets[0] == 4 && resets[1] == 0 && time.now_us() - t0 == 100);
  mmio.poke(at(gc::RlcSrmCntl::kRegister), 0x100);
  rlc_enable_srm(g);
  CHECK(mmio.peek(at(gc::RlcSrmCntl::kRegister)) == 0x103);
}

void test_resume() {
  using M = amd_core::FirmwareLoadMethod;
  // PSP: CSB published and SRM on; the RLC is not stopped.
  {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at(gc::RlcCntl::kRegister), 1);
    RlcResumeConfig config;
    config.load = M::kPsp;
    config.csb_gpu = 0x80000000;
    config.csb_bytes = 3840;
    CHECK(rlc_resume(g, time, config) == LoadError::None);
    CHECK(mmio.peek(at(gc::RlcCsibAddrLo::kRegister)) == 0x80000000 && mmio.peek(at(gc::RlcSrmCntl::kRegister)) == 3);
    CHECK(mmio.writes_to(at(gc::RlcCntl::kRegister)).empty() && time.total_delay_us() == 0);
  }
  // Backdoor auto-load: stop, GUI idle off, CGCG and PG off, CSB, start (handshake off without GFXOFF), in that order.
  {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1103);
    mmio.poke(at(gc::RlcCntl::kRegister), 1);
    mmio.poke(at(gc::RlcCgcgCglsCtrl::kRegister), 0x3);
    mmio.poke(at(gc::RlcPgCntl::kRegister), 0x1);
    mmio.poke(at(gc::CpIntCntlRing0::kRegister), 0xF << 18);
    RlcResumeConfig config;
    config.load = M::kRlcBackdoorAuto;
    config.csb_gpu = 0x1000;
    config.csb_bytes = 3840;
    config.gfxoff = false;
    CHECK(rlc_resume(g, time, config) == LoadError::None);
    CHECK(mmio.wrote_in_order({{at(gc::RlcCntl::kRegister), 0}, {at(gc::CpIntCntlRing0::kRegister), 0}, {at(gc::RlcCgcgCglsCtrl::kRegister), 0},
                               {at(gc::RlcPgCntl::kRegister), 0}, {at(gc::RlcCsibLength::kRegister), 3840},
                               {at(gc::RlcPgCntl::kRegister), 1u << 23}, {at(gc::RlcCntl::kRegister), 1}}));
    CHECK(time.total_delay_us() == 50 && mmio.writes_to(at(gc::RlcSrmCntl::kRegister)).empty());
  }
  // Direct load: the RLC G image goes through RLC_GPM_UCODE before the CSB is published.
  {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    static const uint8_t kCode[8] = {1, 0, 0, 0, 2, 0, 0, 0};
    RlcV2 rlc;
    rlc.rlc_g = ConstByteView(kCode, sizeof(kCode));
    rlc.header.ucode_version = 0x55;
    RlcResumeConfig config;
    config.load = M::kDirect;
    config.csb_gpu = 0x1000;
    config.csb_bytes = 64;
    config.image = &rlc;
    CHECK(rlc_resume(g, time, config) == LoadError::None);
    const uint64_t data = at(gc::RlcGpmUcodeData::kRegister);
    CHECK(mmio.writes_to(data).size() == 2 && mmio.writes_to(data)[0] == 1 && mmio.writes_to(data)[1] == 2);
    CHECK(mmio.wrote_in_order({{data, 2}, {at(gc::RlcCsibLength::kRegister), 64}, {at(gc::RlcCntl::kRegister), 1}}));
  }
  // Failures before any write: no image for a direct load, the SMU method, a bad CSB; and a BAR that does not reach the registers.
  {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    RlcResumeConfig config;
    config.csb_gpu = 0x1000;
    config.csb_bytes = 64;
    config.load = M::kDirect;
    CHECK(rlc_resume(g, time, config) == LoadError::NotApplicable);
    config.load = M::kSmu;
    CHECK(rlc_resume(g, time, config) == LoadError::NotApplicable);
    config.load = M::kPsp;
    config.csb_bytes = 0;
    CHECK(rlc_resume(g, time, config) == LoadError::BadImage);
    config.csb_bytes = 64;
    config.csb_gpu = 1ull << 50;
    CHECK(rlc_resume(g, time, config) == LoadError::BadImage);
    CHECK(mmio.write_count() == 0);
    RegisterModel small("small", 0x1000);
    AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
    config.csb_gpu = 0x1000;
    CHECK(rlc_resume(tiny, time, config) == LoadError::Unreachable);
  }
}

}  // namespace

int main() {
  test_clear_state();
  test_safe_mode();
  test_stop_start_reset();
  test_resume();
  if (g_failed) {
    printf("AmdNavi3xRlcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xRlcTest: all passed\n");
  return 0;
}
