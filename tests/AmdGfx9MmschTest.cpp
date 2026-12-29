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

// Host test of the Vega 10 VF's MMSCH 1.0 descriptor table and start (docs/Hardware/AMD/Vega.md 13.2a). The table is run through a
// model of the MMSCH (the four command types of 13.2a applied to a register map) to check the register state each engine's list
// leaves, next to exact checks of the header, the command encoding and the order of the steps. Failure paths: another chip, every
// truncated buffer size, bad ring sizes and addresses, a second append, a harvested UVD, a bit-flipped command type in the model, the
// start's alignment, empty-table and time-out cases, and an answer that arrives late.
#include <stdio.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Mmsch.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t U = mmsch::kVega10UvdSegment1;
constexpr uint32_t V = mmsch::kVega10VceSegment0;

// A model of the MMSCH executing one engine's list: writes, read-modify-writes ((old & mask) | data) and polls against `regs`.
// `on_poll` lets the test play the firmware (it is called before a poll's condition is checked).
struct MmschModel {
  std::map<uint32_t, uint32_t> regs;
  std::vector<uint32_t> order;        // registers touched, in order
  std::vector<std::pair<uint32_t, uint32_t>> polls;
  std::function<void(uint32_t)> on_poll;
  bool bad_command = false;
  bool poll_failed = false;
  bool ended = false;

  // Runs `size` dwords from `offset`; returns the dwords consumed.
  uint32_t run(const std::vector<uint32_t>& table, uint32_t offset, uint32_t size) {
    uint32_t i = offset;
    const uint32_t limit = offset + size;
    auto next = [&](uint32_t* out) {
      if (i >= limit) return false;
      *out = table[i++];
      return true;
    };
    uint32_t header;
    while (next(&header)) {
      const uint32_t type = header >> 28;
      const uint32_t reg = header & 0x0FFFFFFFu;
      uint32_t a = 0, b = 0;
      switch (type) {
        case 0x0:
          if (!next(&a)) { bad_command = true; return i - offset; }
          regs[reg] = a;
          order.push_back(reg);
          break;
        case 0x2:
          if (!next(&a) || !next(&b)) { bad_command = true; return i - offset; }
          if (on_poll) on_poll(reg);
          polls.push_back({reg, a});
          if ((regs[reg] & a) != b) poll_failed = true;
          break;
        case 0x3:
          if (!next(&a) || !next(&b)) { bad_command = true; return i - offset; }
          regs[reg] = (regs[reg] & b) | a;   // data, then the mask of bits to keep
          order.push_back(reg);
          break;
        case 0xF:
          ended = true;
          return i - offset;
        default:
          bad_command = true;
          return i - offset;
      }
    }
    return i - offset;
  }
};

MmschUvdParams uvd_params(bool psp) {
  MmschUvdParams p;
  p.psp_loaded = psp;
  p.firmware_tmr_address = 0x0000'00F4'1230'0000ull;
  p.buffer_address = 0x0000'0080'0010'0000ull;
  p.firmware_bytes = 0x3F000;                 // + 4 rounds up to 0x40000
  p.encode_ring_address = 0x0000'0080'0200'0000ull;
  p.encode_ring_bytes = 0x4000;
  return p;
}

MmschVceParams vce_params(bool psp) {
  MmschVceParams p;
  p.psp_loaded = psp;
  p.firmware_tmr_address = 0x0000'1234'5678'9A00ull;
  p.buffer_address = 0x0000'00AB'CDEF'0000ull;
  p.ring_address = 0x0000'0080'0300'0000ull;
  p.ring_bytes = 0x1000;
  return p;
}

