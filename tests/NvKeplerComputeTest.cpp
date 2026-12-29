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

// Compute launch on KEPLER_COMPUTE_A/B against docs/Hardware/Nvidia/NVE0Kepler.md 11.7 and the QMD 00_06 table of
// NVE0Kepler.MethodsOther.md: every QMD field the builder writes read back at the bit positions of the document's table (written here
// as literals, not taken from the generated header), every refusal before anything is written, the per-channel set-up on GK104 (no CWD
// counters, SPA 3.0) and GK110 (SPA 4.0, counters 63..0 with 0x380, SERIALIZE), SEND_PCAS, a full push buffer taken back whole, and
// end to end on the VRAM and register models: a compute channel on PGRAPH's runlist and a copy channel on CE0's, the QMD written to
// VRAM, the launch read back by an independent host model (FakeNvKeplerHost), and an indirect launch whose grid the copy engine
// patches into the QMD before the compute channel's semaphore acquire lets the launch go.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerComputeMethods.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;

mf::NvMemFifoChip memfifo(uint16_t chipset) {
  mf::NvMemFifoChip m;
  CHECK(nvk_memfifo_chip(nvktest::chip(chipset), &m) == NvKeplerStatus::Ok);
  return m;
}

// Bits hi:lo of the descriptor, bit 32*w + b being bit b of word w (MethodsOther.md), read independently of nvk_qmd_get.
uint64_t bits(const uint32_t* w, uint32_t hi, uint32_t lo) {
  uint64_t v = 0;
  for (uint32_t b = hi + 1; b-- > lo;) v = (v << 1) | ((w[b / 32] >> (b % 32)) & 1u);
  return v;
}
uint64_t bits(const std::vector<uint32_t>& w, uint32_t hi, uint32_t lo) { return bits(w.data(), hi, lo); }

std::vector<std::pair<uint32_t, uint32_t>> decode(ArrayView<const uint32_t> words, uint32_t subc) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (uint64_t i = 0; i < words.size();) {
    const uint32_t h = words[i++];
    const uint32_t type = h >> 29, count = (h >> 16) & 0x1fff, method = (h & 0xfff) << 2;
    CHECK(((h >> 13) & 7) == subc);
    if (type == 4) {
      out.emplace_back(method, count);
      continue;
    }
    CHECK(type == 1 || type == 3 || type == 5);
    for (uint32_t k = 0; k < count && i < words.size(); ++k) {
      const uint32_t step = type == 1 ? k : (type == 5 ? (k ? 1u : 0u) : 0u);
      out.emplace_back(method + 4 * step, words[i++]);
    }
  }
  return out;
}

NvKeplerComputeLaunch full_launch() {
  NvKeplerComputeLaunch l;
  l.program_offset = 0x12340;
  l.grid[0] = 0x10001;
  l.grid[1] = 0x3f;
  l.grid[2] = 7;
  l.block[0] = 256;
  l.block[1] = 2;
  l.block[2] = 2;
  l.shared_bytes = 0x1234;   // rounds up to 0x1300
  l.local_low_bytes = 0x40;
  l.local_high_bytes = 0x10;
  l.l1 = NvKeplerL1Config::Shared32K;
  l.registers = 63;
  l.barriers = 3;
  l.throttled = true;
  l.eight_byte_banks = true;
  l.sampler_via_header_index = true;
  l.invalidate_texture_headers = true;
  l.invalidate_texture_samplers = true;
  l.invalidate_constants = true;
  l.cb[0].address = 0x0000001234567800ull;
  l.cb[0].bytes = 0x10000;
  l.cb[7].address = 0x0000000000abc000ull;
  l.cb[7].bytes = 0x800;
  l.cb[7].invalidate = true;
  l.release[0].enable = true;
  l.release[0].address = 0x00000099aabbcc00ull;
  l.release[0].payload = 0xfeedf00d;
  l.release[0].one_word = false;
  l.release[1].enable = true;
  l.release[1].address = 0x0000000000001004ull;
  l.release[1].payload = 1;
  l.release[1].reduction = true;
  l.release[1].reduction_op = 0;   // RED_ADD
  l.release[1].reduction_signed = true;
  return l;
}

