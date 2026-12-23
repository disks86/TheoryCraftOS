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

// Fences, swizzle detection, PAT programming, MCR steering and PPGTT TLB invalidation of the Intel memory-and-submission unit
// (MemoryAndSubmission.md 6.7, 9.4, 9.5, 9.6), against register models written from the document.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

using namespace hardware::intel_mem;
using drivertest::IntelMemRig;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t KiB = 1024, MiB = 1024 * KiB;

// ---------------------------------------------------------------- fences (9.4)

void test_fence_encoding() {
  const IntelMemDevice i830 = make_device(Platform::I830), i945 = make_device(Platform::I945G), i915 = make_device(Platform::I915G);
  const IntelMemDevice g965 = make_device(Platform::I965G), snb = make_device(Platform::SandyBridge), ivb = make_device(Platform::IvyBridge);
  CHECK(fence_register(i830, 0) == 0x2000 && fence_register(i830, 7) == 0x201c);
  CHECK(fence_register(i945, 8) == 0x3000 && fence_register(i945, 15) == 0x301c);
  CHECK(fence_register(g965, 3) == 0x3018);
  CHECK(fence_register(snb, 3) == 0x100018);
  CHECK(tile_width(i830, Tiling::X) == 128 && tile_width(i945, Tiling::X) == 512 && tile_width(snb, Tiling::Y) == 128);
  CHECK(tile_width(i915, Tiling::Y) == 512 && tile_width(snb, Tiling::None) == 0);
  CHECK(max_pitch(snb) == 0x400 && max_pitch(ivb) == 0x800);
  uint64_t fenced = 0, align = 0;
  // Gen 3: power-of-two size from 1 MiB, aligned to its size.
  CHECK(fence_layout(i945, 1500 * KiB, 2048, Tiling::X, &fenced, &align) == MemStatus::Ok && fenced == 2 * MiB && align == 2 * MiB);
  CHECK(fence_layout(i830, 100 * KiB, 1024, Tiling::X, &fenced, &align) == MemStatus::Ok && fenced == 512 * KiB);
  CHECK(fence_layout(i945, MiB, 3 * 512, Tiling::X, &fenced, &align) == MemStatus::BadArgument);   // not a power of two
  CHECK(fence_layout(i945, MiB, 16384, Tiling::X, &fenced, &align) == MemStatus::BadArgument);
  CHECK(fence_layout(i945, MiB, 100, Tiling::X, &fenced, &align) == MemStatus::BadArgument);
  CHECK(fence_layout(i945, MiB, 512, Tiling::None, &fenced, &align) == MemStatus::BadArgument);
  // Gen 4+: whole tile rows, 4 KiB aligned.
  CHECK(fence_layout(snb, 100 * KiB, 4096, Tiling::X, &fenced, &align) == MemStatus::Ok && fenced == 128 * KiB && align == 4096);
  CHECK(fence_layout(snb, 100 * KiB, 4096, Tiling::Y, &fenced, &align) == MemStatus::Ok && fenced == 128 * KiB);
  CHECK(fence_layout(snb, 100 * KiB, 0x401 * 128, Tiling::X, &fenced, &align) == MemStatus::BadArgument);
  CHECK(fence_layout(ivb, 100 * KiB, 0x401 * 128, Tiling::Y, &fenced, &align) == MemStatus::Ok);
  CHECK(fence_layout(snb, ~uint64_t{0} - 10, 4096, Tiling::X, &fenced, &align) == MemStatus::BadArgument);
  // Gen 3 values.
  FenceRegion r;
  r.start = 0x02000000;
  r.size = 2 * MiB;
  r.stride = 2048;
  r.tiling = Tiling::Y;
  uint64_t value = 0;
  CHECK(fence_encode(i945, r, &value) == MemStatus::Ok);
  CHECK(value == (0x02000000u | (1u << 12) | (1u << 8) | (4u << 4) | 1u));   // Y tiles are 128 bytes wide on 945
  r.tiling = Tiling::X;
  CHECK(fence_encode(i945, r, &value) == MemStatus::Ok && value == (0x02000000u | (1u << 8) | (2u << 4) | 1u));
  r.start = 0x02100000;   // not aligned to the size
  CHECK(fence_encode(i945, r, &value) == MemStatus::BadArgument);
  r.start = 0x10000000;   // above the gen 3 start mask
  CHECK(fence_encode(i945, r, &value) == MemStatus::BadArgument);
  // Gen 2: 512 KiB units, start mask 0x07F80000, pitch / 128.
  FenceRegion g2{0x00080000, 512 * KiB, 1024, Tiling::X};
  CHECK(fence_encode(i830, g2, &value) == MemStatus::Ok && value == (0x00080000u | (0u << 8) | (3u << 4) | 1u));
  // Gen 4/5: pitch in 11:2, last page in 63:44... gen 6+: pitch in 43:32.
  FenceRegion g4{0x100000, 128 * KiB, 4096, Tiling::Y};
  CHECK(fence_encode(g965, g4, &value) == MemStatus::Ok);
  const uint64_t last = 0x100000 + 128 * KiB - 4096;
  CHECK(value == (((last >> 12) << 44) | 0x100000 | (1u << 1) | 1u | (uint64_t{4096 / 128 - 1} << 2)));
  CHECK(fence_encode(snb, g4, &value) == MemStatus::Ok);
  CHECK(value == (((last >> 12) << 44) | 0x100000 | (1u << 1) | 1u | (uint64_t{4096 / 128 - 1} << 32)));
  g4.size = 100 * KiB;   // not whole rows
  CHECK(fence_encode(snb, g4, &value) == MemStatus::BadArgument);
  g4.size = 128 * KiB;
  g4.start = 0xffffe000;   // past 4 GiB
  CHECK(fence_encode(snb, g4, &value) == MemStatus::BadArgument);
}

