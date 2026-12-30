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

// Host test of the GFX9 kernel packets (docs/Hardware/AMD/Vega.md 10.7, 10.8 step 2, 10.9, 10.10): every packet's words against the
// document, the per-ring register write control, the 8.3 write-then-wait fallback, the VM flush from a real hub's ring flush, the GDS
// switch masks and its limits per chip, the IB control words with the DE metadata before a preemptible IB, the compute IB with the GDS
// wave-ID reset, the CE / DE payloads (fresh and resumed) with the GDS backup address, the cleaner-shader opcode per chip and its gates,
// the NOP insertion rule and the ring alignment, the worst-case graphics frame against the 10.7 budget, every refusal writing nothing,
// writers without room, and the graphics ring preemption of 10.9 against the KIQ model (success, time-out, a hung KIQ, no room, a
// compute ring), with several threads emitting at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Kiq.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Packets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Structures.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Kiq;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;
namespace de_state = hardware::amd_gfx9::structs::de_ib_state;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
};

// A linear buffer and its writer.
struct Buffer {
  explicit Buffer(uint32_t words = 1024) : data(words, 0xDEADBEEFu), w(ArrayView<uint32_t>(data.data(), data.size()), core::CpGeneration::kGfx9) {}
  std::vector<uint32_t> data;
  core::AmdCorePm4Writer w;
  uint32_t operator[](uint32_t i) const { return data[i]; }
  // Nothing was written past the first `n` words.
  bool untouched_after(uint32_t n) const {
    for (size_t i = n; i < data.size(); ++i) {
      if (data[i] != 0xDEADBEEFu) return false;
    }
    return true;
  }
};

uint32_t gc_word(Rig& rig, hardware::amd_gfx9::reg::Reg r) {
  uint32_t word = 0;
  CHECK(rig.gc.gc_word(r, &word));
  return word;
}

constexpr uint32_t hdr(uint8_t opcode, uint32_t count) { return (3u << 30) | (count << 16) | (uint32_t{opcode} << 8); }

CpVersions new_firmware() {
  CpVersions v;
  v.me = 200, v.me_feature = 50, v.pfp = 200, v.pfp_feature = 50, v.mec = 500, v.mec_feature = 50;
  return v;
}
CpVersions old_firmware() {
  CpVersions v;
  v.me = 100, v.me_feature = 30, v.pfp = 100, v.pfp_feature = 30, v.mec = 100, v.mec_feature = 30;
  return v;
}

// The words every packet of a stream takes, from the header (type 3 only), until `end`; false on anything else.
bool walk(const Buffer& b, uint32_t end, std::vector<uint8_t>* opcodes) {
  uint32_t at = 0;
  while (at < end) {
    const core::pm4::Header h = core::pm4::decode_header(b[at]);
    if (h.type != 3) return false;
    if (opcodes) opcodes->push_back(h.opcode);
    at += h.words();
  }
  return at == end;
}

void test_fence() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
  {
    Buffer b;
    FenceRequest f;
    f.address = 0x0000123400005008ull;
    f.sequence = 0x0000000700000042ull;
    f.wide = true;
    f.interrupt = true;
    f.exec = true;
    CHECK(p.fence(b.w, f));
    CHECK_EQ(b.w.written(), 8);
    CHECK_EQ(b[0], hdr(0x49, 6));
    // CACHE_FLUSH_AND_INV_TS_EVENT (20), EVENT_INDEX 5, TCL1 16 | TC 17 | TC_MD 21 | TC_WB 15, EXECUTE 28.
    CHECK_EQ(b[1], 20u | 5u << 8 | 1u << 16 | 1u << 17 | 1u << 21 | 1u << 15 | 1u << 28);
    CHECK_EQ(b[2], 2u << 29 | 2u << 24);
    CHECK_EQ(b[3], 0x00005008u);
    CHECK_EQ(b[4], 0x00001234u);
    CHECK_EQ(b[5], 0x42u);
    CHECK_EQ(b[6], 7u);
    CHECK_EQ(b[7], 0u);
  }
  {
    Buffer b;
    FenceRequest f;
    f.address = 0x1004;
    f.sequence = 9;
    f.writeback_only = true;
    CHECK(p.fence(b.w, f));
    CHECK_EQ(b[1], 20u | 5u << 8 | 1u << 19 | 1u << 15);   // TC_NC | TC_WB only, no EXECUTE
    CHECK_EQ(b[2], 1u << 29);                               // 32-bit, no interrupt
  }
  // Refusals: a 64-bit value at a 4-byte address, a 32-bit fence with a wide sequence, a misaligned address, no room.
  for (int i = 0; i < 4; ++i) {
    Buffer b(i == 3 ? 7 : 64);
    FenceRequest f;
    f.address = i == 0 ? 0x1004 : (i == 2 ? 0x1002 : 0x1000);
    f.wide = i == 0;
    f.sequence = i == 1 ? 0x100000000ull : 1;
    CHECK(!p.fence(b.w, f));
    CHECK(!b.w.ok());
    CHECK_EQ(b.w.written(), 0);
    CHECK(b.untouched_after(0));
  }
}

