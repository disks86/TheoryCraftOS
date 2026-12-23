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

// The UVD block (RadeonKmsCore/AmdRadeonUvd, AmdRadeonUvdDpm) against docs/Hardware/AMD/RadeonKmsCore.md 13.1: the generations, chip
// ids, buffer size and cache windows worked out by hand for each generation, the resume, start and stop write sequences exactly, the
// VCPU wait running out (ten reset pulses) and coming up late, the chip fixes, every ring packet word by word, the bring-up order with
// the clocks and each of its failures, the kernel messages and the IB test on the made-up block of tests/FakeAmdRadeonUvd.hpp (also
// from four threads at once), the UPLL search at hand-computed points with the even rule, the handshake and its time-out, the clock
// gating of each family, and the CI and KV UVD DPM message orders with their failures.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdRadeonUvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvdCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvdDpm.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

namespace r = reg::r600d;

AmdRadeonChip chip_of(Family family, uint16_t device = 0x9400) { return AmdRadeonChip(family, flag::kPcie, device); }

UvdFirmware firmware_of(uint64_t bytes, std::vector<uint8_t>& storage, bool new_format = false, uint32_t sessions = 10) {
  storage.assign(bytes, 0);
  for (uint64_t i = 0; i < bytes; ++i) storage[i] = static_cast<uint8_t>(i ^ 0x5a);
  UvdFirmware f;
  f.image = ConstByteView(storage.data(), storage.size());
  f.new_format = new_format;
  f.max_sessions = sessions;
  return f;
}

void versions_and_ids() {
  CHECK(uvd_version(chip_of(Family::R600)) == UvdVersion::None);
  CHECK(uvd_version(chip_of(Family::RV610)) == UvdVersion::V1_0 && uvd_version(chip_of(Family::RV635)) == UvdVersion::V1_0);
  CHECK(uvd_version(chip_of(Family::RS780, 0x9610)) == UvdVersion::V1_0 && uvd_version(chip_of(Family::RS780, 0x9616)) == UvdVersion::None);
  CHECK(uvd_version(chip_of(Family::RV770)) == UvdVersion::V1_0);
  CHECK(uvd_version(chip_of(Family::RV730)) == UvdVersion::V2_2 && uvd_version(chip_of(Family::RV740)) == UvdVersion::V2_2);
  CHECK(uvd_version(chip_of(Family::Cedar)) == UvdVersion::V2_2 && uvd_version(chip_of(Family::Hemlock)) == UvdVersion::V2_2);
  CHECK(uvd_version(chip_of(Family::Palm)) == UvdVersion::V3_1 && uvd_version(chip_of(Family::Cayman)) == UvdVersion::V3_1);
  CHECK(uvd_version(chip_of(Family::Aruba)) == UvdVersion::V3_1 && uvd_version(chip_of(Family::Oland)) == UvdVersion::V3_1);
  CHECK(uvd_version(chip_of(Family::Hainan)) == UvdVersion::None);
  CHECK(uvd_version(chip_of(Family::Bonaire)) == UvdVersion::V4_2 && uvd_version(chip_of(Family::Mullins)) == UvdVersion::V4_2);
  CHECK(std::string(uvd_version_name(UvdVersion::V3_1)) == "3.1" && std::string(uvd_status_name(UvdStatus::NotResponding)) == "VCPU not responding");

  struct Id { Family family; uint32_t id; };
  static const Id kIds[] = {
      {Family::RV710, 0x01000005}, {Family::RV730, 0x01000006}, {Family::RV740, 0x01000007}, {Family::Cypress, 0x01000008},
      {Family::Hemlock, 0x01000008}, {Family::Juniper, 0x01000009}, {Family::Redwood, 0x0100000a}, {Family::Cedar, 0x0100000b},
      {Family::Sumo, 0x0100000c}, {Family::Sumo2, 0x0100000c}, {Family::Palm, 0x0100000e}, {Family::Cayman, 0x0100000f},
      {Family::Barts, 0x01000010}, {Family::Turks, 0x01000011}, {Family::Caicos, 0x01000012}, {Family::Tahiti, 0x01000014},
      {Family::Verde, 0x01000015}, {Family::Pitcairn, 0x01000016}, {Family::Oland, 0x01000016}, {Family::Aruba, 0x01000017},
  };
  for (const Id& e : kIds) {
    uint32_t id = 0;
    CHECK(uvd_chip_id(e.family, &id) && id == e.id);
  }
  uint32_t id = 0;
  CHECK(!uvd_chip_id(Family::RV610, &id) && !uvd_chip_id(Family::RV770, &id) && !uvd_chip_id(Family::Bonaire, &id));
}

