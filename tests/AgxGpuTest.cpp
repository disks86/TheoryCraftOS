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

// The kernel bring-up of Agx.md 7.2 (steps 2 and 4 to 16) and the dispatch after it (6.3, 10.9), against the RTKit coprocessor model
// (FakeAgxAsc.hpp), the GPU firmware model (FakeAgxFirmware.hpp), a register model of the `sgx` block and devicetree power properties. Also
// the device-control encoders with offsets typed in from 10.9, the decoders of the four receive rings, the firmware cache flush through the
// real FwCtl path, the object-cache flush, a coprocessor crash, and failure at every step (allocation failure at every index included) with
// nothing left allocated.
//
// No threads (tests/KernelStubs.cpp): the mailbox's thread half is pumped by AgxGpu::service(), as on a platform without a thread.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAgxAsc.hpp"
#include "FakeAgxFirmware.hpp"
#include "FakeAgxPowerTree.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxWorkQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

template <class T>
T get(const uint8_t* p) {
  T v;
  memcpy(&v, p, sizeof(T));
  return v;
}

struct Listener final : IAgxGpuListener {
  std::vector<AgxEventMessage> events;
  struct Line {
    AgxLogSource source;
    AgxLogLevel level;
    std::string context, text;
  };
  std::vector<Line> lines;
  std::vector<std::string> order;   // "log" / "event", in delivery order
  int crashes = 0;
  std::string crash_log;
  void event(const AgxEventMessage& message) override {
    events.push_back(message);
    order.push_back("event");
  }
  void log(AgxLogSource source, AgxLogLevel level, StringView context, StringView text) override {
    lines.push_back({source, level, std::string(context.data(), context.size()), std::string(text.data(), text.size())});
    order.push_back("log");
  }
  void crashed(ConstByteView crash_log_bytes) override {
    ++crashes;
    crash_log.assign(reinterpret_cast<const char*>(crash_log_bytes.data()), strnlen(reinterpret_cast<const char*>(crash_log_bytes.data()), crash_log_bytes.size()));
  }
};

struct Combo {
  Soc soc;
  FirmwareLayout layout;
};
constexpr Combo kCombos[] = {
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V12_3}},
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V13_5}},
    {Soc::T8112, {GpuLayout::G14, FirmwareVersion::V13_5}},
    {Soc::T6022, {GpuLayout::G14X, FirmwareVersion::V13_5}},
};

uint64_t sign_extend44(uint64_t address) {
  return (address & (uint64_t{1} << 43)) ? address | ~((uint64_t{1} << 44) - 1) : address;
}

struct Rig {
  Combo combo;
  DmaArena arena{512ull << 20};
  FakeDriverTime time;
  NullTlb tlb;
  FakeAgxAsc asc;
  RegisterModel sgx{"sgx", reg::kSgxBytes, nullptr, true};
  driver::DmaBuffer handoff, ttbs, pagetables;
  AgxPowerConfig power;
  Listener listener;
  FakeAgxFirmware firmware;
  AgxGpu gpu{arena, time, tlb};
  uint64_t base_device = 0, base_heap = 0;

  explicit Rig(Combo c, FakeAgxAsc::Options options = {})
      : combo(c), asc(std::move(options)), firmware(asc, c.layout.version >= FirmwareVersion::V13_0B4, device_control_message_bytes(c.layout)) {
    const ChipConfig& chip = chip_config(c.soc);
    // The identity registers (1.2) of a full chip.
    for (uint64_t offset : {reg::kIdVersion, reg::kIdUnk08, reg::kIdCounts1, reg::kIdCounts2, reg::kIdUnk18, reg::kIdClusters}) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG13) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG14X) sgx.define(offset).read_only();
    const uint32_t cores = chip.max_num_cores, gps = chip.max_num_gps;
    const uint32_t core_mask = (1u << cores) - 1;
    if (c.layout.gpu == GpuLayout::G14X) {
      sgx.poke(reg::kIdVersion, (6u << 24) | (4u << 16) | (0x11u << 8));
      sgx.poke(reg::kIdCounts1, (uint32_t{chip.num_dies} << 16) | (uint32_t{chip.max_num_clusters} / chip.num_dies << 8) | cores);
      sgx.poke(reg::kIdCounts2, gps << 16);
      // Clusters of `cores` bits packed one after another over three words.
      uint32_t words[3] = {};
      for (uint32_t bit = 0; bit < uint32_t{chip.max_num_clusters} * cores; ++bit) words[bit / 32] |= 1u << (bit % 32);
      for (uint32_t i = 0; i < 3; ++i) sgx.poke(reg::kCoreMaskG14X[i], words[i]);
    } else {
      const uint32_t generation = c.layout.gpu == GpuLayout::G13 ? 4 : 5;
      sgx.poke(reg::kIdVersion, (generation << 24) | (2u << 16) | (0x11u << 8));
      sgx.poke(reg::kIdClusters, uint32_t{chip.max_num_clusters} << 12);
      sgx.poke(reg::kIdCounts1, cores);
      sgx.poke(reg::kIdCounts2, gps << 16);
      sgx.poke(reg::kCoreMaskG13[0], core_mask);
    }
    // The UAT regions as the bootloader leaves them: the firmware already wrote its handoff magic.
    if (!handoff.allocate(arena, 0x4000, 0x4000) || !ttbs.allocate(arena, AgxTtbs::kBytes, 0x4000) || !pagetables.allocate(arena, 0x8000, 0x4000)) abort();
    memcpy(handoff.view().data() + 0x8, &AgxHandoff::kMagic, 8);
    // The power configuration from the devicetree.
    Tree tree(options_for(c.soc));
    const char* failure = nullptr;
    if (agx_read_power_config(tree.reader, tree.gpu, chip, &power, &failure) != Status::Ok) abort();
    // The models reach memory through the firmware's address space.
    firmware.translate = [this](uint64_t va, uint64_t bytes) { return translate(va, bytes); };
    firmware.handoff = handoff.view().data();
    asc.resolve = [this](uint64_t iova, uint64_t bytes) { return translate(sign_extend44(iova), bytes); };
    base_device = arena.live_device_allocations();
    base_heap = arena.live_heap_allocations();
  }

  uint8_t* translate(uint64_t va, uint64_t bytes) {
    if (bytes == 0) return nullptr;
    const Optional<uint64_t> first = gpu.space().translate(va), last = gpu.space().translate(va + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return driver::dma_pointer(first.value());
  }

  AgxGpuResources resources() {
    AgxGpuResources r;
    r.soc = combo.soc;
    r.layout = combo.layout;
    r.asc = &asc;
    r.sgx = &sgx;
    r.handoff = handoff.view();
    r.ttbs = ttbs.view();
    r.ttbs_bus = ttbs.bus();
    r.pagetables = pagetables.view();
    r.pagetables_bus = pagetables.bus();
    r.power = &power;
    r.listener = &listener;
    return r;
  }
  bool back_to_baseline() const { return arena.live_device_allocations() == base_device && arena.live_heap_allocations() == base_heap; }
};

