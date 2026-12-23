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

// The VCE block (RadeonKmsCore/AmdRadeonVce) against docs/Hardware/AMD/RadeonKmsCore.md 13.2 and VideoCodecs.Legacy.md part 1: the
// versions and buffer sizes, the VCE 1.0 signature block placed byte by byte (and every truncation and a bit flip in each header word),
// the 1.0 resume write list with the signature check passing, rejected and timing out, the 2.0 resume, the start sequence with the
// firmware coming up late and never, every ring command word by word, the END ring test, the clock gating, and the idle timer (also
// from four threads).
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdRadeonVce.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

namespace s = reg::sid;
namespace c = reg::cikd;

AmdRadeonChip chip_of(Family family) { return AmdRadeonChip(family, flag::kPcie, 0x6798); }

void put32(std::vector<uint8_t>& out, uint64_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
uint32_t get32(const std::vector<uint8_t>& in, uint64_t at) {
  return uint32_t{in[at]} | uint32_t{in[at + 1]} << 8 | uint32_t{in[at + 2]} << 16 | uint32_t{in[at + 3]} << 24;
}

// A VCE 1.0 image: a signature block with entries for `ids` (key 0x100 + i, nonce 0x1000 * (i + 1) + w, signature 0x2000 * (i + 1) +
// w), then `code_bytes` bytes of code.
std::vector<uint8_t> vce1_image(const std::vector<uint32_t>& ids, uint32_t code_bytes) {
  std::vector<uint8_t> file(vce::kSignatureBlockBytes + code_bytes, 0);
  put32(file, 0, 0xffffffff);
  put32(file, 4, code_bytes);
  put32(file, 8, static_cast<uint32_t>(ids.size()));
  for (uint32_t i = 0; i < ids.size(); ++i) {
    const uint64_t at = 12 + 40 * i;
    put32(file, at, ids[i]);
    put32(file, at + 4, 0x100 + i);
    for (uint32_t w = 0; w < 4; ++w) put32(file, at + 8 + 4 * w, 0x1000 * (i + 1) + w);
    for (uint32_t w = 0; w < 4; ++w) put32(file, at + 24 + 4 * w, 0x2000 * (i + 1) + w);
  }
  for (uint32_t i = 0; i < code_bytes; ++i) file[vce::kSignatureBlockBytes + i] = static_cast<uint8_t>(i * 13 + 1);
  return file;
}

void versions_and_sizes() {
  CHECK(vce_version(chip_of(Family::Cayman)) == VceVersion::None);
  CHECK(vce_version(chip_of(Family::Aruba)) == VceVersion::V1_0 && vce_version(chip_of(Family::Verde)) == VceVersion::V1_0);
  CHECK(vce_version(chip_of(Family::Oland)) == VceVersion::None && vce_version(chip_of(Family::Hainan)) == VceVersion::None);
  CHECK(vce_version(chip_of(Family::Bonaire)) == VceVersion::V2_0 && vce_version(chip_of(Family::Mullins)) == VceVersion::V2_0);
  CHECK(vce_data_bytes(VceVersion::V1_0) == 132736 && vce_data_bytes(VceVersion::V2_0) == 376832);
  // 256 + 262144 + 65536 + 132736 = 460672 -> 462848; 262144 + 65536 + 376832 = 704512 (already a page multiple).
  CHECK(vce_buffer_bytes(VceVersion::V1_0) == 462848 && vce_buffer_bytes(VceVersion::V2_0) == 704512);
  CHECK(vce_buffer_bytes(VceVersion::None) == 0);
  uint32_t id = 0;
  CHECK(vce_signature_chip_id(Family::Tahiti, &id) && id == 0x01000014);
  CHECK(vce_signature_chip_id(Family::Verde, &id) && id == 0x01000015);
  CHECK(vce_signature_chip_id(Family::Pitcairn, &id) && id == 0x01000016);
  CHECK(vce_signature_chip_id(Family::Aruba, &id) && id == 0x01000017);
  CHECK(!vce_signature_chip_id(Family::Bonaire, &id));
  CHECK(vce_status_name(VceEngineStatus::SignatureRejected)[0] != '?');

  FakeAmdRadeonVce none(chip_of(Family::Cayman));
  AmdRadeonVce block(none.access, ConstByteView());
  std::vector<uint8_t> buffer(0x100000);
  CHECK(block.set_buffer(ByteView(buffer.data(), buffer.size()), 0x1000) == VceEngineStatus::Unsupported);
  CHECK(block.resume() == VceEngineStatus::Unsupported);
  CHECK(block.start(none.setup1(), none.setup2()) == VceEngineStatus::Unsupported);
  CHECK(none.mmio.write_count() == 0);

  FakeAmdRadeonVce v1(chip_of(Family::Tahiti));
  AmdRadeonVce one(v1.access, ConstByteView());
  CHECK(one.resume() == VceEngineStatus::BadBuffer);
  CHECK(one.set_buffer(ByteView(buffer.data(), 462847), 0x1000) == VceEngineStatus::BadBuffer);
  CHECK(one.set_buffer(ByteView(buffer.data(), buffer.size()), 0x1800) == VceEngineStatus::BadBuffer);
  CHECK(one.set_buffer(ByteView(buffer.data(), buffer.size()), 1ull << 40) == VceEngineStatus::BadBuffer);
  CHECK(one.set_buffer(ByteView(buffer.data(), buffer.size()), (1ull << 40) - 0x1000) == VceEngineStatus::BadBuffer);   // runs past 40 bits
  CHECK(one.set_buffer(ByteView(buffer.data(), buffer.size()), 0x1000) == VceEngineStatus::Ok);
  CHECK(one.resume() == VceEngineStatus::BadFirmware);   // no file
  CHECK(v1.mmio.write_count() == 0);
}

void signature_block() {
  const std::vector<uint8_t> file = vce1_image({0x01000015, 0x01000014, 0x01000017}, 600);
  std::vector<uint8_t> buffer(vce_buffer_bytes(VceVersion::V1_0), 0);
  uint32_t key = 0;
  CHECK(vce1_place_firmware(Family::Tahiti, ConstByteView(file.data(), file.size()), ByteView(buffer.data(), buffer.size()), &key) ==
        VceEngineStatus::Ok);
  CHECK(key == 0x101);   // the second entry
  for (uint32_t w = 0; w < 4; ++w) CHECK(get32(buffer, 192 + 4 * w) == 0x2000 + w);   // its nonce
  CHECK(get32(buffer, 208) == 600 + 64);
  for (uint64_t i = 212; i < 256; ++i) CHECK(buffer[i] == 0);
  for (uint64_t i = 0; i < 192; ++i) CHECK(buffer[i] == 0);
  bool code_ok = true;
  for (uint32_t i = 0; i < 600; ++i) code_ok &= buffer[256 + i] == static_cast<uint8_t>(i * 13 + 1);
  CHECK(code_ok);
  for (uint32_t w = 0; w < 4; ++w) CHECK(get32(buffer, 192 + 600 + 64 + 4 * w) == 0x4000 + w);   // its signature at 856
  CHECK(buffer[872] == 0);

  ConstByteView whole(file.data(), file.size());
  ByteView out(buffer.data(), buffer.size());
  CHECK(vce1_place_firmware(Family::Pitcairn, whole, out, &key) == VceEngineStatus::NoSignature);
  CHECK(vce1_place_firmware(Family::Bonaire, whole, out, &key) == VceEngineStatus::Unsupported);
  // Truncation: anything shorter than the block is refused; a block alone (no code) still places.
  for (uint64_t length = 0; length < vce::kSignatureBlockBytes; ++length) {
    CHECK(vce1_place_firmware(Family::Tahiti, whole.first(length), out, &key) == VceEngineStatus::BadFirmware);
  }
  CHECK(vce1_place_firmware(Family::Tahiti, whole.first(vce::kSignatureBlockBytes), out, &key) == VceEngineStatus::Ok);
  // Too many entries; a code length past the window; a code image larger than the window; a buffer too small.
  {
    std::vector<uint8_t> bad = file;
    put32(bad, 8, 9);
    CHECK(vce1_place_firmware(Family::Tahiti, ConstByteView(bad.data(), bad.size()), out, &key) == VceEngineStatus::BadFirmware);
    bad = file;
    put32(bad, 4, 0x40000 - 15);
    CHECK(vce1_place_firmware(Family::Tahiti, ConstByteView(bad.data(), bad.size()), out, &key) == VceEngineStatus::BadFirmware);
    put32(bad, 4, 0x40000 - 16);
    CHECK(vce1_place_firmware(Family::Tahiti, ConstByteView(bad.data(), bad.size()), out, &key) == VceEngineStatus::Ok);
    const std::vector<uint8_t> big = vce1_image({0x01000014}, 0x40001);
    CHECK(vce1_place_firmware(Family::Tahiti, ConstByteView(big.data(), big.size()), out, &key) == VceEngineStatus::BadFirmware);
    CHECK(vce1_place_firmware(Family::Tahiti, whole, out.first(0x40000), &key) == VceEngineStatus::BadBuffer);
  }
  // A bit flip in every bit of the header words and of the first entry: never past the buffer (ASan), never a crash.
  for (uint64_t bit = 0; bit < 8 * 52; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    std::vector<uint8_t> target(buffer.size(), 0);
    const VceEngineStatus status =
        vce1_place_firmware(Family::Tahiti, ConstByteView(flipped.data(), flipped.size()), ByteView(target.data(), target.size()), &key);
    CHECK(status == VceEngineStatus::Ok || status == VceEngineStatus::BadFirmware || status == VceEngineStatus::NoSignature);
  }
}

struct Vce1 {
  explicit Vce1(Family family = Family::Tahiti) : fake(chip_of(family)), file(vce1_image({0x01000014, 0x01000017}, 4096)),
      block(fake.access, ConstByteView(file.data(), file.size())), buffer(vce_buffer_bytes(VceVersion::V1_0), 0xee) {
    CHECK(block.set_buffer(ByteView(buffer.data(), buffer.size()), FakeAmdRadeonVce::kBufferAddress) == VceEngineStatus::Ok);
    fake.expected_key = family == Family::Aruba ? 0x101 : 0x100;
    CHECK(fake.init_rings());
  }
  FakeAmdRadeonVce fake;
  std::vector<uint8_t> file;
  AmdRadeonVce block;
  std::vector<uint8_t> buffer;
};

void resume_v1() {
  {
    Vce1 v;
    v.fake.mmio.poke(s::kVceUencClockGating, 0xffffffff);
    v.fake.mmio.poke(s::kVceClockGatingB, 0xffffffff);
    CHECK(v.block.resume() == VceEngineStatus::Ok);
    CHECK(v.block.key_select() == 0x100);
    // Buffer: cleared, then the image placed (0xee gone after the signature).
    CHECK(v.buffer[0] == 0 && v.buffer[256] == 1 && v.buffer.back() == 0 && v.buffer[192 + 4096 + 64 + 16] == 0);
    const uint32_t w0 = 0x00001100;   // (0x80001000 + 256) & 0x7fffffff
    CHECK(v.fake.mmio.wrote_exactly({
        {s::kVceClockGatingA, 0},
        {s::kVceUencClockGating, 0x0061ffff | 0x1ff000},   // 0xffffffff with 0xff9ff000 cleared then 0x1ff000 set
        {s::kVceUencRegClockGating, 0x3f},
        {s::kVceClockGatingB, 0},
        {s::kVceLmiFwPeriodicCtrl, 4},
        {s::kVceLmiCtrl, 0x00398000},
        {s::kVceLmiCacheCtrl, 0},
        {s::kVceLmiSwapCntl, 0},
        {s::kVceLmiSwapCntl1, 0},
        {s::kVceLmiVmCtrl, 0},
        {s::kVceVcpuScratch7, 16},
        {s::kVceVcpuCacheOffset0, w0},
        {s::kVceVcpuCacheSize0, 0x40000},
        {s::kVceVcpuCacheOffset1, w0 + 0x40000},
        {s::kVceVcpuCacheSize1, 0x10000},
        {s::kVceVcpuCacheOffset2, w0 + 0x50000},
        {s::kVceVcpuCacheSize2, 132736},
        {s::kVceLmiCtrl2, 0},
        {s::kVceLmiFwStartKeysel, 0x100},
        {s::kVceClockGatingA, 0x10000},
        {s::kVceClockGatingB, 0x1e},
        {s::kVceUencClockGating, 0x0061ffff & ~0xff9ff000u},
        {s::kVceUencRegClockGating, 0},
    }));
    // done (still busy) on the 3rd read, idle on the 4th: 4 reads, each after 10 ms.
    CHECK(v.fake.fw_reads == 4 && v.fake.time.total_delay_us() == 40'000);
  }
  {
    Vce1 v(Family::Aruba);   // the Aruba entry (second) gives key 0x101
    CHECK(v.block.resume() == VceEngineStatus::Ok && v.block.key_select() == 0x101);
  }
  {
    Vce1 v;
    v.fake.expected_key = 0x555;
    CHECK(v.block.resume() == VceEngineStatus::SignatureRejected);
    CHECK(v.fake.mmio.writes().back().offset == s::kVceLmiFwStartKeysel);   // no clock gating, no start
  }
  {
    Vce1 v;
    v.fake.fw_done_after = 10;
    CHECK(v.block.resume() == VceEngineStatus::SignatureTimedOut && v.fake.fw_reads == 10 && v.fake.time.total_delay_us() == 100'000);
  }
  {
    Vce1 v;
    v.fake.fw_done_after = 9;   // done on the last read
    CHECK(v.block.resume() == VceEngineStatus::Ok);
  }
  {
    Vce1 v;
    v.fake.busy_after_done = 11;   // never idle within ten more polls (reads 4 to 13)
    CHECK(v.block.resume() == VceEngineStatus::SignatureTimedOut && v.fake.fw_reads == 13);
  }
  {
    Vce1 v(Family::Verde);   // the image has no Verde entry
    CHECK(v.block.resume() == VceEngineStatus::NoSignature && v.fake.mmio.write_count() == 0);
  }
}

void resume_v2() {
  FakeAmdRadeonVce fake(chip_of(Family::Bonaire));
  std::vector<uint8_t> file(5000);
  for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 3 + 7);
  AmdRadeonVce block(fake.access, ConstByteView(file.data(), file.size()));
  std::vector<uint8_t> buffer(vce_buffer_bytes(VceVersion::V2_0), 0xee);
  CHECK(block.set_buffer(ByteView(buffer.data(), buffer.size()), 0x12'3456'7000ull) == VceEngineStatus::Ok);
  fake.mmio.poke(c::kVceClockGatingA, 0xffffffff);
  fake.mmio.poke(c::kVceUencClockGating, 0);
  fake.mmio.poke(c::kVceClockGatingB, 0x100000);
  CHECK(block.resume() == VceEngineStatus::Ok);
  bool copied = true;
  for (uint32_t i = 0; i < file.size(); ++i) copied &= buffer[i] == file[i];
  CHECK(copied && buffer[5000] == 0 && buffer.back() == 0);
  CHECK(fake.mmio.wrote_exactly({
      {c::kVceClockGatingA, 0xfffeffff},
      {c::kVceUencClockGating, 0x1ff000},
      {c::kVceUencRegClockGating, 0x3f},
      {c::kVceClockGatingB, 0xf7},
      {c::kVceLmiCtrl, 0x00398000},
      {c::kVceLmiCacheCtrl, 0},
      {c::kVceLmiSwapCntl, 0},
      {c::kVceLmiSwapCntl1, 0},
      {c::kVceLmiVmCtrl, 0},
      {c::kVceLmiVcpuCache40bitBar, 0x12345670},
      {c::kVceVcpuCacheOffset0, 0},
      {c::kVceVcpuCacheSize0, 0x40000},
      {c::kVceVcpuCacheOffset1, 0x40000},
      {c::kVceVcpuCacheSize1, 0x10000},
      {c::kVceVcpuCacheOffset2, 0x50000},
      {c::kVceVcpuCacheSize2, 376832},
      {c::kVceLmiCtrl2, 0},
      {c::kVceSysIntEn, 8},
      {c::kVceClockGatingA, (0xfffeffffu & ~0x40fffu) | 0x40 | 0x40000},
      {c::kVceUencClockGating, 0x1ff040},
      {c::kVceClockGatingB, 0xf7},   // 0x10 already set, 0x100000 already clear
  }));
  // A file larger than the firmware window is refused before anything is written.
  FakeAmdRadeonVce fake2(chip_of(Family::Kaveri));
  std::vector<uint8_t> big(0x40001);
  AmdRadeonVce block2(fake2.access, ConstByteView(big.data(), big.size()));
  CHECK(block2.set_buffer(ByteView(buffer.data(), buffer.size()), 0x1000) == VceEngineStatus::Ok);
  CHECK(block2.resume() == VceEngineStatus::BadFirmware && fake2.mmio.write_count() == 0);
}

void start() {
  {
    Vce1 v;
    CHECK(v.fake.ring1.try_allocate(4) == RingStatus::Ok);
    for (int i = 0; i < 4; ++i) v.fake.ring1.write(0);
    v.fake.ring1.commit(false);   // ring 1 write pointer 16 (aligned)
    v.fake.mmio.clear_log();
    v.fake.loaded_after_reads = 0;
    CHECK(v.block.start(v.fake.setup1(), v.fake.setup2()) == VceEngineStatus::Ok);
    CHECK(v.fake.mmio.wrote_exactly({
        {s::kVceStatus, 3},   // read-modify-write: the loaded bit read back is written with it (as radeon does)
        {s::kVceRbRptr, 16}, {s::kVceRbWptr, 16}, {s::kVceRbBaseLo, 0x100000}, {s::kVceRbBaseHi, 0}, {s::kVceRbSize, 1024},
        {s::kVceRbRptr2, 0}, {s::kVceRbWptr2, 0}, {s::kVceRbBaseLo2, 0x101000}, {s::kVceRbBaseHi2, 0}, {s::kVceRbSize2, 1024},
        {s::kVceVcpuCntl, 1},
        {s::kVceSoftReset, 5},
        {s::kVceSoftReset, 0},
        {s::kVceStatus, 2},
    }));
    CHECK(v.fake.time.total_delay_us() == 100'000);
  }
  {
    Vce1 v;
    v.fake.loaded_after_reads = 1 + 100 + 100 + 5;   // the start's own read, two failed attempts, then five more polls
    CHECK(v.block.start(v.fake.setup1(), v.fake.setup2()) == VceEngineStatus::Ok);
    uint32_t pulses = 0;
    for (const W& w : v.fake.mmio.writes()) pulses += w.offset == s::kVceSoftReset && w.value == 1;
    CHECK(pulses == 2);
  }
  {
    Vce1 v;
    v.fake.vcpu_loads = false;
    v.fake.mmio.clear_log();
    CHECK(v.block.start(v.fake.setup1(), v.fake.setup2()) == VceEngineStatus::NotResponding);
    uint32_t pulses = 0;
    for (const W& w : v.fake.mmio.writes()) pulses += w.offset == s::kVceSoftReset && w.value == 1;
    CHECK(pulses == 10);
    CHECK(v.fake.mmio.peek(s::kVceStatus) == 0 && v.fake.mmio.peek(s::kVceVcpuCntl) == 0);
    // 100 ms reset, 10 x (100 x 10 ms + 20 ms).
    CHECK(v.fake.time.total_delay_us() == 100'000 + 10 * (1'000'000 + 20'000));
  }
  {
    Vce1 v;
    AmdRadeonRing unready(v.fake.ring1_hw);
    CHECK(v.block.start({&unready, 0x100000}, v.fake.setup2()) == VceEngineStatus::BadRing);
    CHECK(v.block.start({nullptr, 0x100000}, v.fake.setup2()) == VceEngineStatus::BadRing);
    CHECK(v.block.start(v.fake.setup1(), {&v.fake.ring2, 0x101002}) == VceEngineStatus::BadRing);
    CHECK(v.fake.mmio.write_count() == 0);
  }
}

void ring_commands() {
  std::vector<uint32_t> memory(64, 0xaaaaaaaa);
  FakeAmdRadeonVce fake(chip_of(Family::Bonaire));
  AmdRadeonRing ring(fake.ring1_hw);
  CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0, 16));
  AmdRadeonVcePackets packets(0x12'3456'7890ull);
  CHECK(packets.semaphores());
  CHECK(ring.try_allocate(32) == RingStatus::Ok);
  CHECK(packets.emit_semaphore(ring, RingIndex::Vce1, 0x9'8765'4320ull, true));
  CHECK(packets.emit_semaphore(ring, RingIndex::Vce1, 0x9'8765'4320ull, false));
  IbCall call;
  call.address = 0x1'2000'0100ull;
  call.words = 64;
  packets.emit_ib(ring, RingIndex::Vce1, call);
  packets.emit_fence(ring, RingIndex::Vce1, 0x1'0000'0007ull);
  packets.emit_vm_flush(ring, RingIndex::Vce1, 3, 0x1000);
  CHECK(packets.refused_vm_flushes() == 1);
  const uint32_t lo = (0x987654320ull >> 3) & 0xfffff, hi = (0x987654320ull >> 23) & 0xfffff;
  const std::vector<uint32_t> want = {6, lo, hi, 0x01003001, 6, lo, hi, 0x01003000, 1, 2, 0x20000100, 1, 64,
                                      3, 0x34567890, 0x12, 7, 4, 1};
  for (uint32_t i = 0; i < want.size(); ++i) CHECK(memory[i] == want[i]);
  ring.undo();
  // No room: a semaphore needs 4 (wait) or 5 (signal) words of the allocation.
  CHECK(ring.try_allocate(16) == RingStatus::Ok);
  for (int i = 0; i < 12; ++i) ring.write(0);
  CHECK(!packets.emit_semaphore(ring, RingIndex::Vce1, 0, false) && ring.remaining() == 4);
  CHECK(packets.emit_semaphore(ring, RingIndex::Vce1, 0, true) && ring.remaining() == 0);
  CHECK(!packets.emit_semaphore(ring, RingIndex::Vce1, 0, true));
  ring.undo();
}