void buffer_and_windows() {
  uint64_t bytes = 0;
  // page_align(100008) = 102400, + 200 KiB + 256 KiB + 10 * 50 KiB.
  CHECK(uvd_firmware_buffer_bytes(100000, 10, &bytes) && bytes == 102400 + 204800 + 262144 + 512000);
  CHECK(uvd_firmware_buffer_bytes(100000, 30, &bytes) && bytes == 102400 + 204800 + 262144 + 1536000);
  CHECK(!uvd_firmware_buffer_bytes(100000, 0, &bytes) && !uvd_firmware_buffer_bytes(100000, 31, &bytes));
  CHECK(!uvd_firmware_buffer_bytes(~0ull - 4, 10, &bytes));

  std::vector<uint8_t> storage;
  UvdFirmware f = firmware_of(100000, storage);
  UvdCacheWindows w;
  // 1.0: (0x10000000 >> 3) + 16, page_align(100000) >> 3 = 0x3200.
  CHECK(uvd_cache_windows(UvdVersion::V1_0, 0x10000000, f, &w));
  CHECK(w.registers == 0xf608 && w.offset[0] == 0x2000010 && w.size[0] == 0x3200);
  CHECK(w.offset[1] == 0x2003210 && w.size[1] == 0x8000 && w.offset[2] == 0x200b210 && w.size[2] == (204800 + 512000) / 8);
  CHECK(w.lmi_addr_ext == 0x1001 && w.lmi_ext40 == 0x80090000);
  // 2.2 and 3.1: no 16-unit skip, page_align(100004) >> 3; the rv770d.h range.
  CHECK(uvd_cache_windows(UvdVersion::V2_2, 0x10000000, f, &w) && w.registers == 0xf4d8 && w.offset[0] == 0x2000000 && w.size[0] == 0x3200);
  CHECK(uvd_cache_windows(UvdVersion::V3_1, 0x10000000, f, &w) && w.registers == 0xf4d8 && w.offset[1] == 0x2003200);
  // A firmware of exactly a page: 1.0 takes one page, later versions two (the + 4).
  UvdFirmware page = firmware_of(4096, storage);
  CHECK(uvd_cache_windows(UvdVersion::V1_0, 0, page, &w) && w.size[0] == 512);
  CHECK(uvd_cache_windows(UvdVersion::V2_2, 0, page, &w) && w.size[0] == 1024);
  // 4.2: the new-format image starts 0x200 bytes in; 30 sessions.
  UvdFirmware nf = firmware_of(100000, storage, true, 30);
  CHECK(uvd_cache_windows(UvdVersion::V4_2, 0x10000000, nf, &w) && w.registers == 0xf608 && w.offset[0] == 0x2000040);
  CHECK(w.size[2] == (204800 + 1536000) / 8);
  nf.new_format = false;
  CHECK(uvd_cache_windows(UvdVersion::V4_2, 0x10000000, nf, &w) && w.offset[0] == 0x2000000);
  // Address bits 39:28 and 39:32.
  CHECK(uvd_cache_windows(UvdVersion::V2_2, 0x130000000ull, f, &w) && w.lmi_addr_ext == 0x3003 && w.lmi_ext40 == 0x80090001);
  CHECK(!uvd_cache_windows(UvdVersion::None, 0, f, &w) && !uvd_cache_windows(UvdVersion::V2_2, 1ull << 40, f, &w));
  UvdFirmware empty;
  CHECK(!uvd_cache_windows(UvdVersion::V2_2, 0, empty, &w));
}

void resume_sequences() {
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV730));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    CHECK(uvd.resume() == UvdStatus::BadBuffer);   // no buffer yet
    b.make_buffer(uvd.buffer_bytes() - 1);
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::BadBuffer);
    b.make_buffer(uvd.buffer_bytes());
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress + 0x800) == UvdStatus::BadBuffer);   // not page aligned
    CHECK(uvd.set_buffer(b.buffer_view(), 0x0ffff000) == UvdStatus::BadBuffer);   // crosses a 256 MiB boundary
    CHECK(uvd.set_buffer(b.buffer_view(), 1ull << 40) == UvdStatus::BadBuffer);
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::Ok);
    CHECK(b.mmio.write_count() == 0);
    CHECK(uvd.resume() == UvdStatus::Ok);
    // 0x1000 bytes of firmware: window 0 = 0x2000000, size page_align(0x1004) >> 3 = 0x400.
    CHECK(b.mmio.wrote_exactly({{0xf4d8, 0x2000000}, {0xf4dc, 0x400}, {0xf4e0, 0x2000400}, {0xf4e4, 0x8000}, {0xf4e8, 0x2008400},
                                {0xf4ec, (204800 + 512000) / 8}, {0xf594, 0x1001}, {0xf498, 0x80090000}, {0xf4d4, 0x01000006}}));
    bool copied = true, cleared = true;
    for (uint64_t i = 0; i < b.buffer.size(); ++i) {
      if (i < b.firmware_image.size()) copied &= b.buffer[i] == b.firmware_image[i];
      else cleared &= b.buffer[i] == 0;
    }
    CHECK(copied && cleared);
    CHECK(uvd.message_address() == FakeAmdRadeonUvd::kFirmwareAddress + b.buffer.size() - 4096);
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV610));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.make_buffer(uvd.buffer_bytes());
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::Ok);
    CHECK(uvd.resume() == UvdStatus::Ok);
    const uint32_t first = uint32_t(b.firmware_image[0]) | uint32_t(b.firmware_image[1]) << 8 | uint32_t(b.firmware_image[2]) << 16 |
                           uint32_t(b.firmware_image[3]) << 24;
    CHECK(b.mmio.wrote_exactly({{0xf608, 0x2000010}, {0xf60c, 0x200}, {0xf610, 0x2000210}, {0xf614, 0x8000}, {0xf618, 0x2008210},
                                {0xf61c, (204800 + 512000) / 8}, {0xf594, 0x1001}, {0xf498, 0x80090000}, {0xf51c, first}}));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Bonaire, 0x6649));
    UvdFirmware f;
    b.set_firmware(&f);
    f.new_format = true;
    f.max_sessions = 30;
    AmdRadeonUvd uvd(b.access, f);
    b.make_buffer(uvd.buffer_bytes());
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::Ok);
    CHECK(uvd.resume() == UvdStatus::Ok);
    CHECK(b.mmio.writes().size() == 9 && b.mmio.writes()[0].offset == 0xf608 && b.mmio.writes()[0].value == 0x2000040);
    CHECK(b.mmio.writes()[8].offset == 0xf4e0 && b.mmio.writes()[8].value == 30);   // UVD_GP_SCRATCH4
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Hainan, 0x6660));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.make_buffer(0x200000);
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::Unsupported);
    CHECK(uvd.resume() == UvdStatus::Unsupported);
    uint32_t wptr = 0;
    CHECK(uvd.start(FakeAmdRadeonUvd::kRingAddress, 4096, &wptr) == UvdStatus::Unsupported && b.mmio.write_count() == 0);
  }
}