const char* name_of(const Combo& c) {
  switch (c.soc) {
    case Soc::T8103: return c.layout.version == FirmwareVersion::V12_3 ? "T8103 12.3" : "T8103 13.5";
    case Soc::T8112: return "T8112 13.5";
    default: return "T6022 13.5";
  }
}

// --- Bring-up

void test_bring_up() {
  for (const Combo& combo : kCombos) {
    Rig rig(combo);
    const char* failure = "unset";
    const Status status = rig.gpu.start(rig.resources(), &failure);
    if (status != Status::Ok) printf("%s: start failed at %s (%s)\n", name_of(combo), failure ? failure : "?", status_name(status));
    CHECK(status == Status::Ok && failure == nullptr);
    CHECK(rig.gpu.running() && !rig.gpu.has_crashed());
    // Step 2.
    CHECK(rig.asc.running_bit());
    // Step 4: magic_ap written, context 0 installed.
    CHECK(get<uint64_t>(rig.handoff.view().data()) == AgxHandoff::kMagic);
    CHECK((rig.gpu.ttbs().ttb0(0) & 1) == 1 && (rig.gpu.ttbs().ttb1(0) & ~uint64_t{1}) == rig.pagetables.bus());
    // Step 5.
    CHECK(rig.gpu.identity().generation == (combo.layout.gpu == GpuLayout::G13 ? 13u : 14u));
    CHECK(rig.gpu.identity().g14x == (combo.layout.gpu == GpuLayout::G14X));
    // Step 7: the driver-visible stamps start at slot << 24.
    CHECK(rig.gpu.event_slots().stamp(0) == 0 && rig.gpu.event_slots().stamp(5) == 5u << 24 && rig.gpu.event_slots().stamp(127) == 127u << 24);
    CHECK(rig.gpu.event_slots().free_count() == 128);
    // Steps 13 and 14: the coprocessor runs, both GPU endpoints started.
    CHECK(rig.asc.version() == 12 && rig.asc.started(0x20) && rig.asc.started(0x21));
    // Step 15: INIT once, with the InitData address.
    CHECK(rig.firmware.init_count() == 1 && rig.firmware.initdata() == rig.gpu.init_data().initdata_gpu());
    // Steps 12 and 16: DEVCTRL then KICKFW, and the firmware found exactly the Initialize message on device control.
    CHECK(rig.firmware.doorbells() == std::vector<uint32_t>({0x11, 0x10}) && rig.firmware.kicks() == 1);
    CHECK(rig.firmware.device_control().size() == 1);
    if (!rig.firmware.device_control().empty()) {
      const std::vector<uint8_t>& m = rig.firmware.device_control()[0];
      CHECK(m.size() == device_control_message_bytes(combo.layout));
      CHECK(get<uint32_t>(m.data()) == device_control_tags(combo.layout).initialize);
      bool zero = true;
      for (size_t i = 4; i < m.size(); ++i) zero = zero && m[i] == 0;
      CHECK(zero);
    }
    // The application messages, in order: START_EP is management; on 0x20 INIT, on 0x21 the two doorbells.
    const std::vector<FakeAgxAsc::Sent> sent = rig.asc.application_messages();
    CHECK(sent.size() == 3 && sent[0].endpoint == 0x20 && (sent[0].payload >> 48) == 0x81 && sent[1].payload == ((uint64_t{0x83} << 48) | 0x11) &&
          sent[2].payload == ((uint64_t{0x83} << 48) | 0x10));
    CHECK(rig.asc.violations().empty() && rig.firmware.violations().empty());
    for (const std::string& v : rig.asc.violations()) printf("  asc: %s\n", v.c_str());
    for (const std::string& v : rig.firmware.violations()) printf("  firmware: %s\n", v.c_str());
    // No blobs: nothing to compare.
    CHECK(rig.gpu.calibration_mismatch(0) == AgxGpu::kNoMismatch && rig.gpu.calibration_mismatch(1) == AgxGpu::kNoMismatch);
    // Started twice: refused, nothing changed.
    CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Busy && rig.gpu.running());

    // Stop (15.3): the application endpoints stopped, AP then IOP quiesced, everything given back.
    CHECK(rig.gpu.stop() == Status::Ok);
    CHECK(rig.asc.stopped(0x20) && rig.asc.stopped(0x21) && rig.asc.ap_state() == rtkit::kPowerQuiesced && rig.asc.iop_state() == rtkit::kPowerQuiesced);
    CHECK(!rig.gpu.running() && rig.back_to_baseline());
    CHECK(rig.gpu.send(0x21, fwmsg::doorbell(0x10)) == Status::NoDevice);
    CHECK(rig.gpu.stop() == Status::Ok);   // twice: nothing to do
  }
}

