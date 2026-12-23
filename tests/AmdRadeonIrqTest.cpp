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

// Radeon interrupts (RadeonKmsCore/AmdRadeonIrq) against docs/Hardware/AMD/RadeonKmsCore.md section 14: the family call only on
// changes between zero and non-zero, clear-all before enabling and after a reset, unbalanced puts, the deferred events in thread
// context (folded while running), the IH write pointer in the write-back page, and threads taking and dropping sources at once.
// Built with tests/HostThreads.cpp: the deferred work has a thread; pump() is also exercised.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonIrq.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

class FakeIrqHardware final : public IAmdRadeonIrqHardware {
 public:
  std::mutex mutex;
  std::vector<std::string> log;
  uint64_t enables = 0;
  void set_enables(uint64_t enabled) override {
    std::lock_guard<std::mutex> guard(mutex);
    enables = enabled;
    log.push_back("set " + std::to_string(enabled));
  }
  void clear_all() override {
    std::lock_guard<std::mutex> guard(mutex);
    enables = 0;
    log.push_back("clear");
  }
};

class FakeEvents final : public IAmdRadeonIrqEvents {
 public:
  std::mutex mutex;
  std::vector<std::string> log;
  std::atomic<int> runs{0};
  void hotplug(uint32_t pins) override { add("hpd " + std::to_string(pins)); }
  void dp_short_pulse(uint32_t pins) override { add("dp " + std::to_string(pins)); }
  void audio_format(uint32_t encoders) override { add("afmt " + std::to_string(encoders)); }
  void thermal() override { add("thermal"); }
  void add(const std::string& line) {
    std::lock_guard<std::mutex> guard(mutex);
    log.push_back(line);
    runs.fetch_add(1);
  }
  std::vector<std::string> take() {
    std::lock_guard<std::mutex> guard(mutex);
    std::vector<std::string> out;
    out.swap(log);
    return out;
  }
};

