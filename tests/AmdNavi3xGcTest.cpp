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

// Host test of GC register access and of the register-only parts of GC init (Navi3x.md 5, 7.3 steps 4 and 9, 7.6) against a register
// model of the GC block. The WGP disable registers are banked: the model answers them by the SE and SA that GRBM_GFX_INDEX selects.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;   // 1 MiB: every GC register of both segments fits
uint64_t at(hardware::amd_navi3x::reg::Reg r) { return reg::gc_byte(r); }

void test_access() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  g.write<gc::GrbmGfxIndex>(0x12345678);
  CHECK(mmio.peek(0x30800) == 0x12345678 && g.read<gc::GrbmGfxIndex>() == 0x12345678);
  g.select_queue(1, 2, 5, 9);
  CHECK(mmio.peek(at(gc::GrbmGfxCntl::kRegister)) == (2u | 1u << 2 | 9u << 4 | 5u << 8));
  g.select_none();
  CHECK(mmio.peek(at(gc::GrbmGfxCntl::kRegister)) == 0);
  g.select_se(3, 1, 7);
  CHECK(mmio.peek(0x30800) == gc::GrbmGfxIndex::kSeIndex.place(3) + gc::GrbmGfxIndex::kSaIndex.place(1) + gc::GrbmGfxIndex::kInstanceIndex.place(7));
  g.select_broadcast();
  CHECK(mmio.peek(0x30800) == 0xE0000000);
  // update(): only the masked bits change, the old value comes back.
  mmio.poke(at(gc::GrbmCntl::kRegister), 0xABCD0012);
  g.set_field<gc::GrbmCntl>(gc::GrbmCntl::kReadTimeout, 0xFF);
  CHECK(mmio.peek(at(gc::GrbmCntl::kRegister)) == 0xABCD00FF && !g.faulted());
  // The 11.5.0 header moves registers: the same struct reaches the other index.
  AmdNavi3xGc g115(mmio, reg::GcHeader::Gc1150);
  g115.write<gc::GcvmContext0Cntl>(5);
  CHECK(mmio.peek(at(reg::Reg{0, 0x168C})) == 5);

  // A register past the BAR: reads all-ones, is not written, and is remembered.
  RegisterModel small("small", 0x1000);
  AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
  CHECK(tiny.read<gc::GrbmGfxIndex>() == 0xFFFFFFFF && tiny.faulted());
  const uint64_t before = small.write_count();
  tiny.write<gc::GrbmGfxIndex>(1);
  CHECK(small.write_count() == before);
}

void test_addr_config() {
  // Navi 31: 4 pipes... the raw value is built field by field.
  using A = gc::GbAddrConfig;
  const uint32_t raw = A::kNumPipes.place(3) | A::kPipeInterleaveSize.place(0) | A::kMaxCompressedFrags.place(3) | A::kNumPkrs.place(4) |
                       A::kNumShaderEngines.place(3) | A::kNumRbPerSe.place(2);
  const AddrConfig c = decode_addr_config(raw);
  CHECK(c.raw == raw && c.pipes == 8 && c.pipe_interleave_bytes == 256 && c.max_compressed_frags == 8 && c.packers == 16);
  CHECK(c.shader_engines == 8 && c.rb_per_se == 4);
  CHECK(decode_addr_config(A::kPipeInterleaveSize.place(2)).pipe_interleave_bytes == 1024);
  const FixedConfig d = fixed_config(false), a = fixed_config(true);
  CHECK(d.hw_contexts == 8 && d.sc_prim_fifo_size_frontend == 0x20 && d.sc_prim_fifo_size_backend == 0x100);
  CHECK(d.sc_hiz_tile_fifo_size == 0 && d.sc_earlyz_tile_fifo_size == 0x4C0);
  CHECK(a.sc_hiz_tile_fifo_size == 0x80 && a.sc_earlyz_tile_fifo_size == 0x300);
}

// A GC with 6 SEs x 2 SAs x 4 RBs per SE, 8 WGPs per SA (16 CUs), some of them fused off.
struct Board {
  RegisterModel mmio{"gc", kBarBytes};
  uint32_t inactive_wgps[kMaxShaderEngines][kMaxShPerSe] = {};