// Step 5: the built HwDataA/B against the bootloader's blobs.
void test_calibration() {
  std::vector<uint8_t> hwdata_a, hwdata_b;
  {
    Rig rig(kCombos[1]);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
    const ByteView a = rig.gpu.init_data().hwdata_a().bytes(), b = rig.gpu.init_data().hwdata_b().bytes();
    hwdata_a.assign(a.data(), a.data() + a.size());
    hwdata_b.assign(b.data(), b.data() + b.size());
    CHECK(rig.gpu.stop() == Status::Ok);
  }
  CHECK(hwdata_a.size() > 0x200 && hwdata_b.size() > 0x200);
  {
    // The same tree: they agree (a blob shorter than the structure is compared over its length).
    Rig rig(kCombos[1]);
    AgxGpuResources r = rig.resources();
    r.hw_cal_a = ConstByteView(hwdata_a.data(), hwdata_a.size());
    r.hw_cal_b = ConstByteView(hwdata_b.data(), 0x100);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(r, &failure) == Status::Ok);
    CHECK(rig.gpu.calibration_mismatch(0) == AgxGpu::kNoMismatch && rig.gpu.calibration_mismatch(1) == AgxGpu::kNoMismatch);
    CHECK(rig.listener.lines.empty());
  }
  {
    // One byte differs; a blob longer than the structure differs at the structure's end.
    Rig rig(kCombos[1]);
    std::vector<uint8_t> a = hwdata_a, b = hwdata_b;
    a[0x123] ^= 0x40;
    b.push_back(0);
    AgxGpuResources r = rig.resources();
    r.hw_cal_a = ConstByteView(a.data(), a.size());
    r.hw_cal_b = ConstByteView(b.data(), b.size());
    const char* failure = nullptr;
    CHECK(rig.gpu.start(r, &failure) == Status::Ok);
    // HwDataB holds this rig's TTB address, so the other rig's copy differs where that is; past the structure's end at the latest.
    const ByteView built = rig.gpu.init_data().hwdata_b().bytes();
    uint64_t expected = built.size();
    for (uint64_t k = 0; k < built.size(); ++k)
      if (built[k] != b[k]) {
        expected = k;
        break;
      }
    CHECK(rig.gpu.calibration_mismatch(0) == 0x123 && rig.gpu.calibration_mismatch(1) == expected);
    CHECK(rig.gpu.calibration_mismatch(2) == AgxGpu::kNoMismatch);
    CHECK(rig.listener.lines.size() == 2 && rig.listener.lines[0].source == AgxLogSource::Driver && rig.listener.lines[0].text == "HwDataA differs from hw-cal-a");
  }
}

// --- Dispatch of the receive rings (10.9)

std::vector<uint8_t> event_message(uint32_t tag, std::vector<uint32_t> words) {
  std::vector<uint8_t> m(channel::kEventMessageBytes, 0);
  FakeAgxFirmware::put<uint32_t>(m, 0, tag);
  for (size_t i = 0; i < words.size(); ++i) FakeAgxFirmware::put<uint32_t>(m, 4 + 4 * i, words[i]);
  return m;
}

