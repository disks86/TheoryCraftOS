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

// The CP indexed debug ports (AdrenoGmu/AdrenoGmuCpDebug, docs/Hardware/Qualcomm/AdrenoGmu.md section 6.5) against a register model whose
// DATA registers auto-increment from the index written to ADDR: word counts per generation, the ROQ size read from hardware, the memory-pool
// rules (CHICKEN_DBG on the A650 family and A7xx, MEM_POOL_SIZE on other A6xx), the A8xx aperture, and refusals.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCpDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

// A port: DATA returns tag << 16 | index and the index advances. `pool_size` checks the A6xx MEM_POOL_SIZE rule: data reads while it is not 0
// return 0xdead.
struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  const ChipInfo& info;
  AdrenoGmuRegisterMap map;
  std::map<uint32_t, uint32_t> index;
  std::vector<uint32_t> aperture_during_read;
  explicit World(uint32_t id) : info(*find_chip(id, {})) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, 0x1a000 * 4, &rscc};
    if (map.bind(info, info.power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    for (uint32_t addr : {0x908u, 0x910u, 0x90cu, 0x90eu, 0xa87u, 0xa85u, 0xb29u, 0xb27u, 0xa96u, 0x8f0u, 0x8f4u, 0x8f6u, 0x8f8u}) {
      gpu.define(W(addr)).on_write([this, addr](uint64_t v) { index[addr] = static_cast<uint32_t>(v); });
      gpu.define(W(addr + 1)).on_read([this, addr](uint64_t) -> uint64_t {
        if (addr == 0x90e && generation(info) == Generation::A6xx && !is_a650_family(info) && gpu.peek(W(reg::gpu::kCpMemPoolSize)) != 0)
          return 0xdead;
        if ((addr == 0x90e || addr == 0xa96) && (generation(info) == Generation::A7xx || is_a650_family(info)) &&
            (gpu.peek(W(reg::gpu::kCpChickenDbg)) & 4) == 0)
          return 0xdead;
        if (addr == 0x910 && index[addr] == kUcodeDbgRoqThresholds) return 0x0200'0000;   // 0x20 units -> 0x80 dwords
        if (addr >= 0x8f0 && addr <= 0x8f8) aperture_during_read.push_back(static_cast<uint32_t>(gpu.peek(W(reg::gpu::kCpApertureCntlHostA8xx))));
        return (uint64_t{addr} << 16) | index[addr]++;
      });
    }
  }
};

bool sequence(const std::vector<uint32_t>& words, uint32_t count, uint32_t addr) {
  for (uint32_t i = 0; i < count; ++i)
    if (words[i] != ((addr << 16) | i)) return false;
  return true;
}

void test_counts() {
  World a650(0x06050002), a740(0x43050a01), a702(0x07000200), a830(0x44050001);
  CHECK(cp_debug_port_words(a650.map, a650.info, CpDebugPort::SqeStat) == 0x33);
  CHECK(cp_debug_port_words(a740.map, a740.info, CpDebugPort::SqeStat) == 0x40);
  CHECK(cp_debug_port_words(a740.map, a740.info, CpDebugPort::BvUcodeDbg) == 0x8000);
  CHECK(cp_debug_port_words(a650.map, a650.info, CpDebugPort::MemPool) == 0x2060);
  CHECK(cp_debug_port_words(a740.map, a740.info, CpDebugPort::BvMemPool) == 0x2200);
  CHECK(cp_debug_port_words(a650.map, a650.info, CpDebugPort::BvSqeStat) == 0);   // no BV on A6xx
  CHECK(cp_debug_port_words(a702.map, a702.info, CpDebugPort::LpacSqeStat) == 0);  // nor on the A702
  CHECK(cp_debug_port_words(a830.map, a830.info, CpDebugPort::SqeStat) == 0);      // A8xx: per-pipe ports only
  // ROQ size from the hardware.
  a650.gpu.poke(W(kCpRoqThresholds2A6xx), 0x02000140);
  CHECK(cp_debug_port_words(a650.map, a650.info, CpDebugPort::Roq) == (0x02000140u >> 14));
  CHECK(cp_debug_port_words(a740.map, a740.info, CpDebugPort::Roq) == 0x80);
  CHECK(a740.gpu.writes_to(W(0x910)) == std::vector<uint64_t>({kUcodeDbgRoqThresholds}));
  CHECK(aperture_value(Generation::A7xx, CpPipe::Bv) == 0x2000 && aperture_value(Generation::A8xx, CpPipe::DdeBv) == 0x7000);
  CHECK(aperture_value(Generation::A8xx, CpPipe::Lpac, 2) == ((3u << 12) | (2u << 16) | (1u << 23)));
}