void test_memory_and_pipeline_sync() {
  Rig rig;
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kCompute, new_firmware());
    CHECK(p.memory_sync(b.w));
    CHECK_EQ(b.w.written(), packets::kMemSyncWords);
    const uint32_t expected[] = {hdr(0x58, 5), 1u << 29 | 1u << 27 | 1u << 23 | 1u << 22 | 1u << 18, 0xFFFFFFFFu, 0x00FFFFFFu, 0, 0, 0xA};
    for (uint32_t i = 0; i < 7; ++i) CHECK_EQ(b[i], expected[i]);
  }
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
    CHECK(p.pipeline_sync(b.w, 0x0000004000000100ull, 0x77));
    CHECK_EQ(b.w.written(), packets::kGfxPipelineSyncWords);
    CHECK_EQ(b[0], hdr(0x46, 0));
    CHECK_EQ(b[1], 15u | 4u << 8);   // VS_PARTIAL_FLUSH
    CHECK_EQ(b[2], hdr(0x46, 0));
    CHECK_EQ(b[3], 16u | 4u << 8);   // PS_PARTIAL_FLUSH
    CHECK_EQ(b[4], hdr(0x46, 0));
    CHECK_EQ(b[5], 7u | 4u << 8);    // CS_PARTIAL_FLUSH
    CHECK_EQ(b[6], hdr(0x3C, 5));
    CHECK_EQ(b[7], 3u | 1u << 4 | 1u << 8);   // equal, memory, PFP
    CHECK_EQ(b[8], 0x100u);
    CHECK_EQ(b[9], 0x40u);
    CHECK_EQ(b[10], 0x77u);
    CHECK_EQ(b[11], 0xFFFFFFFFu);
    CHECK_EQ(b[12], 4u);
  }
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kCompute, new_firmware());
    CHECK(p.pipeline_sync(b.w, 0x2000, 5));
    CHECK_EQ(b.w.written(), packets::kComputePipelineSyncWords);
    CHECK_EQ(b[1], 7u | 4u << 8);
    CHECK_EQ(b[3], 3u | 1u << 4);    // engine ME
  }
  // The KIQ takes neither; a misaligned fence and a short writer are refused whole.
  {
    const AmdGfx9Packets kiq(rig.gc, RingKind::kKiq, new_firmware());
    Buffer a, c;
    CHECK(!kiq.memory_sync(a.w));
    CHECK(!kiq.pipeline_sync(c.w, 0x2000, 1));
    CHECK(a.untouched_after(0) && c.untouched_after(0));
    const AmdGfx9Packets gfx(rig.gc, RingKind::kGfx, new_firmware());
    Buffer d, e(12);
    CHECK(!gfx.pipeline_sync(d.w, 0x2002, 1));
    CHECK(!gfx.pipeline_sync(e.w, 0x2000, 1));
    CHECK(d.untouched_after(0) && e.untouched_after(0));
  }
}

void test_register_packets() {
  Rig rig;
  const uint32_t scratch = gc_word(rig, gcr::kScratchReg0);
  struct Case {
    RingKind kind;
    uint32_t control;
  } cases[] = {
      {RingKind::kGfx, 1u << 30 | 1u << 20},   // PFP | WR_CONFIRM
      {RingKind::kKiq, 1u << 16},              // no increment only
      {RingKind::kCompute, 1u << 20},          // WR_CONFIRM
  };
  for (const Case& c : cases) {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, c.kind, new_firmware());
    CHECK(p.write_register(b.w, scratch, 0xCAFE));
    CHECK_EQ(b.w.written(), 5);
    CHECK_EQ(b[0], hdr(0x37, 3));
    CHECK_EQ(b[1], c.control);
    CHECK_EQ(b[2], scratch);
    CHECK_EQ(b[3], 0);
    CHECK_EQ(b[4], 0xCAFE);
  }
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
    CHECK(p.wait_register(b.w, scratch, 0x10, 0x30));
    CHECK_EQ(b[0], hdr(0x3C, 5));
    CHECK_EQ(b[1], 3u);   // equal, register, ME
    CHECK_EQ(b[2], scratch);
    CHECK_EQ(b[4], 0x10);
    CHECK_EQ(b[5], 0x30);
    CHECK_EQ(b[6], 0x20);
  }
  // Write-then-wait: one WAIT_REG_MEM operation 1 with new firmware (8.3), a write and a wait with old firmware.
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
    CHECK(p.write_wait_supported());
    CHECK(p.write_then_wait(b.w, 0x100, 0x104, 0x0F, 0x02));
    CHECK_EQ(b.w.written(), 7);
    CHECK_EQ(b[1], 3u | 1u << 6 | 1u << 8);   // equal, register, operation 1, PFP
    CHECK_EQ(b[2], 0x100);
    CHECK_EQ(b[3], 0x104);
    CHECK_EQ(b[4], 0x0F);
    CHECK_EQ(b[5], 0x02);
  }
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kCompute, old_firmware());
    CHECK(!p.write_wait_supported());
    CHECK(p.write_then_wait(b.w, 0x100, 0x104, 0x0F, 0x02));
    CHECK_EQ(b.w.written(), 12);
    CHECK_EQ(b[0], hdr(0x37, 3));
    CHECK_EQ(b[2], 0x100);
    CHECK_EQ(b[4], 0x0F);
    CHECK_EQ(b[5], hdr(0x3C, 5));
    CHECK_EQ(b[7], 0x104);
    CHECK_EQ(b[9], 0x02);   // reference = mask
    CHECK_EQ(b[10], 0x02);
  }
  // Register read and KIQ fence: the KIQ only.
  {
    Buffer b;
    const AmdGfx9Packets kiq(rig.gc, RingKind::kKiq, new_firmware());
    CHECK(kiq.read_register(b.w, scratch, 0x3000));
    CHECK_EQ(b[0], hdr(0x40, 4));
    CHECK_EQ(b[1], 0u | 5u << 8 | 1u << 20);
    CHECK_EQ(b[2], scratch);
    CHECK_EQ(b[4], 0x3000);
    CHECK(kiq.kiq_fence(b.w, 0x3010, 0x55, true));
    const uint32_t cpc = gc_word(rig, gcr::kCpcIntStatus);
    // WRITE_DATA of the sequence to memory, then 0x20000000 to CPC_INT_STATUS.
    CHECK_EQ(b[6], hdr(0x37, 3));
    CHECK_EQ((b[7] >> 8) & 0xF, 5);
    CHECK_EQ(b[8], 0x3010);
    CHECK_EQ(b[10], 0x55);
    CHECK_EQ(b[11], hdr(0x37, 3));
    CHECK_EQ((b[12] >> 8) & 0xF, 0);
    CHECK_EQ(b[13], cpc);
    CHECK_EQ(b[15], 0x20000000u);
    const AmdGfx9Packets gfx(rig.gc, RingKind::kGfx, new_firmware());
    Buffer c;
    CHECK(!gfx.read_register(c.w, scratch, 0x3000));
    CHECK(!gfx.kiq_fence(c.w, 0x3010, 1, false));
    CHECK(c.untouched_after(0));
  }
}