std::vector<W> start_writes(uint32_t rptr, uint64_t ring_address, uint32_t rb_cntl) {
  return {{0xf4a8, 0},        {0xf500, 0},        {0xf4f4, 0x100},     {0xf480, 0x8},  {0xf680, 0x20ef},     {0x0e60, 0x2},
          {0xf598, 0x302340}, {0xf5b4, 0},        {0xf5bc, 0},         {0xf5e4, 0x40c2040}, {0xf5e8, 0},     {0xf5ec, 0x40c2040},
          {0xf5f0, 0},        {0xf5f8, 0},        {0xf5f4, 0x88},      {0xf680, 0x8},  {0xf660, 0x200},      {0xf4f4, 0},
          {0xf480, 0},        {0xf680, 0},        {0xf500, 0x6},       {0xf6a4, 0x11010101}, {0xf698, 0},    {0xf498, uint32_t(0x80070000u | (ring_address >> 32))},
          {0xf690, 0},        {0xf694, rptr},     {0xf68c, uint32_t(ring_address)}, {0xf6a4, rb_cntl}};
}

void start_and_stop() {
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV730));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.mmio.poke(0x0e60, 0x40002);                 // UVD and BIF in system reset
    b.mmio.define(0xf690).script({0x40});         // the read pointer reads back 0x40 after the write of 0
    uint32_t wptr = 0;
    const uint64_t start_us = b.time.now_us();
    CHECK(uvd.start(0x100100000ull, 4096, &wptr) == UvdStatus::Ok && wptr == 0x40);
    CHECK(b.mmio.wrote_exactly(start_writes(0x40, 0x100100000ull, 0x1100010c)));
    CHECK(b.time.now_us() - start_us == 26000);   // 1 + 5 + 5 + 5 + 10 ms
    CHECK(b.status_reads == 1);
    b.mmio.clear_log();
    uvd.stop();
    CHECK(b.mmio.wrote_exactly({{0xf6a4, 0x11010101}, {0xf4f4, 0x100}, {0xf480, 0x8}, {0xf680, 0x8}, {0xf660, 0}, {0xf4f4, 0}, {0xf480, 0}}));
  }
  {
    // The VCPU never runs: ten attempts of 100 polls, a reset pulse after each, then the block is stopped.
    FakeAmdRadeonUvd b(chip_of(Family::Cedar, 0x68e0));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.vcpu_running = false;
    uint32_t wptr = 7;
    const uint64_t start_us = b.time.now_us();
    CHECK(uvd.start(FakeAmdRadeonUvd::kRingAddress, 4096, &wptr) == UvdStatus::NotResponding && wptr == 7);
    CHECK(b.status_reads == 1000);
    const std::vector<uint64_t> resets = b.mmio.writes_to(0xf680);
    // Start: all, VCPU, 0; ten pulses of VCPU then 0; the stop's VCPU.
    CHECK(resets.size() == 3 + 20 + 1 && resets.back() == 0x8);
    CHECK(b.mmio.writes().back().offset == 0xf480 && b.mmio.writes_to(0xf660).back() == 0);   // VCPU clock off
    CHECK(b.mmio.writes_to(0xf500).size() == 1);                                           // interrupts never enabled
    CHECK(b.mmio.writes_to(0xf6a4).size() == 1);                                           // the ring only held (by the stop)
    CHECK(b.time.now_us() - start_us == 26000 + 10 * (1000000 + 20000) + 6000);
  }
  {
    // Up during the third attempt: two pulses.
    FakeAmdRadeonUvd b(chip_of(Family::Cedar, 0x68e0));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.vcpu_after_reads = 250;
    uint32_t wptr = 0;
    CHECK(uvd.start(FakeAmdRadeonUvd::kRingAddress, 4096, &wptr) == UvdStatus::Ok);
    CHECK(b.status_reads == 251 && b.mmio.writes_to(0xf680).size() == 3 + 4);
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV730));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    uint32_t wptr = 0;
    CHECK(uvd.start(FakeAmdRadeonUvd::kRingAddress, 4096 + 4, &wptr) == UvdStatus::BadRing);
    CHECK(uvd.start(FakeAmdRadeonUvd::kRingAddress, 32, &wptr) == UvdStatus::BadRing);
    CHECK(uvd.start(FakeAmdRadeonUvd::kRingAddress + 2, 4096, &wptr) == UvdStatus::BadRing);
    CHECK(uvd.start(1ull << 40, 4096, &wptr) == UvdStatus::BadRing);
    CHECK(b.mmio.write_count() == 0);
  }
}

void chip_fixes() {
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV610));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    uvd.apply_chip_fixes();
    CHECK(b.mmio.wrote_exactly({{0x2000, 0}, {0x2000, 0x10}, {0x2348, 0x3f}, {0x2000, 0x1f}, {0xf660, 0x10}}));
    CHECK(!uvd.mirror_tiling(1, 2, 3));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV670));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.mmio.poke(0xf660, 0x200);
    uvd.apply_chip_fixes();
    CHECK(b.mmio.wrote_exactly({{0xf660, 0x210}}));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV730));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    uvd.apply_chip_fixes();
    CHECK(b.mmio.write_count() == 0);
    CHECK(uvd.mirror_tiling(0x11, 0x22, 0x33) && b.mmio.wrote_exactly({{0xef40, 0x11}, {0xef44, 0x22}, {0xef48, 0x33}}));
  }
}

// A ring whose read pointer stays at 0, to read back what the packets wrote.
struct StillRing final : IAmdRadeonRingHardware {
  uint32_t read_rptr() override { return 0; }
  void write_wptr(uint32_t) override {}
};

std::vector<uint32_t> emitted(uint32_t words, const std::vector<uint32_t>& memory) { return std::vector<uint32_t>(memory.begin(), memory.begin() + words); }

