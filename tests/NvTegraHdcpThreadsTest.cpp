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

// Host test of HDCP 1.x (Tegra.md 12.13) from several threads at once: an HDMI-block transmitter and a SOR transmitter share one KFUSE and
// authenticate over and over on their own threads (a KFUSE read that interleaved with the other's would hand one of them wrong keys, which the model
// answers with SROM_ERR); a third thread polls both and a fourth replaces their revocation lists and reads their state meanwhile. Every
// authentication succeeds, nothing deadlocks, the KFUSE model sees no read while powered down. Real threads (tests/HostThreads.cpp).
//
// Run: tests/run_host_tests.sh NvTegraHdcpThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraHdcp.hpp"
#include "FakePlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdcp.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Link final : INvTegraHdcpLink {
  NvTegraHdcpPort port;
  explicit Link(NvTegraHdcpPort p) : port(p) {}
  bool hdcp_capable() const override { return true; }
  bool link_enabled() const override { return true; }
  NvTegraHdcpPort hdcp_port() const override { return port; }
};

struct Transmitter {
  FakeHdcpTransmitter tx;
  FakeHdcpReceiver rx;
  Link link;
  NvTegraHdcp hdcp;
  Transmitter(NvTegraHdcpPort port, FakeDriverTime* time, NvTegraKfuse* kfuse, const FakeKfuse& keys)
      : tx(port == NvTegraHdcpPort::HdmiBlock ? std::vector<FakeHdcpTransmitter::Column>{FakeHdcpTransmitter::hdmi_column()}
                                              : std::vector<FakeHdcpTransmitter::Column>{FakeHdcpTransmitter::sor_tmds_column()},
           port == NvTegraHdcpPort::HdmiBlock ? FakeHdcpTransmitter::hdmi_keys() : FakeHdcpTransmitter::sor_keys(), 0x40000),
        rx(time),
        link(port) {
    tx.expected_keys.assign(keys.keys, keys.keys + 144);
    NvTegraHdcp::Config c;
    c.registers = &tx;
    c.time = time;
    c.kfuse = kfuse;
    c.link = &link;
    c.ddc = &rx;
    CHECK(hdcp.initialize(c));
  }
};

}  // namespace

int main() {
  EventLog log;
  FakeDriverTime time;
  FakeKfuse kfuse_regs;
  driver::PlatformDevice node = FakePlatformBus::make("kfuse@7000fc00", "nvidia,tegra124-kfuse");
  NvTegraKfuse kfuse;
  NvTegraKfuse::Config kc;
  kc.device = &node;
  kc.registers = &kfuse_regs;
  kc.time = &time;
  CHECK(kfuse.initialize(kc));
  Transmitter a(NvTegraHdcpPort::HdmiBlock, &time, &kfuse, kfuse_regs);
  Transmitter b(NvTegraHdcpPort::SorTmds, &time, &kfuse, kfuse_regs);

  constexpr int kRounds = 40;
  std::atomic<bool> done{false};
  std::atomic<int> successes{0};
  auto worker = [&](Transmitter& t) {
    for (int i = 0; i < kRounds; ++i) {
      const int error = t.hdcp.enable();
      if (error == 0) ++successes;
      else printf("enable failed: %d %s\n", error, t.hdcp.status());
      t.hdcp.disable();
    }
  };
  std::vector<std::thread> threads;
  threads.emplace_back(worker, std::ref(a));
  threads.emplace_back(worker, std::ref(b));
  threads.emplace_back([&] {
    while (!done.load()) {
      a.hdcp.poll();
      b.hdcp.poll();
      std::this_thread::yield();
    }
  });
  threads.emplace_back([&] {
    uint64_t list[4] = {0x1, 0x2, 0x3, 0x4};
    uint64_t seen = 0;
    while (!done.load()) {
      list[0] = (list[0] + 1) & 0xff;
      CHECK(a.hdcp.set_revocation_list(ArrayView<const uint64_t>(list, 4)) == 0);
      CHECK(b.hdcp.set_revocation_list(ArrayView<const uint64_t>(list, 4)) == 0);
      seen += a.hdcp.authentications() + b.hdcp.failures();
      std::this_thread::yield();
    }
    (void)seen;
  });
  threads[0].join();
  threads[1].join();
  done.store(true);
  threads[2].join();
  threads[3].join();
  CHECK(successes.load() == 2 * kRounds);
  CHECK(a.hdcp.failures() == 0 && b.hdcp.failures() == 0 && kfuse.reads() == 2u * kRounds);
  CHECK(kfuse_regs.violations.empty() && kfuse_regs.pd == 1);
  CHECK(a.hdcp.state() == NvTegraHdcpState::Off && b.hdcp.state() == NvTegraHdcpState::Off);
  if (g_failed.load()) {
    printf("NvTegraHdcpThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraHdcpThreadsTest: all checks passed\n");
  return 0;
}