struct Revoked final : IntelMemFences::IRevoke {
  void fence_revoked(IntelMemFences::Owner owner, uint32_t index) override {
    last_owner = owner;
    last_index = index;
    ++count;
  }
  IntelMemFences::Owner last_owner = 0;
  uint32_t last_index = 0, count = 0;
};

void test_fence_manager() {
  IntelMemRig rig(Platform::SandyBridge);
  IntelMemFences fences(rig.uncore);
  CHECK(fences.count() == 16);
  FenceRegion r{0x100000, 128 * KiB, 4096, Tiling::X};
  uint64_t value = 0;
  CHECK(fence_encode(rig.device, r, &value) == MemStatus::Ok);
  Revoked revoke;
  uint32_t index = 99;
  CHECK(fences.pin(0, r, &revoke, &index) == MemStatus::BadArgument);
  CHECK(fences.pin(1, r, &revoke, &index) == MemStatus::Ok && index == 0);
  // 9.4 write order: low 0, posting read, high, low, posting read.
  CHECK(rig.gt.regs.wrote_exactly({{0x100000, 0}, {0x100004, static_cast<uint32_t>(value >> 32)}, {0x100000, static_cast<uint32_t>(value)}}));
  CHECK(rig.gt.regs.read_count(0x100000) == 2);
  // Pinning again does not rewrite.
  rig.gt.regs.clear_log();
  CHECK(fences.pin(1, r, &revoke, &index) == MemStatus::Ok && index == 0);
  CHECK(rig.gt.regs.write_count() == 0);
  IntelMemFences::Owner owner = 0;
  FenceRegion got;
  uint32_t pins = 0;
  CHECK(fences.assigned(0, &owner, &got, &pins) && owner == 1 && pins == 2 && got.start == 0x100000);
  CHECK(fences.release(1) == MemStatus::Busy);
  fences.unpin(1);
  fences.unpin(1);
  // Fill every slot; then a new owner steals the least recently used unpinned one, which is told.
  for (uint64_t o = 2; o <= 16; ++o) {
    FenceRegion other{0x100000 + o * 0x100000, 128 * KiB, 4096, Tiling::X};
    CHECK(fences.pin(o, other, &revoke, &index) == MemStatus::Ok && index == o - 1);
  }
  FenceRegion extra{0x4000000, 128 * KiB, 4096, Tiling::X};
  CHECK(fences.pin(17, extra, &revoke, &index) == MemStatus::Ok && index == 0);
  CHECK(revoke.count == 1 && revoke.last_owner == 1 && revoke.last_index == 0);
  // All pinned: Busy.
  CHECK(fences.pin(18, extra, nullptr, &index) == MemStatus::Busy);
  // Release clears the register: low dword first.
  fences.unpin(17);
  rig.gt.regs.clear_log();
  CHECK(fences.release(17) == MemStatus::Ok);
  CHECK(rig.gt.regs.wrote_exactly({{0x100000, 0}, {0x100004, 0}}));
  CHECK(!fences.assigned(0, &owner, &got, &pins));
  // Resume: every register written again.
  rig.gt.regs.clear_log();
  CHECK(fences.restore() == MemStatus::Ok);
  CHECK(rig.gt.regs.writes_to(0x100008).size() == 2 && rig.gt.regs.writes_to(0x100000).size() == 1);
  // A bad region is refused before anything is written.
  rig.gt.regs.clear_log();
  FenceRegion bad{0x100000, 100 * KiB, 4096, Tiling::X};
  CHECK(fences.pin(40, bad, nullptr, &index) == MemStatus::BadArgument);
  CHECK(rig.gt.regs.write_count() == 0);
  // Gen 3: one 32-bit write and a posting read; registers 8 to 15 at 0x3000.
  IntelMemRig g3(Platform::I945G);
  IntelMemFences f3(g3.uncore);
  CHECK(f3.count() == 16);
  FenceRegion r3{0x02000000, 2 * MiB, 2048, Tiling::X};
  CHECK(f3.pin(5, r3, nullptr, &index) == MemStatus::Ok);
  CHECK(g3.gt.regs.wrote_exactly({{0x2000, 0x02000000u | (1u << 8) | (2u << 4) | 1u}}));
  // Gen 8+ parts without an aperture have no fences.
  IntelMemRig dg2(Platform::Dg2);
  IntelMemFences none(dg2.uncore);
  CHECK(none.count() == 0 && none.pin(1, r, nullptr, &index) == MemStatus::Unsupported);
}

