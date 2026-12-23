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

// The FSP message queue (Falcon.md 13.4, checklist item L6) against tests/FakeNvFalconFsp.hpp: the boot wait on GH100, GB100 and GB202,
// the send and receive sequences with their register order, MCTP / NVDM framing, the FSP_RESPONSE checks, malformed and oversized
// replies, a busy queue, a lost device, and several threads sharing one FSP (one command and its reply at a time).
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNvFalconFsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFsp.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalconFsp;
using drivertest::FakeNvGpu;

static std::atomic<int> g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}

NvFalconConfig fsp_config(const NvFalconChip& chip) {
  NvFalconConfig config;
  if (nv_falcon_config(chip, NvFalconEngine::Fsp, {}, &config) != NvFalconStatus::Ok) printf("  no FSP config\n");
  return config;
}

bool clean(const FakeNvFalconFsp& f) {
  const auto list = f.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

// FSP's reply to a command: SOM|EOM, NVDM 0x15, {task 0, the command's type, error}.
std::vector<uint32_t> response(const std::vector<uint32_t>& command, uint32_t error = 0) {
  const uint32_t type = command.size() >= 2 ? command[1] >> 24 : 0;
  return {0xc0000000u, 0x1510de7eu, 0, type, error};
}

void test_headers() {
  CHECK(nv_falcon_mctp_header() == 0xc0000000u);
  CHECK(nv_falcon_nvdm_header(kNvdmCot) == 0x1410de7eu);
  CHECK(nv_falcon_nvdm_header(kNvdmResponse) == 0x1510de7eu);
}

void test_boot_wait() {
  CHECK(nv_falcon_fsp_boot_register(chip_of(0x180)) == 0x0200bc);
  CHECK(nv_falcon_fsp_boot_register(chip_of(0x1a0)) == 0x0200bc);   // GB100
  CHECK(nv_falcon_fsp_boot_register(chip_of(0x1b2)) == 0xad00bc);   // GB202
  CHECK(nv_falcon_fsp_boot_register(chip_of(0x172)) == 0);
  {  // Completes after 300 ms.
    FakeNvGpu gpu(0x18000000);
    const uint64_t start = gpu.time.now_us();
    gpu.time.at(300'000, [&] { gpu.bar.poke(0x0200bc, 0xff); });
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x180)) == NvFalconStatus::Ok);
    const uint64_t took = gpu.time.now_us() - start;
    CHECK(took >= 300'000 && took < 310'000);
    CHECK(gpu.bar.read_count(0x0200bc) >= 150);   // polled at 1 ms (plus the time a read takes), not once
  }
  {  // GB202 uses its own register; the GH100 one is not read.
    FakeNvGpu gpu(0x1b200000);
    gpu.bar.poke(0xad00bc, 0xff);
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x1b2)) == NvFalconStatus::Ok);
    CHECK(gpu.bar.read_count(0x0200bc) == 0);
  }
  {  // Still 0 after about 4 s: the boot failed. Another value: a timeout.
    FakeNvGpu gpu(0x18000000);
    const uint64_t start = gpu.time.now_us();
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x180)) == NvFalconStatus::FirmwareError);
    const uint64_t took = gpu.time.now_us() - start;
    CHECK(took >= kFspBootTimeoutUs && took < kFspBootTimeoutUs + 10'000);
    gpu.bar.poke(0x0200bc, 0x7);
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x180)) == NvFalconStatus::Timeout);
    gpu.bar.set_dead(true);
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x180)) == NvFalconStatus::DeviceLost);
    gpu.bar.set_dead(false);
    gpu.bar.poke(0x0200bc, 0xbadf1100);
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x180)) == NvFalconStatus::PrivBlocked);
    CHECK(nv_falcon_fsp_wait_boot(gpu.bar, gpu.time, chip_of(0x172)) == NvFalconStatus::Unsupported);
  }
}

