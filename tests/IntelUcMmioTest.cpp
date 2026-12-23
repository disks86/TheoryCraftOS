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

// The MMIO transport to the GuC (GuCHuC/IntelUcMmio, docs/Hardware/Intel/GuCHuC.md 6.2) against the GuC model of tests/FakeIntelUcGuc.hpp:
// the registers per platform, success and failure answers, a migrated VF, busy answers with and without a final response, retry back-off,
// lost requests and their resends, answers of the wrong type, bad requests, and several threads sharing one transport.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kSuccess = 0xF0000000, kFailure = 0xE0000000, kBusy = 0xB0000000, kRetry = 0xD0000000;

UcPlatform platform(uint16_t graphics, bool media_gt = false) {
  UcPlatform p;
  p.platform = graphics < 1100 ? UcPlatformId::Skylake : UcPlatformId::MeteorLake;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  return p;
}

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  UcPlatform p;
  UcMmioTransport mmio;
  explicit Rig(uint16_t graphics, bool media_gt = false)
      : guc(time, graphics < 1100, media_gt), p(platform(graphics, media_gt)), mmio(guc.gt, time, p) {}
};

void test_registers() {
  {
    Rig rig(1270);
    CHECK(rig.mmio.data_register(0) == 0x190240 && rig.mmio.data_register(3) == 0x19024C && rig.mmio.doorbell_register() == 0x1901F0);
    rig.guc.mmio = [](const std::vector<uint32_t>& r) { return std::vector<uint32_t>{kSuccess | 0x1234, r[1] + 1, 0, 7}; };
    const uint32_t request[] = {hxg_request(HxgType::Request, 0x4100), 41, 2, 3};
    UcMmioReply reply;
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(request, 4), &reply) == UcMmioStatus::Ok);
    CHECK(reply.data0 == 0x1234 && reply.response[1] == 42 && reply.response[3] == 7 && reply.resends == 0);
    CHECK(rig.guc.gt.wrote_exactly({{0x190240, request[0]}, {0x190244, 41}, {0x190248, 2}, {0x19024C, 3}, {0x1901F0, 0}}));
    CHECK(rig.guc.doorbells == 1);
  }
  {
    Rig rig(1270, true);
    CHECK(rig.mmio.data_register(0) == 0x190310 && rig.mmio.doorbell_register() == 0x190304);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{kSuccess}; };
    const uint32_t request[] = {hxg_request(HxgType::Request, 0x0508)};
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(request, 1), nullptr) == UcMmioStatus::Ok);
    CHECK(rig.guc.gt.wrote_exactly({{0x190310, request[0]}, {0x190304, 0}}));
  }
  {
    Rig rig(900);
    CHECK(rig.mmio.data_register(0) == 0xC180 && rig.mmio.doorbell_register() == 0xC4C8 && rig.mmio.doorbell_value() == 1);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{kSuccess}; };
    const uint32_t request[] = {hxg_request(HxgType::Request, 0x4505), 1};
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(request, 2), nullptr) == UcMmioStatus::Ok);
    CHECK(rig.guc.gt.wrote_exactly({{0xC180, request[0]}, {0xC184, 1}, {0xC4C8, 1}}));
  }
}