void test_header_and_order() {
  std::vector<uint32_t> buffer(1024, 0xDEADBEEF);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(table.reset() == MmschStatus::kOk);
  CHECK_EQ(buffer[0], 1);
  CHECK_EQ(buffer[1], 8);
  for (uint32_t i = 2; i < 8; ++i) CHECK_EQ(buffer[i], 0);
  CHECK_EQ(table.total_dwords(), 8);

  CHECK(table.append_uvd(uvd_params(false)) == MmschStatus::kOk);
  const uint32_t uvd_size = buffer[mmsch::kHeaderUvdTableSize];
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableOffset], 8);
  CHECK_EQ(table.total_dwords(), 8 + uvd_size);
  CHECK(table.append_vce(vce_params(false)) == MmschStatus::kOk);
  // The second engine starts where the first ended.
  CHECK_EQ(buffer[mmsch::kHeaderVceTableOffset], 8 + uvd_size);
  const uint32_t vce_size = buffer[mmsch::kHeaderVceTableSize];
  CHECK_EQ(table.total_dwords(), 8 + uvd_size + vce_size);
  // Each list ends with the end command.
  CHECK_EQ(buffer[8 + uvd_size - 1], 0xF0000000u);
  CHECK_EQ(buffer[8 + uvd_size + vce_size - 1], 0xF0000000u);
  // The first UVD command: RMW UVD_STATUS, data 0x4, mask 0xFFFFFFFF.
  CHECK_EQ(buffer[8], 0x30000000u | (U + uvd7_reg::kStatus));
  CHECK_EQ(buffer[9], 0x4);
  CHECK_EQ(buffer[10], 0xFFFFFFFFu);
  // Second append is refused, the header kept.
  CHECK(table.append_uvd(uvd_params(false)) == MmschStatus::kAlreadyAppended);
  CHECK(table.append_vce(vce_params(false)) == MmschStatus::kAlreadyAppended);
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableSize], uvd_size);

  // VCE first, UVD second (the other append order).
  AmdGfx9MmschTable other(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(other.append_vce(vce_params(true)) == MmschStatus::kOk);   // the first append writes the header itself
  CHECK_EQ(buffer[0], 1);
  CHECK_EQ(buffer[mmsch::kHeaderVceTableOffset], 8);
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableOffset], 0);
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableSize], 0);
  const uint32_t first = buffer[mmsch::kHeaderVceTableSize];
  CHECK(other.append_uvd(uvd_params(true)) == MmschStatus::kOk);
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableOffset], 8 + first);
}

void test_uvd_state(bool psp) {
  std::vector<uint32_t> buffer(512, 0);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const MmschUvdParams p = uvd_params(psp);
  CHECK(table.append_uvd(p) == MmschStatus::kOk);
  MmschModel m;
  m.regs[U + uvd7_reg::kStatus] = 0x100;                       // AVP_BUSY, kept by the first RMW
  m.regs[U + uvd7_reg::kCgcCtrl] = 0xFFFFFFFFu;
  m.regs[U + uvd7_reg::kMastintEn] = 0x10;
  m.regs[U + uvd7_reg::kLmiCtrl2] = 0x3;
  bool status_was_init = false;
  m.on_poll = [&](uint32_t reg) {
    if (reg == U + uvd7_reg::kStatus) {
      status_was_init = (m.regs[reg] & 0x4) == 0;   // step 5 cleared the init report before the boot
      m.regs[reg] |= 0x2;                            // the VCPU reports ready
    }
  };
  const uint32_t consumed = m.run(buffer, buffer[mmsch::kHeaderUvdTableOffset], buffer[mmsch::kHeaderUvdTableSize]);
  CHECK_EQ(consumed, buffer[mmsch::kHeaderUvdTableSize]);
  CHECK(m.ended);
  CHECK(!m.bad_command);
  CHECK(!m.poll_failed);
  CHECK(status_was_init);
  CHECK_EQ(m.polls.size(), 1);

  const uint32_t fw = 0x40000;
  if (psp) {
    CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCacheBarLow], 0x12300000u);
    CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCacheBarHigh], 0xF4);
    CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheOffset0], 0);
    CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCache1BarLow], 0x00100000u);
  } else {
    CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCacheBarLow], 0x00100000u);
    CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCacheBarHigh], 0x80);
    CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheOffset0], 32);   // 256 >> 3
    CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCache1BarLow], 0x00100000u + fw);
  }
  const uint32_t heap_low = psp ? 0x00100000u : 0x00100000u + fw;
  CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheSize0], fw);
  CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCache1BarHigh], 0x80);
  CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheOffset1], 1u << 21);
  CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheSize1], 256 * 1024);
  CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCache2BarLow], heap_low + 256 * 1024);
  CHECK_EQ(m.regs[U + uvd7_reg::kLmiVcpuCache2BarHigh], 0x80);
  CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheOffset2], 2u << 21);
  CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCacheSize2], 200 * 1024 + 40 * 50 * 1024);
  CHECK_EQ(m.regs[U + uvd7_reg::kGpScratch4], 40);
  CHECK_EQ(m.regs[U + uvd7_reg::kCgcCtrl], 0xFFFFFFFEu);           // DYN_CLOCK_MODE off, the rest kept
  CHECK_EQ(m.regs[U + uvd7_reg::kMastintEn], 0x16);                // VCPU and SYS on, bit 4 kept
  CHECK_EQ(m.regs[U + uvd7_reg::kLmiCtrl2], 0x3);                  // UMC arbiter stalled, then released
  CHECK_EQ(m.regs[U + uvd7_reg::kLmiCtrl], 0x302340);
  CHECK_EQ(m.regs[U + uvd7_reg::kVcpuCntl], 0x200);
  CHECK_EQ(m.regs[U + uvd7_reg::kSoftReset], 0);
  CHECK_EQ(m.regs[U + uvd7_reg::kRbcRbCntl], 14u | (1u << 16));    // log2(0x4000)
  CHECK_EQ(m.regs[U + uvd7_reg::kRbBaseLo], 0x02000000u);
  CHECK_EQ(m.regs[U + uvd7_reg::kRbBaseHi], 0x80);
  CHECK_EQ(m.regs[U + uvd7_reg::kRbSize], 0x1000);
  CHECK_EQ(m.regs[U + uvd7_reg::kStatus], 0x102);                  // init report cleared, ready set, AVP_BUSY kept

  // UVD_SOFT_RESET goes 0x20EF, 0x8, then 0 (the VCPU boot), and LMI_CTRL is written between the first two.
  std::vector<uint32_t> resets;
  for (uint32_t i = 8; i + 1 < buffer.size(); ++i) {
    if (buffer[i] == (U + uvd7_reg::kSoftReset)) resets.push_back(buffer[i + 1]);
  }
  CHECK(resets == std::vector<uint32_t>({0x20EF, 0x8, 0x0}));
}