void ring_tests() {
  {
    FakeAmdRadeonVce fake(chip_of(Family::Tahiti));
    CHECK(fake.init_rings());
    CHECK(vce_ring_test(fake.ring1, fake.ring1_hw, fake.time) == RingTestStatus::Passed);
    CHECK(fake.ring1_memory[0] == 1 && fake.ring1_memory[1] == 0);   // END, then the NO_OP padding
    CHECK(fake.mmio.peek(s::kVceRbWptr) == 16);
    CHECK(vce_ring_test(fake.ring2, fake.ring2_hw, fake.time) == RingTestStatus::Passed && fake.mmio.peek(s::kVceRbWptr2) == 16);
  }
  {
    FakeAmdRadeonVce fake(chip_of(Family::Tahiti));
    CHECK(fake.init_rings());
    fake.rings_run = false;
    const uint64_t before = fake.time.now_us();
    CHECK(vce_ring_test(fake.ring1, fake.ring1_hw, fake.time) == RingTestStatus::TimedOut);
    CHECK(fake.time.now_us() - before >= 100'000 && fake.time.now_us() - before < 101'000);
  }
  {
    // bring_up: ring 2 never moves -> the VCPU clock is switched off again.
    Vce1 v;
    v.fake.rings_run = false;
    CHECK(v.block.bring_up(v.fake.setup1(), v.fake.ring1_hw, v.fake.setup2(), v.fake.ring2_hw) == VceEngineStatus::RingTestFailed);
    CHECK(v.fake.mmio.peek(s::kVceVcpuCntl) == 0);
  }
  {
    Vce1 v;
    CHECK(v.block.bring_up(v.fake.setup1(), v.fake.ring1_hw, v.fake.setup2(), v.fake.ring2_hw) == VceEngineStatus::Ok);
    CHECK(v.fake.mmio.peek(s::kVceVcpuCntl) == 1 && v.fake.mmio.peek(s::kVceRbWptr) == 16 && v.fake.mmio.peek(s::kVceRbWptr2) == 16);
  }
  {
    Vce1 v;
    v.fake.expected_key = 7;
    CHECK(v.block.bring_up(v.fake.setup1(), v.fake.ring1_hw, v.fake.setup2(), v.fake.ring2_hw) == VceEngineStatus::SignatureRejected);
    CHECK(v.fake.mmio.peek(s::kVceVcpuCntl) == 0 && v.fake.mmio.peek(s::kVceRbSize) == 0);
  }
}