void test_dispatch() {
  Rig rig(kCombos[1]);
  const char* failure = nullptr;
  CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
  const uint32_t stats_bytes = statistics_message_bytes(kCombos[1].layout);
  // The firmware log: one line per level, then entries the driver must skip.
  const char* texts[6] = {"debug line", "info line", "notice line", "warning line", "error line", "critical line"};
  for (uint32_t level = 0; level < 6; ++level) CHECK(rig.firmware.post_log(level, 10 + level, texts[level]));
  CHECK(rig.firmware.post_log(1, 20, "bad entry", 7));
  CHECK(rig.firmware.post_log(1, 21, "bad payload", 2, 9));
  CHECK(rig.firmware.post_log(1, 22, "", 2, 3, false));   // no NUL in 0xc8 bytes
  // The kernel trace.
  std::vector<uint8_t> trace(0x38, 0);
  FakeAgxFirmware::put<uint32_t>(trace, 0, 5);
  FakeAgxFirmware::put<uint64_t>(trace, 4, 0x1122334455667788ull);
  FakeAgxFirmware::put<uint64_t>(trace, 0xc + 3 * 8, 0xabcdefull);
  trace[0x2c] = 0x12;
  trace[0x2d] = 3;
  trace[0x2f] = 9;
  FakeAgxFirmware::put<uint64_t>(trace, 0x30, 0x5555ull);
  CHECK(rig.firmware.post(FakeAgxFirmware::KernelTrace, trace, 0x38, 0x200));
  // Statistics: power (u64 at 0x1c) and a temperature.
  std::vector<uint8_t> power(stats_bytes, 0);
  FakeAgxFirmware::put<uint32_t>(power, 0, 0);
  FakeAgxFirmware::put<uint64_t>(power, 0x1c, 8192ull * 1500);
  CHECK(rig.firmware.post(FakeAgxFirmware::Statistics, power, stats_bytes, 0x100));
  std::vector<uint8_t> temperature(stats_bytes, 0);
  FakeAgxFirmware::put<uint32_t>(temperature, 0, 0xa);
  CHECK(rig.firmware.post(FakeAgxFirmware::Statistics, temperature, stats_bytes, 0x100));
  // Events of every documented tag, and an unknown one.
  CHECK(rig.firmware.post(FakeAgxFirmware::Event, event_message(1, {0x80000001u, 0, 0x4, 0x10000}), channel::kEventMessageBytes, 0x100));
  CHECK(rig.firmware.post(FakeAgxFirmware::Event, event_message(4, {77, 5, 0xFFFFFFFFu}), channel::kEventMessageBytes, 0x100));
  CHECK(rig.firmware.post(FakeAgxFirmware::Event, event_message(7, {3, 9, 41}), channel::kEventMessageBytes, 0x100));
  CHECK(rig.firmware.post(FakeAgxFirmware::Event, event_message(8, {1, 2, 17, 0x1700}), channel::kEventMessageBytes, 0x100));
  CHECK(rig.firmware.post(FakeAgxFirmware::Event, event_message(3, {}), channel::kEventMessageBytes, 0x100));
  CHECK(rig.firmware.post(FakeAgxFirmware::Event, event_message(0, {}), channel::kEventMessageBytes, 0x100));
  // Nothing happens before the doorbell.
  rig.gpu.service();
  CHECK(rig.listener.events.empty() && rig.listener.lines.empty());
  rig.firmware.ring_ap();
  rig.gpu.service();

  const AgxGpu::Counters counters = rig.gpu.counters();
  CHECK(counters.rx_doorbells == 1 && counters.log_lines == 6 && counters.log_skipped == 3 && counters.kernel_traces == 1 && counters.statistics == 2);
  CHECK(counters.last_power == 8192ull * 1500 && counters.events == 5 && counters.unknown_events == 1 && counters.corrupt_rings == 0);
  // Log lines first (10.9 order), in level order, mapped to levels.
  uint32_t firmware_lines = 0;
  for (const Listener::Line& line : rig.listener.lines) {
    if (line.source != AgxLogSource::Firmware) continue;
    CHECK(line.text == texts[firmware_lines] && line.level == static_cast<AgxLogLevel>(firmware_lines));
    ++firmware_lines;
  }
  CHECK(firmware_lines == 6 && rig.listener.order.size() >= 6 && rig.listener.order[0] == "log" && rig.listener.order.back() == "event");
  // Events in ring order with their fields.
  CHECK(rig.listener.events.size() == 5);
  if (rig.listener.events.size() == 5) {
    const AgxEventMessage& flag = rig.listener.events[0];
    CHECK(flag.kind == AgxEventKind::Flag && flag.masks[0] == 0x80000001u && flag.masks[2] == 4 && flag.masks[3] == 0x10000);
    std::vector<uint32_t> slots;
    agx_for_each_flagged_slot(flag.masks, [&](uint32_t slot) { slots.push_back(slot); });
    CHECK(slots == std::vector<uint32_t>({0, 31, 66, 112}));
    const AgxEventMessage& timeout = rig.listener.events[1];
    CHECK(timeout.kind == AgxEventKind::Timeout && timeout.counter == 77 && timeout.timeout_unk == 5 && timeout.timeout_slot == -1);
    const AgxEventMessage& grow = rig.listener.events[2];
    CHECK(grow.kind == AgxEventKind::GrowTvb && grow.vm_slot == 3 && grow.buffer_slot == 9 && grow.counter == 41);
    const AgxEventMessage& error = rig.listener.events[3];
    CHECK(error.kind == AgxEventKind::ChannelError && error.error_type == evt::kErrorDmKilled && error.pipe_type == 2 && error.slot == 17 && error.value == 0x1700);
    CHECK(rig.listener.events[4].kind == AgxEventKind::Fault);
  }
  // A second doorbell with nothing new.
  rig.firmware.ring_ap();
  rig.gpu.service();
  CHECK(rig.gpu.counters().events == 5 && rig.gpu.counters().rx_doorbells == 2);
  // A corrupt write index stops that ring's drain and is counted; the others still drain.
  rig.firmware.corrupt(FakeAgxFirmware::Event);
  CHECK(rig.firmware.post_log(4, 30, "after the corruption"));
  rig.firmware.ring_ap();
  rig.gpu.service();
  CHECK(rig.gpu.counters().corrupt_rings == 1 && rig.gpu.counters().log_lines == 7);
  // A message on endpoint 0x20 that is not the doorbell.
  rig.asc.emit(0x20, uint64_t{0x55} << 48);
  rig.gpu.service();
  CHECK(rig.gpu.counters().unknown_messages == 1);
  // The coprocessor's syslog reaches the listener as well.
  CHECK(rig.asc.emit_syslog(1, "gfx", "syslog text"));
  rig.gpu.service();
  bool syslog = false;
  for (const Listener::Line& line : rig.listener.lines) syslog |= line.source == AgxLogSource::Syslog && line.context == "gfx" && line.text == "syslog text";
  CHECK(syslog);
  CHECK(rig.gpu.stop() == Status::Ok && rig.back_to_baseline());
}