void test_vce_state(bool psp) {
  std::vector<uint32_t> buffer(512, 0);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  const MmschVceParams p = vce_params(psp);
  CHECK(table.append_vce(p) == MmschStatus::kOk);
  MmschModel m;
  m.regs[V + vce4_reg::kLmiCacheCtrl] = 0x3;
  m.regs[V + vce4_reg::kLmiCtrl2] = 0x10F;
  m.regs[V + vce4_reg::kSysIntEn] = 0x1;
  m.regs[V + vce4_reg::kVcpuCntl] = 0x200000 | 0x2;
  m.regs[V + vce4_reg::kSoftReset] = 0x3;
  m.on_poll = [&](uint32_t reg) {
    if (reg == V + vce4_reg::kStatus) m.regs[reg] |= 0x2;
  };
  CHECK_EQ(m.run(buffer, buffer[mmsch::kHeaderVceTableOffset], buffer[mmsch::kHeaderVceTableSize]),
           buffer[mmsch::kHeaderVceTableSize]);
  CHECK(m.ended && !m.bad_command && !m.poll_failed);
  CHECK_EQ(m.regs[V + vce4_reg::kRbBaseLo], 0x03000000u);
  CHECK_EQ(m.regs[V + vce4_reg::kRbBaseHi], 0x80);
  CHECK_EQ(m.regs[V + vce4_reg::kRbSize], 0x400);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiCtrl], 0x398000);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiCacheCtrl], 0x2);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiSwapCntl], 0);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiSwapCntl1], 0);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiVmCtrl], 0);
  const uint64_t w0 = psp ? p.firmware_tmr_address : p.buffer_address;
  CHECK_EQ(m.regs[V + vce4_reg::kLmiVcpuCache40BitBar0], static_cast<uint32_t>(w0 >> 8));
  CHECK_EQ(m.regs[V + vce4_reg::kLmiVcpuCache64BitBar0], (w0 >> 40) & 0xFF);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiVcpuCache40BitBar1], static_cast<uint32_t>(p.buffer_address >> 8));
  CHECK_EQ(m.regs[V + vce4_reg::kLmiVcpuCache64BitBar1], 0);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiVcpuCache40BitBar2], static_cast<uint32_t>(p.buffer_address >> 8));
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCacheOffset0], psp ? 0 : 256);
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCacheSize0], 384 * 1024);
  const uint32_t off1 = psp ? 0 : 256 + 384 * 1024;
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCacheOffset1], off1 | (1u << 24));
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCacheSize1], 64 * 1024);
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCacheOffset2], (off1 + 64 * 1024) | (2u << 24));
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCacheSize2], 308 * 1024);
  CHECK_EQ(m.regs[V + vce4_reg::kLmiCtrl2], 0x0F);
  CHECK_EQ(m.regs[V + vce4_reg::kSysIntEn], 0x8);                  // mask 0x8 keeps only the trap enable
  CHECK_EQ(m.regs[V + vce4_reg::kVcpuCntl], 0x3);                  // CLK_EN on, bit 21 cleared, ED_ENABLE kept
  CHECK_EQ(m.regs[V + vce4_reg::kSoftReset], 0x2);                 // ECPU out of reset
  CHECK_EQ(m.regs[V + vce4_reg::kStatus] & 1, 0);                  // busy cleared at the end

  // The step 5 VCE_STATUS entry carries data ~JOB_BUSY, mask JOB_BUSY, as 13.2a lists them.
  bool found = false;
  for (uint32_t i = 8; i + 2 < buffer.size(); ++i) {
    if (buffer[i] == (0x30000000u | (V + vce4_reg::kStatus)) && buffer[i + 1] == 0xFFFFFFFEu && buffer[i + 2] == 0x1) found = true;
  }
  CHECK(found);
}