void clock_gating() {
  {
    FakeAmdRadeonVce fake(chip_of(Family::Pitcairn));
    AmdRadeonVce block(fake.access, ConstByteView());
    fake.mmio.poke(s::kVceUencClockGating, 0x1ff000);
    fake.mmio.poke(s::kVceUencRegClockGating, 0x3ff);
    block.set_mgcg(true);
    CHECK(fake.mmio.peek(s::kVceClockGatingA) == 0x10000 && fake.mmio.peek(s::kVceUencClockGating) == 0xff800000 &&
          fake.mmio.peek(s::kVceUencRegClockGating) == 0);
    block.set_mgcg(false);
    CHECK(fake.mmio.peek(s::kVceClockGatingA) == 0 && fake.mmio.peek(s::kVceUencClockGating) == 0x1ff000 &&
          fake.mmio.peek(s::kVceUencRegClockGating) == 0x3ff);
  }
  {
    FakeAmdRadeonVce fake(chip_of(Family::Hawaii));
    AmdRadeonVce block(fake.access, ConstByteView());
    fake.mmio.poke(c::kVceClockGatingB, 0x1ff);
    fake.mmio.poke(c::kVceUencClockGating, 0xff000000);
    block.set_mgcg(true);
    CHECK(fake.mmio.peek(c::kVceClockGatingB) == 0xe70000 && fake.mmio.peek(c::kVceUencClockGating) == 0x3ff000 &&
          fake.mmio.peek(c::kVceUencRegClockGating) == 0x3f && fake.mmio.peek(c::kVceCgttClkOverride) == 7);
    block.set_mgcg(false);
    CHECK(fake.mmio.peek(c::kVceClockGatingB) == 0xe7 && fake.mmio.peek(c::kVceUencClockGating) == 0x3ff000 &&   // bit 21 is outside both masks
          fake.mmio.peek(c::kVceUencRegClockGating) == 0 && fake.mmio.peek(c::kVceCgttClkOverride) == 0);
  }
  {
    FakeAmdRadeonVce fake(chip_of(Family::Oland));   // no VCE: nothing written
    AmdRadeonVce block(fake.access, ConstByteView());
    block.set_mgcg(true);
    CHECK(fake.mmio.write_count() == 0);
  }
}

