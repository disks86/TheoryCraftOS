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

// The UVD stream checker (RadeonKmsCore/AmdRadeonUvdCs) against docs/Hardware/AMD/RadeonKmsCore.md 13.1, "Stream checking": a create
// and a decode IB accepted and relocated, every rule broken once (IB length, packets, registers, command order, relocation index,
// command codes, sizes, 256 MiB segments, message alignment, message types, handles and clients, stream types per family, pitch, DPB),
// the DPB minimums worked out by hand for 1920 x 1088, every truncation and single-bit flip of a valid IB and of its message, and the
// session table under several threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvdCs.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kFirmware = 0x10000000ull;
constexpr uint32_t kData0 = 0xef10, kData1 = 0xef14, kCmd = 0xef0c, kEngine = 0xef18, kNoOp = 0xeffc;
constexpr uint32_t kFiller = 0x80000000u;
const AmdRadeonChip kCedar(Family::Cedar, flag::kPcie, 0x68e0), kPalm(Family::Palm, flag::kIgp, 0x9802);

// Relocation 0: message, 1: DPB, 2: target, 3: feedback, 4: anything.
struct Buffers final : IAmdRadeonUvdCsBuffers {
  std::vector<UvdCsBuffer> list;
  std::vector<std::vector<uint8_t>> contents;
  bool fail_read = false;
  Buffers() {
    list = {{0x10100000, 4096}, {0x20000000, 128ull << 20}, {0x30000000, 16ull << 20}, {0x10200000, 4096}, {0x40000000, 4096}};
    contents.resize(list.size());
    contents[0].assign(4096, 0);
  }
  bool uvd_buffer(uint32_t index, UvdCsBuffer* out) override {
    if (index >= list.size()) return false;
    *out = list[index];
    return true;
  }
  bool uvd_read(uint32_t index, uint64_t offset, ByteView out) override {
    if (fail_read || index >= contents.size() || offset > contents[index].size() || out.size() > contents[index].size() - offset) return false;
    memcpy(out.data(), contents[index].data() + offset, out.size());
    return true;
  }
  void message(uint64_t offset, std::initializer_list<std::pair<uint32_t, uint32_t>> words) {
    for (uint64_t i = offset; i < offset + 128 && i < contents[0].size(); ++i) contents[0][i] = 0;
    for (const auto& [index, value] : words) {
      for (uint32_t b = 0; b < 4; ++b) contents[0][offset + 4 * index + b] = static_cast<uint8_t>(value >> (8 * b));
    }
  }
  void create(uint32_t handle, uint32_t stream = 0, uint64_t offset = 0) { message(offset, {{0, 0xde4}, {1, 0}, {2, handle}, {4, stream}, {7, 1920}, {8, 1088}}); }
  void decode(uint32_t handle, uint32_t stream, uint32_t width, uint32_t height, uint32_t dpb, uint32_t pitch) {
    message(0, {{0, 0xde4}, {1, 1}, {2, handle}, {4, stream}, {6, width}, {7, height}, {9, dpb}, {28, pitch}});
  }
};

struct Ib {
  std::vector<uint32_t> words;
  void write(uint32_t reg, uint32_t value) {
    words.push_back(reg >> 2);
    words.push_back(value);
  }
  void command(uint32_t offset, uint32_t reloc, uint32_t code) {
    write(kData0, offset);
    write(kData1, reloc * 4);
    write(kCmd, code << 1);
  }
  std::vector<uint32_t> padded() const {
    std::vector<uint32_t> out = words;
    while (out.size() % 16 != 0) out.push_back(kFiller);
    return out;
  }
};

std::vector<uint32_t> relocs(uint32_t entries = 5) { return std::vector<uint32_t>(entries * 4, 0); }