void test_fence_threads() {
  IntelMemRig rig(Platform::Skylake);
  IntelMemFences fences(rig.uncore);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        const IntelMemFences::Owner owner = 1 + t * 1000 + (i % 20);
        FenceRegion r{0x100000 * (1 + (owner % 64)), 128 * KiB, 4096, Tiling::X};
        uint32_t index = 0;
        const MemStatus st = fences.pin(owner, r, nullptr, &index);
        CHECK(st == MemStatus::Ok || st == MemStatus::Busy);
        if (st == MemStatus::Ok) {
          IntelMemFences::Owner o = 0;
          FenceRegion got;
          uint32_t pins = 0;
          CHECK(index < 32);
          fences.unpin(owner);
          (void)fences.assigned(index, &o, &got, &pins);
        }
      }
    });
  }
  for (std::thread& th : threads) th.join();
  // Every slot ends unpinned and owned at most once.
  std::vector<IntelMemFences::Owner> owners;
  for (uint32_t i = 0; i < fences.count(); ++i) {
    IntelMemFences::Owner o = 0;
    FenceRegion got;
    uint32_t pins = 0;
    if (fences.assigned(i, &o, &got, &pins)) {
      CHECK(pins == 0);
      for (IntelMemFences::Owner seen : owners) CHECK(seen != o);
      owners.push_back(o);
    }
  }
}

