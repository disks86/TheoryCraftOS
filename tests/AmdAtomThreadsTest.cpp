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

// Threaded host test of the interpreter's locking (docs/Hardware/AMD/AtomBios.md 6.2, 8.8, 16): several threads run tables at once through
// execute() and through Sessions that copy a payload into the FB scratch, run a table that transforms it in place, and copy it out. With
// one context per GPU, no thread may ever see another's payload (the amdgpu AUX/I2C scratch race), and the context state reset of each
// run (data block, reg block, FB base) must not leak between threads. Links tests/HostThreads.cpp (real mutexes); clean under TSan.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int main() {
  ImageBuilder b;
  // Table 1: FB[0] += PS0 (FB base in bytes from PS1), result also in PS0; leaves the FB base set (reset at every top-level run).
  b.command(1, {kSetFbBase, attr(kSPs), 1, kAdd + kDFb, attr(kSPs), 0, 0, kMove + kDPs, attr(kSFb), 0, 0, kEot}, 0, 8);
  // Table 2: SET_REG_BLOCK from nothing; writes REG[0x40] <- PS0 (reg block must be 0 at entry: a leak would move the write).
  b.command(2, {kMove + kDReg, attr(kSPs), 0x40, 0x00, 0, kSetRegBlock, 0x00, 0x10, kEot}, 0, 4);
  // ProcessAuxChannelTransaction: echoes the request (FB dwords 1-2: header and 4 payload bytes) into the reply area (FB dwords 5-6) and
  // reports 8 reply bytes (PS1 byte 6). A transaction that saw another thread's request would read back that thread's tag.
  b.command(command::kProcessAuxChannelTransaction,
            {kMove + kDFb, attr(kSFb), 5, 1, kMove + kDFb, attr(kSFb), 6, 2, kMove + kDPs, attr(kSImm), 1, 0, 0, 8, 0, kEot}, 0, 8, 1, 2);
  const std::vector<uint8_t> bytes = b.build();
  AmdAtomImage image;
  CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == AtomError::None);
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  AmdAtomInterpreter interp(image, host, time, arena);
  AmdAtomInterpreter::Config config;
  config.scratch_bytes = 64;   // at least kAuxScratchBytes
  CHECK(interp.initialize(config) == AtomError::None);

  constexpr int kThreads = 6;
  constexpr int kRounds = 400;
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        const uint32_t tag = (uint32_t(t) << 16) | uint32_t(i);
        if (i % 3 == 2) {
          // 12.6 through aux_transaction: the request is copied in, run and copied out under one lock.
          const uint8_t payload[4] = {static_cast<uint8_t>(tag), static_cast<uint8_t>(tag >> 8), static_cast<uint8_t>(tag >> 16),
                                      static_cast<uint8_t>(tag >> 24)};
          AtomAuxTransaction t;
          t.write = true;
          t.request = 0x8;
          t.address = tag & 0xFFFFF;
          t.payload = ConstByteView(payload, 4);
          AtomAuxReply reply;
          uint8_t data[16] = {};
          CHECK(aux_transaction(interp, image, t, ByteView(data, 16), &reply) == AtomError::None);
          CHECK(reply.length == 8 && reply.copied == 8);
          CHECK(data[0] == static_cast<uint8_t>(t.address) && data[1] == static_cast<uint8_t>(t.address >> 8));
          CHECK(data[4] == payload[0] && data[5] == payload[1] && data[6] == payload[2] && data[7] == payload[3]);
        } else if ((i & 1) == 0) {
          // A session: write the tag into scratch dword t (FB base), add t+1, read it back.
          AmdAtomInterpreter::Session session(interp);
          ByteView s = session.scratch();
          const uint32_t at = uint32_t(t) * 4;
          for (uint32_t k = 0; k < 4; ++k) s[at + k] = static_cast<uint8_t>(tag >> (8 * k));
          uint32_t ps[2] = {uint32_t(t) + 1, at};
          const AtomRun run = session.execute(1, ArrayView<uint32_t>(ps, 2));
          CHECK(run.ok());
          uint32_t back = 0;
          for (uint32_t k = 0; k < 4; ++k) back |= uint32_t{s[at + k]} << (8 * k);
          CHECK(back == tag + uint32_t(t) + 1);
          CHECK(ps[0] == back);
        } else {
          uint32_t ps[1] = {tag};
          CHECK(interp.execute(2, ArrayView<uint32_t>(ps, 1)).ok());
        }
      }
    });
  }
  for (std::thread& th : threads) th.join();
  // Every REG write of table 2 went to 0x40: the reg block of an earlier run never leaked into a later one.
  uint32_t writes = 0;
  for (const FakeAtomHost::Access& a : host.writes()) {
    CHECK(a.index == 0x40);
    ++writes;
  }
  uint32_t expected = 0;
  for (int i = 0; i < kRounds; ++i) expected += (i % 3 != 2) && (i & 1);
  CHECK(writes == kThreads * expected);
  const AtomEvents e = interp.events();
  CHECK(e.pci_accesses == 0 && e.iio_bad_program == 0);
  if (g_failed) {
    printf("AmdAtomThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdAtomThreadsTest: all passed\n");
  return 0;
}