// --- Decoders on their own: truncation and bit flips.

void test_decoders() {
  uint8_t bytes[0x40] = {};
  // Events shorter than a ring entry are malformed; every tag decodes to its kind.
  CHECK(agx_decode_event(ConstByteView(bytes, channel::kEventMessageBytes - 1)).kind == AgxEventKind::Malformed);
  const AgxEventKind kinds[10] = {AgxEventKind::Fault,   AgxEventKind::Flag,    AgxEventKind::Unknown, AgxEventKind::Unknown,      AgxEventKind::Timeout,
                                  AgxEventKind::Unknown, AgxEventKind::Unknown, AgxEventKind::GrowTvb, AgxEventKind::ChannelError, AgxEventKind::Unknown};
  for (uint32_t tag = 0; tag < 10; ++tag) {
    memset(bytes, 0, sizeof(bytes));
    bytes[0] = static_cast<uint8_t>(tag);
    CHECK(agx_decode_event(ConstByteView(bytes, channel::kEventMessageBytes)).kind == kinds[tag]);
  }
  // Bit flips in the tag never read outside the message.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    memset(bytes, 0xA5, sizeof(bytes));
    const uint32_t tag = 1u << bit;
    memcpy(bytes, &tag, 4);
    const AgxEventMessage m = agx_decode_event(ConstByteView(bytes, channel::kEventMessageBytes));
    CHECK(m.kind != AgxEventKind::Malformed && m.tag == tag);
  }
  // Firmware log: an index past the payload buffer and sub-rings past 5.
  std::vector<uint8_t> payloads(uint64_t{6} * 0x100 * 0xD8, 0);
  memset(bytes, 0, sizeof(bytes));
  bytes[0] = 2;
  bytes[8] = 0xFF;
  bytes[9] = 0x01;   // index 0x1ff
  AgxFirmwareLogLine line;
  const ConstByteView all(payloads.data(), payloads.size());
  CHECK(agx_decode_firmware_log(0, ConstByteView(bytes, 0x38), all, &line) == AgxLogDecode::BadIndex);
  bytes[9] = 0;
  CHECK(agx_decode_firmware_log(6, ConstByteView(bytes, 0x38), all, &line) == AgxLogDecode::BadIndex);
  // A payload buffer cut short.
  CHECK(agx_decode_firmware_log(5, ConstByteView(bytes, 0x38), ConstByteView(payloads.data(), payloads.size() - 1), &line) == AgxLogDecode::BadIndex);
  // A truncated entry.
  CHECK(agx_decode_firmware_log(0, ConstByteView(bytes, 8), all, &line) == AgxLogDecode::BadEntryType);
  // A good one at the last entry of the last sub-ring.
  uint8_t* payload = payloads.data() + (5 * 0x100 + 0xFF) * 0xD8;
  payload[0] = 3;
  memcpy(payload + 0x10, "last", 5);
  CHECK(agx_decode_firmware_log(5, ConstByteView(bytes, 0x38), all, &line) == AgxLogDecode::Line && line.level == AgxLogLevel::Critical &&
        line.text == StringView("last"));
  // Kernel trace and statistics: short messages.
  AgxKernelTrace trace;
  CHECK(!agx_decode_kernel_trace(ConstByteView(bytes, 0x37), &trace) && agx_decode_kernel_trace(ConstByteView(bytes, 0x38), &trace));
  AgxStatistic statistic;
  memset(bytes, 0, sizeof(bytes));
  CHECK(!agx_decode_statistic(ConstByteView(bytes, 3), &statistic));
  CHECK(!agx_decode_statistic(ConstByteView(bytes, 0x23), &statistic));   // power, but its value is cut
  CHECK(agx_decode_statistic(ConstByteView(bytes, 0x24), &statistic) && statistic.has_power && StringView(statistic.name) == StringView("power"));
  bytes[0] = 0xb;
  CHECK(agx_decode_statistic(ConstByteView(bytes, 0x30), &statistic) && !statistic.has_power && StringView(statistic.name) == StringView("power state") &&
        statistic.payload.size() == 0x2c);
  CHECK(StringView(agx_statistic_name(0x99)) == StringView("unknown"));
}

// --- Device control (10.9)