void test_swizzle() {
  SwizzleModes m;
  // Sandy Bridge: keep the firmware's choice from DISP_ARB_CTL bit 13.
  {
    IntelMemRig rig(Platform::SandyBridge);
    rig.gt.regs.poke(0x45000, 1u << 13);
    CHECK(detect_swizzle(rig.uncore, true, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10 && m.y == Swizzle::Bit9);
    CHECK(rig.gt.regs.write_count() == 0);
    // Choose from MAD_DIMM: equal channel sizes swizzle; the bit is set to match.
    rig.gt.regs.poke(0x45000, 0x12);
    rig.gt.regs.poke(0x145004, 0xabcd1234);
    rig.gt.regs.poke(0x145008, 0x00001234);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10);
    CHECK(rig.gt.regs.writes_to(0x45000) == std::vector<uint64_t>{0x12u | (1u << 13)});
    rig.gt.regs.poke(0x145008, 0x00001235);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::None && m.y == Swizzle::None);
    CHECK(rig.gt.regs.peek(0x45000) == 0x12);
    rig.gt.regs.set_dead(true);
    CHECK(detect_swizzle(rig.uncore, true, &m) == MemStatus::Dead);
  }
  {
    IntelMemRig rig(Platform::Ironlake);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10 && m.y == Swizzle::Bit9);
  }
  // Desktop G4x: DRB3 of both channels.
  {
    IntelMemRig rig(Platform::G4x);
    rig.gt.regs.poke(0x10204, 0x00400000);
    rig.gt.regs.poke(0x10604, 0x00400000);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10);
    rig.gt.regs.poke(0x10604, 0x00200000);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Unknown);
  }
  // Mobile 965 / 945: DCC.
  {
    IntelMemRig rig(Platform::I945GM);
    rig.gt.regs.poke(0x10200, 1);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::None);
    rig.gt.regs.poke(0x10200, 2 | (1u << 10));
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10);
    rig.gt.regs.poke(0x10200, 2);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10_11 && m.y == Swizzle::Bit9_11);
    rig.gt.regs.poke(0x10200, 2 | (1u << 9));
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10_17 && m.y == Swizzle::Bit9_17);
    rig.gt.regs.poke(0x10200, 3);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Unknown);
    rig.gt.regs.poke(0x10200, 0xffffffffu);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Unknown);
  }
  // Gen 4 mobile: DCC2 bit 20 clear means unknown.
  {
    IntelMemRig rig(Platform::I965GM);
    rig.gt.regs.poke(0x10200, 2 | (1u << 10));
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Unknown);
    rig.gt.regs.poke(0x10204, 1u << 20);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::Bit9_10);
  }
  for (const Platform p : {Platform::I830, Platform::Valleyview, Platform::Broadwell, Platform::TigerLake}) {
    IntelMemRig rig(p);
    CHECK(detect_swizzle(rig.uncore, false, &m) == MemStatus::Ok && m.x == Swizzle::None && rig.gt.regs.read_count(0x10200) == 0);
  }
}

// ---------------------------------------------------------------- PAT (9.5)