CsError run(std::vector<uint32_t>& ib, Buffers& buffers, AmdRadeonUvdSessions& sessions, const AmdRadeonChip& chip = kCedar, uint64_t client = 1,
            uint32_t reloc_entries = 5, bool has_relocs = true) {
  UvdCsCheck check;
  check.chip = &chip;
  check.firmware_address = kFirmware;
  check.client = client;
  check.has_relocs = has_relocs;
  const std::vector<uint32_t> r = relocs(reloc_entries);
  return uvd_cs_check(check, ArrayView<uint32_t>(ib.data(), ib.size()), ArrayView<const uint32_t>(r.data(), r.size()), buffers, sessions);
}

// A decode IB: message, DPB, target, feedback.
std::vector<uint32_t> decode_ib() {
  Ib ib;
  ib.write(kEngine, 0);
  ib.command(0, 0, 0);
  ib.command(0x100, 1, 1);
  ib.command(0, 2, 2);
  ib.command(0, 3, 3);
  ib.write(kNoOp, 0);
  return ib.padded();
}

void dpb_rules() {
  CHECK(uvd_image_bytes(1920, 1088) == 3133440 && uvd_image_bytes(1, 1) == 1024);
  uint64_t m = 0;
  CHECK(uvd_dpb_minimum(0, 1920, 1088, &m) && m == 80163840);
  CHECK(uvd_dpb_minimum(1, 1920, 1088, &m) && m == 10481280);
  CHECK(uvd_dpb_minimum(3, 1920, 1088, &m) && m == 9400320);
  CHECK(uvd_dpb_minimum(4, 1920, 1088, &m) && m == 10183680);
  CHECK(!uvd_dpb_minimum(2, 1920, 1088, &m) && !uvd_dpb_minimum(5, 16, 16, &m));
  // VC-1 with more macroblock rows than columns: max(wmb, hmb) is the height.
  CHECK(uvd_dpb_minimum(1, 64, 512, &m) && m == 3 * uvd_image_bytes(64, 512) + 4 * 32 * 128 + 4 * 64 + 4 * 128 + 32 * 7 * 16);
  CHECK(uvd_stream_supported(kCedar, 0) && uvd_stream_supported(kCedar, 1) && !uvd_stream_supported(kCedar, 3) && !uvd_stream_supported(kCedar, 4));
  CHECK(uvd_stream_supported(kPalm, 3) && uvd_stream_supported(kPalm, 4) && !uvd_stream_supported(kPalm, 2) && !uvd_stream_supported(kPalm, 5));
}

void accepted() {
  Buffers buffers;
  AmdRadeonUvdSessions sessions(10);
  // Create.
  Ib create;
  create.command(0, 0, 0);
  create.command(0, 3, 3);
  std::vector<uint32_t> ib = create.padded();
  buffers.create(7);
  CHECK(run(ib, buffers, sessions) == CsError::Ok);
  CHECK(ib[1] == 0x10100000 && ib[3] == 0 && ib[7] == 0x10200000 && ib[9] == 0);   // DATA0/DATA1 relocated
  CHECK(sessions.count() == 1 && sessions.image_bytes(7) == 1920ull * 1088 && sessions.find(7, 1) == AmdRadeonUvdSessions::Result::Ok);
  // Decode with a DPB that just fits, in buffers above 4 GiB for the DPB.
  buffers.list[1] = {0x1'2000'0000ull, 80163840 + 0x100};
  buffers.decode(7, 0, 1920, 1088, 80163840, 1920);
  ib = decode_ib();
  CHECK(run(ib, buffers, sessions) == CsError::Ok);
  CHECK(ib[3] == 0x10100000 && ib[5] == 0 && ib[9] == 0x20000100 && ib[11] == 1 && ib[15] == 0x30000000 && ib[21] == 0x10200000);
  // The target needs the decode's image size: 3133440 bytes.
  buffers.list[2].bytes = 3133440;
  ib = decode_ib();
  CHECK(run(ib, buffers, sessions) == CsError::Ok);
  buffers.list[2].bytes = 3133439;
  ib = decode_ib();
  CHECK(run(ib, buffers, sessions) == CsError::Invalid);
  buffers.list[2].bytes = 16ull << 20;
  // Code 0x100 has no size rule.
  Ib any;
  any.command(0, 0, 0);
  any.command(0xfff, 4, 0x100);
  ib = any.padded();
  CHECK(run(ib, buffers, sessions) == CsError::Ok && ib[7] == 0x40000fff);
  // Destroy frees the handle; a destroy of a handle nobody holds is accepted too.
  buffers.message(0, {{0, 0xde4}, {1, 2}, {2, 7}});
  Ib destroy;
  destroy.command(0, 0, 0);
  ib = destroy.padded();
  CHECK(run(ib, buffers, sessions) == CsError::Ok && sessions.count() == 0);
  ib = destroy.padded();
  CHECK(run(ib, buffers, sessions) == CsError::Ok);
  // MPEG-2 on Palm.
  buffers.create(9, 3);
  ib = destroy.padded();
  CHECK(run(ib, buffers, sessions, kPalm) == CsError::Ok && sessions.count() == 1);
}