void packets() {
  const uint32_t d0 = 0xef10 >> 2, d1 = 0xef14 >> 2, cmd = 0xef0c >> 2, ctx = 0xf6f4 >> 2;
  StillRing still;
  std::vector<uint32_t> memory(256, 0);
  AmdRadeonRing ring(still);
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), uvd_packet::kNop, 16));
  CHECK(uvd_packet::kNop == 0x3bff && uvd_packet::write_header(0xf6f4) == 0x3dbd);
  {
    AmdRadeonUvdPackets p(UvdVersion::V1_0, 0x1234567890ull);
    CHECK(!p.semaphores());
    CHECK(ring.try_allocate(16) == RingStatus::Ok);
    CHECK(!p.emit_semaphore(ring, RingIndex::Uvd, 0x1000, true) && ring.remaining() == 16);
    p.emit_fence(ring, RingIndex::Uvd, 0x1'0000'0007ull);
    CHECK(emitted(12, memory) == std::vector<uint32_t>({d0, 0x34567890, d1, 7, cmd, 0, d0, 0, d1, 0, cmd, 2}));
    ring.undo();
  }
  {
    AmdRadeonUvdPackets p(UvdVersion::V2_2, 0x1234567890ull);
    CHECK(p.semaphores());
    CHECK(ring.try_allocate(16) == RingStatus::Ok);
    p.emit_fence(ring, RingIndex::Uvd, 9);
    CHECK(emitted(14, memory) == std::vector<uint32_t>({ctx, 9, d0, 0x34567890, d1, 0x12, cmd, 0, d0, 0, d1, 0, cmd, 2}));
    ring.undo();
    CHECK(ring.try_allocate(16) == RingStatus::Ok);
    CHECK(p.emit_semaphore(ring, RingIndex::Uvd, 0x12'3456'7808ull, true));
    CHECK(emitted(6, memory) == std::vector<uint32_t>({0xef00 >> 2, (0x1234567808ull >> 3) & 0xfffff, 0xef04 >> 2,
                                                       (0x1234567808ull >> 23) & 0xfffff, 0xef08 >> 2, 1}));
    ring.undo();
    IbCall call;
    call.address = 0x1'0020'0100ull;
    call.words = 16;
    CHECK(ring.try_allocate(16) == RingStatus::Ok);
    p.emit_ib(ring, RingIndex::Uvd, call);
    CHECK(emitted(4, memory) == std::vector<uint32_t>({0xf684 >> 2, 0x00200100, 0xf688 >> 2, 16}));
    p.emit_vm_flush(ring, RingIndex::Uvd, 3, 0x1000);
    CHECK(p.refused_vm_flushes() == 1 && ring.remaining() == 12);   // nothing written
    ring.undo();
  }
  {
    AmdRadeonUvdPackets p(UvdVersion::V3_1, 0x1000);
    CHECK(ring.try_allocate(16) == RingStatus::Ok);
    CHECK(p.emit_semaphore(ring, RingIndex::Uvd, 0x2000, false) && memory[5] == 0x80);
    CHECK(p.emit_semaphore(ring, RingIndex::Uvd, 0x2000, true) && memory[11] == 0x81);
    CHECK(!p.emit_semaphore(ring, RingIndex::Uvd, 0x2000, true));   // only 4 words left
    ring.undo();
  }
}

struct Clocks final : IAmdRadeonUvdClocks {
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  int fail_at = -1;   // the call index that fails
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    calls.push_back({vclk, dclk});
    return static_cast<int>(calls.size()) - 1 != fail_at;
  }
};