void test_vm_flush() {
  Rig rig;
  // MMHUB of Vega 10 uses the semaphore on bare metal (9.6); the GFXHUB does not.
  AmdGfx9Hub mmhub(rig.mmio, Chip::kVega10, bases(Chip::kVega10), HubId::kMm0);
  RingFlush f;
  CHECK(mmhub.ring_flush(5, 3, 0x0000001234567001ull, false, &f) == HubStatus::kOk);
  CHECK(f.semaphore);
  {
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
    CHECK(p.vm_flush(b.w, f));
    CHECK_EQ(b.w.written(), 7 + 5 + 5 + 7 + 5 + 2);
    std::vector<uint8_t> ops;
    CHECK(walk(b, b.w.written(), &ops));
    CHECK(ops == std::vector<uint8_t>({0x3C, 0x37, 0x37, 0x3C, 0x37, 0x42}));
    CHECK_EQ(b[2], f.sem_byte / 4);   // semaphore wait: equal 1, mask 1
    CHECK_EQ(b[4], 1);
    CHECK_EQ(b[5], 1);
    CHECK_EQ(b[9], f.base_lo_byte / 4);
    CHECK_EQ(b[11], f.pde_lo);
    CHECK_EQ(b[14], f.base_hi_byte / 4);
    CHECK_EQ(b[16], f.pde_hi);
    CHECK_EQ(b[18], 3u | 1u << 6 | 1u << 8);
    CHECK_EQ(b[19], f.req_byte / 4);
    CHECK_EQ(b[20], f.ack_byte / 4);
    CHECK_EQ(b[21], f.request);
    CHECK_EQ(b[22], 1u << 3);
    CHECK_EQ(b[26], f.sem_byte / 4);   // semaphore released
    CHECK_EQ(b[28], 0);
    CHECK_EQ(b[29], hdr(0x42, 0));
  }
  {
    // A compute ring with old MEC firmware: no PFP_SYNC_ME, write + wait instead of operation 1, no semaphore on GFXHUB.
    AmdGfx9Hub gfxhub(rig.mmio, Chip::kVega10, bases(Chip::kVega10), HubId::kGfx);
    RingFlush g;
    CHECK(gfxhub.ring_flush(4, 1, 0x1000, false, &g) == HubStatus::kOk);
    CHECK(!g.semaphore);
    Buffer b;
    const AmdGfx9Packets p(rig.gc, RingKind::kCompute, old_firmware());
    CHECK(p.vm_flush(b.w, g));
    std::vector<uint8_t> ops;
    CHECK(walk(b, b.w.written(), &ops));
    CHECK(ops == std::vector<uint8_t>({0x37, 0x37, 0x37, 0x3C}));
  }
  {
    // Refused: the KIQ, a byte offset that is not a register, a writer one word short.
    const AmdGfx9Packets kiq(rig.gc, RingKind::kKiq, new_firmware());
    const AmdGfx9Packets gfx(rig.gc, RingKind::kGfx, new_firmware());
    Buffer a, c, d(30);
    CHECK(!kiq.vm_flush(a.w, f));
    RingFlush odd = f;
    odd.req_byte += 2;
    CHECK(!gfx.vm_flush(c.w, odd));
    CHECK(!gfx.vm_flush(d.w, f));
    CHECK(a.untouched_after(0) && c.untouched_after(0) && d.untouched_after(0));
  }
}

void test_gds_switch() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
  GdsAssignment g;
  g.vmid = 5;
  g.gds_base = 0x1000;
  g.gds_size = 0x2000;
  g.gws_base = 3;
  g.gws_size = 10;
  g.oa_base = 2;
  g.oa_size = 3;
  Buffer b;
  CHECK(p.gds_switch(b.w, g));
  CHECK_EQ(b.w.written(), packets::kGdsSwitchWords);
  const uint32_t regs[] = {gc_word(rig, gcr::kGdsVmid0Base) + 10, gc_word(rig, gcr::kGdsVmid0Size) + 10, gc_word(rig, gcr::kGdsGwsVmid0) + 5,
                           gc_word(rig, gcr::kGdsOaVmid0) + 5};
  const uint32_t values[] = {0x1000, 0x2000, 10u << 16 | 3u, 0x1Cu};
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ(b[5 * i], hdr(0x37, 3));
    CHECK_EQ(b[5 * i + 1], 0);   // engine ME, register, no confirm
    CHECK_EQ(b[5 * i + 2], regs[i]);
    CHECK_EQ(b[5 * i + 4], values[i]);
  }
  // The whole OA and the whole GWS.
  {
    Buffer c;
    GdsAssignment all;
    all.vmid = 15;
    all.gds_size = 64 * 1024;
    all.gws_size = 64;
    all.oa_size = 16;
    CHECK(p.gds_switch(c.w, all));
    CHECK_EQ(c[19], 0xFFFFu);
    CHECK_EQ(c[14], 64u << 16);
  }
  // Limits: VMID 16, GDS past the chip's 64 KiB (Raven: 4 KiB), GWS past 64, OA past 16, the KIQ.
  GdsAssignment bad[6] = {g, g, g, g, g, g};
  bad[0].vmid = 16;
  bad[1].gds_size = 64 * 1024;
  bad[2].gws_base = 60, bad[2].gws_size = 5;
  bad[3].oa_base = 15, bad[3].oa_size = 2;
  bad[4].gds_base = 0xFFFFFFFFu;
  for (const GdsAssignment& a : bad) {
    Buffer c;
    if (&a == &bad[5]) {
      const AmdGfx9Packets kiq(rig.gc, RingKind::kKiq, new_firmware());
      CHECK(!kiq.gds_switch(c.w, a));
    } else {
      CHECK(!p.gds_switch(c.w, a));
    }
    CHECK(c.untouched_after(0));
  }
  Rig raven(Chip::kRaven);
  const AmdGfx9Packets r(raven.gc, RingKind::kGfx, new_firmware());
  Buffer c;
  GdsAssignment small = g;
  small.gds_base = 0;
  small.gds_size = 4 * 1024;
  CHECK(r.gds_switch(c.w, small));
  small.gds_size = 4 * 1024 + 4;
  CHECK(!r.gds_switch(c.w, small));
}