void test_pat_tables() {
  PatWrite w[IntelMemPat::kMaxWrites];
  uint32_t n = 0;
  CHECK(!IntelMemPat::table(make_device(Platform::Haswell), false, w, &n) && n == 0);
  // Broadwell: WB/LLC, WC, WT, UC, WB ages 0..3, in two dwords.
  CHECK(IntelMemPat::table(make_device(Platform::Broadwell), false, w, &n) && n == 2);
  CHECK(w[0].offset == 0x40e0 && w[1].offset == 0x40e4);
  CHECK((w[0].value & 0xff) == gen8_pat(PatMemType::WriteBack, 1, 0));
  CHECK(((w[0].value >> 24) & 0xff) == 0);                                  // entry 3: uncached
  CHECK(((w[1].value >> 24) & 0xff) == gen8_pat(PatMemType::WriteBack, 2, 3));   // LLC/eLLC is target 2
  // Skylake: entry 2 WB with the eLLC override.
  CHECK(IntelMemPat::table(make_device(Platform::Skylake), false, w, &n) && n == 2);
  CHECK(((w[0].value >> 16) & 0xff) == gen8_pat(PatMemType::WriteBack, 0, 0));   // target 0: eLLC override
  // Cherryview: the snoop bit only.
  CHECK(IntelMemPat::table(make_device(Platform::Cherryview), false, w, &n));
  CHECK(w[0].value == 0x40 && w[1].value == 0x40404040u);
  // Ice Lake: eight registers with the Skylake values.
  CHECK(IntelMemPat::table(make_device(Platform::IceLake), false, w, &n) && n == 8 && w[7].offset == 0x40fc);
  // Tiger Lake, DG2: 3,1,2,0,3,3,3,3 at 0x4800.
  CHECK(IntelMemPat::table(make_device(Platform::TigerLake), false, w, &n) && n == 8);
  const uint32_t gen12[8] = {3, 1, 2, 0, 3, 3, 3, 3};
  for (uint32_t i = 0; i < 8; ++i) CHECK(w[i].offset == 0x4800 + 4 * i && w[i].value == gen12[i]);
  CHECK(!IntelMemPat::table(make_device(Platform::XeHpSdv), false, w, &n));
  // Meteor Lake: five entries.
  CHECK(IntelMemPat::table(make_device(Platform::MeteorLake), true, w, &n) && n == 5);
  CHECK(w[2].value == 0xc && w[4].value == 0x3);
  // Lunar Lake: 0..15 and 20..31 (16 and 17..19 are Xe3/Xe3p), ATS but no PTA (integrated); not on the media GT.
  CHECK(IntelMemPat::table(make_device(Platform::LunarLake), false, w, &n) && n == 28 + 1);
  CHECK(w[8].offset == 0x4848 && w[n - 1].offset == 0x47fc);
  CHECK(w[0].value == xe2_pat(0, 0, 0, 0, 3, 0));
  CHECK(w[15].value == xe2_pat(1, 1, 0, 1, 1, 0));
  CHECK(IntelMemPat::table(make_device(Platform::LunarLake), true, w, &n) && n == 28);
  // Battlemage (20.01): only the first 28 entries, plus ATS and PTA.
  CHECK(IntelMemPat::table(make_device(Platform::Battlemage), false, w, &n) && n == 16 + 8 + 2);
  CHECK(w[n - 1].offset == 0x4820 && w[n - 2].offset == 0x47fc);
  // Panther Lake: index 16 too; Xe3p: 18 and 19.
  CHECK(IntelMemPat::table(make_device(Platform::PantherLake), false, w, &n) && n == 29 + 1);
  CHECK(IntelMemPat::table(make_device(Platform::Xe3pAndLater), false, w, &n) && n == 31 + 1);
  // Indices drivers use.
  CHECK(IntelMemPat::index_for(make_device(Platform::Skylake), CacheLevel::Cached) == 4);
  CHECK(IntelMemPat::index_for(make_device(Platform::TigerLake), CacheLevel::Uncached) == 3);
  CHECK(IntelMemPat::index_for(make_device(Platform::MeteorLake), CacheLevel::Uncached) == 2);
  CHECK(IntelMemPat::index_for(make_device(Platform::LunarLake), CacheLevel::DisplayWriteThrough) == 15);
  CHECK(IntelMemPat::directory_index(make_device(Platform::PonteVecchio)) == 3);
}

void test_pat_program() {
  {
    IntelMemRig rig(Platform::TigerLake);
    CHECK(IntelMemPat::program(rig.uncore, nullptr) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x4804) == std::vector<uint64_t>{1});
  }
  {
    IntelMemRig rig(Platform::Haswell);
    CHECK(IntelMemPat::program(rig.uncore, nullptr) == MemStatus::Unsupported);
  }
  // DG2: multicast through the MCR object; refused without one.
  {
    IntelMemRig rig(Platform::Dg2);
    CHECK(IntelMemPat::program(rig.uncore, nullptr) == MemStatus::NotReady);
    IntelMemMcr mcr(rig.uncore, SteerTopology{});
    CHECK(IntelMemPat::program(rig.uncore, &mcr) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0x4808) == std::vector<uint64_t>{2});
  }
  // Meteor Lake primary GT: the semaphore and the multicast selector around every write.
  {
    IntelMemRig rig(Platform::MeteorLake);
    rig.gt.regs.define(0xfd0).reset_value(1);   // the semaphore reads 1: taken
    IntelMemMcr mcr(rig.uncore, SteerTopology{});
    CHECK(IntelMemPat::program(rig.uncore, &mcr) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0xfd4, 0x80000000u}, {0x4800, 0}, {0xfd0, 1}, {0xfd4, 0x80000000u}, {0x4804, 4}, {0xfd0, 1}}));
    // Media GT: plain writes at + 0x380000.
    IntelMemRig media(Platform::MeteorLake, true);
    CHECK(IntelMemPat::program(media.uncore, nullptr) == MemStatus::Ok);
    CHECK(media.gt.regs.writes_to(0x380000 + 0x4810) == std::vector<uint64_t>{3});
  }
}

// ---------------------------------------------------------------- MCR (6.7)

