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

// Host test of the SR-IOV guest (docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.5) against tests/FakeAmdPolarisMailbox.hpp: detection
// on every chip, a request with its acknowledgement and its time-out (the message withdrawn), receiving with and without RCV_MSG_VALID,
// the acknowledgement that is never cleared, the guest's state machine through load, unload and a guest reset with every wrong-state
// refusal, the host reset announced through IH source 135 and recovered, the interrupt enables and sources, and two threads using one
// guest.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisMailbox.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisVirt.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisMailbox;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kVf = 1u | 1u << 31;

struct Guest {
  explicit Guest(Chip chip, uint32_t identifier = kVf) : gpu(chip_info(chip).apu), mailbox(gpu), access(mailbox, time, chip_info(chip)) {
    gpu.poke(reg::kBifIovFuncIdentifier, identifier);
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisMailbox mailbox;
  AmdPolarisAccess access;
};

void test_detection() {
  for (const Chip chip : {Chip::Tonga, Chip::Fiji}) {
    Guest g(chip);
    const VirtDetection d = detect_virtualization(g.access);
    CHECK(d.virtual_function && d.iov_enabled);
    AmdPolarisVirt virt(g.access);
    CHECK(virt.active());
    Guest pf(chip, 1u << 31);   // the physical function of an SR-IOV device
    CHECK(!detect_virtualization(pf.access).virtual_function);
    CHECK(detect_virtualization(pf.access).iov_enabled);
    Guest passthrough(chip, 0);
    CHECK(!AmdPolarisVirt(passthrough.access).active());
  }
  for (const Chip chip : {Chip::Topaz, Chip::Carrizo, Chip::Stoney, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    Guest g(chip);
    CHECK(!detect_virtualization(g.access).virtual_function);
    AmdPolarisVirt virt(g.access);
    CHECK(!virt.active());
    CHECK(virt.request_init_access() == VirtStatus::NotVirtual);
    CHECK(g.mailbox.requests().empty());
  }
  CHECK(strcmp(virt_status_name(VirtStatus::NoAck), virt_status_name(VirtStatus::Done)) != 0);
  CHECK(strcmp(virt_state_name(VirtState::Running), "running") == 0);
}

void test_mailbox() {
  Guest g(Chip::Fiji);
  CHECK(mailbox_send(g.access, VirtRequest::ReleaseInit) == VirtStatus::Done);
  CHECK(g.mailbox.requests() == std::vector<uint32_t>{2});
  CHECK_EQ(g.gpu.peek(reg::kMailboxControl) & 3, 0);   // valid withdrawn, the ack gone with it
  // No acknowledgement: 12 s of 5 ms polls, then the message is withdrawn.
  g.mailbox.ack_stuck = true;
  const uint64_t before = g.time.now_us();
  CHECK(mailbox_send(g.access, VirtRequest::LogVfError) == VirtStatus::NoAck);
  CHECK(g.time.now_us() - before >= kMailboxTimeoutUs);
  CHECK(g.time.now_us() - before < kMailboxTimeoutUs + 2 * kMailboxPollUs);
  CHECK_EQ(g.gpu.peek(reg::kMailboxControl) & 1, 0);
  g.mailbox.ack_stuck = false;
  // Receiving: the wrong code is "nothing yet"; a matching code without RCV_MSG_VALID too (except FLR complete).
  g.gpu.poke(reg::kMailboxMsgbufRcvDw0, 1);
  CHECK(mailbox_receive(g.access, VirtEvent::Ready, kMailboxPollUs, 50'000) == VirtStatus::NoAnswer);
  g.mailbox.post(2, true);
  CHECK(mailbox_receive(g.access, VirtEvent::Ready, kMailboxPollUs, 50'000) == VirtStatus::NoAnswer);
  CHECK(mailbox_receive(g.access, VirtEvent::FlrNotification) == VirtStatus::Done);
  CHECK_EQ(g.gpu.peek(reg::kMailboxControl) & (1u << 8 | 1u << 9), 0);
  CHECK_EQ(g.mailbox.acknowledged(), 1);
  g.mailbox.post(3, false);
  CHECK(mailbox_receive(g.access, VirtEvent::FlrComplete) == VirtStatus::Done);
  // The host never takes its message back.
  g.mailbox.valid_stuck = true;
  g.mailbox.post(1, true);
  CHECK(mailbox_receive(g.access, VirtEvent::Ready) == VirtStatus::NotCleared);
  g.mailbox.valid_stuck = false;
}

void test_state_machine() {
  Guest g(Chip::Tonga);
  AmdPolarisVirt virt(g.access);
  CHECK(virt.state() == VirtState::Idle);
  CHECK(virt.release_init_access() == VirtStatus::WrongState);
  CHECK(virt.request_fini_access() == VirtStatus::WrongState);
  CHECK(virt.release_fini_access() == VirtStatus::WrongState);
  CHECK(g.mailbox.requests().empty());
  // Load.
  CHECK(virt.request_init_access() == VirtStatus::Done);
  CHECK(virt.state() == VirtState::InitAccess);
  CHECK(virt.request_init_access() == VirtStatus::WrongState);
  CHECK(virt.release_init_access() == VirtStatus::Done);
  CHECK(virt.state() == VirtState::Running);
  // Unload.
  CHECK(virt.request_fini_access() == VirtStatus::Done);
  CHECK(virt.state() == VirtState::FiniAccess);
  CHECK(virt.release_fini_access() == VirtStatus::Done);
  CHECK(virt.state() == VirtState::Idle);
  CHECK(g.mailbox.requests() == (std::vector<uint32_t>{1, 2, 3, 4}));
  CHECK_EQ(g.mailbox.acknowledged(), 2);   // the two "ready" events
  // A guest reset while running: request 5, "ready", "FLR complete"; Idle, then initialised again.
  CHECK(virt.request_init_access() == VirtStatus::Done);
  CHECK(virt.release_init_access() == VirtStatus::Done);
  CHECK(virt.request_reset() == VirtStatus::Done);
  CHECK(virt.state() == VirtState::Idle);
  CHECK(virt.request_init_access() == VirtStatus::Done);
  CHECK(virt.release_init_access() == VirtStatus::Done);
  // The host does not answer: the state stays.
  g.mailbox.silent = true;
  const uint64_t before = g.time.now_us();
  CHECK(virt.request_fini_access() == VirtStatus::NoAnswer);
  CHECK(g.time.now_us() - before >= kMailboxTimeoutUs);
  CHECK(virt.state() == VirtState::Running);
  g.mailbox.silent = false;
  // No FLR complete after a reset: NoAnswer, the guest must start over.
  g.mailbox.no_flr_complete = true;
  CHECK(virt.request_reset() == VirtStatus::NoAnswer);
  CHECK(virt.state() == VirtState::Idle);
  g.mailbox.no_flr_complete = false;
  g.mailbox.ack_stuck = true;
  CHECK(virt.request_init_access() == VirtStatus::NoAck);
  CHECK(virt.state() == VirtState::Idle);
}

void test_host_flr() {
  Guest g(Chip::Fiji);
  AmdPolarisVirt virt(g.access);
  AmdPolarisIhSources sources;
  CHECK(virt.attach_interrupts(sources));
  CHECK(!virt.attach_interrupts(sources));
  virt.set_interrupts(true);
  CHECK_EQ(g.gpu.peek(reg::kMailboxIntCntl) & 3, 3);
  CHECK(virt.host_flr_recovery() == VirtStatus::WrongState);
  CHECK(virt.request_init_access() == VirtStatus::Done);
  CHECK(virt.release_init_access() == VirtStatus::Done);
  // The ack interrupt is counted only; a valid interrupt with another code is ignored.
  IhEntry ack;
  ack.source = reg::kSrcBifVfPfMsgbufAck;
  sources.dispatch(ack);
  CHECK_EQ(virt.ack_interrupts(), 1);
  g.mailbox.post(255, true);
  IhEntry valid;
  valid.source = reg::kSrcBifPfVfMsgbufValid;
  sources.dispatch(valid);
  CHECK(!virt.flr_pending());
  CHECK(mailbox_receive(g.access, VirtEvent::TextMessage) == VirtStatus::Done);
  // The FLR notification.
  g.mailbox.post(2, true);
  sources.dispatch(valid);
  CHECK(virt.flr_pending());
  CHECK_EQ(virt.flr_notifications(), 1);
  // The host completes the reset after the notification was acknowledged; the recovery waits for it.
  g.time.at(20'000, [&] { g.mailbox.post(3, false); });
  const uint64_t before = g.time.now_us();
  CHECK(virt.host_flr_recovery() == VirtStatus::Done);
  CHECK(g.time.now_us() - before >= 20'000);
  CHECK(!virt.flr_pending());
  CHECK(virt.state() == VirtState::Idle);
  CHECK(virt.request_init_access() == VirtStatus::Done);
  virt.set_interrupts(false);
  CHECK_EQ(g.gpu.peek(reg::kMailboxIntCntl) & 3, 0);
  virt.detach_interrupts(sources);
  sources.dispatch(valid);
  CHECK_EQ(sources.unhandled(), 1);
  CHECK(virt.attach_interrupts(sources));
}

void test_threads() {
  // Two threads cycle the guest; the mutex keeps the requests in pairs.
  Guest g(Chip::Tonga);
  AmdPolarisVirt virt(g.access);
  std::atomic<int> cycles{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 20; ++i) {
        if (virt.request_init_access() == VirtStatus::Done) {
          if (virt.release_init_access() != VirtStatus::Done) ++g_failed;
          if (virt.request_fini_access() != VirtStatus::Done && virt.state() != VirtState::FiniAccess) continue;
          (void)virt.release_fini_access();
          ++cycles;
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  const auto requests = g.mailbox.requests();
  // Every 1 is followed by 2, and every 3 by 4 (no other thread's request in between).
  for (size_t i = 0; i < requests.size(); ++i) {
    if (requests[i] == 1 || requests[i] == 3) {
      CHECK(i + 1 < requests.size());
      if (i + 1 < requests.size()) CHECK_EQ(requests[i + 1], requests[i] + 1);
    }
  }
  CHECK(cycles.load() >= 1);
  CHECK(virt.state() == VirtState::Idle);
}

}  // namespace

int main() {
  test_detection();
  test_mailbox();
  test_state_machine();
  test_host_flr();
  test_threads();
  if (g_failed != 0) {
    printf("AmdPolarisVirtTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisVirtTest: all passed\n");
  return 0;
}