std::vector<uint32_t> saved_de() {
  std::vector<uint32_t> s(de_state::kWords);
  for (uint32_t i = 0; i < s.size(); ++i) s[i] = 0x100 + i;
  return s;
}

void test_ibs_and_metadata() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
  // A constant-engine IB.
  {
    Buffer b;
    GfxIb ib;
    ib.address = 0x0000000800001000ull;
    ib.words = 0x40;
    ib.vmid = 2;
    ib.constant_engine = true;
    ib.preemptible = true;
    CHECK(p.gfx_ib(b.w, ib, nullptr));
    CHECK_EQ(b.w.written(), 4);
    CHECK_EQ(b[0], hdr(0x33, 2));
    CHECK_EQ(b[1], 0x1000);
    CHECK_EQ(b[2], 8);
    CHECK_EQ(b[3], 0x40u | 2u << 24 | 1u << 21);
  }
  // A preemptible draw IB of VMID 4 needs the DE metadata; with it, the 31 DE words come first.
  const CsaParams csa{0x0000000100000000ull, 128 * 1024};
  {
    Buffer b;
    GfxIb ib;
    ib.address = 0x2000;
    ib.words = 16;
    ib.vmid = 4;
    ib.preemptible = true;
    ib.pre_resume = true;
    CHECK(!p.gfx_ib(b.w, ib, nullptr));
    CHECK(b.untouched_after(0));
    Buffer c;
    DeMeta de{csa, {}};
    CHECK(p.gfx_ib(c.w, ib, &de));
    CHECK_EQ(c.w.written(), packets::kDeMetaWords + 4);
    CHECK_EQ(c[0], hdr(0x37, 29));
    CHECK_EQ(c[1], 1u << 30 | 8u << 8 | 1u << 20);   // PFP, DST_SEL 8, WR_CONFIRM
    CHECK_EQ(c[2], static_cast<uint32_t>(csa.address + 4 * 64));
    CHECK_EQ(c[3], 1);
    const uint64_t backup = csa.address + csa.bytes - 64 * 1024;
    for (uint32_t i = 0; i < de_state::kWords; ++i) {
      const uint32_t expected = i == de_state::kGdsBackupAddrlo ? static_cast<uint32_t>(backup)
                                : i == de_state::kGdsBackupAddrhi ? static_cast<uint32_t>(backup >> 32) : 0u;
      CHECK_EQ(c[4 + i], expected);
    }
    CHECK_EQ(c[31], hdr(0x3F, 2));
    CHECK_EQ(c[34], 16u | 4u << 24 | 1u << 21 | 1u << 30);
    // VMID 0 needs none.
    Buffer d;
    ib.vmid = 0;
    CHECK(p.gfx_ib(d.w, ib, nullptr));
    CHECK_EQ(d.w.written(), 4);
  }
  // DE resume: the saved payload with ib_completion_status = PREEMPTED.
  {
    const std::vector<uint32_t> s = saved_de();
    Buffer b;
    DeMeta de{csa, ArrayView<const uint32_t>(s.data(), s.size())};
    CHECK(p.de_meta(b.w, de));
    CHECK_EQ(b[4 + de_state::kIbCompletionStatus], 1);
    CHECK_EQ(b[4 + 5], 0x105);
    CHECK_EQ(b[4 + de_state::kSampleCntl], 0x100 + de_state::kSampleCntl);
    CHECK_EQ(b[4 + de_state::kGdsBackupAddrlo], static_cast<uint32_t>(csa.address + csa.bytes - 64 * 1024));
    // A saved payload of the wrong size, a CSA whose GDS backup is not page aligned, one smaller than the metadata plus the GDS.
    Buffer c;
    DeMeta short_saved{csa, ArrayView<const uint32_t>(s.data(), s.size() - 1)};
    CHECK(!p.de_meta(c.w, short_saved));
    DeMeta odd{{csa.address + 4, csa.bytes}, {}};
    CHECK(!p.de_meta(c.w, odd));
    DeMeta tiny{{csa.address, 64 * 1024}, {}};
    CHECK(!p.de_meta(c.w, tiny));
    CHECK(c.untouched_after(0));
  }
  // CE metadata: zeros, or the saved copy; engine CE.
  {
    Buffer b;
    CHECK(p.ce_meta(b.w, csa, {}));
    CHECK_EQ(b.w.written(), packets::kCeMetaWords);
    CHECK_EQ(b[0], hdr(0x37, 12));
    CHECK_EQ(b[1], 2u << 30 | 8u << 8 | 1u << 20);
    CHECK_EQ(b[2], static_cast<uint32_t>(csa.address));
    for (uint32_t i = 4; i < 14; ++i) CHECK_EQ(b[i], 0);
    const uint32_t saved[10] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
    Buffer c;
    CHECK(p.ce_meta(c.w, csa, ArrayView<const uint32_t>(saved, 10)));
    for (uint32_t i = 0; i < 10; ++i) CHECK_EQ(c[4 + i], saved[i]);
    Buffer d;
    CHECK(!p.ce_meta(d.w, csa, ArrayView<const uint32_t>(saved, 9)));
    CHECK(!p.ce_meta(d.w, CsaParams{csa.address, 4095}, {}));
    CHECK(!p.ce_meta(d.w, CsaParams{0xFFFFFFFFFFFFF000ull, 0x2000}, {}));
    CHECK(d.untouched_after(0));
  }
  // The GDS backup rule.
  CHECK(AmdGfx9Packets::gds_backup_address({0x10000, 0x20000}, 0x10000).value() == 0x20000);
  CHECK(AmdGfx9Packets::gds_backup_address({0x10000, 0x20000}, 0).value() == 0x30000);
  CHECK(!AmdGfx9Packets::gds_backup_address({0x10000, 0x20000}, 0x1F001));
  CHECK(!AmdGfx9Packets::gds_backup_address({0x10000, 0x20000}, 0x800));
  CHECK(!AmdGfx9Packets::gds_backup_address({0xFFFFFFFFFFFF0000ull, 0x20000}, 0x1000));
  // Compute rings and compute-only chips take no graphics IB.
  {
    GfxIb ib;
    ib.address = 0x1000;
    ib.words = 4;
    Buffer b;
    const AmdGfx9Packets compute(rig.gc, RingKind::kCompute, new_firmware());
    CHECK(!compute.gfx_ib(b.w, ib, nullptr));
    Rig arct(Chip::kArcturus);
    const AmdGfx9Packets a(arct.gc, RingKind::kGfx, new_firmware());
    CHECK(!a.gfx_ib(b.w, ib, nullptr));
    CHECK(!a.context_control(b.w, false, false));
    CHECK(b.untouched_after(0));
    ib.words = 1u << 20;
    Buffer c;
    CHECK(!p.gfx_ib(c.w, ib, nullptr));
  }
}