struct UvdBoard {
  explicit UvdBoard(const AmdRadeonChip& chip, bool v10_fence = false)
      : uvd_fake(chip), packets(uvd_version(chip), v10_fence ? FakeAmdRadeonUvd::kFenceAddress : FakeAmdRadeonUvd::kFenceAddress),
        pool(arena), scheduler(chip, packets, pool, nullptr) {
    uvd_fake.set_firmware(&firmware);
    uvd = std::make_unique<AmdRadeonUvd>(uvd_fake.access, firmware);
    uvd_fake.make_buffer(uvd->buffer_bytes());
    CHECK(uvd->set_buffer(uvd_fake.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::Ok);
    CHECK(uvd_fake.init_ring());
    CHECK(pool.init(ArrayView<uint32_t>(uvd_fake.pool_memory.data(), uvd_fake.pool_memory.size()), FakeAmdRadeonUvd::kPoolAddress));
  }
  [[nodiscard]] UvdStatus bring_up() {
    const UvdStatus status = uvd->bring_up(uvd_fake.ring, FakeAmdRadeonUvd::kRingAddress, clocks);
    if (status == UvdStatus::Ok) scheduler.attach(RingIndex::Uvd, uvd_fake.ring, uvd_fake.fences);
    return status;
  }
  DmaArena arena;
  FakeAmdRadeonUvd uvd_fake;
  UvdFirmware firmware;
  AmdRadeonUvdPackets packets;
  AmdRadeonIbPool pool;
  AmdRadeonScheduler scheduler;
  Clocks clocks;
  std::unique_ptr<AmdRadeonUvd> uvd;
};

void bring_up() {
  {
    UvdBoard b(chip_of(Family::RV610));
    CHECK(b.bring_up() == UvdStatus::Ok);
    CHECK(b.clocks.calls == (std::vector<std::pair<uint32_t, uint32_t>>{{10000, 10000}, {0, 0}}));
    CHECK(b.uvd_fake.mmio.peek(r::kUvdContextId) == 0xdeadbeef);
    CHECK(b.uvd_fake.mmio.peek(r::kUvdSemaWaitFaultTimeoutCntl) == 0xfffff && b.uvd_fake.mmio.peek(r::kUvdSemaWaitIncompleteTimeoutCntl) == 0xfffff);
    CHECK(b.uvd_fake.mmio.peek(r::kUvdSemaSignalIncompleteTimeoutCntl) == 0xfffff && b.uvd_fake.mmio.peek(r::kUvdSemaTimeoutStatus) == 8);
    CHECK(b.uvd_fake.mmio.peek(r::kUvdSemaCntl) == 3);
    // The order: firmware (resume), start (the ring released last), the ring test value, then the chip fixes last.
    CHECK(b.uvd_fake.mmio.wrote_in_order({{0xf608, 0x2000010}, {0xf680, 0x20ef}, {0xf6a4, 0x1100010c}, {0xf6f4, 0xcafedead},
                                          {0x2000, 0}, {0x2000, 0x1f}, {0xf660, 0x210}}));
    CHECK(b.uvd_fake.mmio.writes().back().offset == 0xf660);
  }
  {
    UvdBoard b(chip_of(Family::RV740));
    CHECK(b.bring_up() == UvdStatus::Ok);
    CHECK(b.clocks.calls == (std::vector<std::pair<uint32_t, uint32_t>>{{53300, 40000}, {0, 0}}));
    CHECK(b.uvd_fake.mmio.writes_to(0x2000).empty());
  }
  {
    UvdBoard b(chip_of(Family::RV740));
    b.clocks.fail_at = 0;
    CHECK(b.bring_up() == UvdStatus::ClockFailed);
    CHECK(b.clocks.calls.size() == 2 && b.clocks.calls[1] == std::make_pair(0u, 0u));
    CHECK(b.uvd_fake.mmio.writes_to(0xf680).empty());   // never started
  }
  {
    UvdBoard b(chip_of(Family::Tahiti, 0x6798));
    b.uvd_fake.executes = false;   // the ring controller never fetches
    CHECK(b.bring_up() == UvdStatus::RingTestFailed);
    CHECK(b.uvd_fake.mmio.writes_to(0xf660).back() == 0 && b.clocks.calls.back() == std::make_pair(0u, 0u));
  }
  {
    UvdBoard b(chip_of(Family::Tahiti, 0x6798));
    b.uvd_fake.vcpu_running = false;
    CHECK(b.bring_up() == UvdStatus::NotResponding);
    CHECK(b.clocks.calls.back() == std::make_pair(0u, 0u));
  }
  {
    UvdBoard b(chip_of(Family::Tahiti, 0x6798));
    b.clocks.fail_at = 1;   // the clocks cannot be switched off
    CHECK(b.bring_up() == UvdStatus::ClockFailed);
    CHECK(b.uvd_fake.mmio.writes_to(0xf660).back() == 0);   // stopped again
  }
  {
    UvdBoard b(chip_of(Family::RV610));
    AmdRadeonRing unready(b.uvd_fake.ring_hw);
    CHECK(b.uvd->bring_up(unready, FakeAmdRadeonUvd::kRingAddress, b.clocks) == UvdStatus::BadRing && b.clocks.calls.empty());
  }
}

uint32_t le(const std::vector<uint8_t>& bytes, uint64_t at) {
  return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8 | uint32_t(bytes[at + 2]) << 16 | uint32_t(bytes[at + 3]) << 24;
}

void messages() {
  UvdBoard b(chip_of(Family::Cedar, 0x68e0));
  const uint64_t page = b.uvd_fake.buffer.size() - 4096;
  CHECK(b.uvd->write_message(uvd::kMessageCreate, 0x55));
  CHECK(le(b.uvd_fake.buffer, page) == 0xde4 && le(b.uvd_fake.buffer, page + 4) == 0 && le(b.uvd_fake.buffer, page + 8) == 0x55);
  CHECK(le(b.uvd_fake.buffer, page + 28) == 0x780 && le(b.uvd_fake.buffer, page + 32) == 0x440 && le(b.uvd_fake.buffer, page + 40) == 0x01b37000);
  bool rest_zero = true;
  for (uint64_t at = page + 12; at < page + 4096; at += 4) {
    if (at != page + 28 && at != page + 32 && at != page + 40) rest_zero &= le(b.uvd_fake.buffer, at) == 0;
  }
  CHECK(rest_zero);
  CHECK(b.uvd->write_message(uvd::kMessageDestroy, 0x55));
  CHECK(le(b.uvd_fake.buffer, page + 4) == 2 && le(b.uvd_fake.buffer, page + 28) == 0 && le(b.uvd_fake.buffer, page + 40) == 0);
  CHECK(!b.uvd->write_message(uvd::kMessageDecode, 1));

  std::vector<uint32_t> ib(16, 0xffffffff);
  CHECK(AmdRadeonUvd::write_message_ib(ArrayView<uint32_t>(ib.data(), ib.size()), 0x1'2345'6000ull) == 16);
  const uint32_t nop = 0xeffc >> 2;
  CHECK(ib == std::vector<uint32_t>({0xef10 >> 2, 0x23456000, 0xef14 >> 2, 1, 0xef0c >> 2, 0, nop, 0, nop, 0, nop, 0, nop, 0, nop, 0}));
  CHECK(AmdRadeonUvd::write_message_ib(ArrayView<uint32_t>(ib.data(), 15), 0) == 0);

  // The IB test on the running block: clocks up, create and destroy of handle 1, clocks down.
  CHECK(b.bring_up() == UvdStatus::Ok);
  b.clocks.calls.clear();
  CHECK(b.uvd->ib_test(b.scheduler, b.pool, b.clocks) == UvdStatus::Ok);
  CHECK(b.uvd_fake.messages() == std::vector<std::string>({"create 1", "destroy 1"}));
  CHECK(b.clocks.calls == (std::vector<std::pair<uint32_t, uint32_t>>{{53300, 40000}, {0, 0}}));
  CHECK(b.uvd_fake.trap_count() == 2 && b.pool.pending() <= 2);

  b.clocks.fail_at = static_cast<int>(b.clocks.calls.size());
  CHECK(b.uvd->ib_test(b.scheduler, b.pool, b.clocks) == UvdStatus::ClockFailed);
  CHECK(b.uvd_fake.messages().size() == 2);   // nothing sent
}

void message_failures() {
  {
    UvdBoard b(chip_of(Family::RV610));   // 1.0 fences
    CHECK(b.bring_up() == UvdStatus::Ok);
    CHECK(b.uvd->send_message(b.scheduler, b.pool, uvd::kMessageCreate, 3) == UvdStatus::Ok);
    CHECK(b.uvd_fake.messages() == std::vector<std::string>({"create 3"}));
  }
  {
    UvdBoard b(chip_of(Family::Cedar, 0x68e0));
    // Not attached to the scheduler: nothing can be scheduled, and the pool piece goes back.
    CHECK(b.uvd->send_message(b.scheduler, b.pool, uvd::kMessageCreate, 3) == UvdStatus::Failed);
    CHECK(b.pool.pending() == 0);
    CHECK(b.uvd->send_message(b.scheduler, b.pool, uvd::kMessageDecode, 3) == UvdStatus::BadBuffer);
  }
  {
    UvdBoard b(chip_of(Family::Cedar, 0x68e0));
    CHECK(b.bring_up() == UvdStatus::Ok);
    b.uvd_fake.drop_fences = true;   // the VCPU never completes the IB
    CHECK(b.uvd->send_message(b.scheduler, b.pool, uvd::kMessageCreate, 4) == UvdStatus::TimedOut);
  }
}

void message_threads() {
  UvdBoard b(chip_of(Family::Cayman, 0x6718));
  CHECK(b.bring_up() == UvdStatus::Ok);
  std::vector<std::thread> threads;
  int failures = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 8; ++i) {
        if (b.uvd->send_message(b.scheduler, b.pool, uvd::kMessageCreate, 100 + t * 10 + i) != UvdStatus::Ok) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failures == 0);
  const std::vector<std::string> log = b.uvd_fake.messages();
  CHECK(log.size() == 32);
  // Each message the VCPU read is the one its sender wrote: every handle exactly once.
  for (uint32_t t = 0; t < 4; ++t) {
    for (uint32_t i = 0; i < 8; ++i) {
      uint32_t seen = 0;
      for (const std::string& line : log) seen += line == "create " + std::to_string(100 + t * 10 + i);
      CHECK(seen == 1);
    }
  }
}