void test_truncation() {
  // Every buffer shorter than the full table fails with kNoSpace and leaves the header and the committed part unchanged.
  std::vector<uint32_t> full(512, 0);
  AmdGfx9MmschTable reference(Chip::kVega10, ArrayView<uint32_t>(full.data(), full.size()));
  CHECK(reference.append_uvd(uvd_params(false)) == MmschStatus::kOk);
  CHECK(reference.append_vce(vce_params(false)) == MmschStatus::kOk);
  const uint32_t uvd_end = 8 + full[mmsch::kHeaderUvdTableSize];
  const uint32_t total = reference.total_dwords();
  for (uint32_t size = 0; size < total; ++size) {
    std::vector<uint32_t> buffer(size, 0);
    AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    const MmschStatus u = table.append_uvd(uvd_params(false));
    if (size < uvd_end) {
      CHECK(u == MmschStatus::kNoSpace);
      CHECK(!table.has_uvd());
      if (size >= 8) {
        CHECK_EQ(buffer[mmsch::kHeaderUvdTableSize], 0);
        CHECK_EQ(table.total_dwords(), 8);
      }
      continue;
    }
    CHECK(u == MmschStatus::kOk);
    CHECK(table.append_vce(vce_params(false)) == MmschStatus::kNoSpace);
    CHECK(!table.has_vce());
    CHECK_EQ(buffer[mmsch::kHeaderVceTableSize], 0);
    CHECK_EQ(buffer[mmsch::kHeaderVceTableOffset], 0);
    CHECK_EQ(table.total_dwords(), uvd_end);
  }
  // Exactly enough space works and matches the reference dword for dword.
  std::vector<uint32_t> exact(total, 0);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(exact.data(), exact.size()));
  CHECK(table.append_uvd(uvd_params(false)) == MmschStatus::kOk);
  CHECK(table.append_vce(vce_params(false)) == MmschStatus::kOk);
  bool same = true;
  for (uint32_t i = 0; i < total; ++i) same &= exact[i] == full[i];
  CHECK(same);
}

void test_bit_flips() {
  // A flipped bit in a command type makes the model stop with a bad command or change the command's meaning; a flip in the
  // register field moves the access. The builder's output is the reference: every flip is detected as a difference.
  std::vector<uint32_t> buffer(512, 0);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(table.append_uvd(uvd_params(true)) == MmschStatus::kOk);
  const uint32_t off = buffer[mmsch::kHeaderUvdTableOffset];
  const uint32_t size = buffer[mmsch::kHeaderUvdTableSize];
  MmschModel clean;
  clean.on_poll = [&](uint32_t reg) { clean.regs[reg] |= 0x2; };
  clean.run(buffer, off, size);
  int detected = 0, flips = 0;
  for (uint32_t bit = 28; bit < 32; ++bit) {
    std::vector<uint32_t> copy = buffer;
    copy[off] ^= 1u << bit;   // the first command's type
    MmschModel m;
    m.on_poll = [&](uint32_t reg) { m.regs[reg] |= 0x2; };
    m.run(copy, off, size);
    ++flips;
    detected += (m.bad_command || !m.ended || m.regs != clean.regs || m.order != clean.order) ? 1 : 0;
  }
  CHECK_EQ(detected, flips);
}

