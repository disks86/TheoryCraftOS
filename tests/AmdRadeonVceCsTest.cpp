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

// The VCE stream checker and kernel IBs (RadeonKmsCore/AmdRadeonVceCs) against docs/Hardware/AMD/RadeonKmsCore.md 13.2 and
// VideoCodecs.Legacy.md 1.8 and 1.9: a create, an encode and a destroy IB accepted with every relocation patched to the hand-computed
// address, every rule broken once (packet size, order, ids, handles of other clients, a full table, create on an old handle, a new
// handle without create, relocation index and buffer sizes), the slot clean-up after failures and destroys, every truncation and
// single-bit flip of a valid IB, the session table under several threads, and the kernel's create/destroy IBs word by word, run through
// the scheduler on a made-up VCE ring that executes IB, FENCE, TRAP and END (the IB test, its time-out, the close of a client).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVceCs.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// Relocation 0: luma (1 MiB), 1: chroma (512 KiB), 2: context (2 MiB), 3: bitstream (64 KiB), 4: feedback (4 KiB).
struct Buffers final : IAmdRadeonVceCsBuffers {
  std::vector<VceCsBuffer> list = {{0x1'0000'0000ull, 1u << 20}, {0x2000'0000, 512u << 10}, {0x3000'0000, 2u << 20},
                                   {0x4000'0000, 64u << 10}, {0x5000'0000, 4096}};
  bool vce_buffer(uint32_t index, VceCsBuffer* out) override {
    if (index >= list.size()) return false;
    *out = list[index];
    return true;
  }
};

struct Ib {
  std::vector<uint32_t> words;
  void packet(uint32_t id, std::vector<uint32_t> body) {
    words.push_back(static_cast<uint32_t>(8 + 4 * body.size()));
    words.push_back(id);
    words.insert(words.end(), body.begin(), body.end());
  }
  void session(uint32_t handle) { packet(vce_cs::kSession, {handle}); }
  // A 64 x 64 picture: image = 64 * 64 * 8 * 3 / 2 = 49152 bytes.
  void create() { packet(vce_cs::kCreate, {0, 0x42, 0x0a, 1, 0x80, 0x60, 64, 0, 64, 0}); }
  void feedback(uint32_t offset = 0, uint32_t reloc = 4) { packet(vce_cs::kFeedbackBuffer, {reloc * 4, offset, 1}); }
};

std::vector<uint32_t> relocs(uint32_t entries = 5) { return std::vector<uint32_t>(entries * 4, 0); }

CsError run(std::vector<uint32_t>& ib, Buffers& buffers, AmdRadeonVceSessions& sessions, uint64_t client = 1, uint32_t entries = 5,
            bool has_relocs = true) {
  VceCsCheck check;
  check.client = client;
  check.has_relocs = has_relocs;
  const std::vector<uint32_t> r = relocs(entries);
  return vce_cs_check(check, ArrayView<uint32_t>(ib.data(), ib.size()), ArrayView<const uint32_t>(r.data(), r.size()), buffers, sessions);
}

std::vector<uint32_t> create_ib(uint32_t handle = 7) {
  Ib ib;
  ib.session(handle);
  ib.packet(vce_cs::kTaskInfo, {0, 0});
  ib.create();
  ib.feedback();
  return ib.words;
}

// session, config extension, picture control, rate control, motion estimation, RDO, VUI, context, bitstream, feedback, encode.
std::vector<uint32_t> encode_ib(uint32_t handle = 7) {
  Ib ib;
  ib.session(handle);
  for (const uint32_t id : {vce_cs::kConfigExtension, vce_cs::kPictureControl, vce_cs::kRateControl, vce_cs::kMotionEstimation, vce_cs::kRdo,
                            vce_cs::kVui}) {
    ib.packet(id, {1, 2});
  }
  ib.packet(vce_cs::kContextBuffer, {2 * 4, 0x100});          // words 2 (hi), 3 (lo)
  ib.packet(vce_cs::kBitstreamBuffer, {3 * 4, 0x10, 0x8000});  // minimum = word 4
  ib.feedback(0);
  // Encode: luma lo 10 hi 9, chroma lo 12 hi 11 (counted from the packet start, so body positions 8, 7, 10, 9).
  ib.packet(vce_cs::kEncode, {0, 0, 0, 0, 0, 0, 0, 0 * 4, 0x40, 1 * 4, 0x80});
  return ib.words;
}