void test_mcr() {
  CHECK(steer_table(make_device(Platform::Broadwell), false) == SteerTableId::None);
  CHECK(steer_table(make_device(Platform::IceLake), false) == SteerTableId::Gen11XeLp);
  CHECK(steer_table(make_device(Platform::Dg2), false) == SteerTableId::Dg2);
  CHECK(steer_table(make_device(Platform::MeteorLake), true) == SteerTableId::MtlMedia);
  CHECK(steer_table(make_device(Platform::LunarLake), false) == SteerTableId::Xe2Primary);
  CHECK(steer_table(make_device(Platform::LunarLake), true) == SteerTableId::MediaXe2);
  // Tiger Lake: default steering to the lowest DSS, kept multicast bit; a DSS read uses the default; a unicast write steers and restores.
  {
    IntelMemRig rig(Platform::TigerLake);
    SteerTopology t;
    t.dss_mask = 0b1100;
    IntelMemMcr mcr(rig.uncore, t);
    rig.gt.regs.poke(0xfdc, 0x80000000u | (5u << 27) | (7u << 24) | 0x5);
    CHECK(mcr.start() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xfdc) == (0x80000000u | (2u << 24) | 0x5));
    CHECK(mcr.selector_value(0, 3, 5, true) == (0x80000000u | (3u << 27) | (5u << 24)));
    uint32_t group = 0, instance = 0;
    MemStatus st = MemStatus::Ok;
    CHECK(mcr.read_target(0x9520, &group, &instance, &st) && st == MemStatus::Ok && group == 0 && instance == 2);
    // L3 bank: lowest fused-on bank (MIRROR_FUSE3 bits are disables).
    t.mirror_fuse3 = 0x3;
    IntelMemMcr m2(rig.uncore, t);
    CHECK(m2.read_target(0xb100, &group, &instance, &st) && instance == 2);
    CHECK(!mcr.read_target(0x2000, &group, &instance, &st));
    rig.gt.regs.poke(0x9520, 0x1234);
    rig.gt.regs.clear_log();
    uint32_t value = 0;
    CHECK(mcr.read(0x9520, &value) == MemStatus::Ok && value == 0x1234);
    const uint32_t old = static_cast<uint32_t>(rig.gt.regs.peek(0xfdc));
    CHECK(rig.gt.regs.wrote_in_order({{0xfdc, (old & ~0x7f000000u) | (2u << 24)}, {0xfdc, old}}));
    rig.gt.regs.clear_log();
    CHECK(mcr.write_unicast(0x9520, 1, 3, 0x55) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_exactly({{0xfdc, (old & ~0xff000000u) | (1u << 27) | (3u << 24)}, {0x9520, 0x55}, {0xfdc, old}}));
    // No DSS: start fails, nothing written.
    IntelMemMcr empty(rig.uncore, SteerTopology{});
    rig.gt.regs.clear_log();
    CHECK(empty.start() == MemStatus::Invalid && rig.gt.regs.write_count() == 0);
    // A dead selector.
    rig.gt.regs.poke(0xfdc, 0xffffffffu);
    CHECK(mcr.write_unicast(0x9520, 0, 0, 1) == MemStatus::Dead);
  }
  // Broadwell: no default; a steered read uses bits 27:24.
  {
    IntelMemRig rig(Platform::Broadwell);
    IntelMemMcr mcr(rig.uncore, SteerTopology{});
    CHECK(mcr.start() == MemStatus::Ok && rig.gt.regs.write_count() == 0);
    CHECK(mcr.selector_value(0xf0000000u, 2, 3, false) == (0xf0000000u | (2u << 26) | (3u << 24)));
    IntelMemRig hsw(Platform::Haswell);
    IntelMemMcr old(hsw.uncore, SteerTopology{});
    uint32_t v = 0;
    CHECK(old.read_steered(0x9520, 0, 0, &v) == MemStatus::Unsupported);
  }
  // DG2: the group that names an MSLICE and an LNCF wins; the other selectors get their fixed values.
  {
    IntelMemRig rig(Platform::Dg2);
    SteerTopology t;
    t.dss_mask = (0xfull << 8) | (0x6ull << 16);   // groups 2 and 4
    t.mirror_fuse3 = 0x4;                            // MSLICE 2 present
    IntelMemMcr mcr(rig.uncore, t);
    CHECK(mcr.start() == MemStatus::Ok);
    CHECK(((rig.gt.regs.peek(0xfdc) >> 27) & 0xf) == 2 && ((rig.gt.regs.peek(0xfdc) >> 24) & 7) == 0);
    CHECK(((rig.gt.regs.peek(0xfd0) >> 24) & 7) == 2 && ((rig.gt.regs.peek(0xfd8) >> 24) & 7) == 2);
    CHECK(((rig.gt.regs.peek(0xfe0) >> 27) & 0xf) == 1);
    uint32_t group = 0, instance = 0;
    MemStatus st = MemStatus::Ok;
    CHECK(mcr.read_target(0xdd00, &group, &instance, &st) && group == 2);   // MSLICE
    CHECK(mcr.read_target(0xb100, &group, &instance, &st) && group == 4 && instance == 0);   // bank 16
    SteerTopology vf = t;
    vf.sriov_vf = true;
    IntelMemRig r2(Platform::Dg2);
    IntelMemMcr m2(r2.uncore, vf);
    CHECK(m2.start() == MemStatus::Ok && r2.gt.regs.write_count() == 0);
  }
  // Meteor Lake: semaphore, selector, release; a semaphore never granted is counted and the access goes on.
  {
    IntelMemRig rig(Platform::MeteorLake);
    SteerTopology t;
    t.dss_mask = 0b10000;
    IntelMemMcr mcr(rig.uncore, t);
    CHECK(mcr.start() == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_exactly({{0xfd0, 1}, {0xfd4, 0x80000000u}}));
    rig.gt.regs.clear_log();
    rig.gt.regs.poke(0x5500, 0x77);
    rig.gt.regs.poke(0xfd0, 0);   // a firmware agent holds the semaphore
    uint32_t v = 0;
    CHECK(mcr.read(0x5500, &v) == MemStatus::Ok && v == 0x77);
    CHECK(mcr.semaphore_timeouts() == 1);   // the model's semaphore reads 0
    CHECK(rig.time.total_delay_us() >= IntelMemMcr::kSemaphoreTimeoutUs);
    CHECK(rig.gt.regs.wrote_in_order({{0xfd4, 0x80000000u | (1u << 8)}, {0xfd0, 1}}));   // (and the forcewake requests)
    rig.gt.regs.clear_log();   // the release left the semaphore reading 1
    CHECK(mcr.write_unicast(0x5500, 1, 0, 9) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_exactly({{0xfd4, 1u << 8}, {0x5500, 9}, {0xfd4, 0x80000000u}, {0xfd0, 1}}));
    CHECK(mcr.semaphore_timeouts() == 1);
    // Fuses: all-ones is a dead device.
    rig.gt.regs.poke(0x9118, 0xffffffffu);
    rig.gt.regs.poke(0x9114, 0xffffffffu);
    CHECK(mcr.read_fuses() == MemStatus::Dead);
  }
}