void idle_timer() {
  AmdRadeonVideoIdle idle;
  CHECK(!idle.active() && !idle.idle_check(5'000'000, false));
  CHECK(idle.note_use(1'000));              // raise
  CHECK(!idle.note_use(500'000));           // already up
  CHECK(!idle.idle_check(1'499'999, false));
  CHECK(!idle.idle_check(1'500'000, true));  // fences outstanding: keep
  CHECK(idle.idle_check(1'500'000, false) && !idle.active());
  CHECK(!idle.idle_check(9'000'000, false));
  CHECK(idle.note_use(9'000'000));

  // Four threads submitting; one timer thread. Each raise is matched by at most one lowering.
  AmdRadeonVideoIdle shared(100);
  uint32_t raises = 0, lowers = 0;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      for (uint64_t i = 0; i < 2000; ++i) {
        if (shared.note_use(i * 50 + t)) __atomic_add_fetch(&raises, 1, __ATOMIC_RELAXED);
      }
    });
  }
  threads.emplace_back([&]() {
    for (uint64_t i = 0; i < 4000; ++i) {
      if (shared.idle_check(i * 50, false)) __atomic_add_fetch(&lowers, 1, __ATOMIC_RELAXED);
    }
  });
  for (std::thread& thread : threads) thread.join();
  CHECK(raises >= 1 && (raises == lowers || raises == lowers + 1));
  CHECK(shared.active() == (raises == lowers + 1));
}

}  // namespace

int main() {
  versions_and_sizes();
  signature_block();
  resume_v1();
  resume_v2();
  start();
  ring_commands();
  ring_tests();
  clock_gating();
  idle_timer();
  if (g_failed != 0) {
    printf("AmdRadeonVceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonVceTest: all passed\n");
  return 0;
}