void qmd_fields() {
  NvKeplerQmd d;
  CHECK(nvk_qmd_build(full_launch(), &d) == NvKeplerStatus::Ok);
  const uint32_t* w = d.words;
  CHECK(bits(w, 250, 250) == 1 && bits(w, 251, 251) == 1 && bits(w, 252, 252) == 0 && bits(w, 253, 253) == 0);
  CHECK(bits(w, 254, 254) == 0 && bits(w, 255, 255) == 1);
  CHECK(bits(w, 287, 256) == 0x12340);
  CHECK(bits(w, 366, 366) == 1);        // RELEASE_MEMBAR_TYPE FE_SYSMEMBAR
  CHECK(bits(w, 369, 368) == 1);        // CWD_MEMBAR_TYPE L1_SYSMEMBAR
  CHECK(bits(w, 372, 372) == 1);        // THROTTLED
  CHECK(bits(w, 378, 378) == 1);        // API_VISIBLE_CALL_LIMIT NO_CHECK
  CHECK(bits(w, 379, 379) == 1 && bits(w, 382, 382) == 1);
  CHECK(bits(w, 415, 384) == 0x10001 && bits(w, 431, 416) == 0x3f && bits(w, 447, 432) == 7);
  CHECK(bits(w, 511, 448) == 0);        // the resume fields stay 0
  CHECK(bits(w, 561, 544) == 0x1300);   // SHARED_MEMORY_SIZE rounded up to 0x100
  CHECK(bits(w, 579, 576) == 6 && bits(w, 583, 580) == 0);
  CHECK(bits(w, 607, 592) == 256 && bits(w, 623, 608) == 2 && bits(w, 639, 624) == 2);
  CHECK(bits(w, 647, 640) == 0x81);     // CONSTANT_BUFFER_VALID 0 and 7
  CHECK(bits(w, 671, 669) == 2);        // L1 32 KiB
  // RELEASE0: four words, no reduction; RELEASE1: one word, signed RED_ADD.
  CHECK(bits(w, 202, 202) == 1 && bits(w, 203, 203) == 1);
  CHECK(bits(w, 767, 736) == 0xaabbcc00u && bits(w, 775, 768) == 0x99 && bits(w, 799, 799) == 0 && bits(w, 794, 794) == 0);
  CHECK(bits(w, 831, 800) == 0xfeedf00du);
  CHECK(bits(w, 863, 832) == 0x1004 && bits(w, 871, 864) == 0 && bits(w, 895, 895) == 1 && bits(w, 890, 890) == 1);
  CHECK(bits(w, 886, 884) == 0 && bits(w, 889, 888) == 1 && bits(w, 927, 896) == 1);
  // Constant buffer 0 at bits 991:928, 7 at 1439:1376.
  CHECK(bits(w, 959, 928) == 0x34567800u && bits(w, 967, 960) == 0x12 && bits(w, 974, 974) == 0 && bits(w, 991, 975) == 0x10000);
  CHECK(bits(w, 959 + 7 * 64, 928 + 7 * 64) == 0x00abc000u && bits(w, 974 + 7 * 64, 974 + 7 * 64) == 1 &&
        bits(w, 991 + 7 * 64, 975 + 7 * 64) == 0x800);
  for (uint32_t i = 1; i < 7; ++i) CHECK(bits(w, 991 + i * 64, 928 + i * 64) == 0);
  CHECK(bits(w, 1463, 1440) == 0x40 && bits(w, 1471, 1467) == 3 && bits(w, 1495, 1472) == 0x10 && bits(w, 1503, 1496) == 63);
  CHECK(bits(w, 1527, 1504) == 0x800 && bits(w, 1535, 1528) == 0x30);
  // Everything reserved or not written is zero: the words named above are the only non-zero ones.
  CHECK(w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0 && w[4] == 0 && w[5] == 0);
  for (uint32_t i = 48; i < 64; ++i) CHECK(w[i] == 0);

  // A minimal launch: 48 KiB split, nothing invalidated, no constant buffers, no releases.
  NvKeplerComputeLaunch m;
  CHECK(nvk_qmd_build(m, &d) == NvKeplerStatus::Ok);
  CHECK(bits(w, 255, 250) == 0 && bits(w, 671, 669) == 3 && bits(w, 647, 640) == 0 && bits(w, 203, 202) == 0);
  CHECK(bits(w, 415, 384) == 1 && bits(w, 561, 544) == 0 && bits(w, 1527, 1504) == 0x800);

  // nvk_qmd_set / get round trips, a field across words included, and refuse wide values and bad fields.
  NvKeplerQmd t;
  CHECK(nvk_qmd_set(t, {30, 33}, 0xf) && t.words[0] == 0xc0000000u && t.words[1] == 0x3 && nvk_qmd_get(t, {30, 33}) == 0xf);
  CHECK(!nvk_qmd_set(t, {0, 3}, 0x10) && !nvk_qmd_set(t, {2048, 2048}, 0) && !nvk_qmd_set(t, {5, 4}, 0) && !nvk_qmd_set(t, {0, 32}, 0));
  CHECK(nvk_qmd_set(t, {2016, 2047}, 0xffffffffu) && t.words[63] == 0xffffffffu && nvk_qmd_get(t, {2040, 2047}) == 0xff);
  CHECK(nvk_qmd_get(t, {2048, 2049}) == 0);
}

