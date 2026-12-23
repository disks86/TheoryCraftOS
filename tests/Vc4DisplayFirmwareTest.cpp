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

// Vc4DisplayFirmware: the mailbox port over a register model (FULL/EMPTY handshakes, a reply for another channel, timeouts), and the display's
// firmware calls against a pretend firmware that answers property messages the way Vc4Display.md section 8 and 15 describe (NOTIFY_DISPLAY_DONE,
// GET_MAX_CLOCK_RATE, GET/SET_DOMAIN_STATE), including refusals and wrong answers.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A firmware that answers in place, as the real one does: it walks the tags of the message at the address it was sent.
class FakeFirmware final : public IVcMailboxPort, public IVcMessageMemory {
 public:
  static constexpr uint32_t kBus = 0xc0001000;
  uint32_t words_[64] = {};
  bool domain_interface = true;
  bool refuse = false;           // answers with the parse-error code
  bool wrong_clock = false;      // answers GET_MAX_CLOCK_RATE for another clock
  bool wrong_state = false;      // SET_DOMAIN_STATE reports the old state
  bool silent = false;           // never answers
  uint32_t core_hz = 600000000;
  std::vector<uint32_t> tags_seen;
  std::vector<std::pair<uint32_t, uint32_t>> domain_sets;
  uint32_t domain_state[32] = {};

  ArrayView<uint32_t> words() override { return words_; }
  uint32_t bus_address() const override { return kBus; }

  bool send(uint32_t channel, uint32_t value) override {
    if (channel != kVcMailboxPropertyChannel || value != kBus) return false;
    if (silent) return true;
    answer();
    pending_ = true;
    return true;
  }
  bool receive(uint32_t channel, uint32_t* value) override {
    if (!pending_ || channel != kVcMailboxPropertyChannel) return false;
    pending_ = false;
    *value = kBus;
    return true;
  }

 private:
  void answer() {
    if (refuse) {
      words_[1] = 0x80000001;
      return;
    }
    words_[1] = 0x80000000;
    uint32_t at = 2;
    while (at + 3 <= 64 && words_[at] != 0) {
      const uint32_t id = words_[at], bytes = words_[at + 1];
      uint32_t* v = &words_[at + 3];
      uint32_t used = 0;
      tags_seen.push_back(id);
      if (id == kTagNotifyDisplayDone) {
        used = 0;
      } else if (id == vc_tag::kGetMaxClockRate) {
        v[1] = v[0] == vc_clock::kCore ? core_hz : 0;
        if (wrong_clock) v[0] = vc_clock::kArm;
        used = 8;
      } else if (id == kTagGetDomainState) {
        if (domain_interface) v[1] = v[0] < 32 ? domain_state[v[0]] : 0;
        used = 8;   // an old firmware echoes the request unchanged
      } else if (id == kTagSetDomainState) {
        domain_sets.push_back({v[0], v[1]});
        if (v[0] < 32 && !wrong_state) domain_state[v[0]] = v[1];
        if (wrong_state) v[1] = !v[1];
        used = 8;
      }
      words_[at + 2] = 0x80000000 | used;
      at += 3 + bytes / 4;
    }
  }
  bool pending_ = false;
};

void port() {
  FakeDriverTime time;
  RegisterModel mailbox("mailbox", 0x40);
  RegisterMailboxPort p(mailbox, time);
  // Write status FULL for a while, then free: the write waits for it.
  mailbox.define(RegisterMailboxPort::kWriteStatus).script({RegisterMailboxPort::kFull, RegisterMailboxPort::kFull, 0});
  CHECK(p.send(8, 0xc0001000));
  CHECK(mailbox.wrote_exactly({{RegisterMailboxPort::kWrite, 0xc0001008}}));
  CHECK(!p.send(8, 0xc0001004) && !p.send(16, 0xc0001000));   // unaligned, bad channel
  // A reply for channel 1 first, then ours.
  mailbox.define(RegisterMailboxPort::kReadStatus).script({RegisterMailboxPort::kEmpty, 0, 0});
  mailbox.define(RegisterMailboxPort::kRead).script({0x12340001, 0xc0001008});
  uint32_t value = 0;
  CHECK(p.receive(8, &value) && value == 0xc0001000);
  // Never FULL-free / never non-empty: a timeout after 1 s, not a hang.
  mailbox.poke(RegisterMailboxPort::kWriteStatus, RegisterMailboxPort::kFull);
  const uint64_t before = time.now_us();
  CHECK(!p.send(8, 0xc0001000));
  CHECK(time.now_us() - before >= kMailboxTimeoutUs && time.now_us() - before < kMailboxTimeoutUs + 1000);
  mailbox.poke(RegisterMailboxPort::kReadStatus, RegisterMailboxPort::kEmpty);
  CHECK(!p.receive(8, &value));
  // Only replies for other channels: also a timeout.
  mailbox.poke(RegisterMailboxPort::kReadStatus, 0);
  mailbox.poke(RegisterMailboxPort::kRead, 0x00000003);
  CHECK(!p.receive(8, &value));
}