void test_failures() {
  const uint32_t request[] = {hxg_request(HxgType::Request, 0x4509), 0};
  const ArrayView<const uint32_t> req(request, 2);
  {
    Rig rig(1200);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{kFailure | (0x23u << 16) | 0x30}; };
    UcMmioReply reply;
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::Failure && reply.error == 0x30 && reply.hint == 0x23);
  }
  {
    Rig rig(1200);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{kFailure | 0x107}; };
    UcMmioReply reply;
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::VfMigrated && reply.error == 0x107);
  }
  {
    // Busy, then the answer 30 ms later.
    Rig rig(1200);
    rig.guc.mmio = [&rig](const std::vector<uint32_t>&) {
      rig.time.at(30'000, [&rig] { rig.guc.gt.poke(0x190240, kSuccess | 9); });
      return std::vector<uint32_t>{kBusy};
    };
    UcMmioReply reply;
    const uint64_t before = rig.time.now_us();
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::Ok && reply.data0 == 9);
    CHECK(rig.time.now_us() - before >= 30'000 && rig.time.now_us() - before < 40'000);
  }
  {
    // Busy for ever: 2 s.
    Rig rig(1200);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{kBusy}; };
    const uint64_t before = rig.time.now_us();
    CHECK(rig.mmio.send(req, nullptr) == UcMmioStatus::BusyTimeout);
    CHECK(rig.time.now_us() - before >= kMmioBusyTimeoutUs);
  }
  {
    // Busy then a "retry" final answer is not a response type: the busy wait only ends on success or failure.
    Rig rig(1200);
    rig.guc.mmio = [&rig](const std::vector<uint32_t>&) {
      rig.time.at(1'000, [&rig] { rig.guc.gt.poke(0x190240, kRetry); });
      return std::vector<uint32_t>{kBusy};
    };
    CHECK(rig.mmio.send(req, nullptr) == UcMmioStatus::BusyTimeout);
  }
  {
    // Three retries, then success: delays 1, 2 and 4 ms, request written each time.
    Rig rig(1200);
    int calls = 0;
    rig.guc.mmio = [&calls](const std::vector<uint32_t>&) { return std::vector<uint32_t>{++calls <= 3 ? kRetry : kSuccess}; };
    UcMmioReply reply;
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::Ok && reply.resends == 3 && rig.guc.doorbells == 4);
    CHECK(rig.time.total_delay_us() >= 7'000 && rig.time.total_delay_us() < 8'000);
  }
  {
    // Retry for ever: gives up after kMmioMaxRetries, the back-off capped at 256 ms.
    Rig rig(1200);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{kRetry}; };
    CHECK(rig.mmio.send(req, nullptr) == UcMmioStatus::RetryExhausted);
    CHECK(rig.guc.doorbells == kMmioMaxRetries + 1);
    const uint64_t backoff = 1'000 + 2'000 + 4'000 + 8'000 + 16'000 + 32'000 + 64'000 + 128'000 + uint64_t{kMmioMaxRetries - 8} * 256'000;
    CHECK(rig.time.total_delay_us() >= backoff && rig.time.total_delay_us() < backoff + 100'000);
  }
  {
    // Lost: no answer at all; two resends 256 ms apart, then Lost.
    Rig rig(1200);
    UcMmioReply reply;
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::Lost && reply.resends == 2 && rig.guc.doorbells == 3);
    CHECK(rig.time.total_delay_us() >= 3 * kMmioReplyTimeoutUs + 2 * kMmioLostDelayUs);
  }
  {
    // Lost once (the GuC went through an FLR), answered on the resend.
    Rig rig(1200);
    int calls = 0;
    rig.guc.mmio = [&calls](const std::vector<uint32_t>&) { return ++calls == 1 ? std::vector<uint32_t>{} : std::vector<uint32_t>{kSuccess | 5}; };
    UcMmioReply reply;
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::Ok && reply.data0 == 5 && reply.resends == 1);
  }
  {
    // An answer from the GuC of another type (an event or a request): protocol error.
    Rig rig(1200);
    rig.guc.mmio = [](const std::vector<uint32_t>&) { return std::vector<uint32_t>{0x90008002}; };
    CHECK(rig.mmio.send(req, nullptr) == UcMmioStatus::ProtocolError);
  }
  {
    // A dead device: all-ones reads as origin GuC, type success.
    Rig rig(1200);
    rig.guc.gt.set_dead(true);
    UcMmioReply reply;
    CHECK(rig.mmio.send(req, &reply) == UcMmioStatus::Ok && reply.data0 == 0x0FFFFFFF);
  }
  // Bad requests touch no register.
  {
    Rig rig(1200);
    const uint32_t five[] = {hxg_request(HxgType::Request, 1), 0, 0, 0, 0};
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(five, 5), nullptr) == UcMmioStatus::BadRequest);
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(five, 0), nullptr) == UcMmioStatus::BadRequest);
    const uint32_t event[] = {hxg_request(HxgType::Event, 1)};
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(event, 1), nullptr) == UcMmioStatus::BadRequest);
    const uint32_t fast[] = {hxg_request(HxgType::FastRequest, 1)};
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(fast, 1), nullptr) == UcMmioStatus::BadRequest);
    const uint32_t from_guc[] = {hxg_request(HxgType::Request, 1, 0, HxgOrigin::Guc)};
    CHECK(rig.mmio.send(ArrayView<const uint32_t>(from_guc, 1), nullptr) == UcMmioStatus::BadRequest);
    CHECK(rig.guc.gt.writes().empty());
  }
  CHECK(uc_mmio_status_name(UcMmioStatus::Lost) != nullptr);
}

void test_threads() {
  // Four threads share one transport; the model answers with the request's own parameter, so a request whose registers were overwritten by
  // another thread's before the doorbell would get the wrong answer.
  Rig rig(1270);
  rig.guc.mmio = [](const std::vector<uint32_t>& r) {
    std::this_thread::yield();
    return std::vector<uint32_t>{kSuccess | (r[1] & 0xFFFFFFF), r[2], r[3]};
  };
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &wrong, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        const uint32_t request[] = {hxg_request(HxgType::Request, 0x4100), t * 1000 + i, t, i};
        UcMmioReply reply;
        const UcMmioStatus s = rig.mmio.send(ArrayView<const uint32_t>(request, 4), &reply);
        if (s != UcMmioStatus::Ok || reply.data0 != t * 1000 + i || reply.response[1] != t || reply.response[2] != i) wrong.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(wrong.load() == 0);
  CHECK(rig.guc.doorbells == 800);
}

}  // namespace

int main() {
  test_registers();
  test_failures();
  test_threads();
  if (g_failed) {
    printf("IntelUcMmioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcMmioTest: all passed\n");
  return 0;
}