void qmd_refusals() {
  std::vector<NvKeplerComputeLaunch> bad;
  const NvKeplerComputeLaunch ok = full_launch();
  bad.push_back(ok), bad.back().grid[0] = 0;
  bad.push_back(ok), bad.back().grid[1] = 0x10000;
  bad.push_back(ok), bad.back().grid[2] = 0;
  bad.push_back(ok), bad.back().block[0] = 0;
  bad.push_back(ok), bad.back().block[2] = 0x10000;
  bad.push_back(ok), bad.back().shared_bytes = 0x8001;               // beyond the 32 KiB split
  bad.push_back(ok), bad.back().l1 = NvKeplerL1Config::Shared16K, bad.back().shared_bytes = 0x4001;   // past 16 KiB
  bad.push_back(ok), bad.back().shared_bytes = 0xffffffffu;
  bad.push_back(ok), bad.back().l1 = static_cast<NvKeplerL1Config>(0);
  bad.push_back(ok), bad.back().l1 = static_cast<NvKeplerL1Config>(4);
  bad.push_back(ok), bad.back().local_low_bytes = 0x1000000;
  bad.push_back(ok), bad.back().local_high_bytes = 0x1000000;
  bad.push_back(ok), bad.back().registers = 256;
  bad.push_back(ok), bad.back().barriers = 32;
  bad.push_back(ok), bad.back().cb[1].bytes = 0x10001, bad.back().cb[1].address = 0x1000;
  bad.push_back(ok), bad.back().cb[1].bytes = 0x100, bad.back().cb[1].address = 0x1080;     // not 256-byte aligned
  bad.push_back(ok), bad.back().cb[1].bytes = 0x100, bad.back().cb[1].address = uint64_t{1} << 40;
  bad.push_back(ok), bad.back().cb[1].bytes = 0x200, bad.back().cb[1].address = (uint64_t{1} << 40) - 0x100;
  bad.push_back(ok), bad.back().cb[1].address = 0x1000;                                     // an address without a size
  bad.push_back(ok), bad.back().cb[1].invalidate = true;
  bad.push_back(ok), bad.back().release[0].address += 4;                                    // four-word report not 16-byte aligned
  bad.push_back(ok), bad.back().release[1].address += 2;
  bad.push_back(ok), bad.back().release[1].reduction_op = 8;
  bad.push_back(ok), bad.back().release[1].address = (uint64_t{1} << 40) - 2;
  bad.push_back(ok), bad.back().release[0].enable = false, bad.back().release[0].reduction = true;
  NvKeplerQmd d;
  d.words[9] = 0x5a5a;
  for (size_t i = 0; i < bad.size(); ++i) {
    if (nvk_qmd_build(bad[i], &d) != NvKeplerStatus::BadArgument) {
      printf("bad launch %zu accepted\n", i);
      CHECK(false);
    }
  }
  CHECK(d.words[9] == 0x5a5a);   // untouched
  CHECK(nvk_qmd_build(ok, nullptr) == NvKeplerStatus::BadArgument);
  // The limits themselves are allowed.
  NvKeplerComputeLaunch edge = ok;
  edge.grid[0] = 0xffffffffu;
  edge.grid[1] = edge.grid[2] = 0xffff;
  edge.block[0] = edge.block[1] = edge.block[2] = 0xffff;
  edge.shared_bytes = 0x8000;
  edge.registers = 255;
  edge.barriers = 31;
  edge.local_low_bytes = edge.local_high_bytes = 0xffffff;
  CHECK(nvk_qmd_build(edge, &d) == NvKeplerStatus::Ok);
  CHECK(bits(d.words, 415, 384) == 0xffffffffu && bits(d.words, 561, 544) == 0x8000 && bits(d.words, 1471, 1467) == 31);
}