void test_device_control_encoders() {
  struct Case {
    FirmwareLayout layout;
    uint32_t bytes, grow, recover, idle, destroy, initialize;
    bool v133;
  };
  const Case cases[] = {
      {{GpuLayout::G13, FirmwareVersion::V12_3}, 0x30, 0xd, 0xe, 0xf, 0x17, 0x19, false},
      {{GpuLayout::G14, FirmwareVersion::V12_4}, 0x30, 0xd, 0xe, 0xf, 0x17, 0x19, false},
      {{GpuLayout::G13, FirmwareVersion::V13_5}, 0x30, 0xe, 0xf, 0x10, 0x18, 0x1a, true},
      {{GpuLayout::G14, FirmwareVersion::V13_5}, 0x40, 0xe, 0xf, 0x10, 0x18, 0x1a, true},
      {{GpuLayout::G14X, FirmwareVersion::V13_5}, 0x30, 0xe, 0xf, 0x10, 0x18, 0x1a, true},
  };
  for (const Case& c : cases) {
    const AgxDeviceControl encoder(c.layout);
    CHECK(encoder.message_bytes() == c.bytes);
    std::vector<uint8_t> m(c.bytes, 0xEE);
    const ByteView out(m.data(), m.size());
    CHECK(encoder.initialize(out) == Status::Ok && get<uint32_t>(m.data()) == c.initialize);
    for (size_t i = 4; i < m.size(); ++i) CHECK(m[i] == 0);
    std::fill(m.begin(), m.end(), 0xEE);
    CHECK(encoder.grow_tvb_ack(out, 7, 3, 99, 0x123456789ull) == Status::Ok);
    CHECK(get<uint32_t>(&m[0]) == c.grow && get<uint32_t>(&m[4]) == 1 && get<uint32_t>(&m[8]) == 7 && get<uint32_t>(&m[0xc]) == 3 && get<uint32_t>(&m[0x10]) == 99 &&
          get<uint32_t>(&m[0x14]) == 0 && get<uint64_t>(&m[0x18]) == 0x123456789ull && m[0x20] == 0 && m.back() == 0);
    std::fill(m.begin(), m.end(), 0xEE);
    CHECK(encoder.recover_channel(out, 2, 0xffffffa012345680ull, 0x4400) == Status::Ok);
    CHECK(get<uint32_t>(&m[0]) == c.recover && get<uint32_t>(&m[4]) == 2 && get<uint64_t>(&m[8]) == 0xffffffa012345680ull && get<uint32_t>(&m[0x10]) == 0x4400 &&
          m[0x14] == 0 && m.back() == 0);
    CHECK(encoder.idle_power_off(out, 5) == Status::Ok && get<uint32_t>(&m[0]) == c.idle && get<uint32_t>(&m[4]) == 5);
    std::fill(m.begin(), m.end(), 0xEE);
    AgxContextBytes context;
    context.byte0 = 0x11;
    context.byte1 = 0x22;
    context.byte4 = 0x44;
    context.byte23 = 0x99;
    CHECK(encoder.destroy_context(out, context, 0xffffffa8000000c0ull) == Status::Ok);
    CHECK(get<uint32_t>(&m[0]) == c.destroy && get<uint32_t>(&m[4]) == 0 && m[8] == 0x99);
    if (c.v133) {
      CHECK(get<uint32_t>(&m[9]) == 0 && get<uint32_t>(&m[0xd]) == 0 && m[0x11] == 0x11 && m[0x12] == 0x22 && m[0x13] == 0x44 && get<uint64_t>(&m[0x14]) == 0xffffffa8000000c0ull);
      for (size_t i = 0x1c; i < m.size(); ++i) CHECK(m[i] == 0);
    } else {
      CHECK(m[9] == 0 && m[0xa] == 0 && m[0xb] == 0 && get<uint32_t>(&m[0xc]) == 0 && get<uint32_t>(&m[0x10]) == 0 && m[0x14] == 0x11 && m[0x15] == 0x22 &&
            m[0x16] == 0x44 && m[0x17] == 0 && get<uint32_t>(&m[0x18]) == 0 && get<uint64_t>(&m[0x1c]) == 0xffffffa8000000c0ull);
      for (size_t i = 0x24; i < m.size(); ++i) CHECK(m[i] == 0);
    }
    // The object-cache flush: bytes 0 and 1 0xff, a null address.
    CHECK(encoder.object_cache_flush(out) == Status::Ok && get<uint32_t>(&m[0]) == c.destroy && m[8] == 0);
    CHECK(c.v133 ? (m[0x11] == 0xff && m[0x12] == 0xff && m[0x13] == 0 && get<uint64_t>(&m[0x14]) == 0)
                 : (m[0x14] == 0xff && m[0x15] == 0xff && m[0x16] == 0 && get<uint64_t>(&m[0x1c]) == 0));
    // A slot of the wrong size.
    std::vector<uint8_t> wrong(c.bytes + 4, 0);
    CHECK(encoder.initialize(ByteView(wrong.data(), c.bytes - 1)) == Status::Invalid);
    CHECK(encoder.destroy_context(ByteView(wrong.data(), wrong.size()), context, 0) == Status::Invalid);
  }
}

void test_device_control() {
  Rig rig(kCombos[2]);   // T8112 13.5: 0x40-byte messages
  const char* failure = nullptr;
  CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
  std::vector<uint8_t> m(rig.gpu.encoder().message_bytes());
  CHECK(rig.gpu.encoder().recover_channel(ByteView(m.data(), m.size()), 1, 0xffffffa0000a0000ull, 0x300) == Status::Ok);
  CHECK(rig.gpu.device_control(ConstByteView(m.data(), m.size())) == Status::Ok);
  CHECK(rig.firmware.device_control().size() == 2 && rig.firmware.device_control()[1] == m);
  CHECK(rig.firmware.doorbells().back() == 0x11);
  // A firmware that does not take it: TimedOut after 1000 ms.
  rig.firmware.consume_device_control = false;
  const uint64_t before = rig.time.now_us();
  CHECK(rig.gpu.device_control(ConstByteView(m.data(), m.size())) == Status::TimedOut);
  CHECK(rig.time.now_us() - before >= channel::kConsumeTimeoutUs);
  // Taken late (a later doorbell): the next message's wait covers both.
  rig.firmware.consume_device_control = true;
  CHECK(rig.gpu.device_control(ConstByteView(m.data(), m.size())) == Status::Ok && rig.firmware.device_control().size() == 4);
  // A message too large for the ring.
  std::vector<uint8_t> large(m.size() + 1, 0);
  CHECK(rig.gpu.device_control(ConstByteView(large.data(), large.size())) == Status::Invalid);
  CHECK(rig.firmware.violations().empty());
  CHECK(rig.gpu.stop() == Status::Ok && rig.back_to_baseline());
}