void upll() {
  UpllParameters p;
  UpllDividers d;
  // R6xx with a 27 MHz reference: divider 4, factor 5. 100 MHz at VCO 500 MHz: post dividers 5, feedback 50000 * 5 / 2700 = 92.
  CHECK(upll_parameters(chip_of(Family::RV630), 2700, &p) && p.reference_divider == 4 && p.fb_factor == 5 && p.fb_mask == 0xfff);
  CHECK(p.vco_min == 50000 && p.vco_max == 160000 && p.pd_min == 2 && p.pd_max == 30 && p.pd_even == 0xffffffffu && !p.fb_bit0);
  CHECK(upll_dividers(10000, 10000, 2700, p, &d) && d.feedback == 92 && d.vclk_divider == 5 && d.dclk_divider == 5);
  CHECK(upll_parameters(chip_of(Family::RS880, 0x9710), 10000, &p) && p.reference_divider == 34 && p.fb_factor == 35);
  CHECK(upll_dividers(10000, 10000, 10000, p, &d) && d.feedback == 175);
  // RV770 class: feedback 50000 * 43663 / 2700 = 808574, bit 0 set afterwards.
  CHECK(upll_parameters(chip_of(Family::RV740), 2700, &p) && p.fb_bit0 && p.pd_min == 1);
  CHECK(upll_dividers(10000, 10000, 2700, p, &d) && d.feedback == 808575 && d.vclk_divider == 5);
  // Evergreen: 500 MHz is exact at VCO 1500 MHz (dividers 3); 200 MHz needs an even divider above 5: VCO 1400 MHz would use 7, which
  // becomes 8 (175 MHz), so the exact VCO 1600 MHz with 8 wins.
  CHECK(upll_parameters(chip_of(Family::Juniper, 0x68b8), 2700, &p) && p.vco_min == 125000 && p.pd_even == 5 && p.pd_max == 128);
  CHECK(upll_dividers(50000, 50000, 2700, p, &d) && d.feedback == 910222 && d.vclk_divider == 3 && d.dclk_divider == 3);
  CHECK(upll_dividers(20000, 20000, 2700, p, &d) && d.feedback == 970903 && d.vclk_divider == 8 && d.dclk_divider == 8);
  // The decode clocks: whatever is chosen never runs a clock above its target.
  // The decode clocks: the chosen dividers keep both clocks at or below their targets, and any divider above 5 is even.
  CHECK(upll_dividers(53300, 40000, 2700, p, &d));
  {
    const uint64_t vco = uint64_t{d.feedback} * 2700 / 16384;   // (the feedback divider rounds down, so this is at most 100 low)
    CHECK(vco >= 125000 - 100 && vco <= 250000 && (vco + 100) / d.vclk_divider >= 53300 * 9 / 10 && vco / d.vclk_divider <= 53300);
    CHECK(vco / d.dclk_divider <= 40000 && (d.vclk_divider <= 5 || d.vclk_divider % 2 == 0) && (d.dclk_divider <= 5 || d.dclk_divider % 2 == 0));
  }
  CHECK(upll_parameters(chip_of(Family::Tahiti, 0x6798), 2700, &p) && p.fb_factor == 16384);
  // Nothing fits: a target above the VCO range, a feedback divider past the mask from the start, zero inputs.
  CHECK(upll_parameters(chip_of(Family::RV630), 2700, &p));
  CHECK(!upll_dividers(200000, 10000, 2700, p, &d) && !upll_dividers(10000, 10000, 10, p, &d));
  CHECK(!upll_dividers(0, 10000, 2700, p, &d) && !upll_dividers(10000, 0, 2700, p, &d) && !upll_dividers(10000, 10000, 0, p, &d));
  CHECK(!upll_parameters(chip_of(Family::R600), 2700, &p) && !upll_parameters(chip_of(Family::Bonaire, 0x6649), 2700, &p));

  uint32_t reg = 0;
  CHECK(upll_func_cntl_register(chip_of(Family::RV610), &reg) && reg == 0x7e0);
  CHECK(upll_func_cntl_register(chip_of(Family::RS880, 0x9710), &reg) && reg == 0x7e0);
  CHECK(upll_func_cntl_register(chip_of(Family::RV770), &reg) && reg == 0x718);
  CHECK(upll_func_cntl_register(chip_of(Family::Cayman, 0x6718), &reg) && reg == 0x718);
  CHECK(!upll_func_cntl_register(chip_of(Family::Aruba, 0x9900), &reg) && !upll_func_cntl_register(chip_of(Family::R600), &reg));

  {
    FakeAmdRadeonUvd b(chip_of(Family::Cedar, 0x68e0));
    b.mmio.poke(0x718, 0x8 | 0x4);
    b.mmio.define(0x718).on_write([&](uint64_t value) {
      if (value & 0x8) b.mmio.poke_bits(0x718, 0xc0000000u);
      else b.mmio.poke_bits(0x718, 0, 0xc0000000u);
    });
    const uint64_t start = b.time.now_us();
    CHECK(upll_control_request(b.access, 0x718));
    CHECK(b.mmio.wrote_exactly({{0x718, 0x4}, {0x718, 0xc}, {0x718, 0xc0000004u}}));
    CHECK(b.time.now_us() - start == 10000);
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Cedar, 0x68e0));
    b.mmio.define(0x718).on_write([&](uint64_t value) {
      if (value & 0x8) b.mmio.poke_bits(0x718, 0x40000000u);   // only one acknowledge ever comes
    });
    const uint64_t start = b.time.now_us();
    CHECK(!upll_control_request(b.access, 0x718));
    CHECK(b.mmio.read_count(0x718) == 3 + 100 && (b.mmio.writes().back().value & 0x8) == 0);
    CHECK(b.time.now_us() - start == 10000 + 100 * 10000);
  }
}