void test_mcr_threads() {
  IntelMemRig rig(Platform::TigerLake);
  SteerTopology t;
  t.dss_mask = 1;
  IntelMemMcr mcr(rig.uncore, t);
  CHECK(mcr.start() == MemStatus::Ok);
  const uint32_t idle = static_cast<uint32_t>(rig.gt.regs.peek(0xfdc));
  std::vector<std::thread> threads;
  for (uint32_t th = 0; th < 4; ++th) {
    threads.emplace_back([&, th] {
      for (uint32_t i = 0; i < 300; ++i) {
        uint32_t v = 0;
        if (i % 2) CHECK(mcr.write_unicast(0x9520, th, i & 7, i) == MemStatus::Ok);
        else CHECK(mcr.read_steered(0x9520, th, i & 7, &v) == MemStatus::Ok);
      }
    });
  }
  for (std::thread& x : threads) x.join();
  // Every access put the selector back; none interleaved (the selector never holds another thread's value at a register access).
  CHECK(rig.gt.regs.peek(0xfdc) == idle);
}

// ---------------------------------------------------------------- PPGTT TLB invalidation (9.6)

void test_ppgtt_tlb() {
  // Gen 9: per-engine registers, bit 0, wait until clear.
  {
    IntelMemRig rig(Platform::Skylake);
    rig.gt.regs.define(0x4260).self_clearing(1, 1);
    rig.gt.regs.define(0x4268).self_clearing(1, 1);
    IntelMemTlb tlb(rig.uncore);
    const EngineInstance engines[] = {{EngineClass::Render, 0}, {EngineClass::Video, 1}};
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(engines, 2)) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_exactly({{0x4260, 1}, {0x4268, 1}}) || rig.gt.regs.wrote_in_order({{0x4260, 1}, {0x4268, 1}}));
    const EngineInstance bad[] = {{EngineClass::Compute, 0}};
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(bad, 1)) == MemStatus::BadArgument);
    // Never clears: 4 ms and more.
    IntelMemRig stuck(Platform::Skylake);
    stuck.gt.regs.define(0x426c).read_only(0).on_read([](uint64_t) -> uint64_t { return 1; });
    IntelMemTlb t2(stuck.uncore);
    const EngineInstance bcs[] = {{EngineClass::Copy, 0}};
    CHECK(t2.invalidate_ppgtt(ArrayView<const EngineInstance>(bcs, 1)) == MemStatus::Timeout);
    CHECK(stuck.time.total_delay_us() >= 4000);
    uint32_t off = 0, bit = 0;
    bool masked = false;
    CHECK(t2.ppgtt_register({EngineClass::VideoEnhance, 2}, &off, &bit, &masked) && off == 0x4270 && bit == 4 && !masked);
  }
  // Tiger Lake: masked video registers, the OA TLB.
  {
    IntelMemRig rig(Platform::TigerLake);
    for (const uint32_t r : {0xcedcu, 0xcee4u, 0xceecu}) rig.gt.regs.define(r).self_clearing(0xffffffffu, 1);
    IntelMemTlb tlb(rig.uncore);
    const EngineInstance engines[] = {{EngineClass::Video, 2}, {EngineClass::Copy, 0}};
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(engines, 2)) == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0xcedc, (4u << 16) | 4u}, {0xcee4, 1}, {0xceec, 1}}));
    rig.gt.regs.set_dead(true);
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(engines, 1)) == MemStatus::Dead);
  }
  // DG2: multicast through the MCR object.
  {
    IntelMemRig rig(Platform::Dg2);
    IntelMemTlb none(rig.uncore);
    const EngineInstance rcs[] = {{EngineClass::Render, 0}};
    CHECK(none.invalidate_ppgtt(ArrayView<const EngineInstance>(rcs, 1)) == MemStatus::NotReady);
    rig.gt.regs.define(0xced8).self_clearing(1, 1);
    IntelMemMcr mcr(rig.uncore, SteerTopology{});
    IntelMemTlb tlb(rig.uncore, &mcr);
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(rcs, 1)) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0xced8) == std::vector<uint64_t>{1});
  }
  // Meteor Lake media GT: the GSC bit.
  {
    IntelMemRig media(Platform::MeteorLake, true);
    media.gt.regs.define(0x380000 + 0xcf04).self_clearing(0xffffffffu, 1);
    IntelMemTlb tlb(media.uncore);
    const EngineInstance gsc[] = {{EngineClass::Other, 0}};
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>(gsc, 1)) == MemStatus::Ok);
    CHECK(media.gt.regs.writes_to(0x380000 + 0xcf04) == std::vector<uint64_t>{(2u << 16) | 2u});
  }
  // Not documented: Xe_HP SDV, Lunar Lake (the GuC does it), gen 7.
  for (const Platform p : {Platform::XeHpSdv, Platform::LunarLake, Platform::Haswell}) {
    IntelMemRig rig(p);
    IntelMemTlb tlb(rig.uncore);
    CHECK(tlb.invalidate_ppgtt(ArrayView<const EngineInstance>()) == MemStatus::Unsupported);
  }
}

}  // namespace

int main() {
  test_fence_encoding();
  test_fence_manager();
  test_fence_threads();
  test_swizzle();
  test_pat_tables();
  test_pat_program();
  test_mcr();
  test_mcr_threads();
  test_ppgtt_tlb();
  if (g_failed) {
    printf("IntelMemFencePatTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemFencePatTest: all passed\n");
  return 0;
}