void test_compute_ib() {
  struct Case {
    Chip chip;
    uint32_t wave_id;
  } cases[] = {{Chip::kVega10, 0x7FF}, {Chip::kVega12, 0x27F}, {Chip::kRaven2, 0x77}, {Chip::kArcturus, 0xFFF}};
  for (const Case& c : cases) {
    Rig rig(c.chip);
    const AmdGfx9Packets p(rig.gc, RingKind::kCompute, new_firmware());
    Buffer b;
    CHECK(p.compute_ib(b.w, 0x0000000300004000ull, 0x80, 7, true));
    CHECK_EQ(b.w.written(), packets::kComputeIbWords);
    CHECK_EQ(b[0], hdr(0x68, 1));
    CHECK_EQ(b[1], 0x1348);   // GDS_COMPUTE_MAX_WAVE_ID relative to the config space start
    CHECK_EQ(b[2], c.wave_id);
    CHECK_EQ(b[3], hdr(0x3F, 2));
    CHECK_EQ(b[4], 0x4000);
    CHECK_EQ(b[5], 3);
    CHECK_EQ(b[6], 0x80u | 1u << 23 | 7u << 24);
  }
  Rig ald(Chip::kAldebaran);
  const AmdGfx9Packets a(ald.gc, RingKind::kCompute, new_firmware());
  Buffer b;
  CHECK(!a.compute_ib(b.w, 0x1000, 4, 1, true));   // no GDS
  CHECK(b.untouched_after(0));
  Buffer e;
  CHECK(a.compute_ib(e.w, 0x1000, 4, 1, false));
  CHECK_EQ(e.w.written(), 4);
  Rig rig;
  const AmdGfx9Packets gfx(rig.gc, RingKind::kGfx, new_firmware());
  Buffer c, d(6);
  CHECK(!gfx.compute_ib(c.w, 0x1000, 4, 1, false));
  const AmdGfx9Packets compute(rig.gc, RingKind::kCompute, new_firmware());
  CHECK(!compute.compute_ib(c.w, 0x1002, 4, 1, false));
  CHECK(!compute.compute_ib(d.w, 0x1000, 4, 1, true));
  CHECK(c.untouched_after(0) && d.untouched_after(0));
}