void setup_streams() {
  // GK104: SPA 3.0, no CWD counters.
  std::vector<uint32_t> buffer(512, 0);
  mf::NvMemFifoPushWriter push(memfifo(0xe4), ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const NvKeplerChip gk104 = nvktest::chip(0xe4);
  CHECK(nvk_compute_bind(push, gk104, kNvKeplerComputeSubchannel) == NvKeplerStatus::Ok);
  NvKeplerComputeSetup s;
  s.scratch_address = 0x0000002300000000ull;
  s.scratch_bytes = 0x123456 * 8 + 5;
  s.sm_count = 8;
  s.code_address = 0x0000004500100000ull;
  CHECK(nvk_compute_setup(push, gk104, kNvKeplerComputeSubchannel, s) == NvKeplerStatus::Ok);
  auto p = decode(push.words(), 1);
  const std::vector<std::pair<uint32_t, uint32_t>> want = {
      {0x0000, 0xa0c0}, {0x0790, 0x23}, {0x0794, 0}, {0x02e4, 0}, {0x02e8, 0x120000}, {0x02ec, 0xff}, {0x02f0, 0}, {0x02f4, 0x120000},
      {0x02f8, 0xff}, {0x077c, 0xff000000u}, {0x0214, 0xfe000000u}, {0x1608, 0x45}, {0x160c, 0x00100000}, {0x0310, 0x300}};
  CHECK(p == want);
  CHECK(nvk_compute_local_per_sm(0x123456 * 8 + 5, 8) == 0x120000);
  CHECK(nvk_compute_local_per_sm(uint64_t{0x3} << 36, 2) == (uint64_t{0x18} << 32));
  CHECK(nvk_compute_local_per_sm(0x1000, 0) == 0);

  // GK110: SPA 4.0, the 64 CWD counters 63..0 with VALUE 0x380, SERIALIZE; SPA left out on request.
  push.reset();
  const NvKeplerChip gk110 = nvktest::chip(0xf0);
  CHECK(nvk_compute_bind(push, gk110, 1) == NvKeplerStatus::Ok);
  s.sm_count = 15;
  s.scratch_bytes = uint64_t{15} << 33;   // 8 GiB per SM: SIZE_UPPER 2
  CHECK(nvk_compute_setup(push, gk110, 1, s) == NvKeplerStatus::Ok);
  p = decode(push.words(), 1);
  CHECK(p.size() == 14 + 64 + 1);
  CHECK(p[0] == std::make_pair(0x0000u, 0xa1c0u));
  CHECK(p[3] == std::make_pair(0x02e4u, 2u) && p[4] == std::make_pair(0x02e8u, 0u) && p[6] == std::make_pair(0x02f0u, 2u));
  CHECK(p[13] == std::make_pair(0x0310u, 0x400u));
  for (uint32_t k = 0; k < 64 && 14 + k < p.size(); ++k) CHECK(p[14 + k] == std::make_pair(0x0248u, 0x38000u | (63 - k)));
  CHECK(p.back() == std::make_pair(0x0110u, 0u));
  push.reset();
  s.spa_version = false;
  CHECK(nvk_compute_setup(push, gk110, 2, s) == NvKeplerStatus::Ok);
  p = decode(push.words(), 2);
  CHECK(p.size() == 12 + 64 + 1);
  for (const auto& e : p) CHECK(e.first != 0x0310);

  // Refusals: nothing written.
  push.reset();
  NvKeplerComputeSetup b = s;
  b.scratch_address = uint64_t{1} << 40;
  CHECK(nvk_compute_setup(push, gk104, 1, b) == NvKeplerStatus::BadArgument);
  b = s, b.scratch_address = (uint64_t{1} << 40) - 0x1000, b.scratch_bytes = 0x2000;
  CHECK(nvk_compute_setup(push, gk104, 1, b) == NvKeplerStatus::BadArgument);
  b = s, b.code_address = uint64_t{1} << 40;
  CHECK(nvk_compute_setup(push, gk104, 1, b) == NvKeplerStatus::BadArgument);
  b = s, b.sm_count = 0;
  CHECK(nvk_compute_setup(push, gk104, 1, b) == NvKeplerStatus::BadArgument);
  b = s, b.scratch_address = 0, b.scratch_bytes = uint64_t{1} << 40, b.sm_count = 1;   // per-SM size beyond SIZE_UPPER
  CHECK(nvk_compute_setup(push, gk104, 1, b) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_setup(push, gk104, 4, s) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_bind(push, gk104, 4) == NvKeplerStatus::BadArgument);
  NvKeplerChip none = gk104;
  none.classes.compute = 0xa097;
  CHECK(nvk_compute_bind(push, none, 1) == NvKeplerStatus::BadArgument);
  CHECK(push.size() == 0);
  b = s, b.scratch_bytes = 0, b.sm_count = 0;   // no scratch at all is allowed: sizes 0
  CHECK(nvk_compute_setup(push, gk104, 1, b) == NvKeplerStatus::Ok);
  p = decode(push.words(), 1);
  CHECK(p[2].second == 0 && p[3].second == 0 && p[5].second == 0 && p[6].second == 0);

  // A push buffer too small: nothing of the set-up stays.
  std::vector<uint32_t> small(40, 0);
  mf::NvMemFifoPushWriter tiny(memfifo(0xf0), ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(nvk_compute_bind(tiny, gk110, 1) == NvKeplerStatus::Ok);
  const uint64_t before = tiny.size();
  CHECK(nvk_compute_setup(tiny, gk110, 1, s) == NvKeplerStatus::OutOfMemory && tiny.size() == before && !tiny.failed());
}

void launch_streams() {
  std::vector<uint32_t> buffer(256, 0);
  mf::NvMemFifoPushWriter push(memfifo(0xe4), ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(nvk_compute_launch(push, 1, 0x0000001234567800ull, true) == NvKeplerStatus::Ok);
  auto p = decode(push.words(), 1);
  const std::vector<std::pair<uint32_t, uint32_t>> want = {{0x02b4, 0x12345678}, {0x02bc, 3}, {0x0110, 0}};
  CHECK(p == want);
  push.reset();
  CHECK(nvk_compute_launch(push, 0, 0x100, false) == NvKeplerStatus::Ok);
  CHECK(decode(push.words(), 0).size() == 2);
  push.reset();
  CHECK(nvk_compute_launch(push, 1, 0x180, true) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_launch(push, 1, uint64_t{1} << 40, true) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_launch(push, 1, (uint64_t{1} << 40) - 0x100, true) == NvKeplerStatus::Ok);
  push.reset();
  CHECK(nvk_compute_launch(push, 5, 0x100, true) == NvKeplerStatus::BadArgument && push.size() == 0);
  std::vector<uint32_t> small(3, 0);
  mf::NvMemFifoPushWriter tiny(memfifo(0xe4), ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(nvk_compute_launch(tiny, 1, 0x123456700ull, true) == NvKeplerStatus::OutOfMemory && tiny.size() == 0 && !tiny.failed());

  // The indirect patch: two copies, 8 bytes to QMD + 48 and 4 bytes to QMD + 54, the second with the semaphore.
  push.reset();
  NvKeplerCeSemaphore done;
  done.kind = NvKeplerCeSemaphoreKind::OneWord;
  done.address = 0x3000;
  done.payload = 9;
  CHECK(nvk_compute_indirect_patch(push, 4, 0x2000, 0x5000, done) == NvKeplerStatus::Ok);
  p = decode(push.words(), 4);
  std::vector<std::pair<uint32_t, uint32_t>> launches;
  for (const auto& e : p) {
    if (e.first == 0x404 || e.first == 0x40c || e.first == 0x418 || e.first == 0x244 || e.first == 0x248) launches.push_back(e);
  }
  const std::vector<std::pair<uint32_t, uint32_t>> want_patch = {
      {0x404, 0x2000}, {0x40c, 0x5030}, {0x418, 8}, {0x404, 0x2008}, {0x40c, 0x5036}, {0x418, 4}, {0x244, 0x3000}, {0x248, 9}};
  CHECK(launches == want_patch);
  push.reset();
  CHECK(nvk_compute_indirect_patch(push, 4, 0x2002, 0x5000, done) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_indirect_patch(push, 4, 0x2000, 0x5080, done) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_indirect_patch(push, 4, (uint64_t{1} << 40) - 8, 0x5000, done) == NvKeplerStatus::BadArgument);
  CHECK(nvk_compute_indirect_patch(push, 2, 0x2000, 0x5000, done) == NvKeplerStatus::BadArgument);
  NvKeplerCeSemaphore odd = done;
  odd.address = 0x3002;
  CHECK(nvk_compute_indirect_patch(push, 4, 0x2000, 0x5000, odd) == NvKeplerStatus::BadArgument);
  CHECK(push.size() == 0);
  std::vector<uint32_t> few(20, 0);
  mf::NvMemFifoPushWriter part(memfifo(0xe4), ArrayView<uint32_t>(few.data(), few.size()));
  CHECK(nvk_compute_indirect_patch(part, 4, 0x2000, 0x5000, done) == NvKeplerStatus::OutOfMemory && part.size() == 0);
}

void end_to_end() {
  DmaArena arena;
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  FakeNvKeplerVram vram(bar0, 128 * kMiB, 64 * kMiB);
  bar0.poke(0x100c80, 0x00ff8000u);
  bar0.define(0x000204).read_only(~uint64_t{0x7});
  nvktest::write_ptop(bar0, nvktest::kepler_board());
  const NvKeplerChip chip = nvktest::chip(0xe4);
  NvKeplerInstmem instmem(arena, chip, bar0, time, vram);
  NvKeplerInstmemConfig ic;
  ic.heap_address = 32 * kMiB;
  ic.heap_bytes = 12 * kMiB;
  ic.bar1_bytes = 64 * kMiB;
  ic.bar2_bytes = 16 * kMiB;
  vram.bar2_bytes = ic.heap_bytes;
  CHECK(instmem.start(ic) == NvKeplerStatus::Ok);
  NvKeplerVm vm(arena, instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerFifoManager fifo(arena, instmem);
  CHECK(fifo.start() == NvKeplerStatus::Ok);
  const Optional<uint32_t> gr = fifo.engine_runlist(NvKeplerEngineKind::Gr);
  const Optional<uint32_t> ce0 = fifo.engine_runlist(NvKeplerEngineKind::Ce0);
  CHECK(gr.has_value() && ce0.has_value());
  NvKeplerChannel cp(fifo, vm), ce(fifo, vm);
  NvKeplerChannelConfig cc;
  cc.runlist = gr.has_value() ? gr.value() : 0;
  cc.gpfifo_entries = 32;
  cc.push_bytes = 0x4000;
  CHECK(cp.create(cc) == NvKeplerStatus::Ok);
  cc.runlist = ce0.has_value() ? ce0.value() : 0;
  CHECK(ce.create(cc) == NvKeplerStatus::Ok);

  // QMDs, the indirect buffer and the semaphore in VRAM, mapped in the shared VM.
  const uint64_t qmd = 80 * kMiB, data = 84 * kMiB;
  for (uint32_t i = 0; i < 0x1000; ++i) vram.data()[qmd + i] = 0;
  for (uint32_t i = 0; i < 0x1000; ++i) vram.data()[data + i] = 0;
  NvKeplerMapRequest r;
  r.bytes = 0x1000;
  NvKeplerMapping mq, md;
  r.physical = qmd;
  CHECK(vm.map(r, &mq) == NvKeplerStatus::Ok);
  r.physical = data;
  CHECK(vm.map(r, &md) == NvKeplerStatus::Ok);

  // A direct launch: set-up, the QMD written by the CPU, SEND_PCAS.
  NvKeplerComputeLaunch l = full_launch();
  l.cb[0].address = md.va + 0x800;
  l.cb[0].bytes = 0x100;
  l.cb[7] = NvKeplerQmdConstantBuffer();
  l.release[0].address = md.va + 0x100;
  l.release[1].address = md.va + 0x200;
  NvKeplerQmd d;
  CHECK(nvk_qmd_build(l, &d) == NvKeplerStatus::Ok);
  for (uint32_t i = 0; i < kNvKeplerQmdWords; ++i) vram.write32(qmd + i * 4, d.words[i]);
  std::vector<uint32_t> words(512, 0);
  mf::NvMemFifoPushWriter push(fifo.instmem().memfifo(), ArrayView<uint32_t>(words.data(), words.size()));
  CHECK(nvk_compute_bind(push, chip, kNvKeplerComputeSubchannel) == NvKeplerStatus::Ok);
  NvKeplerComputeSetup s;
  s.scratch_address = md.va;
  s.scratch_bytes = 0x80000;
  s.sm_count = 8;
  s.code_address = mq.va;
  CHECK(nvk_compute_setup(push, chip, kNvKeplerComputeSubchannel, s) == NvKeplerStatus::Ok);
  CHECK(nvk_compute_launch(push, kNvKeplerComputeSubchannel, mq.va, true) == NvKeplerStatus::Ok);
  CHECK(cp.submit(push.words()) == NvKeplerStatus::Ok);
  FakeNvKeplerHost host(vram, cp.instance().address, fifo.userd_bar1() + uint64_t{cp.id()} * 0x200);
  CHECK(host.run() == 1);
  CHECK(host.errors == 0 && host.qmds.size() == 1 && host.serializes == 1 && cp.idle());
  if (host.qmds.size() == 1) {
    for (uint32_t i = 0; i < kNvKeplerQmdWords; ++i) CHECK(host.qmds[0][i] == d.words[i]);
    CHECK(bits(host.qmds[0], 415, 384) == 0x10001 && bits(host.qmds[0], 959, 928) == static_cast<uint32_t>(md.va + 0x800));
  }

  // An indirect launch at QMD + 0x100: the copy channel patches the grid (17 x 5 x 3) and releases the semaphore the compute channel
  // waits for.
  l.grid[0] = l.grid[1] = l.grid[2] = 1;
  CHECK(nvk_qmd_build(l, &d) == NvKeplerStatus::Ok);
  for (uint32_t i = 0; i < kNvKeplerQmdWords; ++i) vram.write32(qmd + 0x100 + i * 4, d.words[i]);
  vram.write32(data + 0x400, 17);
  vram.write32(data + 0x404, 5);
  vram.write32(data + 0x408, 3);
  vram.write32(data + 0x500, 0);
  push.reset();
  uint32_t acquire = 0;
  CHECK(mf::nvmf_semaphored_value(fifo.instmem().memfifo(), mf::NvMemFifoSemaphoreOp::Acquire, false, false, false, &acquire));
  CHECK(push.semaphore(kNvKeplerComputeSubchannel, md.va + 0x500, 1, acquire));
  CHECK(nvk_compute_launch(push, kNvKeplerComputeSubchannel, mq.va + 0x100, true) == NvKeplerStatus::Ok);
  CHECK(cp.submit(push.words()) == NvKeplerStatus::Ok);
  CHECK(host.run() == 0 && host.stalled && host.qmds.size() == 1);   // waiting for the patch
  push.reset();
  CHECK(nvk_ce_bind(push, kNvKeplerCopySubchannel) == NvKeplerStatus::Ok);
  NvKeplerCeSemaphore done;
  done.kind = NvKeplerCeSemaphoreKind::OneWord;
  done.address = md.va + 0x500;
  done.payload = 1;
  CHECK(nvk_compute_indirect_patch(push, kNvKeplerCopySubchannel, md.va + 0x400, mq.va + 0x100, done) == NvKeplerStatus::Ok);
  CHECK(ce.submit(push.words()) == NvKeplerStatus::Ok);
  FakeNvKeplerHost copier(vram, ce.instance().address, fifo.userd_bar1() + uint64_t{ce.id()} * 0x200);
  CHECK(copier.run() == 1 && copier.errors == 0 && copier.launches == 2 && copier.unsupported == 0);
  CHECK(host.run() == 1 && !host.stalled && host.errors == 0 && host.qmds.size() == 2);
  if (host.qmds.size() == 2) {
    const std::vector<uint32_t>& w = host.qmds[1];
    CHECK(bits(w, 415, 384) == 17 && bits(w, 431, 416) == 5 && bits(w, 447, 432) == 3);
    CHECK(bits(w, 479, 448) == 0);   // the high half of Z (0) lands in the low half of CTA_RASTER_WIDTH_RESUME
    for (uint32_t i = 0; i < kNvKeplerQmdWords; ++i) {
      if (i != 12 && i != 13 && i != 14) CHECK(w[i] == d.words[i]);
    }
  }

  CHECK(cp.destroy() == NvKeplerStatus::Ok && ce.destroy() == NvKeplerStatus::Ok);
  CHECK(vm.unmap(&mq) == NvKeplerStatus::Ok && vm.unmap(&md) == NvKeplerStatus::Ok);
  fifo.stop();
  vm.shutdown();
  instmem.stop();
  CHECK(arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  qmd_fields();
  qmd_refusals();
  setup_streams();
  launch_streams();
  end_to_end();
  return nvktest::report("NvKeplerComputeTest");
}