  Board() {
    const uint64_t index = at(gc::GrbmGfxIndex::kRegister);
    auto banked = [this, index](uint64_t) -> uint64_t {
      const uint32_t sel = static_cast<uint32_t>(mmio.peek(index));
      const uint32_t se = gc::GrbmGfxIndex::kSeIndex.take(sel), sa = gc::GrbmGfxIndex::kSaIndex.take(sel);
      if (gc::GrbmGfxIndex::kSeBroadcastWrites.take(sel) || se >= kMaxShaderEngines || sa >= kMaxShPerSe) return 0xDEAD0000;
      return gc::CcGcShaderArrayConfig::kInactiveWgps.place(inactive_wgps[se][sa]);
    };
    mmio.define(at(gc::CcGcShaderArrayConfig::kRegister)).on_read(banked);
    mmio.define(at(gc::GcUserShaderArrayConfig::kRegister)).reset_value(0);
  }
};

const GcLimits kLimits{6, 2, 4, 16};

void test_active_units() {
  Board b;
  b.mmio.poke(at(gc::CcRbBackendDisable::kRegister), gc::CcRbBackendDisable::kBackendDisable.place(0x00000003));      // RB 0, 1
  b.mmio.poke(at(gc::GcUserRbBackendDisable::kRegister), gc::GcUserRbBackendDisable::kBackendDisable.place(0x00100000));   // RB 20
  b.mmio.poke(at(gc::CcGcSaUnitDisable::kRegister), gc::CcGcSaUnitDisable::kSaDisable.place(0x0004));     // SE 1 SA 0
  b.mmio.poke(at(gc::GcUserSaUnitDisable::kRegister), gc::GcUserSaUnitDisable::kSaDisable.place(0x0C00));   // SE 5, both arrays
  b.inactive_wgps[0][0] = 0x80;
  b.inactive_wgps[2][1] = 0x0F;
  AmdNavi3xGc g(b.mmio, reg::GcHeader::Gc1100);
  ActiveUnits u;
  CHECK(read_active_units(g, kLimits, &u));
  // 24 RBs, minus 0, 1, 20 and SE 5's RBs 20 to 23.
  CHECK(u.rb_mask == (0xFFFFFFull & ~0x3ull & ~0xF00000ull) && u.rb_count == 18);
  CHECK(u.sa_mask == (0xFFFu & ~0x4u & ~0xC00u));
  CHECK(u.wgp_mask[0][0] == 0x7F && u.wgp_mask[0][1] == 0xFF && u.wgp_mask[1][0] == 0 && u.wgp_mask[2][1] == 0xF0 && u.wgp_mask[5][1] == 0);
  CHECK(u.cu_bitmap[0][0] == 0x3FFF && u.cu_bitmap[2][1] == 0xFF00 && u.cu_bitmap[1][0] == 0 && u.cu_bitmap[1][1] == 0xFFFF);
  // SE 4 and 5 go to [se % 4][2 + sa].
  CHECK(u.cu_bitmap[0][2] == 0xFFFF && u.cu_bitmap[1][2] == 0 && u.cu_bitmap[1][3] == 0);
  // 12 arrays x 16 = 192, minus SE1 SA0 (16), SE5 (32), 1 WGP (2) and 4 WGPs (8).
  CHECK(u.cu_count == 192 - 16 - 32 - 2 - 8);
  // Every (SE, SA) was selected in order, then broadcast again.
  const std::vector<uint64_t> selects = b.mmio.writes_to(at(gc::GrbmGfxIndex::kRegister));
  CHECK(selects.size() == 13 && selects.back() == 0xE0000000);
  CHECK(selects[3] == (gc::GrbmGfxIndex::kSeIndex.place(1) | gc::GrbmGfxIndex::kSaIndex.place(1)));
  CHECK(b.mmio.violations().empty());
}