void test_send_receive() {
  FakeNvGpu gpu(0x18000000);
  FakeNvFalconFsp model(gpu);
  NvFalcon falcon(gpu.bar, gpu.time, fsp_config(chip_of(0x180)));
  NvFalconFsp fsp(falcon);
  const uint8_t packet[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  CHECK(fsp.send(ConstByteView(packet, sizeof(packet))) == NvFalconStatus::Ok);
  CHECK(model.commands().size() == 1 && model.commands()[0] == (std::vector<uint32_t>{0x04030201, 0x08070605, 0x0c0b0a09}));
  CHECK(gpu.bar.wrote_in_order({{0x8f2ac0, 1u << 24}, {0x8f2ac4, 0x04030201}, {0x8f2ac4, 0x0c0b0a09}, {0x8f2c04, 8}, {0x8f2c00, 0}}));
  // Lengths that are not whole words, empty or larger than the channel are refused before any write.
  gpu.bar.clear_log();
  uint8_t big[kFspQueueBytes + 4] = {};
  CHECK(fsp.send(ConstByteView(packet, 10)) == NvFalconStatus::BadArgument);
  CHECK(fsp.send(ConstByteView()) == NvFalconStatus::BadArgument);
  CHECK(fsp.send(ConstByteView(big, sizeof(big))) == NvFalconStatus::BadArgument);
  CHECK(fsp.send(ConstByteView(big, kFspQueueBytes)) == NvFalconStatus::Ok);
  CHECK(model.commands().back().size() == kFspQueueBytes / 4);

  // A busy queue: FSP has not taken the last command after 2 s.
  model.consume = false;
  CHECK(fsp.send(ConstByteView(packet, 8)) == NvFalconStatus::Ok);   // (a one-word packet leaves head == tail == 0: always idle)
  const uint64_t before = gpu.time.now_us();
  gpu.bar.clear_log();
  CHECK(fsp.send(ConstByteView(packet, 4)) == NvFalconStatus::QueueFull);
  CHECK(gpu.time.now_us() - before >= kFspQueueTimeoutUs);
  CHECK(gpu.bar.writes_to(0x8f2c04).empty());
  model.consume = true;
  gpu.bar.poke(0x8f2c00, gpu.bar.peek(0x8f2c04));

  // Receive: the message, then the queue released (tail first).
  uint8_t out[64] = {};
  uint32_t bytes = 0;
  model.post({0x11111111, 0x22222222, 0x33333333});
  gpu.bar.clear_log();
  CHECK(fsp.receive(ByteView(out, sizeof(out)), &bytes) == NvFalconStatus::Ok && bytes == 12);
  CHECK(out[0] == 0x11 && out[4] == 0x22 && out[11] == 0x33);
  CHECK(gpu.bar.wrote_in_order({{0x8f2ac0, 1u << 25}, {0x8f2c84, 0}, {0x8f2c80, 0}}));
  // Nothing within 2 s.
  CHECK(fsp.receive(ByteView(out, sizeof(out)), &bytes) == NvFalconStatus::Timeout);
  // Too large for the buffer, not a whole word, larger than the channel, tail below head: Protocol, and the queue is released.
  const uint32_t bad[][2] = {{0, 64}, {0, 5}, {0, kFspQueueBytes}, {8, 4}};
  for (const auto& b : bad) {
    model.post_raw(b[0], b[1]);
    gpu.bar.clear_log();
    CHECK(fsp.receive(ByteView(out, sizeof(out)), &bytes) == NvFalconStatus::Protocol);
    CHECK(gpu.bar.peek(0x8f2c80) == 0 && gpu.bar.peek(0x8f2c84) == 0);
    CHECK(gpu.bar.writes_to(0x8f2ac0).empty());
  }
  // A lost device.
  gpu.bar.set_dead(true);
  CHECK(fsp.receive(ByteView(out, sizeof(out)), &bytes) == NvFalconStatus::DeviceLost);
  CHECK(fsp.send(ConstByteView(packet, 4)) == NvFalconStatus::DeviceLost);
  gpu.bar.set_dead(false);
  CHECK(clean(model));

  // Only FSP has these queues.
  NvFalconConfig gsp;
  gsp.engine = NvFalconEngine::Gsp;
  NvFalcon other(gpu.bar, gpu.time, gsp);
  NvFalconFsp wrong(other);
  CHECK(wrong.send(ConstByteView(packet, 4)) == NvFalconStatus::Unsupported);
  CHECK(wrong.receive(ByteView(out, sizeof(out)), &bytes) == NvFalconStatus::Unsupported);
}

void test_command() {
  FakeNvGpu gpu(0x18000000);
  FakeNvFalconFsp model(gpu);
  NvFalcon falcon(gpu.bar, gpu.time, fsp_config(chip_of(0x180)));
  NvFalconFsp fsp(falcon);
  model.answer = [](const std::vector<uint32_t>& c) { return response(c); };
  const uint8_t payload[8] = {0xaa, 0, 0, 0, 0xbb, 0, 0, 0};
  NvFalconFspResponse reply;
  CHECK(fsp.command(kNvdmCot, ConstByteView(payload, sizeof(payload)), &reply) == NvFalconStatus::Ok);
  CHECK(model.commands().back() == (std::vector<uint32_t>{0xc0000000u, 0x1410de7eu, 0xaa, 0xbb}));
  CHECK(reply.command_type == kNvdmCot && reply.error == 0 && reply.task_id == 0);
  // An error code; a reply naming another command.
  model.answer = [](const std::vector<uint32_t>& c) { return response(c, 0x2e); };
  CHECK(fsp.command(kNvdmCot, ConstByteView(payload, sizeof(payload)), &reply) == NvFalconStatus::FirmwareError && reply.error == 0x2e);
  model.answer = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{0xc0000000u, 0x1510de7eu, 0, kNvdmPrc, 0}; };
  CHECK(fsp.command(kNvdmCot, ConstByteView(payload, sizeof(payload)), &reply) == NvFalconStatus::FirmwareError);
  // Extra payload (a PRC read's value) goes to the caller.
  model.answer = [](const std::vector<uint32_t>& c) {
    std::vector<uint32_t> r = response(c);
    r.push_back(0x12345678);
    return r;
  };
  uint8_t extra[8] = {};
  uint32_t extra_bytes = 0;
  CHECK(fsp.command(kNvdmPrc, ConstByteView(payload, 4), &reply, ByteView(extra, sizeof(extra)), &extra_bytes) == NvFalconStatus::Ok);
  CHECK(extra_bytes == 4 && extra[0] == 0x78 && extra[3] == 0x12);
  CHECK(fsp.command(kNvdmPrc, ConstByteView(payload, 4), &reply) == NvFalconStatus::Protocol);   // no room for it
  // Bad framing: no EOM, another message type, another vendor, another NVDM type, too short.
  const std::vector<std::vector<uint32_t>> bad = {
      {0x80000000u, 0x1510de7eu, 0, kNvdmCot, 0}, {0xc0000000u, 0x1510de7fu, 0, kNvdmCot, 0}, {0xc0000000u, 0x1510ee7eu, 0, kNvdmCot, 0},
      {0xc0000000u, 0x1410de7eu, 0, kNvdmCot, 0}, {0xc0000000u, 0x1510de7eu, 0, kNvdmCot}};
  for (const auto& b : bad) {
    model.answer = [b](const std::vector<uint32_t>&) { return b; };
    CHECK(fsp.command(kNvdmCot, ConstByteView(payload, sizeof(payload)), &reply) == NvFalconStatus::Protocol);
  }
  // No reply.
  model.answer = nullptr;
  CHECK(fsp.command(kNvdmCot, ConstByteView(payload, sizeof(payload)), &reply) == NvFalconStatus::Timeout);
  // Payloads: not whole words, too large for the channel with the headers.
  uint8_t big[kFspQueueBytes] = {};
  CHECK(fsp.command(kNvdmCot, ConstByteView(payload, 6), &reply) == NvFalconStatus::BadArgument);
  CHECK(fsp.command(kNvdmCot, ConstByteView(big, kFspQueueBytes - 4), &reply) == NvFalconStatus::BadArgument);
  model.answer = [](const std::vector<uint32_t>& c) { return response(c); };
  CHECK(fsp.command(kNvdmCot, ConstByteView(big, kFspQueueBytes - 8), &reply) == NvFalconStatus::Ok);
  CHECK(clean(model));
}