void test_context_control_and_cleaner() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
  Buffer b;
  CHECK(p.context_control(b.w, false, false));
  CHECK(p.context_control(b.w, true, false));
  CHECK(p.context_control(b.w, true, true));
  CHECK_EQ(b[0], hdr(0x28, 1));
  CHECK_EQ(b[1], 0x80000000u);
  CHECK_EQ(b[2], 0);
  CHECK_EQ(b[4], 0x80000000u | 0x8001u | 0x01000000u | 0x10002u);
  CHECK_EQ(b[7], 0x80000000u | 0x8001u | 0x01000000u | 0x10002u | 0x10000000u);

  // 10.10: RUN_CLEANER_SHADER_9_0 with ME >= 167, PFP >= 196, MEC >= 474; RUN_CLEANER_SHADER on GC 9.4.2 with MEC >= 88; never on 9.4.1.
  CpVersions gate;
  gate.me = 167, gate.pfp = 196, gate.mec = 474;
  {
    const AmdGfx9Packets q(rig.gc, RingKind::kGfx, gate);
    Buffer c;
    CHECK(q.cleaner_shader(c.w, true));
    CHECK_EQ(c[0], hdr(0xD7, 0));
    CHECK_EQ(c[1], 0);
    Buffer d;
    CHECK(!q.cleaner_shader(d.w, false));   // no shader installed
    CpVersions low = gate;
    low.pfp = 195;
    const AmdGfx9Packets r(rig.gc, RingKind::kGfx, low);
    CHECK(!r.cleaner_shader(d.w, true));
    const AmdGfx9Packets kiq(rig.gc, RingKind::kKiq, gate);
    CHECK(!kiq.cleaner_shader(d.w, true));
    CHECK(d.untouched_after(0));
  }
  {
    Rig ald(Chip::kAldebaran);
    CpVersions v;
    v.mec = 88;
    const AmdGfx9Packets q(ald.gc, RingKind::kCompute, v);
    Buffer c;
    CHECK(q.cleaner_shader(c.w, true));
    CHECK_EQ(c[0], hdr(0xD2, 0));
    v.mec = 87;
    const AmdGfx9Packets r(ald.gc, RingKind::kCompute, v);
    CHECK(!r.cleaner_shader(c.w, true));
  }
  {
    Rig arct(Chip::kArcturus);
    const AmdGfx9Packets q(arct.gc, RingKind::kCompute, new_firmware());
    Buffer c;
    CHECK(!q.cleaner_shader(c.w, true));
  }
}

void test_vmid_reset_tail() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
  Buffer b;
  CHECK(p.gfx_vmid_reset_tail(b.w, 0x0000000500002000ull, 10, 11));
  CHECK_EQ(b.w.written(), packets::kGfxVmidResetTailWords);
  std::vector<uint8_t> ops;
  CHECK(walk(b, b.w.written(), &ops));
  CHECK(ops == std::vector<uint8_t>({0x49, 0x3C, 0x37, 0x46, 0x49, 0x3C}));
  CHECK_EQ(b[5], 10);                       // first fence
  CHECK_EQ(b[9], 3u | 1u << 4);             // wait on it, engine ME
  CHECK_EQ(b[12], 10);
  CHECK_EQ(b[17], gc_word(rig, gcr::kCpVmidReset));
  CHECK_EQ(b[19], 0);
  CHECK_EQ(b[21], 62u);                     // ENABLE_LEGACY_PIPELINE
  CHECK_EQ(b[27], 11);                      // second fence
  CHECK_EQ(b[31], 3u | 1u << 4 | 1u << 8);  // engine PFP
  CHECK_EQ(b[34], 11);
  const AmdGfx9Packets compute(rig.gc, RingKind::kCompute, new_firmware());
  Buffer c, d(36);
  CHECK(!compute.gfx_vmid_reset_tail(c.w, 0x2000, 1, 2));
  CHECK(!p.gfx_vmid_reset_tail(d.w, 0x2000, 1, 2));
  CHECK(c.untouched_after(0) && d.untouched_after(0));
}

void test_nops_and_alignment() {
  for (uint32_t n : {0u, 1u, 2u, 3u, 5u, 0x3FFFu, 0x4000u, 0x4001u, 0x4002u, 0x4005u}) {
    Buffer b(0x4100);
    CHECK(AmdGfx9Packets::insert_nops(b.w, n));
    CHECK_EQ(b.w.written(), n);
    CHECK(walk(b, n, nullptr));
    CHECK(b.untouched_after(n));
    if (n >= 2) {
      const uint32_t count = n - 2 < 0x3FFE ? n - 2 : 0x3FFE;
      CHECK_EQ(b[0], hdr(0x10, count));
      for (uint32_t i = 1; i < n; ++i) {
        if (b[i] != 0xFFFF1000u) {
          CHECK_EQ(b[i], 0xFFFF1000u);
          break;
        }
      }
    } else if (n == 1) {
      CHECK_EQ(b[0], 0xFFFF1000u);
    }
  }
  {
    Buffer b(4);
    CHECK(!AmdGfx9Packets::insert_nops(b.w, 5));
    CHECK(b.untouched_after(0));
  }
  // Ring alignment from every start inside one granule of a 1024-word ring.
  std::vector<uint32_t> ring(1024, 0);
  for (uint32_t start : {0u, 1u, 3u, 255u, 256u, 700u, 1023u}) {
    core::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), start, 512, core::CpGeneration::kGfx9);
    CHECK(AmdGfx9Packets::align_ring(w));
    CHECK_EQ(w.position() % 256, 0);
    CHECK_EQ(w.written(), (256 - start % 256) % 256);
  }
}