void image_size() {
  CHECK(vce_image_bytes(64, 64) == 49152);
  CHECK(vce_image_bytes(0x100, 0x0c) == 0x100ull * 0x0c * 12);
  CHECK(vce_image_bytes(0x10000, 0x10000) == 0x10000ull * 0x10000 * 12);   // no 32-bit wrap
}

void accepted() {
  Buffers buffers;
  AmdRadeonVceSessions sessions;
  std::vector<uint32_t> ib = create_ib();
  CHECK(run(ib, buffers, sessions) == CsError::Ok);
  CHECK(sessions.count() == 1);
  uint32_t slot = 99;
  CHECK(sessions.claim(7, 1, &slot) == AmdRadeonVceSessions::Result::Existing && sessions.image(slot) == 49152);
  // Feedback relocation patched: hi (word 2 of the packet) = address bits 63:32, lo = bits 31:0.
  const uint32_t fb = 3 + 4 + 12;
  CHECK(ib[fb + 2] == 0 && ib[fb + 3] == 0x5000'0000);

  std::vector<uint32_t> enc = encode_ib();
  CHECK(run(enc, buffers, sessions) == CsError::Ok);
  // Word positions: session 3, six packets of 4, context at 27, bitstream at 31, feedback at 36, encode at 41.
  CHECK(enc[27 + 2] == 0 && enc[27 + 3] == 0x3000'0100);
  CHECK(enc[31 + 2] == 0 && enc[31 + 3] == 0x4000'0010);
  CHECK(enc[36 + 2] == 0 && enc[36 + 3] == 0x5000'0000);
  CHECK(enc[41 + 9] == 1 && enc[41 + 10] == 0x40);            // luma in the buffer above 4 GiB
  CHECK(enc[41 + 11] == 0 && enc[41 + 12] == 0x2000'0080);
  CHECK(sessions.count() == 1);

  Ib destroy;
  destroy.session(7);
  destroy.feedback();
  destroy.packet(vce_cs::kDestroy, {});
  CHECK(run(destroy.words, buffers, sessions) == CsError::Ok);
  CHECK(sessions.count() == 0);

  // Create, encode and destroy in one IB, and an empty IB.
  Ib all;
  all.session(9);
  all.create();
  all.feedback();
  all.packet(vce_cs::kDestroy, {});
  CHECK(run(all.words, buffers, sessions) == CsError::Ok && sessions.count() == 0);
  std::vector<uint32_t> empty;
  CHECK(run(empty, buffers, sessions) == CsError::Ok);
  // Two sessions in one IB.
  Ib two;
  two.session(1);
  two.create();
  two.session(2);
  two.create();
  CHECK(run(two.words, buffers, sessions) == CsError::Ok && sessions.count() == 2);
}

void refused() {
  Buffers buffers;
  const auto refused_with = [&](std::vector<uint32_t> ib, CsError expected, uint64_t client = 1) {
    AmdRadeonVceSessions sessions;
    std::vector<uint32_t> setup = create_ib(7);
    CHECK(run(setup, buffers, sessions) == CsError::Ok);
    const CsError result = run(ib, buffers, sessions, client);
    CHECK(result == expected);
    CHECK(sessions.count() == 1);   // a failing IB that allocated nothing leaves the table as it was
    return result;
  };
  {
    std::vector<uint32_t> ib = create_ib(7);
    AmdRadeonVceSessions sessions;
    CHECK(run(ib, buffers, sessions, 1, 5, false) == CsError::Invalid);   // no RELOCS chunk
  }
  // Packet sizes: below 8, not a multiple of 4, past the IB.
  { std::vector<uint32_t> ib = encode_ib(); ib[0] = 4; refused_with(ib, CsError::Invalid); }
  { std::vector<uint32_t> ib = encode_ib(); ib[0] = 13; refused_with(ib, CsError::Invalid); }
  { std::vector<uint32_t> ib = encode_ib(); ib[41] = 4 * 14; refused_with(ib, CsError::Invalid); }
  // A packet before the session packet; an unknown id; the amdgpu-only ids.
  { Ib ib; ib.feedback(); refused_with(ib.words, CsError::Invalid); }
  { Ib ib; ib.session(7); ib.packet(0x01000002, {}); refused_with(ib.words, CsError::Invalid); }
  for (const uint32_t id : {0x05000002u, 0x05000009u, 0x0500000cu, 0x0500000du}) {
    Ib ib; ib.session(7); ib.packet(id, {0, 0, 0, 0}); refused_with(ib.words, CsError::Invalid);
  }
  // A packet after destroy (also another session packet).
  { Ib ib; ib.session(7); ib.packet(vce_cs::kDestroy, {}); ib.feedback(); refused_with(ib.words, CsError::Invalid); }
  { Ib ib; ib.session(7); ib.packet(vce_cs::kDestroy, {}); ib.session(7); refused_with(ib.words, CsError::Invalid); }
  // Another client's handle; handle 0; a create on a handle this IB did not allocate.
  refused_with(encode_ib(7), CsError::Invalid, 2);
  { Ib ib; ib.session(0); refused_with(ib.words, CsError::Invalid); }
  refused_with(create_ib(7), CsError::Invalid);
  // Create and encode packets too short for the dwords they need.
  { Ib ib; ib.session(8); ib.packet(vce_cs::kCreate, {0, 0, 0, 0, 0, 0, 1, 0}); refused_with(ib.words, CsError::Invalid); }
  { std::vector<uint32_t> ib = encode_ib(); ib.resize(41 + 12); ib[41] = 4 * 12; refused_with(ib, CsError::Invalid); }
  { Ib ib; ib.session(7); ib.packet(vce_cs::kBitstreamBuffer, {3 * 4, 0}); refused_with(ib.words, CsError::Invalid); }
  // Relocations: index outside the chunk, no buffer, offset at the end, too little space.
  { Ib ib; ib.session(7); ib.feedback(0, 5); refused_with(ib.words, CsError::Invalid); }
  {
    AmdRadeonVceSessions sessions;
    std::vector<uint32_t> setup = create_ib(7);
    CHECK(run(setup, buffers, sessions) == CsError::Ok);
    Ib ib; ib.session(7); ib.feedback(0, 5);
    CHECK(run(ib.words, buffers, sessions, 1, 6) == CsError::NotFound);   // in the chunk, but no buffer behind it
  }
  { Ib ib; ib.session(7); ib.feedback(1); refused_with(ib.words, CsError::Invalid); }        // 4095 bytes left
  { Ib ib; ib.session(7); ib.packet(vce_cs::kBitstreamBuffer, {3 * 4, 0, 0x10001}); refused_with(ib.words, CsError::Invalid); }
  { Ib ib; ib.session(7); ib.packet(vce_cs::kBitstreamBuffer, {3 * 4, 0x10000, 0}); refused_with(ib.words, CsError::Invalid); }   // at the end
  {
    std::vector<uint32_t> ib = encode_ib();
    ib[27 + 3] = (2u << 20) - 2 * 49152 + 1;   // context: one byte short of 2 * image
    refused_with(ib, CsError::Invalid);
  }
  {
    std::vector<uint32_t> ib = encode_ib();
    ib[41 + 10] = (1u << 20) - 49152 + 4;   // luma: 4 bytes short
    refused_with(ib, CsError::Invalid);
  }
  {
    std::vector<uint32_t> ib = encode_ib();
    ib[41 + 12] = (512u << 10) - 49152 / 3 + 4;   // chroma: 4 bytes short of image / 3
    refused_with(ib, CsError::Invalid);
  }
  {
    std::vector<uint32_t> ib = encode_ib();
    ib[41 + 12] = (512u << 10) - 49152 / 3;   // exactly enough
    AmdRadeonVceSessions sessions;
    std::vector<uint32_t> setup = create_ib(7);
    CHECK(run(setup, buffers, sessions) == CsError::Ok);
    CHECK(run(ib, buffers, sessions) == CsError::Ok);
  }
}

void slot_cleanup() {
  Buffers buffers;
  {
    // A new handle without its create: NotFound, and the slot is freed.
    AmdRadeonVceSessions sessions;
    Ib ib; ib.session(5); ib.feedback();
    CHECK(run(ib.words, buffers, sessions) == CsError::NotFound && sessions.count() == 0);
  }
  {
    // A failure after the create of a new handle frees it too; an old handle of the same IB stays.
    AmdRadeonVceSessions sessions;
    std::vector<uint32_t> setup = create_ib(7);
    CHECK(run(setup, buffers, sessions) == CsError::Ok);
    Ib ib; ib.session(7); ib.session(8); ib.create(); ib.feedback(9);
    CHECK(run(ib.words, buffers, sessions) == CsError::Invalid && sessions.count() == 1);
    uint32_t slot = 0;
    CHECK(sessions.claim(7, 1, &slot) == AmdRadeonVceSessions::Result::Existing);
  }
  {
    // A destroy in an IB that then fails is not carried out.
    AmdRadeonVceSessions sessions;
    std::vector<uint32_t> setup = create_ib(7);
    CHECK(run(setup, buffers, sessions) == CsError::Ok);
    Ib ib; ib.session(7); ib.packet(vce_cs::kDestroy, {}); ib.feedback();
    CHECK(run(ib.words, buffers, sessions) == CsError::Invalid && sessions.count() == 1);
  }
  {
    // Sixteen slots, then Full; Full frees nothing.
    AmdRadeonVceSessions sessions;
    for (uint32_t h = 1; h <= 16; ++h) {
      std::vector<uint32_t> ib = create_ib(h);
      CHECK(run(ib, buffers, sessions, h % 3) == CsError::Ok);
    }
    std::vector<uint32_t> ib = create_ib(17);
    CHECK(run(ib, buffers, sessions) == CsError::Invalid && sessions.count() == 16);
    uint32_t mine[16] = {};
    CHECK(sessions.handles_of(1, ArrayView<uint32_t>(mine, 16)) == 6);   // 1, 4, 7, 10, 13, 16
    CHECK(mine[0] == 1 && mine[5] == 16);
    CHECK(sessions.handles_of(2, ArrayView<uint32_t>(mine, 2)) == 5);    // more than copied
    CHECK(sessions.destroy(4) && !sessions.destroy(4) && sessions.count() == 15);
    uint32_t slot = 0;
    CHECK(sessions.handle_at(3) == 0 && sessions.handle_at(4) == 5);   // handle h took slot h - 1
    CHECK(sessions.release(4, 5) && !sessions.release(4, 5) && !sessions.release(5, 5) && !sessions.release(16, 1));
    CHECK(sessions.claim(0, 1, &slot) == AmdRadeonVceSessions::Result::Invalid);
  }
}

// Every prefix and every single-bit flip of a valid encode IB: no crash, no read outside the view (ASan), and the table stays one
// handle (the flips can allocate a new handle only together with a create, which the encode IB does not carry).
void truncation_and_flips() {
  Buffers buffers;
  const std::vector<uint32_t> valid = encode_ib();
  uint32_t accepted = 0;
  for (uint64_t length = 0; length <= valid.size(); ++length) {
    AmdRadeonVceSessions sessions;
    std::vector<uint32_t> setup = create_ib(7);
    CHECK(run(setup, buffers, sessions) == CsError::Ok);
    std::vector<uint32_t> ib(valid.begin(), valid.begin() + length);
    const CsError result = run(ib, buffers, sessions);
    accepted += result == CsError::Ok;
    CHECK(sessions.count() == 1);
  }
  // Packets end at 3, 7, ..., 27, 31, 36, 41, 54 words (and 0): those twelve prefixes are whole IBs.
  CHECK(accepted == 12);
  for (uint64_t word = 0; word < valid.size(); ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      AmdRadeonVceSessions sessions;
      std::vector<uint32_t> setup = create_ib(7);
      CHECK(run(setup, buffers, sessions) == CsError::Ok);
      std::vector<uint32_t> ib = valid;
      ib[word] ^= 1u << bit;
      const CsError result = run(ib, buffers, sessions);
      CHECK(sessions.count() <= 1);
      if (word == 2) CHECK(result != CsError::Ok);   // another handle has no create
      if (word == 1) CHECK(result != CsError::Ok);   // the session id
    }
  }
}

void session_threads() {
  AmdRadeonVceSessions sessions;
  std::atomic<uint32_t> allocated{0}, full{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 6; ++i) {
        uint32_t slot = 0;
        const auto result = sessions.claim(1 + t * 100 + i, t, &slot);
        if (result == AmdRadeonVceSessions::Result::Allocated) {
          ++allocated;
          sessions.set_image(slot, t);
          CHECK(sessions.claim(1 + t * 100 + i, t, &slot) == AmdRadeonVceSessions::Result::Existing);
          CHECK(sessions.claim(1 + t * 100 + i, t + 1, &slot) == AmdRadeonVceSessions::Result::OtherClient);
        } else if (result == AmdRadeonVceSessions::Result::Full) {
          ++full;
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(allocated == 16 && full == 20 && sessions.count() == 16);
  threads.clear();
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      uint32_t mine[16] = {};
      const uint32_t count = sessions.handles_of(t, ArrayView<uint32_t>(mine, 16));
      for (uint32_t i = 0; i < count && i < 16; ++i) CHECK(sessions.destroy(mine[i]));
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(sessions.count() == 0);
}

void kernel_ib_words() {
  std::vector<uint32_t> ib(vce_cs::kKernelIbWords, 0xdead);
  CHECK(vce_write_create_ib(ArrayView<uint32_t>(ib.data(), ib.size()), 0x1'2345'6700ull, 1) == 1024);
  const std::vector<uint32_t> create = {0x0c, 1, 1, 0x30, 0x01000001, 0, 0x42, 0x0a, 1, 0x80, 0x60, 0x100, 0x100, 0x0c, 0,
                                        0x14, 0x05000005, 1, 0x2345'6b00, 1};
  CHECK(std::vector<uint32_t>(ib.begin(), ib.begin() + 20) == create);
  bool zero = true;
  for (uint64_t i = 20; i < ib.size(); ++i) zero &= ib[i] == 0;
  CHECK(zero);
  std::fill(ib.begin(), ib.end(), 0xdead);
  CHECK(vce_write_destroy_ib(ArrayView<uint32_t>(ib.data(), ib.size()), 0x200000, 3) == 1024);
  const std::vector<uint32_t> destroy = {0x0c, 1, 3, 0x14, 0x05000005, 0, 0x200400, 1, 0x08, 0x02000001};
  CHECK(std::vector<uint32_t>(ib.begin(), ib.begin() + 10) == destroy && ib[10] == 0 && ib[1023] == 0);
  std::vector<uint32_t> small(1023, 0);
  CHECK(vce_write_create_ib(ArrayView<uint32_t>(small.data(), small.size()), 0, 1) == 0);
  CHECK(vce_write_destroy_ib(ArrayView<uint32_t>(small.data(), small.size()), 0, 1) == 0);
  // The kernel's own IBs pass the checker (with the feedback as relocation 4 instead of an address).
  Buffers buffers;
  AmdRadeonVceSessions sessions;
  std::fill(ib.begin(), ib.end(), 0);
  (void)vce_write_create_ib(ArrayView<uint32_t>(ib.data(), ib.size()), 0, 1);
  ib[17] = 16, ib[18] = 0;
  std::vector<uint32_t> head(ib.begin(), ib.begin() + 20);
  CHECK(run(head, buffers, sessions) == CsError::Ok && sessions.count() == 1);
}

// A VCE ring that executes its commands when the write pointer moves: IB (logs the IB's session handle and last packet id), FENCE
// (stores the sequence number), TRAP (counted), END, NO_OP.
class Ring final : public IAmdRadeonRingHardware, public AmdRadeonFenceRing::ISource {
 public:
  static constexpr uint64_t kPoolAddress = 0x0020'0000ull, kFenceAddress = 0x0030'0c18ull;
  static constexpr uint32_t kRingWords = 1024;
  Ring() : ring(*this), fences(*this), memory(kRingWords, 0), pool_memory(ib_pool::kBytes / 4, 0) {
    CHECK(ring.init(ArrayView<uint32_t>(memory.data(), memory.size()), 0, 16));
  }
  uint32_t read_rptr() override {
    std::lock_guard<std::recursive_mutex> guard(mutex);
    return rptr;
  }
  void write_wptr(uint32_t wptr) override {
    {
      std::lock_guard<std::recursive_mutex> guard(mutex);
      if (!executes) return;
      const uint32_t mask = kRingWords - 1;
      const auto at = [&](uint32_t i) { return memory[(rptr + i) & mask]; };
      while (rptr != (wptr & mask)) {
        const uint32_t command = at(0);
        uint32_t length = 1;
        if (command == 2) {
          const uint64_t address = uint64_t{at(2)} << 32 | at(1);
          const uint64_t first = (address - kPoolAddress) / 4;
          const uint32_t handle = pool_memory[first + 2];
          // The last packet: destroy (8 bytes) or feedback (20 bytes).
          uint64_t p = first;
          uint32_t last = 0;
          while (p < pool_memory.size() && pool_memory[p] != 0) {
            last = pool_memory[p + 1];
            p += pool_memory[p] / 4;
          }
          log.push_back({handle, last, at(3)});
          length = 4;
        } else if (command == 3) {
          const uint64_t address = uint64_t{at(2)} << 32 | at(1);
          if (address == kFenceAddress && !drop_fences) slot = at(3);
          length = 4;
        } else if (command == 4) {
          ++traps;
        } else if (command == 6) {
          length = 4;
        }
        rptr = (rptr + length) & mask;
      }
    }
    (void)fences.process();
  }
  uint32_t read_fence_slot() override {
    std::lock_guard<std::recursive_mutex> guard(mutex);
    return slot;
  }
  bool locked_up() override { return false; }

  struct Logged {
    uint32_t handle, last_id, words;
    bool operator==(const Logged&) const = default;
  };
  std::recursive_mutex mutex;
  AmdRadeonRing ring;
  AmdRadeonFenceRing fences;
  std::vector<uint32_t> memory, pool_memory;
  std::vector<Logged> log;
  uint32_t rptr = 0, slot = 0, traps = 0;
  bool executes = true, drop_fences = false;
};

struct Board {
  Board() : packets(Ring::kFenceAddress), pool(arena), scheduler(chip, packets, pool, nullptr) {
    CHECK(pool.init(ArrayView<uint32_t>(ring.pool_memory.data(), ring.pool_memory.size()), Ring::kPoolAddress));
    scheduler.attach(RingIndex::Vce1, ring.ring, ring.fences);
    scheduler.set_wait_timeout(vce::kIbTimeoutUs);
  }
  AmdRadeonChip chip{Family::Tahiti, flag::kPcie, 0x6798};
  DmaArena arena;
  Ring ring;
  AmdRadeonVcePackets packets;
  AmdRadeonIbPool pool;
  AmdRadeonScheduler scheduler;
};

void ib_test() {
  {
    Board b;
    CHECK(vce_ib_test(b.scheduler, b.pool, RingIndex::Vce1) == VceEngineStatus::Ok);
    CHECK(b.ring.log == (std::vector<Ring::Logged>{{1, vce_cs::kFeedbackBuffer, 1024}, {1, vce_cs::kDestroy, 1024}}));
    CHECK(b.ring.traps == 2);
    // The feedback address of each IB lies 1024 bytes into it.
    const uint64_t first = 0;
    CHECK(b.ring.pool_memory[first + 18] == static_cast<uint32_t>(Ring::kPoolAddress + 1024));
  }
  {
    Board b;
    CHECK(vce_ib_test(b.scheduler, b.pool, RingIndex::Vce2) == VceEngineStatus::Failed);   // ring 2 not attached
    CHECK(vce_ib_test(b.scheduler, b.pool, RingIndex::Uvd) == VceEngineStatus::BadRing);
    CHECK(b.pool.pending() == 0 && b.ring.log.empty());
  }
  {
    Board b;
    b.ring.drop_fences = true;   // the destroy never completes
    CHECK(vce_ib_test(b.scheduler, b.pool, RingIndex::Vce1) == VceEngineStatus::TimedOut);
    CHECK(b.ring.log.size() == 2);
  }
}

void close_client() {
  Board b;
  Buffers buffers;
  AmdRadeonVceSessions sessions;
  for (const auto& [handle, client] : {std::pair<uint32_t, uint64_t>{3, 1}, {4, 2}, {5, 1}}) {
    std::vector<uint32_t> ib = create_ib(handle);
    CHECK(run(ib, buffers, sessions, client) == CsError::Ok);
  }
  CHECK(vce_close_client(b.scheduler, b.pool, sessions, 1) == VceEngineStatus::Ok);
  CHECK(b.ring.log == (std::vector<Ring::Logged>{{3, vce_cs::kDestroy, 1024}, {5, vce_cs::kDestroy, 1024}}));
  CHECK(sessions.count() == 1);
  CHECK(vce_close_client(b.scheduler, b.pool, sessions, 9) == VceEngineStatus::Ok && b.ring.log.size() == 2);
  b.scheduler.detach(RingIndex::Vce1);
  CHECK(vce_close_client(b.scheduler, b.pool, sessions, 2) == VceEngineStatus::Failed && sessions.count() == 0);
}

}  // namespace

int main() {
  image_size();
  accepted();
  refused();
  slot_cleanup();
  truncation_and_flips();
  session_threads();
  kernel_ib_words();
  ib_test();
  close_client();
  if (g_failed != 0) {
    printf("AmdRadeonVceCsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonVceCsTest: all passed\n");
  return 0;
}