// Several threads issue commands through one FSP: each gets the reply to its own command (the type it sent), none overlaps another.
void test_threads() {
  FakeNvGpu gpu(0x18000000);
  FakeNvFalconFsp model(gpu);
  NvFalcon falcon(gpu.bar, gpu.time, fsp_config(chip_of(0x180)));
  NvFalconFsp fsp(falcon);
  model.answer = [](const std::vector<uint32_t>& c) {
    std::vector<uint32_t> r = response(c);
    r.push_back(c.size() > 2 ? c[2] : 0);   // echo the payload so each thread can tell its reply
    return r;
  };
  constexpr int kThreads = 4, kRounds = 50;
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        const uint32_t tag = static_cast<uint32_t>(t * 1000 + i);
        const uint8_t payload[4] = {static_cast<uint8_t>(tag), static_cast<uint8_t>(tag >> 8), 0, 0};
        uint8_t extra[4] = {};
        uint32_t n = 0;
        NvFalconFspResponse reply;
        const uint8_t type = t % 2 ? kNvdmCot : kNvdmPrc;
        const NvFalconStatus status = fsp.command(type, ConstByteView(payload, 4), &reply, ByteView(extra, 4), &n);
        CHECK(status == NvFalconStatus::Ok && reply.command_type == type && n == 4);
        CHECK((uint32_t{extra[0]} | (uint32_t{extra[1]} << 8)) == tag);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(model.commands().size() == kThreads * kRounds);
  CHECK(clean(model));
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_headers();
  test_boot_wait();
  test_send_receive();
  test_command();
  test_threads();
  if (g_failed) {
    printf("NvFalconFspTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvFalconFspTest: all passed\n");
  return 0;
}
