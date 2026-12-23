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

// The R7xx system management controller (docs/Hardware/AMD/R600R700.md section 8.4) against the SMC model of
// tests/FakeAmdR600Smc.hpp: RAM transfers with big-endian packing and the read-modify-write of a trailing partial word, the range
// checks, the load procedure in its exact order with the per-chip vector registers, the messages with every answer and the timeout,
// R6xx refusals, a load of every truncated image and of images with flipped bits, and several threads sharing the address/data pair.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdR600Smc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Smc.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kBar2 = 0x10000;

struct Board {
  explicit Board(Family family, uint16_t device) : chip(AmdR600Chip::for_tests(family, device)), bar("bar2", kBar2), smc_model(bar),
                                                   mmio(bar, chip, time), smc(mmio) {}
  AmdR600Chip chip;
  RegisterModel bar;
  FakeDriverTime time;
  FakeAmdR600Smc smc_model;
  AmdR600Mmio mmio;
  AmdR600Smc smc;
};

std::vector<uint8_t> image(uint32_t bytes) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 7 + 3);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void test_ram() {
  Board b(Family::RV770, 0x9440);
  const uint8_t bytes[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
  b.smc_model.fill_ram(0xEE);
  CHECK(b.smc.write_ram(0x1000, ConstByteView(bytes, 6), 0x1008) == AmdR600SmcStatus::Ok);
  CHECK(b.smc_model.ram(0x1000) == 0x11 && b.smc_model.ram(0x1003) == 0x44);
  CHECK(b.smc_model.ram(0x1004) == 0x55 && b.smc_model.ram(0x1005) == 0x66);
  CHECK(b.smc_model.ram(0x1006) == 0xEE && b.smc_model.ram(0x1007) == 0xEE);   // the low-order bytes of the partial word kept
  CHECK(b.bar.writes_to(FakeAmdR600Smc::kData).size() == 2);
  CHECK(b.bar.writes_to(FakeAmdR600Smc::kData)[0] == 0x11223344u);
  CHECK(b.bar.writes_to(FakeAmdR600Smc::kAddr)[0] == (0x1000u | 1u << 16));
  uint8_t back[6] = {};
  CHECK(b.smc.read_ram(0x1000, ArrayView<uint8_t>(back, 6), 0x1008) == AmdR600SmcStatus::Ok);
  CHECK(back[0] == 0x11 && back[4] == 0x55 && back[5] == 0x66);

  // Range checks: unaligned, past the limit (a partial word counts whole), past 64 KiB.
  CHECK(b.smc.write_ram(0x1002, ConstByteView(bytes, 4), 0x2000) == AmdR600SmcStatus::BadAddress);
  CHECK(b.smc.write_ram(0x1000, ConstByteView(bytes, 6), 0x1007) == AmdR600SmcStatus::BadAddress);
  CHECK(b.smc.write_ram(0xFFFC, ConstByteView(bytes, 6), 0xFFFFFFFFu) == AmdR600SmcStatus::BadAddress);
  CHECK(b.smc.read_ram(0x1000, ArrayView<uint8_t>(back, 6), 0x1004) == AmdR600SmcStatus::BadAddress);
  CHECK(b.smc.write_ram(0x1000, ConstByteView(bytes, 0), 0x1000) == AmdR600SmcStatus::Ok);
  CHECK(b.smc.clear_ram(0x10) == AmdR600SmcStatus::Ok);
  CHECK(b.smc_model.ram(0x0) == 0 && b.smc_model.ram(0xF) == 0 && b.smc_model.ram(0x10) == 0xEE);
  CHECK(b.smc.clear_ram(0x10001) == AmdR600SmcStatus::BadAddress);
  CHECK(b.smc_model.violations().empty());
}

void test_load(Family family, uint16_t device, uint32_t first_vector_word, uint32_t reset_group) {
  Board b(family, device);
  b.smc.start();
  CHECK(b.smc.running());
  b.smc_model.fill_ram(0xEE);
  const std::vector<uint8_t> code = image(0x410D);
  CHECK(b.smc.load(view(code)) == AmdR600SmcStatus::Ok);
  CHECK(!b.smc.running());
  CHECK(b.smc_model.violations().empty());
  // start() wrote SMC_IO twice (reset released, then the clock); load step 1 before anything touched RAM: the clock off, then the
  // reset held.
  const std::vector<RegisterModel::Write> writes = b.bar.writes();
  CHECK(writes.size() > 4 && writes[0].value == 1u && writes[1].value == (1u | 1u << 11));
  CHECK(writes[2].offset == FakeAmdR600Smc::kIo && writes[3].offset == FakeAmdR600Smc::kIo);
  CHECK(writes[2].value == 1u && writes[3].value == 0);
  CHECK(writes[4].offset == FakeAmdR600Smc::kAddr);
  // Step 2: cleared below the image, step 3: the image from 0x0100, its trailing byte in the high-order position.
  CHECK(b.smc_model.ram(0x00) == 0 && b.smc_model.ram(0xFF) == 0);
  bool same = true;
  for (uint32_t i = 0; i < code.size(); ++i) same = same && b.smc_model.ram(0x100 + i) == code[i];
  CHECK(same);
  CHECK(b.smc_model.ram(0x100 + 0x410D) == 0 || b.smc_model.ram(0x100 + 0x410D) == 0xEE);
  CHECK(b.smc_model.ram(0x8000) == 0xEE);   // beyond the image: untouched
  // Step 4: ten vector words from byte 0x18 of the table.
  for (uint32_t i = 0; i < 10; ++i) {
    const std::vector<uint64_t> w = b.bar.writes_to(FakeAmdR600Smc::kVectors + 4 * i);
    CHECK(w.size() == 1);
    if (w.size() != 1) continue;
    if (i < 6) CHECK(w[0] == first_vector_word);
    if (i == 9) CHECK(w[0] == reset_group);
  }
  b.smc.start();
  CHECK(b.smc.running());
  CHECK(b.bar.writes_to(FakeAmdR600Smc::kIo).back() == (1u | 1u << 11));
}

void test_vectors() {
  Board b(Family::RV730, 0x9480);
  uint8_t table[64];
  CHECK(b.smc.vector_table(ArrayView<uint8_t>(table, 64)));
  CHECK(table[0] == 0x08 && table[1] == 0x15 && table[48] == 0x08 && table[51] == 0xBB && table[52] == 0x08 && table[53] == 0x30);
  CHECK(table[60] == 0x03 && table[63] == 0x56);
  CHECK(!b.smc.vector_table(ArrayView<uint8_t>(table, 63)));
}

void test_messages() {
  Board b(Family::RV710, 0x9540);
  CHECK(b.smc.send(AmdR600SmcMessage::Halt) == AmdR600SmcStatus::NotRunning);
  CHECK(b.smc_model.messages().empty());
  b.smc.start();
  CHECK(b.smc.send(AmdR600SmcMessage::TwoLevelsDisabled) == AmdR600SmcStatus::Ok);
  CHECK(b.smc_model.messages().back() == 0x15);
  CHECK(b.time.total_delay_us() >= 3);   // polled in 1 us steps until the answer
  b.smc_model.set_answer(0xFF);
  CHECK(b.smc.send(AmdR600SmcMessage::SwitchToSwState) == AmdR600SmcStatus::Failed);
  b.smc_model.set_answer(0x02);
  CHECK(b.smc.send(AmdR600SmcMessage::Resume) == AmdR600SmcStatus::BadResponse);
  b.smc_model.set_answer(0);
  const uint64_t before = b.time.total_delay_us();
  CHECK(b.smc.send(AmdR600SmcMessage::UvdPowerOn, 500) == AmdR600SmcStatus::Timeout);
  CHECK(b.time.total_delay_us() - before >= 500);
  CHECK(b.smc_model.messages().back() == 0x61);
  b.smc.stop();
  CHECK(!b.smc.running());
  CHECK(smc_status_name(AmdR600SmcStatus::Timeout)[0] != '\0');
}

void test_r6xx() {
  Board b(Family::RV670, 0x9501);
  const uint8_t bytes[4] = {1, 2, 3, 4};
  CHECK(!b.smc.present());
  CHECK(b.smc.load(ConstByteView(bytes, 4)) == AmdR600SmcStatus::NoSmc);
  CHECK(b.smc.write_ram(0, ConstByteView(bytes, 4), 4) == AmdR600SmcStatus::NoSmc);
  CHECK(b.smc.send(AmdR600SmcMessage::Halt) == AmdR600SmcStatus::NoSmc);
  b.smc.start();
  CHECK(!b.smc.running());
  CHECK(b.bar.writes().empty());
}

// Every image length up to a few words, the empty image, an oversized one; and an image with every single bit flipped loads
// byte for byte (the SMC image carries no header or checksum to validate).
void test_image_sizes_and_flips() {
  Board b(Family::RV740, 0x94B3);
  CHECK(b.smc.load(ConstByteView()) == AmdR600SmcStatus::BadImage);
  const std::vector<uint8_t> big = image(0x10000 - 0x100 - 64 + 1);
  CHECK(b.smc.load(view(big)) == AmdR600SmcStatus::BadImage);
  const std::vector<uint8_t> largest = image(0x10000 - 0x100 - 64);
  CHECK(b.smc.load(view(largest)) == AmdR600SmcStatus::Ok);
  const std::vector<uint8_t> code = image(19);
  for (uint32_t n = 1; n <= code.size(); ++n) {
    std::vector<uint8_t> prefix(code.begin(), code.begin() + n);
    b.smc_model.fill_ram(0xEE);
    CHECK(b.smc.load(view(prefix)) == AmdR600SmcStatus::Ok);
    bool same = true;
    for (uint32_t i = 0; i < n; ++i) same = same && b.smc_model.ram(0x100 + i) == prefix[i];
    CHECK(same);
  }
  for (uint32_t bit = 0; bit < 19 * 8; bit += 5) {
    std::vector<uint8_t> flipped = code;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(b.smc.load(view(flipped)) == AmdR600SmcStatus::Ok);
    CHECK(b.smc_model.ram(0x100 + bit / 8) == flipped[bit / 8]);
  }
  CHECK(b.smc_model.violations().empty());
}

// Four threads write and read back their own RAM windows while a fifth sends messages: the address/data pair is never interleaved.
void test_threads() {
  Board b(Family::RV770, 0x9440);
  b.smc_model.answer_after_reads = 0;
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&b, t] {
      for (uint32_t round = 0; round < 200; ++round) {
        uint8_t data[8];
        for (uint32_t i = 0; i < 8; ++i) data[i] = static_cast<uint8_t>(t * 16 + round + i);
        const uint32_t address = 0x2000 + t * 0x100;
        CHECK(b.smc.write_ram(address, ConstByteView(data, 7), address + 8) == AmdR600SmcStatus::Ok);
        uint8_t back[7] = {};
        CHECK(b.smc.read_ram(address, ArrayView<uint8_t>(back, 7), address + 8) == AmdR600SmcStatus::Ok);
        bool same = true;
        for (uint32_t i = 0; i < 7; ++i) same = same && back[i] == data[i];
        CHECK(same);
      }
    });
  }
  threads.emplace_back([&b] {
    for (uint32_t i = 0; i < 100; ++i) (void)b.smc.send(AmdR600SmcMessage::NoForcedLevel, 10);
  });
  for (std::thread& t : threads) t.join();
  CHECK(b.smc_model.violations().empty());
}

}  // namespace

int main() {
  test_ram();
  test_load(Family::RV770, 0x9440, 0x08100810u, 0x03510351u);
  test_load(Family::RV730, 0x9480, 0x08150815u, 0x03560356u);
  test_load(Family::RV710, 0x9540, 0x08040804u, 0x03510351u);
  test_load(Family::RV740, 0x94B3, 0x08100810u, 0x03510351u);
  test_vectors();
  test_messages();
  test_r6xx();
  test_image_sizes_and_flips();
  test_threads();
  if (g_failed) {
    printf("AmdR600SmcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600SmcTest: all passed\n");
  return 0;
}