void test_active_units_failures() {
  Board b;
  AmdNavi3xGc g(b.mmio, reg::GcHeader::Gc1100);
  ActiveUnits u;
  u.rb_count = 77;
  CHECK(!read_active_units(g, GcLimits{9, 2, 4, 16}, &u) && u.rb_count == 77);
  CHECK(!read_active_units(g, GcLimits{4, 3, 4, 16}, &u));
  CHECK(!read_active_units(g, GcLimits{8, 2, 9, 16}, &u));
  CHECK(!read_active_units(g, GcLimits{4, 2, 4, 34}, &u));
  CHECK(!read_active_units(g, GcLimits{0, 2, 4, 16}, &u));
  CHECK(b.mmio.write_count() == 0);
  // A dead device: everything disabled by all-ones is not a success, since the reads faulted... they did not (the BAR is in reach),
  // so the result is no units at all, and the selection is still restored.
  b.mmio.set_dead(true);
  CHECK(read_active_units(g, kLimits, &u) && u.rb_count == 0 && u.cu_count == 0 && u.sa_mask == 0);
  b.mmio.set_dead(false);
  // A BAR too small for GRBM_GFX_INDEX: refused.
  RegisterModel small("small", 0x10000);
  AmdNavi3xGc tiny(small, reg::GcHeader::Gc1100);
  CHECK(!read_active_units(tiny, kLimits, &u));
}

void test_constants() {
  Board b;
  b.mmio.poke(at(gc::TaCntl2::kRegister), gc::TaCntl2::kTruncateCoordMode.place(1));
  b.mmio.poke(at(gc::CgtsTccDisable::kRegister), gc::CgtsTccDisable::kTccDisable.place(0x0101) | gc::CgtsTccDisable::kHiTccDisable.place(0x02));
  b.mmio.poke(at(gc::CgtsUserTccDisable::kRegister), gc::CgtsTccDisable::kTccDisable.place(0x8000));
  b.mmio.poke(at(gc::DbRingControl::kRegister), 0xF0);
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    b.mmio.poke(at(AmdNavi3xGc::offset(gc::GdsVmid0Base::kRegister, 2 * vmid)), 0x55);
    b.mmio.poke(at(AmdNavi3xGc::offset(gc::GdsOaVmid0::kRegister, vmid)), 0x66);
  }
  b.mmio.poke(at(gc::GdsVmid0Base::kRegister), 0x77);
  AmdNavi3xGc g(b.mmio, reg::GcHeader::Gc1100);
  ConstantsResult r;
  CHECK(program_constants(g, kLimits, 1, &r));
  CHECK(r.truncate_coord_mode && r.tcc_disabled == (0x8101u | 0x02u << 16) && r.units.rb_count == 24);
  CHECK(b.mmio.peek(at(gc::GrbmCntl::kRegister)) == 0xFF);
  CHECK(b.mmio.peek(at(gc::DbRingControl::kRegister)) == 0xF1);
  // SH_MEM per VMID: VMID 0 gets no SH_MEM_BASES; the compute VMIDs end with their own bases and the trap enable.
  const std::vector<uint64_t> configs = b.mmio.writes_to(at(gc::ShMemConfig::kRegister));
  const std::vector<uint64_t> bases = b.mmio.writes_to(at(gc::ShMemBases::kRegister));
  CHECK(configs.size() == 16 + 8 && bases.size() == 15 + 8);
  CHECK(configs[0] == kShMemConfig && bases[0] == kShMemBasesGraphics && bases.back() == kShMemBasesCompute);
  CHECK(b.mmio.writes_to(at(gc::SpiGdbgPerVmidCntl::kRegister)).size() == 8);
  CHECK(b.mmio.peek(at(gc::SpiGdbgPerVmidCntl::kRegister)) == gc::SpiGdbgPerVmidCntl::kTrapEn.place(1));
  // Every select ends at 0.
  CHECK(b.mmio.peek(at(gc::GrbmGfxCntl::kRegister)) == 0 && b.mmio.peek(at(gc::GrbmGfxIndex::kRegister)) == 0xE0000000);
  const std::vector<uint64_t> cntl = b.mmio.writes_to(at(gc::GrbmGfxCntl::kRegister));
  CHECK(cntl.size() == 16 + 1 + 8 + 1 && cntl[15] == gc::GrbmGfxCntl::kVmid.place(15) && cntl[16] == 0);
  // GDS of VMIDs 1 to 15 cleared, VMID 0 kept.
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    CHECK(b.mmio.peek(at(AmdNavi3xGc::offset(gc::GdsVmid0Base::kRegister, 2 * vmid))) == 0);
    CHECK(b.mmio.peek(at(AmdNavi3xGc::offset(gc::GdsOaVmid0::kRegister, vmid))) == 0);
  }
  CHECK(b.mmio.peek(at(gc::GdsVmid0Base::kRegister)) == 0x77);
  // Two gfx pipes: COUNTER_CONTROL 0.
  Board two;
  AmdNavi3xGc g2(two.mmio, reg::GcHeader::Gc1100);
  two.mmio.poke(at(gc::DbRingControl::kRegister), 0x3);
  CHECK(program_constants(g2, kLimits, 2, &r) && two.mmio.peek(at(gc::DbRingControl::kRegister)) == 0);
  // Failure: bad limits stop before any SH_MEM write.
  Board bad;
  AmdNavi3xGc g3(bad.mmio, reg::GcHeader::Gc1100);
  CHECK(!program_constants(g3, GcLimits{9, 2, 4, 16}, 1, &r));
  CHECK(bad.mmio.writes_to(at(gc::ShMemConfig::kRegister)).empty());
}