// 10.10: freed private objects past 2048 make the firmware flush its object cache before the memory is reused.
void test_object_cache_flush() {
  Rig rig(kCombos[1]);
  const char* failure = nullptr;
  CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
  CHECK(rig.gpu.flush_object_cache_if_wanted() == Status::Ok && rig.firmware.device_control().size() == 1);   // nothing wanted
  std::vector<AgxAllocation> objects(2100);
  for (AgxAllocation& object : objects) CHECK(rig.gpu.space().allocate(AgxKernelHeap::Private, 0x80, 0x80, &object) == Status::Ok);
  for (AgxAllocation& object : objects) CHECK(rig.gpu.space().free(AgxKernelHeap::Private, object.gpu) == Status::Ok);
  CHECK(rig.gpu.space().object_cache_flush_wanted());
  // The firmware does not answer: the objects stay held.
  rig.firmware.consume_device_control = false;
  CHECK(rig.gpu.flush_object_cache_if_wanted() == Status::TimedOut && rig.gpu.space().object_cache_flush_wanted());
  rig.firmware.consume_device_control = true;
  CHECK(rig.gpu.flush_object_cache_if_wanted() == Status::Ok && !rig.gpu.space().object_cache_flush_wanted());
  const std::vector<uint8_t>& flush = rig.firmware.device_control().back();
  CHECK(get<uint32_t>(flush.data()) == 0x18 && flush[0x11] == 0xff && flush[0x12] == 0xff && get<uint64_t>(&flush[0x14]) == 0);
  CHECK(rig.gpu.stop() == Status::Ok && rig.back_to_baseline());
}

// 10.10: a destroyed queue's GpuContextData is destroyed in the firmware before the next kernel allocation, and freed only then.
void test_lazy_destroy_context() {
  Rig rig(kCombos[1]);   // T8103 13.5
  const char* failure = nullptr;
  CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
  AgxQueueContext context(rig.gpu.space(), rig.gpu.layout());
  CHECK(context.create(9) == Status::Ok);
  const uint64_t gpu = context.context_gpu();
  // The firmware changed byte 0x23 while the context ran.
  {
    const Optional<uint64_t> physical = rig.gpu.space().translate(gpu);
    CHECK(physical.has_value());
    if (physical.has_value()) driver::dma_pointer(physical.value())[0x23] = 0x77;
  }
  const AgxAllocation kept = context.release_keeping_context();
  CHECK(!context.created() && kept.gpu == gpu);
  CHECK(rig.gpu.retire_context(kept) == Status::Ok && rig.gpu.retired_contexts() == 1);
  CHECK(rig.gpu.retire_context(AgxAllocation()) == Status::Invalid);
  const size_t before = rig.firmware.device_control().size();
  // The firmware does not take it: it stays listed and allocated.
  rig.firmware.consume_device_control = false;
  CHECK(rig.gpu.before_kernel_allocation() == Status::TimedOut && rig.gpu.retired_contexts() == 1);
  CHECK(rig.gpu.space().translate(gpu).has_value());
  rig.firmware.consume_device_control = true;
  CHECK(rig.gpu.before_kernel_allocation() == Status::Ok && rig.gpu.retired_contexts() == 0);
  const std::vector<std::vector<uint8_t>>& sent = rig.firmware.device_control();
  CHECK(sent.size() == before + 2);
  const std::vector<uint8_t>& m = sent.back();
  CHECK(get<uint32_t>(m.data()) == 0x18 && m[8] == 0x77 && m[0x11] == 0xff && m[0x12] == 0xff && m[0x13] == 0 && get<uint64_t>(&m[0x14]) == gpu);
  CHECK(rig.gpu.reap_contexts() == Status::Ok && rig.firmware.device_control().size() == before + 2);   // nothing left
  // One still listed at stop is dropped with the heaps.
  AgxQueueContext second(rig.gpu.space(), rig.gpu.layout());
  CHECK(second.create(10) == Status::Ok && rig.gpu.retire_context(second.release_keeping_context()) == Status::Ok);
  CHECK(rig.firmware.violations().empty());
  CHECK(rig.gpu.stop() == Status::Ok && rig.back_to_baseline() && rig.gpu.retired_contexts() == 0);
  CHECK(rig.gpu.reap_contexts() == Status::NoDevice);
}

// 9.1.4 through the real FwCtl ring: unmapping firmware-cached memory once the firmware runs.
void test_cache_flush_wired() {
  Rig rig(kCombos[0]);
  const char* failure = nullptr;
  CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
  driver::DmaBuffer page;
  CHECK(page.allocate(rig.arena, 0x8000, 0x4000));
  const uint64_t va = 0xffffffa580000000ull;   // inside the private range, above its heap
  CHECK(rig.gpu.space().map(va, page.bus(), 0x8000, uat::Protection::FwPrivateRw, false) == Status::Ok);
  CHECK(rig.gpu.space().unmap(va, 0x8000) == Status::Ok);
  CHECK(rig.firmware.flushes() == 1 && !rig.gpu.space().translate(va).has_value());
  CHECK(rig.gpu.handoff().flush_state(AgxHandoff::kFirmwareFlushSlot) == 0);
  // The firmware does not serve FwCtl: the range stays mapped.
  rig.firmware.serve_fwctl = false;
  CHECK(rig.gpu.space().map(va, page.bus(), 0x4000, uat::Protection::FwPrivateRw, false) == Status::Ok);
  CHECK(rig.gpu.space().unmap(va, 0x4000) == Status::TimedOut && rig.gpu.space().translate(va).has_value());
  CHECK(rig.firmware.violations().empty());
  CHECK(rig.gpu.stop() == Status::Ok);
  page.release();
  CHECK(rig.back_to_baseline());
}