void calls() {
  FakeFirmware fw;
  VcMailbox mailbox(fw, fw);
  CHECK(notify_display_done(mailbox));
  CHECK(fw.tags_seen.size() == 1 && fw.tags_seen[0] == 0x00030066);
  CHECK(*max_core_clock(mailbox) == 600000000);
  fw.wrong_clock = true;
  CHECK(!max_core_clock(mailbox));
  fw.wrong_clock = false;
  fw.refuse = true;
  CHECK(!notify_display_done(mailbox) && !max_core_clock(mailbox));
  fw.refuse = false;
  fw.silent = true;
  CHECK(!notify_display_done(mailbox));
  fw.silent = false;

  CoreClockLimits limits = core_clock_limits(500000000);
  CHECK(!limits.hdmi_above_340mhz && !limits.wide_4k_50hz);
  limits = core_clock_limits(550000000);
  CHECK(limits.hdmi_above_340mhz && !limits.wide_4k_50hz);
  limits = core_clock_limits(600000000);
  CHECK(limits.hdmi_above_340mhz && limits.wide_4k_50hz);
}

void domains() {
  {
    FakeFirmware fw;
    fw.domain_state[22] = 1;
    VcMailbox mailbox(fw, fw);
    FirmwarePowerDomains d(mailbox);
    CHECK(!d.set(PowerDomain::Hdmi, true));   // before detection
    CHECK(fw.domain_sets.empty());
    CHECK(d.detect() && d.available());
    CHECK(d.set(PowerDomain::Hdmi, true) && d.set(PowerDomain::Dsi1, true) && d.set(PowerDomain::Hdmi, false));
    CHECK(fw.domain_sets.size() == 3 && fw.domain_sets[0] == std::make_pair(6u, 1u) && fw.domain_sets[1] == std::make_pair(19u, 1u) &&
          fw.domain_sets[2] == std::make_pair(6u, 0u));
    CHECK(firmware_domain(PowerDomain::Vec) == 8 && firmware_domain(PowerDomain::Dsi0) == 18);
    fw.wrong_state = true;
    CHECK(!d.set(PowerDomain::Vec, true));
    fw.wrong_state = false;
    fw.refuse = true;
    CHECK(!d.set(PowerDomain::Vec, true));
  }
  {
    // An old firmware leaves the probe state as sent: no interface, nothing offered.
    FakeFirmware fw;
    fw.domain_interface = false;
    VcMailbox mailbox(fw, fw);
    FirmwarePowerDomains d(mailbox);
    CHECK(!d.detect() && !d.available());
    CHECK(!d.set(PowerDomain::Hdmi, true) && fw.domain_sets.empty());
  }
  {
    FakeFirmware fw;
    fw.refuse = true;
    VcMailbox mailbox(fw, fw);
    FirmwarePowerDomains d(mailbox);
    CHECK(!d.detect());
  }
}