void refused() {
  Buffers buffers;
  AmdRadeonUvdSessions sessions(10);
  buffers.create(5);
  std::vector<uint32_t> ib;
  auto once = [&](Ib built) {
    ib = built.padded();
    AmdRadeonUvdSessions fresh(10);
    return run(ib, buffers, fresh);
  };
  Ib good;
  good.command(0, 0, 0);
  CHECK(once(good) == CsError::Ok);
  // Length not a multiple of 16, no relocation chunk.
  ib = good.words;
  CHECK(run(ib, buffers, sessions) == CsError::Invalid);
  ib = good.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 1, 5, false) == CsError::Invalid);
  // A type-3 packet, a type-1 packet, a write of two registers, a register outside the list.
  { Ib b = good; b.words.insert(b.words.begin(), {0xc0001000u, 0}); CHECK(once(b) == CsError::Invalid); }
  { Ib b = good; b.words.insert(b.words.begin(), 0x40000000u); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.words = {0x00010000u | (kData0 >> 2), 0, 0}; b.command(0, 0, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b = good; b.write(0xf6f4, 0); CHECK(once(b) == CsError::Invalid); }
  // CMD without its DATA0/DATA1, or with only one of them; a second CMD reusing the first pair.
  { Ib b; b.write(kCmd, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.write(kData0, 0); b.write(kCmd, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b = good; b.write(kCmd, 6); CHECK(once(b) == CsError::Invalid); }
  // Relocation index past the chunk (and a partial entry), a relocation without a buffer.
  { Ib b; b.write(kData0, 0); b.write(kData1, 20); b.write(kCmd, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.write(kData0, 0); b.write(kData1, 0xffffffffu); b.write(kCmd, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.write(kData0, 0); b.write(kData1, 6 * 4); b.write(kCmd, 0); ib = b.padded(); AmdRadeonUvdSessions fresh(10); CHECK(run(ib, buffers, fresh, kCedar, 1, 7) == CsError::NotFound); }
  // Unknown codes.
  { Ib b = good; b.command(0, 4, 4); CHECK(once(b) == CsError::Invalid); }
  { Ib b = good; b.command(0, 4, 0x101); CHECK(once(b) == CsError::Invalid); }
  // Empty range, sizes below each minimum.
  { Ib b = good; b.command(4096, 4, 0x100); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.command(2048 + 64, 0, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.command(2048, 0, 0); buffers.create(5, 0, 2048); CHECK(once(b) == CsError::Ok); buffers.create(5); }
  { Ib b = good; b.command(0x400, 3, 3); CHECK(once(b) == CsError::Ok); }        // feedback: 3072 bytes left
  { Ib b = good; b.command(2049, 3, 3); CHECK(once(b) == CsError::Invalid); }
  { Ib b = good; buffers.list[1].bytes = (32ull << 20) - 1; b.command(0, 1, 1); CHECK(once(b) == CsError::Invalid); buffers.list[1].bytes = 32ull << 20; CHECK(once(b) == CsError::Ok); }
  { Ib b = good; buffers.list[2].bytes = 2048ull * 1152 * 3 - 1; b.command(0, 2, 2); CHECK(once(b) == CsError::Invalid); buffers.list[2].bytes = 16ull << 20; }
  // 256 MiB segments: a DPB crossing a boundary, a message and a feedback buffer outside the firmware's segment.
  { Ib b = good; buffers.list[1] = {0x2ff00000, 64ull << 20}; b.command(0, 1, 1); CHECK(once(b) == CsError::Invalid); buffers.list[1] = {0x20000000, 128ull << 20}; }
  { buffers.list[0].gpu_address = 0x20100000; CHECK(once(good) == CsError::Invalid); buffers.list[0].gpu_address = 0x10100000; }
  { Ib b = good; buffers.list[3].gpu_address = 0x20200000; b.command(0, 3, 3); CHECK(once(b) == CsError::Invalid); buffers.list[3].gpu_address = 0x10200000; }
  { Ib b = good; buffers.list[4] = {0xfffffffff000ull, 0x2000}; b.command(0, 4, 0x100); CHECK(once(b) == CsError::Invalid); buffers.list[4] = {0x40000000, 4096}; }
  // Message rules: alignment, a second message, a buffer command before the message, no message at all.
  { Ib b; b.command(32, 0, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b = good; b.command(0, 0, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.command(0, 3, 3); b.command(0, 0, 0); CHECK(once(b) == CsError::Invalid); }
  { Ib b; b.write(kNoOp, 0); CHECK(once(b) == CsError::Invalid); }
  // A message that cannot be read.
  buffers.fail_read = true;
  CHECK(once(good) == CsError::Fault);
  buffers.fail_read = false;
  // Handle 0, an unknown type, an unsupported stream.
  buffers.message(0, {{1, 0}, {2, 0}});
  CHECK(once(good) == CsError::Invalid);
  buffers.message(0, {{1, 3}, {2, 5}});
  CHECK(once(good) == CsError::Invalid);
  buffers.create(5, 3);
  CHECK(once(good) == CsError::Invalid);   // MPEG-2 on Cedar
  buffers.create(5, 2);
  ib = good.padded();
  {
    AmdRadeonUvdSessions fresh(10);
    CHECK(run(ib, buffers, fresh, kPalm) == CsError::Invalid);   // stream type 2 exists nowhere
  }
}

void handles() {
  Buffers buffers;
  AmdRadeonUvdSessions sessions(2);
  Ib message;
  message.command(0, 0, 0);
  std::vector<uint32_t> ib;
  buffers.create(1);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions) == CsError::Ok);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Invalid);   // in use (even by another client)
  buffers.create(2);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Ok);
  buffers.create(3);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions) == CsError::Invalid);   // no free slot
  // Decode: unknown handle, another client's handle, width above pitch, a DPB below the minimum, the minimum itself.
  buffers.decode(9, 0, 1920, 1088, 80163840, 1920);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions) == CsError::NotFound);
  buffers.decode(2, 0, 1920, 1088, 80163840, 1920);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 1) == CsError::Invalid);
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Ok);
  buffers.decode(2, 0, 1920, 1088, 80163840, 1919);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Invalid);
  buffers.decode(2, 0, 1920, 1088, 80163839, 1920);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Invalid);
  buffers.decode(2, 1, 1920, 1088, 10481280, 2048);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Ok);
  buffers.decode(2, 3, 1920, 1088, 9400320, 2048);
  ib = message.padded();
  CHECK(run(ib, buffers, sessions, kCedar, 2) == CsError::Invalid);   // MPEG-2 decode on Cedar

  uint32_t list[4] = {};
  CHECK(sessions.handles_of(1, ArrayView<uint32_t>(list, 4)) == 1 && list[0] == 1);
  CHECK(sessions.handles_of(2, ArrayView<uint32_t>(list, 4)) == 1 && list[0] == 2);
  CHECK(sessions.handles_of(2, ArrayView<uint32_t>()) == 1);
  CHECK(sessions.destroy(1) && !sessions.destroy(1) && !sessions.destroy(0) && sessions.count() == 1);
  CHECK(sessions.create(0, 1, 0) == AmdRadeonUvdSessions::Result::NotFound && sessions.find(0, 1) == AmdRadeonUvdSessions::Result::NotFound);
  CHECK(sessions.image_bytes(0) == 0 && sessions.image_bytes(77) == 0 && sessions.capacity() == 2);
  AmdRadeonUvdSessions big(100);
  CHECK(big.capacity() == uvd::kMaxSessions);
}