// 14.3: a coprocessor crash.
void test_crash() {
  Rig rig(kCombos[1]);
  const char* failure = nullptr;
  CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Ok);
  rig.asc.crash("firmware panic: test");
  rig.gpu.service();
  CHECK(rig.gpu.has_crashed() && !rig.gpu.running() && rig.listener.crashes == 1 && rig.listener.crash_log == "firmware panic: test");
  std::vector<uint8_t> m(rig.gpu.encoder().message_bytes(), 0);
  CHECK(rig.gpu.send(0x21, fwmsg::doorbell(0x10)) == Status::NoDevice);
  CHECK(rig.gpu.device_control(ConstByteView(m.data(), m.size())) == Status::NoDevice);
  const size_t sent = rig.asc.received().size();
  CHECK(rig.gpu.stop() == Status::Ok);   // no stop sequence for a dead coprocessor
  CHECK(rig.asc.received().size() == sent && rig.back_to_baseline());
}

// --- Failures: nothing stays allocated, and the step is named.

void test_failures() {
  {
    Rig rig(kCombos[0]);
    AgxGpuResources r = rig.resources();
    r.power = nullptr;
    const char* failure = nullptr;
    CHECK(rig.gpu.start(r, &failure) == Status::Invalid && failure && std::string(failure) == "missing resources");
    CHECK(rig.back_to_baseline() && !rig.asc.running_bit());
  }
  {
    Rig rig(kCombos[0]);   // the firmware never wrote its handoff magic
    memset(rig.handoff.view().data() + 8, 0, 8);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Io && failure && std::string(failure) == "handoff");
    CHECK(rig.back_to_baseline());
  }
  {
    Rig rig(kCombos[0]);   // a region too small for the TTBs
    AgxGpuResources r = rig.resources();
    r.ttbs = r.ttbs.first(0x100);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(r, &failure) == Status::Invalid && std::string(failure) == "UAT regions" && rig.back_to_baseline());
  }
  {
    Rig rig(kCombos[0]);   // the registers describe another chip
    rig.sgx.poke(reg::kIdCounts1, 9);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(rig.resources(), &failure) == Status::Io && std::string(failure) == "identity" && rig.back_to_baseline());
  }
  {
    FakeAgxAsc::Options options;   // the coprocessor speaks only RTKit 13
    options.min_version = 13;
    options.max_version = 13;
    Rig rig(kCombos[0], options);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(rig.resources(), &failure) == Status::NoDevice && std::string(failure) == "RTKit boot" && rig.back_to_baseline());
    CHECK(rig.firmware.init_count() == 0);
  }
  {
    FakeAgxAsc::Options options;   // the IOP never reports ON
    options.never_iop_ack = true;
    Rig rig(kCombos[0], options);
    const char* failure = nullptr;
    CHECK(rig.gpu.start(rig.resources(), &failure) == Status::TimedOut && std::string(failure) == "RTKit boot" && rig.back_to_baseline());
  }
  {
    FakeAgxAsc::Options options;   // the GPU endpoints are not in the endpoint map
    options.endpoints = {0, 1, 2, 3, 4, 8};
    Rig rig(kCombos[0], options);
    const char* failure = nullptr;
    const Status status = rig.gpu.start(rig.resources(), &failure);
    CHECK(status != Status::Ok && failure && (std::string(failure) == "GPU endpoints" || std::string(failure) == "INIT"));
    CHECK(rig.back_to_baseline() && rig.firmware.init_count() == 0);
  }
  // Allocation failure at every index of the bring-up, for a G13 and the G14X layout.
  for (const Combo& combo : {kCombos[0], kCombos[3]}) {
    uint32_t n = 0;
    for (;; ++n) {
      Rig rig(combo);
      rig.arena.fail_after(n);
      const char* failure = nullptr;
      const Status status = rig.gpu.start(rig.resources(), &failure);
      rig.arena.clear_failures();
      if (status == Status::Ok) {
        // An RTKit buffer that could not be allocated is refused (no answer, 6.2), and the model starts all the same: go on past it.
        const bool complete = rig.gpu.rtkit().refused_buffers() == 0;
        CHECK(rig.gpu.stop() == Status::Ok && rig.back_to_baseline());
        if (complete) break;
        continue;
      }
      CHECK(status == Status::OutOfMemory);
      CHECK(!rig.gpu.running() && rig.back_to_baseline());
      if (n > 600) break;
    }
    CHECK(n >= 10 && n <= 600);
  }
}

}  // namespace

int main() {
  test_bring_up();
  test_calibration();
  test_dispatch();
  test_decoders();
  test_device_control_encoders();
  test_device_control();
  test_object_cache_flush();
  test_lazy_destroy_context();
  test_cache_flush_wired();
  test_crash();
  test_failures();
  if (g_failed) {
    printf("AgxGpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxGpuTest: all passed\n");
  return 0;
}