// The 10.7 frame of a graphics job with every entry at its largest (semaphore, the write-then-wait fallback, DE and CE metadata,
// 16 IBs) fits the 242 + 4 per IB budget.
void test_frame_budget() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, old_firmware());
  CpVersions gate;
  gate.me = 167, gate.pfp = 196, gate.mec = 474;
  const AmdGfx9Packets cleaner(rig.gc, RingKind::kGfx, gate);
  AmdGfx9Hub mmhub(rig.mmio, Chip::kVega10, bases(Chip::kVega10), HubId::kMm0);
  RingFlush f;
  CHECK(mmhub.ring_flush(5, 3, 0x1000, false, &f) == HubStatus::kOk);
  Buffer b(2048);
  const CsaParams csa{0x100000000ull, 128 * 1024};
  const Optional<uint32_t> cond = b.w.cond_exec(0x3000);
  CHECK(cond.has_value());
  CHECK(p.pipeline_sync(b.w, 0x3008, 1));
  CHECK(p.vm_flush(b.w, f));
  FenceRequest fence;
  fence.address = 0x3010;
  CHECK(p.fence(b.w, fence));
  GdsAssignment gds;
  gds.vmid = 3;
  CHECK(p.gds_switch(b.w, gds));
  b.w.switch_buffer();
  b.w.switch_buffer();
  CHECK(b.w.cond_exec(0x3000).has_value());
  CHECK(AmdGfx9Packets::insert_nops(b.w, 7 + 4));   // HDP flush (10.4) and VGT flush are other owners' packets: their reserve
  CHECK(p.ce_meta(b.w, csa, {}));
  CHECK(p.de_meta(b.w, DeMeta{csa, {}}));
  CHECK(p.context_control(b.w, true, true));
  CHECK(AmdGfx9Packets::insert_nops(b.w, 5));       // HDP invalidate reserve
  CHECK(p.fence(b.w, fence));
  CHECK(p.fence(b.w, fence));
  b.w.switch_buffer();
  CHECK(p.memory_sync(b.w));
  CHECK(cleaner.cleaner_shader(b.w, true));
  const uint32_t frame = b.w.written();
  for (uint32_t i = 0; i < packets::kGfxMaxIbs; ++i) {
    GfxIb ib;
    ib.address = 0x10000 + 0x100 * i;
    ib.words = 8;
    CHECK(p.gfx_ib(b.w, ib, nullptr));
  }
  CHECK(b.w.ok());
  CHECK(frame <= packets::kGfxFrameWords);
  CHECK_EQ(b.w.written() - frame, packets::kGfxMaxIbs * packets::kGfxIbWords);
  CHECK(walk(b, b.w.written(), nullptr));
}

// The graphics ring, the KIQ ring and the KIQ model.
struct PreemptRig {
  static constexpr uint64_t kWritebackGpu = 0x100000;
  static constexpr uint64_t kKiqGpu = 0x200000, kGfxGpu = 0x300000;
  explicit PreemptRig(Rig& rig)
      : doorbells(doorbell_indices(Chip::kVega10)),
        model(rig.gpu.bar, doorbell_dword(doorbells.kiq)),
        writeback_words(core::AmdCoreWriteback::kWords, 0),
        kiq_words(1024, 0),
        gfx_words(1024, 0),
        writeback(ArrayView<uint32_t>(writeback_words.data(), writeback_words.size()), kWritebackGpu),
        kiq_ring(config(core::RingType::kKiq, doorbell_dword(doorbells.kiq)), ArrayView<uint32_t>(kiq_words.data(), kiq_words.size()),
                 kKiqGpu, writeback, rig.mmio, &model.doorbells),
        gfx_ring(config(core::RingType::kGfx, doorbell_dword(doorbells.gfx_ring0)),
                 ArrayView<uint32_t>(gfx_words.data(), gfx_words.size()), kGfxGpu, writeback, rig.mmio, &model.doorbells) {
    model.doorbells.define(uint64_t{doorbell_dword(doorbells.gfx_ring0)} * 4).width(8);
    ok = kiq_ring.init() == core::RingError::kNone && gfx_ring.init() == core::RingError::kNone;
    kiq_ring.set_ready(true);
    gfx_ring.set_ready(true);
    model.attach(kiq_words.data(), static_cast<uint32_t>(kiq_words.size()), writeback_words.data(),
                 static_cast<uint32_t>(writeback_words.size()), kWritebackGpu, kiq_ring.rptr_slot());
    fences.emplace(writeback, kiq_ring.fence_slot(), core::ring_defaults(core::RingType::kKiq).hw_submissions, rig.time);
    kiq.emplace(kiq_ring, *fences, core::CpGeneration::kGfx9, rig.time);
  }
  static core::RingConfig config(core::RingType type, uint32_t doorbell) {
    core::RingConfig c;
    c.type = type;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = doorbell;
    c.doorbell_64 = true;
    return c;
  }
  // The CP's side of PREEMPT_QUEUES_NO_UNMAP: it writes the fence value of the packet to its address (the trailing fence).
  void complete_preemption() {
    model.queue_hook = [this](const std::vector<uint32_t>& p) {
      if (((p[0] >> 8) & 0xFF) != FakeAmdGfx9Kiq::kUnmapQueues || (p[1] & 3) != 3) return;
      const uint64_t address = (uint64_t{p[4]} << 32) | p[3];
      if (address >= kWritebackGpu && (address - kWritebackGpu) / 4 < writeback_words.size()) {
        __atomic_store_n(&writeback_words[(address - kWritebackGpu) / 4], p[5], __ATOMIC_RELEASE);
      }
    };
  }
  DoorbellIndices doorbells;
  FakeAmdGfx9Kiq model;
  std::vector<uint32_t> writeback_words, kiq_words, gfx_words;
  core::AmdCoreWriteback writeback;
  core::AmdCoreRing kiq_ring, gfx_ring;
  Optional<core::AmdCoreFences> fences;
  Optional<core::AmdCoreKiq> kiq;
  bool ok = false;
};