void clock_gating() {
  {
    FakeAmdRadeonUvd b(chip_of(Family::Tahiti, 0x6798));
    b.mmio.poke(0xf4b0, 0xffffffff);
    uvd_set_dcm(b.access, false);
    CHECK(b.mmio.wrote_exactly({{0xf4b0, 0xfffff907}, {0xf4a0, 0xc1}, {0xf4a4, 0}}));
    b.mmio.poke(0xf4b0, 0);
    b.mmio.clear_log();
    uvd_set_dcm(b.access, true);
    CHECK(b.mmio.wrote_exactly({{0xf4b0, 0x105}, {0xf4a0, 0xc1}, {0xf4a4, 0x1f}}));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Pitcairn, 0x6818));
    b.mmio.poke(0xf4a4, 0x10000);   // the context data the read returns
    CHECK(uvd_clock_gating(b.access, true) == UvdStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0xf4a0, 0xc0}, {0xf4a0, 0xc0}, {0xf4a4, 0x13fff}, {0xf4b0, 0x1}, {0x200, 0xc0030400}, {0x204, 0},
                                {0x200, 0xc0030401}, {0x204, 0}}));
    b.mmio.clear_log();
    CHECK(uvd_clock_gating(b.access, false) == UvdStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0xf4a0, 0xc0}, {0xf4a0, 0xc0}, {0xf4a4, 0x10000}, {0xf4b0, 0}, {0x200, 0xc0030400}, {0x204, 0xffffffff},
                                {0x200, 0xc0030401}, {0x204, 0xffffffff}}));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Kaveri, 0x1304));
    CHECK(uvd_clock_gating(b.access, true) == UvdStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0xf4a0, 0xc0}, {0xf4a4, 0xfff}, {0xf4b0, 0x1}}));
    b.mmio.clear_log();
    CHECK(uvd_clock_gating(b.access, false) == UvdStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{0xf4a0, 0xc0}, {0xf4a0, 0xc0}, {0xf4a4, 0}, {0xf4b0, 0}}));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Barts, 0x6738));
    CHECK(uvd_clock_gating(b.access, true) == UvdStatus::Ok && b.mmio.wrote_exactly({{0xf4a8, 0}}));
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::RV670));
    CHECK(uvd_clock_gating(b.access, true) == UvdStatus::Unsupported && b.mmio.write_count() == 0);
    FakeAmdRadeonUvd h(chip_of(Family::Hainan, 0x6660));
    CHECK(uvd_clock_gating(h.access, true) == UvdStatus::Unsupported && h.mmio.write_count() == 0);
  }
  CHECK(uvd_gating_before_internal(chip_of(Family::Verde, 0x6820)) && !uvd_gating_before_internal(chip_of(Family::Hawaii, 0x67b0)));
}

struct Smu final : IAmdRadeonSmu {
  std::vector<std::pair<uint32_t, uint32_t>> messages;   // (message, parameter or ~0)
  uint32_t sram = 0x12345678;
  uint32_t refuse = 0;   // a message number the SMU refuses
  bool refuse_sram = false;
  bool smc_message(uint32_t message) override {
    messages.push_back({message, ~0u});
    return message != refuse;
  }
  bool smc_message_with_parameter(uint32_t message, uint32_t parameter) override {
    messages.push_back({message, parameter});
    return message != refuse;
  }
  bool smc_read(uint32_t address, uint32_t* value) override {
    if (refuse_sram || address != kCiDpmTable475) return false;
    *value = sram;
    return true;
  }
  bool smc_write(uint32_t address, uint32_t value) override {
    if (refuse_sram || address != kCiDpmTable475) return false;
    sram = value;
    return true;
  }
};