bool wait_for(const std::function<bool()>& ready) {
  for (int i = 0; i < 2000; ++i) {
    if (ready()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return ready();
}

void counts() {
  FakeIrqHardware hardware;
  FakeEvents events;
  AmdRadeonIrq irq(hardware, events);
  CHECK(static_cast<uint32_t>(irq_ring(RingIndex::Vce2)) == 7 && static_cast<uint32_t>(irq_vblank(0)) == 8 &&
        static_cast<uint32_t>(irq_pflip(5)) == 19 && static_cast<uint32_t>(irq_hpd(0)) == 20 && static_cast<uint32_t>(irq_afmt(0)) == 26 &&
        static_cast<uint32_t>(irq_dp_short_pulse(5)) == 37 && static_cast<uint32_t>(IrqSource::Thermal) == 38 && kIrqSourceCount == 40);
  // Before install: counts change, the family is not called.
  irq.get(irq_ring(RingIndex::Gfx));
  CHECK(hardware.log.empty() && irq.count(irq_ring(RingIndex::Gfx)) == 1);
  CHECK(irq.install());
  CHECK(hardware.log == (std::vector<std::string>{"clear", "set 1"}) && irq.installed());
  hardware.log.clear();
  // Only changes between zero and non-zero call the family.
  irq.get(irq_vblank(1));
  irq.get(irq_vblank(1));
  irq.put(irq_vblank(1));
  CHECK(hardware.log == (std::vector<std::string>{"set " + std::to_string(1 | irq_bit(irq_vblank(1)))}));
  irq.put(irq_vblank(1));
  CHECK(hardware.log.size() == 2 && hardware.enables == 1);
  irq.put(irq_vblank(1));   // unbalanced: ignored
  CHECK(hardware.log.size() == 2 && irq.count(irq_vblank(1)) == 0);
  irq.get(IrqSource::Count);   // not a source
  CHECK(irq.count(IrqSource::Count) == 0 && hardware.log.size() == 2);
  // Reset: clear first, then the current counts.
  irq.get(IrqSource::Thermal);
  hardware.log.clear();
  irq.reset();
  CHECK(hardware.log == (std::vector<std::string>{"clear", "set " + std::to_string(1 | irq_bit(IrqSource::Thermal))}));
  CHECK(irq.enabled() == (1 | irq_bit(IrqSource::Thermal)));
  // Uninstall: cleared, counts kept, later changes do not reach the family; install again programs them.
  hardware.log.clear();
  irq.uninstall();
  CHECK(hardware.log == (std::vector<std::string>{"clear"}) && !irq.installed());
  irq.get(irq_hpd(2));
  irq.reset();
  CHECK(hardware.log == (std::vector<std::string>{"clear", "clear"}));
  CHECK(irq.install());
  CHECK(hardware.enables == (1 | irq_bit(IrqSource::Thermal) | irq_bit(irq_hpd(2))));
  irq.uninstall();
  irq.uninstall();
}

void deferred() {
  FakeIrqHardware hardware;
  FakeEvents events;
  AmdRadeonIrq irq(hardware, events);
  CHECK(irq.install());
  irq.note_hotplug(1);
  CHECK(wait_for([&]() { return events.runs.load() >= 1; }));
  CHECK(events.take() == (std::vector<std::string>{"hpd 2"}));
  irq.note_dp_short_pulse(0);
  irq.note_dp_short_pulse(5);
  irq.note_audio_format(3);
  irq.note_thermal();
  irq.note_hotplug(6);       // no such pin
  irq.note_audio_format(6);  // no such encoder
  CHECK(wait_for([&]() { return events.runs.load() >= 4; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  std::vector<std::string> seen = events.take();
  // The four kinds may arrive in one run or in several; each pin is reported once.
  std::string all;
  for (const std::string& line : seen) all += line + ";";
  CHECK(all.find("afmt 8;") != std::string::npos && all.find("thermal;") != std::string::npos);
  CHECK(all.find("dp 33;") != std::string::npos || (all.find("dp 1;") != std::string::npos && all.find("dp 32;") != std::string::npos));
  CHECK(all.find("hpd") == std::string::npos);
  irq.uninstall();
  // After the work stopped, a noted event waits for pump().
  irq.note_hotplug(4);
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(events.take().empty());
  CHECK(irq.pump() && events.take() == (std::vector<std::string>{"hpd 16"}));
  CHECK(!irq.pump());

  // Many fast-routine notes from several threads while the thread half runs: every pin is reported at least once after its note.
  AmdRadeonIrq busy(hardware, events);
  CHECK(busy.install());
  std::vector<std::thread> raisers;
  for (uint32_t pin = 0; pin < 6; ++pin) {
    raisers.emplace_back([&, pin]() {
      for (int i = 0; i < 1000; ++i) busy.note_hotplug(pin);
    });
  }
  for (std::thread& raiser : raisers) raiser.join();
  uint32_t seen_pins = 0;
  CHECK(wait_for([&]() {
    for (const std::string& line : events.take()) seen_pins |= uint32_t(std::stoul(line.substr(4)));
    return seen_pins == 0x3f;
  }));
  busy.uninstall();

  // Threads taking and dropping sources: the family always sees the state of the counts at its last change.
  AmdRadeonIrq shared(hardware, events);
  CHECK(shared.install());
  std::vector<std::thread> users;
  for (int t = 0; t < 4; ++t) {
    users.emplace_back([&, t]() {
      for (int i = 0; i < 2000; ++i) {
        shared.get(irq_vblank(uint32_t(t % 2)));
        shared.get(irq_ring(RingIndex::Gfx));
        shared.put(irq_ring(RingIndex::Gfx));
        shared.put(irq_vblank(uint32_t(t % 2)));
      }
    });
  }
  for (std::thread& user : users) user.join();
  CHECK(shared.enabled() == 0 && hardware.enables == 0);
  shared.uninstall();
}

void ih_pointer() {
  alignas(4096) static uint8_t page[4096] = {};
  page[2048] = 0x31;   // 0x1231 with the overflow bit
  page[2049] = 0x12;
  uint32_t wptr = 0, raw = 0;
  CHECK(ih_writeback_wptr(ConstByteView(page, sizeof(page)), 0x1000, &wptr, &raw) && raw == 0x1231 && wptr == 0x230);
  CHECK(ih_writeback_wptr(ConstByteView(page, sizeof(page)), 0x10000, &wptr, &raw) && wptr == 0x1230);
  CHECK(!ih_writeback_wptr(ConstByteView(page, sizeof(page)), 0x1001, &wptr, &raw) && !ih_writeback_wptr(ConstByteView(page, sizeof(page)), 8, &wptr, &raw));
  CHECK(!ih_writeback_wptr(ConstByteView(page, 2050), 0x1000, &wptr, &raw));
}

}  // namespace

int main() {
  counts();
  deferred();
  ih_pointer();
  if (g_failed != 0) {
    printf("AmdRadeonIrqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonIrqTest: all passed\n");
  return 0;
}