void test_preemption() {
  {
    Rig rig;
    PreemptRig k(rig);
    CHECK(k.ok);
    k.complete_preemption();
    rig.gpu.bar.poke(gc_byte(gcr::kCpVmidPreempt), 0x0010);
    CHECK_EQ(k.writeback.read(k.gfx_ring.cond_exec_slot()), 1);
    const uint32_t before = k.gfx_ring.position();
    CHECK(preempt_gfx_ring(rig.gc, *k.kiq, k.gfx_ring, 0x1234) == PreemptStatus::kOk);
    // The trailing fence on the graphics ring: EXECUTE and the interrupt, to the trailing slot.
    CHECK_EQ(k.gfx_words[before], hdr(0x49, 6));
    CHECK((k.gfx_words[before + 1] & (1u << 28)) != 0);
    CHECK_EQ(k.gfx_words[before + 2], 1u << 29 | 2u << 24);
    CHECK_EQ(k.gfx_words[before + 3], static_cast<uint32_t>(k.gfx_ring.slot_address(k.gfx_ring.trail_slot())));
    CHECK_EQ(k.gfx_words[before + 5], 0x1234);
    CHECK_EQ(k.gfx_ring.position() % 256, 0);   // committed with the ring's padding
    // UNMAP_QUEUES: PREEMPT_QUEUES_NO_UNMAP (3), engine 4, one queue, the graphics doorbell, the trailing fence.
    const auto packets = k.model.packets();
    CHECK_EQ(packets.size(), 1);
    if (packets.size() == 1) {
      const std::vector<uint32_t>& u = packets[0];
      CHECK_EQ((u[0] >> 8) & 0xFF, 0xA3);
      CHECK_EQ(u[1] & 3, 3);
      CHECK_EQ((u[1] >> 26) & 7, 4);
      CHECK_EQ((u[1] >> 29) & 7, 1);
      CHECK_EQ(u[2], doorbell_dword(k.doorbells.gfx_ring0) << 2);
      CHECK_EQ(u[3], static_cast<uint32_t>(k.gfx_ring.slot_address(k.gfx_ring.trail_slot())));
      CHECK_EQ(u[5], 0x1234);
    }
    CHECK_EQ(k.writeback.read(k.gfx_ring.trail_slot()), 0x1234);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpVmidPreempt)), 0);
    CHECK_EQ(k.writeback.read(k.gfx_ring.cond_exec_slot()), 1);
    CHECK_EQ(k.model.violations(), 0);
  }
  {
    // The CP never writes the trailing fence: a time-out, and step 4 still runs.
    Rig rig;
    PreemptRig k(rig);
    rig.gpu.bar.poke(gc_byte(gcr::kCpVmidPreempt), 0x0010);
    const uint64_t start = rig.time.now_us();
    CHECK(preempt_gfx_ring(rig.gc, *k.kiq, k.gfx_ring, 7, 500) == PreemptStatus::kTimeout);
    CHECK(rig.time.now_us() - start >= 500);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpVmidPreempt)), 0);
    CHECK_EQ(k.writeback.read(k.gfx_ring.cond_exec_slot()), 1);
  }
  {
    // A hung KIQ.
    Rig rig;
    PreemptRig k(rig);
    k.model.set_hung(true);
    rig.gpu.bar.poke(gc_byte(gcr::kCpVmidPreempt), 0x0010);
    CHECK(preempt_gfx_ring(rig.gc, *k.kiq, k.gfx_ring, 7) == PreemptStatus::kKiqFailed);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpVmidPreempt)), 0);
    CHECK_EQ(k.writeback.read(k.gfx_ring.cond_exec_slot()), 1);
  }
  {
    // Refused before anything is written: a ring that is not ready, a compute-only chip, a full ring.
    Rig rig;
    PreemptRig k(rig);
    k.gfx_ring.set_ready(false);
    CHECK(preempt_gfx_ring(rig.gc, *k.kiq, k.gfx_ring, 7) == PreemptStatus::kBadArgument);
    CHECK(preempt_gfx_ring(rig.gc, *k.kiq, k.kiq_ring, 7) == PreemptStatus::kBadArgument);
    k.gfx_ring.set_ready(true);
    Rig arct(Chip::kArcturus);
    CHECK(preempt_gfx_ring(arct.gc, *k.kiq, k.gfx_ring, 7) == PreemptStatus::kBadArgument);
    uint32_t start = 0;
    // Fill the ring: the engine never reads (its read pointer stays 0).
    while (k.gfx_ring.begin(256 - 8, &start) == core::RingError::kNone) k.gfx_ring.commit(256 - 8);
    CHECK(preempt_gfx_ring(rig.gc, *k.kiq, k.gfx_ring, 7) == PreemptStatus::kNoRoom);
    CHECK_EQ(k.writeback.read(k.gfx_ring.cond_exec_slot()), 1);
    CHECK_EQ(k.model.packets().size(), 0);
  }
}

// Several threads emit whole frames into their own buffers from one shared emitter (it has no state): all identical.
void test_threads() {
  Rig rig;
  const AmdGfx9Packets p(rig.gc, RingKind::kGfx, new_firmware());
  auto frame = [&](std::vector<uint32_t>* out) {
    Buffer b(256);
    FenceRequest f;
    f.address = 0x3000;
    f.sequence = 3;
    GdsAssignment g;
    g.vmid = 1, g.gds_size = 0x1000, g.oa_size = 4;
    const bool ok = p.pipeline_sync(b.w, 0x3000, 2) && p.gds_switch(b.w, g) && p.context_control(b.w, true, false) && p.memory_sync(b.w) &&
                    p.fence(b.w, f);
    if (!ok) out->clear();
    else out->assign(b.data.begin(), b.data.begin() + b.w.written());
  };
  std::vector<uint32_t> reference;
  frame(&reference);
  CHECK(!reference.empty());
  std::vector<std::vector<uint32_t>> results(8);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < results.size(); ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        std::vector<uint32_t> out;
        frame(&out);
        if (out != reference) {
          results[t] = out;
          return;
        }
      }
      results[t] = reference;
    });
  }
  for (std::thread& thread : threads) thread.join();
  for (const std::vector<uint32_t>& r : results) CHECK(r == reference);
}

}  // namespace

int main() {
  test_fence();
  test_memory_and_pipeline_sync();
  test_register_packets();
  test_vm_flush();
  test_gds_switch();
  test_ibs_and_metadata();
  test_compute_ib();
  test_context_control_and_cleaner();
  test_vmid_reset_tail();
  test_nops_and_alignment();
  test_frame_budget();
  test_preemption();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9PacketsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9PacketsTest: all passed\n");
  return 0;
}