void uvd_dpm() {
  CHECK(ci_uvd_boot_level(true, 5) == 0 && ci_uvd_boot_level(false, 0) == 0 && ci_uvd_boot_level(false, 5) == 4);
  const uint32_t volts[] = {900, 1000, 1100, 1200};
  const ArrayView<const uint32_t> levels(volts, 4);
  CHECK(ci_uvd_enabled_mask(levels, 1100, true) == 0x7 && ci_uvd_enabled_mask(levels, 1100, false) == 0x4);
  CHECK(ci_uvd_enabled_mask(levels, 1300, false) == 0x8 && ci_uvd_enabled_mask(levels, 800, true) == 0);
  {
    Smu smu;
    AmdRadeonCiUvdDpm dpm(0x7);
    CHECK(dpm.set_active(smu, true, 2, 0x7) == UvdStatus::Ok && dpm.active() && dpm.mclk_mask() == 0x6);
    CHECK(smu.sram == 0x02345678);
    CHECK(smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x12d, 0x7}, {0x146, 0x6}, {0x154, ~0u}}));
    smu.messages.clear();
    CHECK(dpm.set_active(smu, false, 0, 0) == UvdStatus::Ok && !dpm.active() && dpm.mclk_mask() == 0x7);
    CHECK(smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x146, 0x7}, {0x155, ~0u}}));
  }
  {
    Smu smu;
    AmdRadeonCiUvdDpm dpm(0x6);   // level 0 not enabled anyway: the memory mask is left alone
    CHECK(dpm.set_active(smu, true, 0, 0x1) == UvdStatus::Ok);
    CHECK(smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x12d, 0x1}, {0x154, ~0u}}));
    smu.messages.clear();
    CHECK(dpm.set_active(smu, false, 0, 0) == UvdStatus::Ok && smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x155, ~0u}}));
  }
  {
    Smu smu;
    smu.refuse = 0x146;
    AmdRadeonCiUvdDpm dpm(0x3);
    CHECK(dpm.set_active(smu, true, 0, 0x1) == UvdStatus::SmuFailed && dpm.mclk_mask() == 0x3 && !dpm.active());
    Smu sram;
    sram.refuse_sram = true;
    CHECK(dpm.set_active(sram, true, 0, 0x1) == UvdStatus::SmuFailed && sram.messages.empty());
  }
  CHECK(kv_uvd_dpm_mask(3, false) == 0x8 && kv_uvd_dpm_mask(3, true) == 0x1f);
  {
    FakeAmdRadeonUvd b(chip_of(Family::Kabini, 0x9830));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    b.make_buffer(uvd.buffer_bytes());
    CHECK(uvd.set_buffer(b.buffer_view(), FakeAmdRadeonUvd::kFirmwareAddress) == UvdStatus::Ok);
    CHECK(b.init_ring());
    Smu smu;
    KvUvdPowerGate state;
    state.ring = &b.ring;
    state.ring_address = FakeAmdRadeonUvd::kRingAddress;
    state.boot_level = 1;
    state.active_streams = 1;
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, true, state) == UvdStatus::Busy && smu.messages.empty() && b.mmio.write_count() == 0);
    state.active_streams = 0;
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, true, state) == UvdStatus::Ok);
    CHECK(smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x155, ~0u}, {0x60, ~0u}}));
    CHECK(b.mmio.wrote_in_order({{0xf6a4, 0x11010101}, {0xf660, 0}, {0xf4a4, 0}, {0xf4b0, 0}}));   // stop, then gating off
    smu.messages.clear();
    b.mmio.clear_log();
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, false, state) == UvdStatus::Ok);
    CHECK(smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x61, ~0u}, {0x12d, 0x2}, {0x154, ~0u}}));
    CHECK(b.mmio.wrote_in_order({{0xf608, 0x2000000}, {0xf680, 0x20ef}, {0xf6a4, 0x1100010c}, {0xf4a4, 0xfff}, {0xf4b0, 0x1}}));
    // The VCPU does not come up: powered off again.
    b.vcpu_running = false;
    smu.messages.clear();
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, false, state) == UvdStatus::NotResponding);
    CHECK(smu.messages == (std::vector<std::pair<uint32_t, uint32_t>>{{0x61, ~0u}, {0x60, ~0u}}));
    // The SMU refuses the enable: everything undone.
    b.vcpu_running = true;
    smu.messages.clear();
    smu.refuse = 0x154;
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, false, state) == UvdStatus::SmuFailed);
    CHECK(smu.messages.back() == std::make_pair(0x60u, ~0u) && b.mmio.writes_to(0xf660).back() == 0);
    smu.refuse = 0x61;
    smu.messages.clear();
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, false, state) == UvdStatus::SmuFailed && smu.messages.size() == 1);
    KvUvdPowerGate no_ring;
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, false, no_ring) == UvdStatus::BadRing);
  }
  {
    FakeAmdRadeonUvd b(chip_of(Family::Bonaire, 0x6649));
    UvdFirmware f;
    b.set_firmware(&f);
    AmdRadeonUvd uvd(b.access, f);
    Smu smu;
    KvUvdPowerGate state;
    CHECK(kv_uvd_power_gate(uvd, b.access, smu, true, state) == UvdStatus::Unsupported && smu.messages.empty());
  }
}

void close_client() {
  {
    UvdBoard b(chip_of(Family::Turks, 0x6740));
    CHECK(b.bring_up() == UvdStatus::Ok);
    AmdRadeonUvdSessions sessions(b.uvd->sessions());
    CHECK(sessions.create(3, 1, 0) == AmdRadeonUvdSessions::Result::Ok && sessions.create(5, 2, 0) == AmdRadeonUvdSessions::Result::Ok);
    CHECK(sessions.create(4, 1, 0) == AmdRadeonUvdSessions::Result::Ok);
    CHECK(uvd_close_client(*b.uvd, b.scheduler, b.pool, sessions, 1) == UvdStatus::Ok);
    CHECK(b.uvd_fake.messages() == std::vector<std::string>({"destroy 3", "destroy 4"}));
    CHECK(sessions.count() == 1 && sessions.find(5, 2) == AmdRadeonUvdSessions::Result::Ok);
    CHECK(uvd_close_client(*b.uvd, b.scheduler, b.pool, sessions, 9) == UvdStatus::Ok && b.uvd_fake.messages().size() == 2);
  }
  {
    // The block is not running: the messages fail, the handles are freed all the same (the client is gone).
    UvdBoard b(chip_of(Family::Turks, 0x6740));
    AmdRadeonUvdSessions sessions(10);
    CHECK(sessions.create(3, 1, 0) == AmdRadeonUvdSessions::Result::Ok && sessions.create(4, 1, 0) == AmdRadeonUvdSessions::Result::Ok);
    CHECK(uvd_close_client(*b.uvd, b.scheduler, b.pool, sessions, 1) == UvdStatus::Failed && sessions.count() == 0);
  }
}

}  // namespace

int main() {
  versions_and_ids();
  buffer_and_windows();
  resume_sequences();
  start_and_stop();
  chip_fixes();
  packets();
  bring_up();
  messages();
  message_failures();
  message_threads();
  close_client();
  upll();
  clock_gating();
  uvd_dpm();
  if (g_failed != 0) {
    printf("AmdRadeonUvdTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonUvdTest: all passed\n");
  return 0;
}