// 16.1: GC 11.0.1 / 11.0.4 take gc_11_0_1 then gc_11_0; every other GC 11 part gc_11_0; nothing under SR-IOV.
void test_golden() {
  using hardware::amd_core::IpVersion;
  const uint64_t tcp_cntl = at(reg::Reg{1, 0x19A2}), pa_cl = at(reg::Reg{0, 0x1025}), gl2c = at(reg::Reg{1, 0x2E0C});
  {
    RegisterModel mmio("gc", kBarBytes);
    mmio.poke(tcp_cntl, 0x00000005);
    mmio.poke(pa_cl, 0xFFFFFFFF);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    uint32_t written = 0;
    CHECK(apply_golden(g, IpVersion{11, 0, 1, 0, 0}, false, &written) && written == 10);
    // Read-modify-write: (old & ~mask) | (value & mask).
    CHECK(mmio.peek(pa_cl) == ((0xFFFFFFFFu & ~0xF0FFFFFFu) | (0x00880007u & 0xF0FFFFFFu)));
    CHECK(mmio.peek(tcp_cntl) == 0x20000005);
    CHECK(mmio.peek(gl2c) == (0x00F01988u & 0xFFFF001Bu));
    // The gc_11_0_1 list first, gc_11_0's TCP_CNTL last.
    CHECK(mmio.writes().front().offset == at(reg::Reg{1, 0x5087}) && mmio.writes().back().offset == tcp_cntl);
  }
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1150);
    uint32_t written = 0;
    CHECK(apply_golden(g, IpVersion{11, 5, 1, 0, 0}, false, &written) && written == 1);
    CHECK(mmio.wrote_exactly({{tcp_cntl, 0x20000000}}));
    CHECK(apply_golden(g, IpVersion{11, 0, 4, 2, 0}, false, &written) && written == 10);   // variant digits ignored
  }
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    uint32_t written = 7;
    CHECK(apply_golden(g, IpVersion{11, 0, 1, 0, 0}, true, &written) && written == 0 && mmio.write_count() == 0);
    CHECK(!apply_golden(g, IpVersion{10, 3, 0, 0, 0}, false, &written));
  }
  {
    RegisterModel small("small", 0x1000);
    AmdNavi3xGc g(small, reg::GcHeader::Gc1100);
    CHECK(!apply_golden(g, IpVersion{11, 0, 0, 0, 0}, false) && small.write_count() == 0);
  }
}

}  // namespace

int main() {
  test_golden();
  test_access();
  test_addr_config();
  test_active_units();
  test_active_units_failures();
  test_constants();
  if (g_failed) {
    printf("AmdNavi3xGcTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xGcTest: all passed\n");
  return 0;
}