// A firmware that finds the message through the bus address it is sent, as the real one does: it reads the words of the DmaMessageMemory only if
// the address it got is that memory's, and only after the CPU cleaned it (the test counts the cache calls through a wrapper).
class DmaFirmware final : public IVcMailboxPort, public IVcMessageMemory {
 public:
  DmaMessageMemory& memory;
  uint32_t sent = 0, cleans = 0, invalidates = 0;
  bool answered = false, saw_notify = false;
  explicit DmaFirmware(DmaMessageMemory& m) : memory(m) {}
  ArrayView<uint32_t> words() override { return memory.words(); }
  uint32_t bus_address() const override { return memory.bus_address(); }
  void clean() override { ++cleans; memory.clean(); }
  void invalidate() override { ++invalidates; memory.invalidate(); }
  bool send(uint32_t channel, uint32_t value) override {
    sent = value;
    if (channel != kVcMailboxPropertyChannel || value != memory.bus_address() || cleans == 0) return false;
    ArrayView<uint32_t> w = memory.words();
    saw_notify = w[0] >= 20 && w[1] == 0 && w[2] == kTagNotifyDisplayDone;
    w[1] = 0x80000000;
    w[4] = 0x80000000;
    answered = true;
    return true;
  }
  bool receive(uint32_t channel, uint32_t* value) override {
    if (!answered || channel != kVcMailboxPropertyChannel) return false;
    answered = false;
    *value = sent;
    return true;
  }
};

void message_memory() {
  // BCM2712: the bus address is the physical address.
  {
    DmaArena arena;
    DmaMessageMemory memory;
    CHECK(!memory.valid() && memory.words().empty());
    CHECK(memory.allocate(arena, chip_info(Chip::Bcm2712D0)));
    CHECK(memory.valid() && memory.words().size() == DmaMessageMemory::kWords);
    CHECK(memory.bus_address() == driver::dma_bus_address(memory.words().data()));
    CHECK(memory.bus_address() % 16 == 0 && arena.is_device_memory(memory.words().data()));
    CHECK(arena.live_device_allocations() == 1);
    // A whole call through it: NOTIFY_DISPLAY_DONE reaches the firmware at that address after a clean, the answer is read after an invalidate.
    DmaFirmware fw(memory);
    VcMailbox mailbox(fw, fw);
    CHECK(notify_display_done(mailbox));
    CHECK(fw.saw_notify && fw.sent == memory.bus_address() && fw.cleans == 1 && fw.invalidates >= 1);
    // Allocating again replaces the block.
    CHECK(memory.allocate(arena, chip_info(Chip::Bcm2712C0)));
    CHECK(arena.live_device_allocations() == 1);
    memory.release();
    CHECK(!memory.valid() && arena.live_device_allocations() == 0);
  }
  // The window of the other chips: bus = physical + offset.
  for (Chip c : {Chip::Bcm2835, Chip::Bcm2837, Chip::Bcm2711}) {
    DmaArena arena;
    DmaMessageMemory memory;
    const ChipInfo& chip = chip_info(c);
    const bool ok = memory.allocate(arena, chip);
    // The arena lies below 2 GiB; whether it is inside a 512 MiB or 1 GiB window depends on where the host put it.
    if (ok) {
      const uint64_t physical = driver::dma_bus_address(memory.words().data());
      CHECK(memory.bus_address() == chip.dma.bus_offset + physical);
      CHECK(physical + DmaMessageMemory::kWords * 4 <= chip.dma.bytes);
    } else {
      CHECK(arena.live_device_allocations() == 0);
    }
  }
  // A window the arena lies outside of, and one whose bus addresses leave 32 bits: refused, nothing kept.
  {
    DmaArena arena;
    DmaMessageMemory memory;
    ChipInfo tiny = chip_info(Chip::Bcm2711);
    tiny.dma.bytes = 0x1000;
    CHECK(!memory.allocate(arena, tiny) && !memory.valid());
    CHECK(arena.live_device_allocations() == 0);
    ChipInfo high = chip_info(Chip::Bcm2712D0);
    high.dma.bus_offset = 0xfffffff0ull;
    CHECK(!memory.allocate(arena, high));
    CHECK(arena.live_device_allocations() == 0);
    ChipInfo odd = chip_info(Chip::Bcm2712D0);
    odd.dma.bus_offset = 8;   // not 16-byte aligned as the firmware sees it
    CHECK(!memory.allocate(arena, odd));
    CHECK(arena.live_device_allocations() == 0);
  }
  // Allocation failure.
  {
    DmaArena arena;
    arena.fail_after(0);
    DmaMessageMemory memory;
    CHECK(!memory.allocate(arena, chip_info(Chip::Bcm2712D0)) && !memory.valid());
    CHECK(arena.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  message_memory();
  port();
  calls();
  domains();
  if (g_failed) {
    printf("Vc4DisplayFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayFirmwareTest: all passed\n");
  return 0;
}