void test_bad_inputs() {
  std::vector<uint32_t> buffer(512, 0);
  for (Chip chip : {Chip::kVega12, Chip::kVega20, Chip::kRaven, Chip::kArcturus}) {
    AmdGfx9MmschTable table(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    CHECK(table.reset() == MmschStatus::kUnsupportedChip);
    CHECK(table.append_uvd(uvd_params(true)) == MmschStatus::kUnsupportedChip);
    CHECK(table.append_vce(vce_params(true)) == MmschStatus::kUnsupportedChip);
  }
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  for (uint32_t bytes : {0u, 32u, 0x3000u, 0x2000001u, 1u << 25}) {
    MmschUvdParams u = uvd_params(true);
    u.encode_ring_bytes = bytes;
    CHECK(table.append_uvd(u) == MmschStatus::kBadValue);
    MmschVceParams v = vce_params(true);
    v.ring_bytes = bytes;
    CHECK(table.append_vce(v) == MmschStatus::kBadValue);
  }
  MmschUvdParams u = uvd_params(false);
  u.encode_ring_address += 0x20;
  CHECK(table.append_uvd(u) == MmschStatus::kBadValue);
  MmschVceParams v = vce_params(false);
  v.ring_address += 4;
  CHECK(table.append_vce(v) == MmschStatus::kBadValue);
  u = uvd_params(false);
  u.firmware_bytes = 0;
  CHECK(table.append_uvd(u) == MmschStatus::kBadValue);
  u.firmware_bytes = 0x1FFFFC;   // + 4 rounds past SIZE0's 21 bits
  CHECK(table.append_uvd(u) == MmschStatus::kBadValue);
  u.firmware_bytes = 0xFFFFFFFFu;
  CHECK(table.append_uvd(u) == MmschStatus::kBadValue);
  CHECK(!table.has_uvd() && !table.has_vce());
  CHECK_EQ(table.total_dwords(), 8);
  // A rejected UVD can be retried with good values.
  CHECK(table.append_uvd(uvd_params(false)) == MmschStatus::kOk);
}

void test_harvested() {
  std::vector<uint32_t> buffer(512, 0x55555555);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  MmschUvdParams u = uvd_params(false);
  u.harvested = true;
  u.encode_ring_bytes = 0;   // not looked at for a harvested instance
  CHECK(table.append_uvd(u) == MmschStatus::kOk);
  CHECK(table.has_uvd());
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableOffset], 8);
  CHECK_EQ(buffer[mmsch::kHeaderUvdTableSize], 0);
  CHECK_EQ(table.total_dwords(), 8);
  CHECK_EQ(buffer[8], 0x55555555u);   // nothing written
  CHECK(table.append_vce(vce_params(false)) == MmschStatus::kOk);
  CHECK_EQ(buffer[mmsch::kHeaderVceTableOffset], 8);
}

class FakeRing final : public hardware::amd_gfx9::IMmschRingReset {
 public:
  explicit FakeRing(std::vector<std::string>* log) : log_(log) {}
  void zero_ring_pointers() override { log_->push_back("ring"); }

 private:
  std::vector<std::string>* log_;
};

constexpr uint64_t vb(uint32_t reg) { return 4 * uint64_t{V + reg}; }