void test_reads() {
  {
    World w(0x43050a01);
    std::vector<uint32_t> out(0x8000);
    uint32_t words = 0;
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::SqeStat, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::Ok);
    CHECK(words == 0x40 && sequence(out, 0x40, 0x908) && w.gpu.writes_to(W(0x908)) == std::vector<uint64_t>({0}));
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::LpacUcodeDbg, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::Ok);
    CHECK(words == 0x8000 && sequence(out, 0x8000, 0xb27));
    // The BR and BV pools with CHICKEN_DBG (and the BV copy) bit 2 set around them, and cleared afterwards.
    w.gpu.poke(W(reg::gpu::kCpChickenDbg), 0x1);
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::BvMemPool, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::Ok);
    CHECK(words == 0x2200 && sequence(out, 0x2200, 0xa96));
    CHECK(w.gpu.peek(W(reg::gpu::kCpChickenDbg)) == 1 && w.gpu.writes_to(W(kCpBvChickenDbg)) == std::vector<uint64_t>({4, 0}));
    // Too small an output: nothing read.
    w.gpu.clear_log();
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::MemPool, ArrayView<uint32_t>(out.data(), 0x21ff), &words) == CpDebugStatus::TooSmall);
    CHECK(words == 0 && w.gpu.write_count() == 0);
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::Roq, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::Ok && words == 0x80);
  }
  {
    // A640: MEM_POOL_SIZE saved, zeroed, restored, and put in word 0x2000.
    World w(0x06040001);
    w.gpu.poke(W(reg::gpu::kCpMemPoolSize), 0x80);
    std::vector<uint32_t> out(0x2060);
    uint32_t words = 0;
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::MemPool, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::Ok);
    CHECK(words == 0x2060 && sequence(out, 0x2000, 0x90e) && out[0x2000] == 0x80 && out[0x2001] == ((0x90eu << 16) | 0x2001));
    CHECK(w.gpu.writes_to(W(reg::gpu::kCpMemPoolSize)) == std::vector<uint64_t>({0, 0x80}));
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::BvMemPool, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::NoSuchPort);
  }
  {
    // A650: CHICKEN_DBG instead.
    World w(0x06050002);
    std::vector<uint32_t> out(0x2060);
    uint32_t words = 0;
    CHECK(read_cp_debug_port(w.map, w.info, CpDebugPort::MemPool, ArrayView<uint32_t>(out.data(), out.size()), &words) == CpDebugStatus::Ok);
    CHECK(sequence(out, 0x2060, 0x90e) && w.gpu.writes_to(W(reg::gpu::kCpMemPoolSize)).empty());
  }
  {
    // A8xx: the pipe selected through the aperture during the read, and cleared after.
    World w(0x44050001);
    std::vector<uint32_t> out(0x40);
    CHECK(read_pipe_port(w.map, w.info, CpDebugPort::SqeStat, CpPipe::Bv, ArrayView<uint32_t>(out.data(), out.size())) == CpDebugStatus::Ok);
    CHECK(sequence(out, 0x40, 0x8f0) && w.aperture_during_read.size() == 0x40 && w.aperture_during_read[0] == 0x2000);
    CHECK(w.gpu.writes_to(W(reg::gpu::kCpApertureCntlHostA8xx)) == std::vector<uint64_t>({0x2000, 0}));
    CHECK(read_pipe_port(w.map, w.info, CpDebugPort::MemPool, CpPipe::Br, ArrayView<uint32_t>(out.data(), out.size())) == CpDebugStatus::Ok);
    CHECK(w.gpu.writes_to(W(kCpChickenDbgPipe)) == std::vector<uint64_t>({4, 0}));
    CHECK(read_pipe_port(w.map, w.info, CpDebugPort::BvSqeStat, CpPipe::Br, ArrayView<uint32_t>(out.data(), out.size())) == CpDebugStatus::NoSuchPort);
    World a740(0x43050a01);
    CHECK(read_pipe_port(a740.map, a740.info, CpDebugPort::SqeStat, CpPipe::Br, ArrayView<uint32_t>(out.data(), out.size())) == CpDebugStatus::NoSuchPort);
  }
}

}  // namespace

int main() {
  test_counts();
  test_reads();
  if (g_failed) {
    printf("AdrenoGmuCpDebugTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuCpDebugTest: all passed\n");
  return 0;
}