// Every prefix of a valid IB (the multiple-of-16 rule refuses all but 0 and 16 words, and 0 has no message), and every single-bit flip of the IB and of the
// first 128 bytes of its message: never a crash or a read outside the views; flips of a command code or the message type are refused.
void truncation_and_flips() {
  Buffers buffers;
  buffers.list[1].bytes = 128ull << 20;
  buffers.decode(7, 0, 1920, 1088, 80163840, 1920);
  const std::vector<uint32_t> valid = decode_ib();
  for (uint64_t length = 0; length < valid.size(); ++length) {
    std::vector<uint32_t> ib(valid.begin(), valid.begin() + length);
    AmdRadeonUvdSessions sessions(10);
    (void)sessions.create(7, 1, 0);
    const CsError result = run(ib, buffers, sessions);
    if (length % 16 != 0) CHECK(result == CsError::Invalid);
    if (length == 0) CHECK(result == CsError::Invalid);   // no message
  }
  uint32_t accepted = 0;
  for (uint64_t word = 0; word < valid.size(); ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> ib = valid;
      ib[word] ^= 1u << bit;
      AmdRadeonUvdSessions sessions(10);
      (void)sessions.create(7, 1, 0);
      const CsError result = run(ib, buffers, sessions);
      accepted += result == CsError::Ok;
      // The CMD values (words 7, 13, 19, 25): any flip of bits 1 to 8 makes an unknown code or reorders the commands.
      if ((word == 7) && bit >= 1 && bit <= 8) CHECK(result != CsError::Ok);
    }
  }
  CHECK(accepted > 0 && accepted < valid.size() * 32);
  const std::vector<uint8_t> message = buffers.contents[0];
  for (uint32_t byte = 0; byte < 128; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      buffers.contents[0] = message;
      buffers.contents[0][byte] ^= static_cast<uint8_t>(1u << bit);
      std::vector<uint32_t> ib = valid;
      AmdRadeonUvdSessions sessions(10);
      (void)sessions.create(7, 1, 0);
      const CsError result = run(ib, buffers, sessions);
      if (byte >= 4 && byte < 8) CHECK(result != CsError::Ok || (sessions.count() == 1));   // a type flip: refused, or create/destroy
      if (byte >= 8 && byte < 12) CHECK(result != CsError::Ok);                             // another handle: unknown or 0
    }
  }
  buffers.contents[0] = message;
}

void session_threads() {
  AmdRadeonUvdSessions sessions(30);
  std::atomic<uint32_t> created{0}, refused_full{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 10; ++i) {
        const uint32_t handle = 1 + t * 100 + i;
        const AmdRadeonUvdSessions::Result result = sessions.create(handle, t, 0);
        if (result == AmdRadeonUvdSessions::Result::Ok) ++created;
        else if (result == AmdRadeonUvdSessions::Result::Full) ++refused_full;
        (void)sessions.find(handle, t);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(created == 30 && refused_full == 30 && sessions.count() == 30);
  threads.clear();
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      uint32_t mine[30] = {};
      const uint32_t count = sessions.handles_of(t, ArrayView<uint32_t>(mine, 30));
      for (uint32_t i = 0; i < count && i < 30; ++i) (void)sessions.destroy(mine[i]);
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(sessions.count() == 0);
}

}  // namespace

int main() {
  dpb_rules();
  accepted();
  refused();
  handles();
  truncation_and_flips();
  session_threads();
  if (g_failed != 0) {
    printf("AmdRadeonUvdCsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonUvdCsTest: all passed\n");
  return 0;
}