void test_start() {
  std::vector<uint32_t> buffer(512, 0);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(table.append_uvd(uvd_params(true)) == MmschStatus::kOk);
  CHECK(table.append_vce(vce_params(true)) == MmschStatus::kOk);

  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
  std::vector<std::string> log;
  FakeRing ring(&log);
  gpu.bar.define(vb(vce4_reg::kMmschVfVmid)).reset_value(0xA5);
  int resp_reads = 0;
  bool host_written = false;
  gpu.bar.define(vb(vce4_reg::kMmschVfMailboxHost)).on_write([&](uint64_t v) {
    host_written = v == mmsch::kMailboxHostStart;
    log.push_back("host");
  });
  gpu.bar.define(vb(vce4_reg::kMmschVfMailboxResp)).on_write([&](uint64_t) { log.push_back("resp=0"); }).on_read([&](uint64_t v) -> uint64_t {
    ++resp_reads;
    return (host_written && resp_reads > 5) ? 0x10000002u : v;
  });
  const uint64_t address = 0x0000'0081'2345'6740ull;
  CHECK(mmsch_start(mmio, table, address, ring) == MmschStatus::kOk);
  CHECK_EQ(gpu.bar.peek(vb(vce4_reg::kMmschVfCtxAddrLo)), 0x23456740u);
  CHECK_EQ(gpu.bar.peek(vb(vce4_reg::kMmschVfCtxAddrHi)), 0x81);
  CHECK_EQ(gpu.bar.peek(vb(vce4_reg::kMmschVfVmid)), 0xA0);   // VF_CTX_VMID cleared, GPCOM VMID kept
  CHECK_EQ(gpu.bar.peek(vb(vce4_reg::kMmschVfCtxSize)), table.total_dwords());
  CHECK(log == std::vector<std::string>({"resp=0", "ring", "host"}));
  CHECK_EQ(resp_reads, 6);
  CHECK_EQ(time.total_delay_us(), 50);
  // The order of the register writes.
  CHECK(gpu.bar.wrote_in_order({{vb(vce4_reg::kMmschVfCtxAddrLo), 0x23456740u}, {vb(vce4_reg::kMmschVfCtxAddrHi), 0x81},
                                {vb(vce4_reg::kMmschVfVmid), 0xA0}, {vb(vce4_reg::kMmschVfCtxSize), table.total_dwords()},
                                {vb(vce4_reg::kMmschVfMailboxResp), 0}, {vb(vce4_reg::kMmschVfMailboxHost), 0x10000001u}}));
}

void test_start_failures() {
  std::vector<uint32_t> buffer(512, 0);
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
  std::vector<std::string> log;
  FakeRing ring(&log);

  AmdGfx9MmschTable empty(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(empty.reset() == MmschStatus::kOk);
  CHECK(mmsch_start(mmio, empty, 0x1000, ring) == MmschStatus::kNotBuilt);
  AmdGfx9MmschTable wrong(Chip::kVega20, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(mmsch_start(mmio, wrong, 0x1000, ring) == MmschStatus::kUnsupportedChip);
  AmdGfx9MmschTable table(Chip::kVega10, ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(table.append_vce(vce_params(false)) == MmschStatus::kOk);
  CHECK(mmsch_start(mmio, table, 0x1020, ring) == MmschStatus::kBadValue);
  CHECK_EQ(gpu.bar.write_count(), 0);
  CHECK(log.empty());

  // Only one of the two response bits: a time-out after 1000 polls 10 us apart.
  gpu.bar.define(vb(vce4_reg::kMmschVfMailboxResp)).on_read([](uint64_t) -> uint64_t { return 0x10000000u; });
  CHECK(mmsch_start(mmio, table, 0x1000, ring) == MmschStatus::kTimeout);
  CHECK_EQ(gpu.bar.read_count(vb(vce4_reg::kMmschVfMailboxResp)), 1000);
  CHECK_EQ(time.total_delay_us(), 10000);
  gpu.bar.define(vb(vce4_reg::kMmschVfMailboxResp)).on_read([](uint64_t) -> uint64_t { return 0x00000002u; });
  CHECK(mmsch_start(mmio, table, 0x1000, ring) == MmschStatus::kTimeout);
  // A device that answers all ones has fallen off the bus: that is not the MMSCH's answer.
  gpu.bar.define(vb(vce4_reg::kMmschVfMailboxResp)).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFFu; });
  CHECK(mmsch_start(mmio, table, 0x1000, ring) == MmschStatus::kDeviceLost);
}

}  // namespace

int main() {
  test_header_and_order();
  test_uvd_state(false);
  test_uvd_state(true);
  test_vce_state(false);
  test_vce_state(true);
  test_truncation();
  test_bit_flips();
  test_bad_inputs();
  test_harvested();
  test_start();
  test_start_failures();
  if (g_failed) {
    printf("AmdGfx9MmschTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdGfx9MmschTest: all passed\n");
  return 0;
}
