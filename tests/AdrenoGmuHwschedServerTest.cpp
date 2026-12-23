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
// Serving the GMU's requests in HWSCHED mode (AdrenoGmu/AdrenoGmuHwschedServer, docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 4, 9.1 step 7,
// 9.2, 9.4, 9.6, 9.7) against the HWSCHED firmware model tests/FakeAdrenoGmuHwsched.hpp: MEM_ALLOC (placement, alignment, zeroing, MMIO kinds,
// repeated handles, every refusal), GMU_CNTR_REGISTER, PROCESS_TRACE and PLATFORM_LA during a START wait, any other message refused there, ERR
// fatal, a hung acknowledgement, the dispatch after start (TS_RETIRE, CONTEXT_BAD with its reply, counter release, priority, sync-object
// queries, log messages), every truncation and bit flip of the new parsers and of a served MEM_ALLOC.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuHwsched.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwschedServer.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuCounters;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::FakeAdrenoGmuHwsched;
using drivertest::FakeAdrenoGmuHwschedEvents;
using drivertest::FakeAdrenoGmuRequestMemory;
using drivertest::RegisterModel;
using Words = std::vector<uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kHfiGmuAddress = 0x60010000;
constexpr uint32_t kA830 = 0x44050001, kA640 = 0x06040001;
constexpr uint32_t kRingFlags = kMemGpuAccess | kMemGpuWritable | kMemGmuAccess | kMemGmuWritable | kMemGmuUncachedWindow | kMemHostAccess;

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> hfi_memory = std::vector<uint32_t>(AdrenoGmuHfiQueues::kBufferBytes / 4);
  const ChipInfo* chip;
  AdrenoGmuRegisterMap map;
  AdrenoGmuHfiQueues queues;
  AdrenoGmuHfiChannel channel;
  FakeAdrenoGmuFirmware firmware;
  FakeAdrenoGmuHwsched model{firmware};
  FakeAdrenoGmuRequestMemory memory;
  FakeAdrenoGmuCounters counters;
  FakeAdrenoGmuHwschedEvents events;
  AdrenoGmuHwschedServer server;

  explicit World(uint32_t chip_id = kA830, bool legacy = false, HwschedWindows windows = {}, bool with_counters = true)
      : chip(find_chip(chip_id, {})), firmware(gmu, kGmuOffset, FakeAdrenoGmuFirmware::Scheme::V2) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(*chip, chip->power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    ByteView view(reinterpret_cast<uint8_t*>(hfi_memory.data()), AdrenoGmuHfiQueues::kBufferBytes);
    if (!queues.init(view, kHfiGmuAddress, HfiVersion::V2)) printf("init failed\n");
    firmware.set_hfi_memory(view.data(), AdrenoGmuHfiQueues::kBufferBytes, kHfiGmuAddress);
    channel.bind(map, queues, time);
    if (windows.uncached.bytes == 0 && windows.cached.bytes == 0 && !default_hwsched_windows(*chip, &windows)) printf("no windows\n");
    if (!server.bind(channel, queues, map, memory, events, with_counters ? &counters : nullptr, windows, legacy)) printf("server bind failed\n");
  }
  HfiResult start() {
    server.set_phase(AdrenoGmuHwschedServer::Phase::Starting);
    return channel.send(kHfiStart, ArrayView<const uint32_t>());
  }
  bool clean() const { return model.violations.empty() && firmware.violations.empty() && memory.violations.empty() && map.bad_accesses() == 0; }
};

ArrayView<const uint32_t> view(const Words& w) { return ArrayView<const uint32_t>(w.data(), w.size()); }
uint32_t message_header(uint32_t id, uint32_t dwords) { return HfiHeader::make(id, dwords, HfiHeader::kTypeCommand, 3); }

// ------------------------------------------------------------------------------------------------------------------------------ parsers

void test_parsers() {
  // ERR: code, then the text (little-endian bytes, up to a NUL, at most 16 characters).
  Words err{message_header(kHfiError, 6), 0x00030004, 0x6c696166, 0x206e6f20, 0x00004d43, 0x41414141};
  GmuErrorReport report;
  CHECK(parse_error_message(view(err), &report) == HwschedParse::Ok && report.code == 0x00030004 && report.high_code() == 3 &&
        report.low_code() == 4 && report.text_length == 10 && strcmp(report.text, "fail on CM") == 0);
  Words long_text{message_header(kHfiError, 18), 1};
  for (uint32_t i = 0; i < 16; ++i) long_text.push_back(0x41424344);
  CHECK(parse_error_message(view(long_text), &report) == HwschedParse::Ok && report.text_length == 16 && strlen(report.text) == 16);
  Words bare{message_header(kHfiError, 2), 9};
  CHECK(parse_error_message(view(bare), &report) == HwschedParse::Ok && report.code == 9 && report.text_length == 0);
  CHECK(parse_error_message(view(Words{message_header(kHfiError, 1)}), &report) == HwschedParse::Truncated);
  CHECK(parse_error_message(view(Words{message_header(kHfiDebug, 2), 1}), &report) == HwschedParse::WrongId);
  // The header's size bounds the text: a size of 3 reads one text dword only.
  Words cut = err;
  cut[0] = message_header(kHfiError, 3);
  CHECK(parse_error_message(view(cut), &report) == HwschedParse::Ok && report.text_length == 4 && strcmp(report.text, "fail") == 0);

  // PLATFORM_LA: sub-type 0 with the GMU level; any other sub-type, or no level, is refused.
  PlatformLaRequest la;
  CHECK(parse_platform_la(view(Words{message_header(kHfiPlatformLa, 3), 0, 2}), &la) == HwschedParse::Ok && la.gmu_level == 2 && la.subtype == 0);
  CHECK(parse_platform_la(view(Words{message_header(kHfiPlatformLa, 3), 1, 2}), &la) == HwschedParse::BadField);
  CHECK(parse_platform_la(view(Words{message_header(kHfiPlatformLa, 2), 0}), &la) == HwschedParse::Truncated);
  CHECK(parse_platform_la(view(Words{message_header(kHfiPlatformLa, 3), 0}), &la) == HwschedParse::Truncated);
  CHECK(parse_header_only(view(Words{message_header(kHfiProcessTrace, 1)}), kHfiProcessTrace) == HwschedParse::Ok);
  CHECK(parse_header_only(view(Words{}), kHfiProcessTrace) == HwschedParse::Truncated);

  PriorityUpdateDone done;
  CHECK(parse_priority_update_done(view(Words{message_header(kHfiContextPriUpdateDone, 4), 7, 2, 5}), &done) == HwschedParse::Ok &&
        done.context == 7 && done.current == 2 && done.requested == 5);
  SyncobjQuery query;
  CHECK(parse_syncobj_query(view(Words{message_header(kHfiSyncobjQuery, 8), 1, 9, 0x55, 1, 2, 4, 8}), &query) == HwschedParse::Ok &&
        query.version == 1 && query.context == 9 && query.timestamp == 0x55 && query.mask[0] == 1 && query.mask[3] == 8);

  // Every truncation of each message: never Ok with fewer words than the layout, never a read past the view (ASan).
  const Words full_la{message_header(kHfiPlatformLa, 3), 0, 2};
  const Words full_done{message_header(kHfiContextPriUpdateDone, 4), 7, 2, 5};
  const Words full_query{message_header(kHfiSyncobjQuery, 8), 1, 9, 0x55, 1, 2, 4, 8};
  for (uint32_t n = 0; n < full_query.size(); ++n) {
    const ArrayView<const uint32_t> q(full_query.data(), n);
    CHECK(parse_syncobj_query(q, &query) == HwschedParse::Truncated);
    if (n < full_done.size()) CHECK(parse_priority_update_done(ArrayView<const uint32_t>(full_done.data(), n), &done) == HwschedParse::Truncated);
    if (n < full_la.size()) CHECK(parse_platform_la(ArrayView<const uint32_t>(full_la.data(), n), &la) != HwschedParse::Ok);
    if (n < 2) CHECK(parse_error_message(ArrayView<const uint32_t>(err.data(), n), &report) == HwschedParse::Truncated);
  }
  // Every bit flip: whatever the result, the parsers stay inside the message and a text stays terminated.
  for (uint32_t bit = 0; bit < err.size() * 32; ++bit) {
    Words f = err;
    f[bit / 32] ^= 1u << (bit % 32);
    if (parse_error_message(view(f), &report) == HwschedParse::Ok) CHECK(report.text_length <= 16 && report.text[report.text_length] == '\0');
    Words g = full_query;
    if (bit < g.size() * 32) {
      g[bit / 32] ^= 1u << (bit % 32);
      (void)parse_syncobj_query(view(g), &query);
      Words h = full_la;
      if (bit < h.size() * 32) {
        h[bit / 32] ^= 1u << (bit % 32);
        if (parse_platform_la(view(h), &la) == HwschedParse::Ok) CHECK(la.subtype == 0);
      }
    }
  }
}

void test_windows() {
  HwschedWindows w;
  CHECK(default_hwsched_windows(*find_chip(kA830, {}), &w) && w.uncached.start == 0xc0000000u && w.uncached.bytes == 0x20000000u &&
        w.cached.bytes == 0);
  CHECK(default_hwsched_windows(*find_chip(0x43050a01, {}), &w));
  CHECK(!default_hwsched_windows(*find_chip(kA640, {}), &w) && w.uncached.bytes == 0);
  // Unaligned, wrapping or zero-based windows are refused by bind().
  World world;
  AdrenoGmuHwschedServer s;
  const HwschedWindows bad[] = {{{0xc0000800u, 0x1000}, {}}, {{0xfffff000u, 0x2000}, {}}, {{0, 0x1000}, {}}, {{}, {0x1000, 0x1800}}};
  for (const HwschedWindows& b : bad) CHECK(!s.bind(world.channel, world.queues, world.map, world.memory, world.events, nullptr, b, false));
  const HwschedWindows top{{0xfffff000u, 0x1000}, {}};
  CHECK(s.bind(world.channel, world.queues, world.map, world.memory, world.events, nullptr, top, false));
}

// ------------------------------------------------------------------------------------------------------------------------------ during START

void test_start_requests() {
  World w;
  // A ring buffer for GPU and GMU, 6 KiB asked, GMU address aligned to 8 KiB and the mapping to 8 KiB; zeroed by the host.
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindRingBuffer, kRingFlags | kMemHostZeroInit, 0x1800, 7, 0x0d0d));
  w.model.start_requests.push_back(w.model.make_counter(3, 5));
  w.model.start_requests.push_back(w.model.make_message(kHfiProcessTrace, {}));
  w.model.start_requests.push_back(w.model.make_message(kHfiPlatformLa, {0, 2}));
  // GPU-only memory: no GMU address.
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindMemstore, kMemGpuAccess | kMemHostAccess, 0x1000, 8));
  // A TCSR register block for the GMU.
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindTcsrMmio, kMemGmuAccess, 0x1000, 9));
  CHECK(w.start() == HfiResult::Ok);
  CHECK(w.model.starts_executed == 1 && w.clean());
  CHECK(w.memory.calls.size() == 3);
  const auto& ring = w.memory.calls[0];
  CHECK(ring.kind == kMemKindRingBuffer && ring.bytes == 0x2000 && ring.gmu_address == 0xc0000000u && !ring.registers &&
        ring.flags == (kRingFlags | kMemHostZeroInit));
  CHECK(w.memory.calls[1].gmu_address == 0 && w.memory.calls[1].bytes == 0x1000);
  CHECK(w.memory.calls[2].registers && w.memory.calls[2].kind == kMemKindTcsrMmio && w.memory.calls[2].gmu_address == 0xc0002000u);
  // The host zeroed the zero-init buffer, and only that one.
  const AdrenoGmuHwschedServer::Allocation* a = w.server.find(7);
  CHECK(a && a->bytes == 0x2000 && a->gmu_address == 0xc0000000u && a->buffer.host.size() == 0x2000);
  bool zero = true;
  for (uint8_t b : a->buffer.host) zero &= b == 0;
  CHECK(zero && w.server.find(8)->buffer.host[0] == 0xa5 && w.server.find(9)->registers);
  // Replies: MEM_ALLOC with the addresses filled and host handle = GMU handle; the counter with byte offsets.
  CHECK(w.model.replies.size() == 4);
  const Words& r0 = w.model.replies[0].words;
  CHECK(w.model.replies[0].id == kHfiMemAlloc && r0[2] == static_cast<uint32_t>(a->buffer.gpu_address) && r0[3] == 1 && r0[6] == 7 && r0[7] == 7 &&
        r0[8] == 0xc0000000u && r0[9] == 0x1800 && r0[10] == 0x0d0d);
  const Words& c = w.model.replies[1].words;
  CHECK(w.model.replies[1].id == kHfiGmuCntrRegister && c[2] == 3 && c[3] == 5 && c[4] == 0x3c2 * 4 && c[5] == 0x3c3 * 4);
  CHECK(w.counters.reserved.size() == 1 && w.events.trace_drains == 1 && w.events.scales == Words({2}));
  // Replies are acknowledgement-type messages with their own sequence numbers on the command queue.
  CHECK(HfiHeader::type(r0[0]) == HfiHeader::kTypeAck && HfiHeader::sequence(r0[0]) == 2 && w.channel.last_sequence() == 5);
  CHECK(w.server.served() == 6 && w.server.allocation_count() == 3);
  // release_all() returns every buffer.
  w.server.release_all();
  CHECK(w.memory.live.empty() && w.memory.releases == 3 && w.server.allocation_count() == 0 && w.clean());
}

void test_start_request_failures() {
  struct Case {
    Words request;
    AdrenoGmuHwschedServer::Refusal refusal;
  };
  World probe;
  const Case cases[] = {
      // The cached window does not exist on A8xx (the icache buffer covers it).
      {probe.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess | kMemGmuCachedWindow, 0x1000, 1), AdrenoGmuHwschedServer::Refusal::NoWindow},
      // Both windows at once.
      {probe.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess | kMemGmuCachedWindow | kMemGmuUncachedWindow, 0x1000, 1),
       AdrenoGmuHwschedServer::Refusal::Malformed},
      // 1 GiB does not fit the 512 MiB window.
      {probe.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess, 0x40000000, 1), AdrenoGmuHwschedServer::Refusal::NoSpace},
      // A mapping alignment of 2^31 rounds the 4 KiB request up to 2 GiB, which the window cannot hold.
      {probe.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess, 0x1000, 1, 31u << 8), AdrenoGmuHwschedServer::Refusal::NoSpace},
      // A size that rounds past 32 bits.
      {probe.model.make_mem_alloc(kMemKindGeneric, kMemGpuAccess, 0xfffff001u, 1), AdrenoGmuHwschedServer::Refusal::Malformed},
      // 0 bytes and an unknown kind are malformed.
      {probe.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess, 0, 1), AdrenoGmuHwschedServer::Refusal::Malformed},
      {probe.model.make_mem_alloc(kMemKindCount, kMemGmuAccess, 0x1000, 1), AdrenoGmuHwschedServer::Refusal::Malformed},
  };
  for (const Case& c : cases) {
    World w;
    w.model.start_requests.push_back(c.request);
    CHECK(w.start() == HfiResult::RequestFailed && w.server.last_refusal() == c.refusal && w.memory.calls.empty());
    CHECK(w.server.allocation_count() == 0 && w.model.starts_executed == 0);
  }
  // The allocation itself fails: the GMU range is given back, so the next request gets the same address.
  {
    World w;
    w.memory.fail_at = 0;
    w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindScratch, kMemGmuAccess, 0x1000, 4));
    CHECK(w.start() == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::AllocationFailed);
    w.model.start_requests.clear();
    w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindScratch, kMemGmuAccess, 0x1000, 4));
    CHECK(w.start() == HfiResult::Ok && w.memory.calls.size() == 2 && w.memory.calls[1].gmu_address == 0xc0000000u && w.clean());
  }
  // An MMIO block the SoC does not have.
  {
    World w;
    w.memory.mmio_present = false;
    w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindQdssStmMmio, kMemGmuAccess, 0x1000, 4));
    CHECK(w.start() == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::AllocationFailed);
  }
  // A message the host may not receive during the start (Hfi.md 9.1 step 7).
  {
    World w;
    w.model.start_requests.push_back(w.model.make_message(kHfiTsRetire, Words(14, 0)));
    CHECK(w.start() == HfiResult::Unexpected && w.server.last_unexpected_id() == kHfiTsRetire && w.events.retires.empty());
  }
  // PLATFORM_LA for a GMU level that does not exist.
  {
    World w;
    w.model.start_requests.push_back(w.model.make_message(kHfiPlatformLa, {0, 9}));
    CHECK(w.start() == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::EventRefused);
  }
  // ERR: fatal, reported with its text.
  {
    World w;
    w.model.start_requests.push_back(w.model.make_message(kHfiError, {0x00020001, 0x20554d47, 0x746c7566}));
    CHECK(w.start() == HfiResult::FirmwareError && w.events.errors.size() == 1 && w.events.errors[0].code == 0x00020001 &&
          strcmp(w.events.errors[0].text, "GMU fult") == 0 && w.channel.error_messages() == 1);
  }
  // A hung acknowledgement.
  {
    World w;
    w.model.hung_start = true;
    CHECK(w.start() == HfiResult::Hung);
  }
  // No counter free, or no allocator: answered with 0 and 0, the start goes on.
  {
    World w;
    w.counters.free = false;
    w.model.start_requests.push_back(w.model.make_counter(1, 2));
    CHECK(w.start() == HfiResult::Ok && w.model.replies.size() == 1 && w.model.replies[0].words[4] == 0 && w.model.replies[0].words[5] == 0);
    World n(kA830, false, {}, false);
    n.model.start_requests.push_back(n.model.make_counter(1, 2));
    CHECK(n.start() == HfiResult::Ok && n.model.replies[0].words[4] == 0 && n.clean());
  }
  // Without a handler (Linux mode) the requests are skipped and START never comes: a timeout, nothing served.
  {
    World w;
    w.server.stop();
    w.model.start_requests.push_back(w.model.make_counter(1, 2));
    CHECK(w.channel.send(kHfiStart, ArrayView<const uint32_t>()) == HfiResult::Timeout && w.counters.reserved.empty());
  }
}

void test_repeated_and_legacy() {
  World w;
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindPreemptRecordNonSecure, kRingFlags, 0x3000, 0x11));
  w.model.start_requests.push_back(w.model.make_mem_alloc(kMemKindPreemptCounter, kRingFlags, 0x1000, 0x12));
  CHECK(w.start() == HfiResult::Ok);
  // A second start (a firmware restart) asks for the same handles: the same buffers, no new allocation.
  CHECK(w.start() == HfiResult::Ok && w.memory.calls.size() == 2 && w.model.replies.size() == 4);
  CHECK(w.model.replies[2].words[8] == w.model.replies[0].words[8] && w.model.replies[3].words[8] == w.model.replies[1].words[8]);
  CHECK(w.model.replies[1].words[8] == 0xc0003000u && w.clean());
  // The same handle for another kind, or for more memory, is refused.
  w.model.start_requests = {w.model.make_mem_alloc(kMemKindScratch, kRingFlags, 0x1000, 0x11)};
  CHECK(w.start() == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::HandleMismatch);
  w.model.start_requests = {w.model.make_mem_alloc(kMemKindPreemptCounter, kRingFlags, 0x2000, 0x12)};
  CHECK(w.start() == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::HandleMismatch);

  // The pre-HFI-2 form: padding instead of the version, no align field, and a reply without it.
  World legacy(kA830, true);
  legacy.model.start_requests.push_back(legacy.model.make_mem_alloc(kMemKindGeneric, kRingFlags, 0x1000, 3, 0, true));
  CHECK(legacy.start() == HfiResult::Ok && legacy.model.replies.size() == 1 && legacy.model.replies[0].words.size() == 10 && legacy.clean());

  // A cached window supplied by the caller (A6xx, which has no default).
  HwschedWindows windows{{0x70000000u, 0x100000}, {0x00100000u, 0x100000}};
  World a640(kA640, false, windows);
  a640.model.start_requests.push_back(a640.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess | kMemGmuCachedWindow, 0x1000, 5));
  a640.model.start_requests.push_back(a640.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess, 0x1000, 6));
  CHECK(a640.start() == HfiResult::Ok && a640.memory.calls[0].gmu_address == 0x00100000u && a640.memory.calls[1].gmu_address == 0x70000000u);
  CHECK(a640.clean());
}

void test_too_many() {
  World w;
  w.model.strict_replies = false;
  w.server.set_phase(AdrenoGmuHwschedServer::Phase::Starting);
  for (uint32_t i = 0; i < AdrenoGmuHwschedServer::kMaxAllocations; ++i) {
    const Words request = w.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess, 0x1000, 100 + i);
    CHECK(w.server.serve(view(request)) == HfiResult::Ok);
  }
  const Words one_more = w.model.make_mem_alloc(kMemKindGeneric, kMemGmuAccess, 0x1000, 99);
  CHECK(w.server.serve(view(one_more)) == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::TooMany);
  // Every buffer has its own GMU page.
  CHECK(w.server.find(100)->gmu_address == 0xc0000000u && w.server.find(227)->gmu_address == 0xc0000000u + 127 * 0x1000);
  // A full command queue: the reply cannot be written.
  World q;
  q.model.strict_replies = false;
  q.server.set_phase(AdrenoGmuHwschedServer::Phase::Starting);
  q.hfi_memory[(6 * 4 + 10 * 4) / 4] = 4;   // command queue read index 4, write 0: three dwords free
  CHECK(q.server.serve(view(q.model.make_counter(1, 1))) == HfiResult::QueueFull &&
        q.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::ReplyFailed);
  // Stopped: nothing is served.
  World s;
  CHECK(s.server.serve(view(s.model.make_counter(1, 1))) == HfiResult::Unexpected && s.counters.reserved.empty());
  CHECK(s.server.serve(ArrayView<const uint32_t>()) == HfiResult::RequestFailed);
}

void test_mem_alloc_bit_flips() {
  World w;
  w.model.strict_replies = false;
  w.server.set_phase(AdrenoGmuHwschedServer::Phase::Starting);
  const Words request = w.model.make_mem_alloc(kMemKindRingBuffer, kRingFlags, 0x2000, 1, 0x0c0c);
  uint32_t ok = 0;
  for (uint32_t bit = 0; bit < request.size() * 32; ++bit) {
    Words f = request;
    f[bit / 32] ^= 1u << (bit % 32);
    const HfiResult r = w.server.serve(view(f));
    CHECK(r == HfiResult::Ok || r == HfiResult::RequestFailed || r == HfiResult::Unexpected || r == HfiResult::FirmwareError ||
          r == HfiResult::QueueFull);
    ok += r == HfiResult::Ok;
    w.server.release_all();
    // Drain the command queue the replies went to, so it never fills.
    w.hfi_memory[(6 * 4 + 10 * 4) / 4] = w.hfi_memory[(6 * 4 + 11 * 4) / 4];
  }
  CHECK(ok > 0 && w.memory.live.empty() && w.memory.violations.empty());
  // Every truncation is refused before anything is allocated.
  for (uint32_t n = 0; n < request.size(); ++n) {
    CHECK(w.server.serve(ArrayView<const uint32_t>(request.data(), n)) == HfiResult::RequestFailed);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------ after start

void test_dispatch() {
  World w;
  CHECK(w.start() == HfiResult::Ok);
  w.server.set_phase(AdrenoGmuHwschedServer::Phase::Running);
  // TS_RETIRE, a CONTEXT_BAD (answered), a counter release, a priority update, a sync-object query, DEBUG and LOG_BLOCK, a stale ack.
  w.model.push(w.model.make_message(kHfiTsRetire, {0x21, 0x99, 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 1}));
  Words bad = w.model.make_message(kHfiContextBad, {2, 0x21, 1, 0x98, 0, 0, 0, 7, (2u << 16) | kSectionRingBuffer, 2, 0x40});
  w.model.push(bad);
  w.model.push(w.model.make_message(kHfiGmuCntrRelease, {3, 5}));
  w.model.push(w.model.make_message(kHfiContextPriUpdateDone, {0x21, 1, 3}));
  w.model.push(w.model.make_message(kHfiSyncobjQuery, {1, 0x21, 0x55, 1, 0, 0, 0}));
  w.model.push(w.model.make_message(kHfiDebug, {1, 2, 3}));
  w.model.push(w.model.make_message(kHfiLogBlock, {1, 0, 10}));
  w.model.push({FakeAdrenoGmuFirmware::header_of(kHfiStart, 3, 1, 9), FakeAdrenoGmuFirmware::header_of(kHfiStart, 1, 0, 9), 0});
  w.events.context_bad_answer = 0;
  CHECK(w.server.process_messages() == HfiResult::Ok);
  CHECK(w.events.retires.size() == 1 && w.events.retires[0].context == 0x21 && w.events.retires[0].timestamp == 0x99 &&
        w.events.retires[0].end_of_pipe == 3 && w.events.retires[0].version == 1);
  CHECK(w.events.faults_seen == Words({0x21}));
  CHECK(w.model.replies.size() == 1 && w.model.replies[0].id == kHfiContextBad && w.model.replies[0].words[1] == bad[0] &&
        w.model.replies[0].words[2] == 0);
  CHECK(w.counters.released.size() == 1 && w.counters.released[0] == std::make_pair(3u, 5u));
  CHECK(w.events.priorities.size() == 1 && w.events.priorities[0].requested == 3 && w.events.queries.size() == 1);
  CHECK(w.server.log_messages() == 2 && w.server.stale_acknowledgements() == 1 && w.clean());
  // MSGQ was cleared before the queue was read.
  CHECK(!w.gmu.writes_to(uint64_t{reg::gmu::kGmuGmu2hostIntrClr} * 4 - kGmuOffset).empty());
  // The requests of the start are still served after it.
  w.model.push(w.model.make_message(kHfiProcessTrace, {}));
  CHECK(w.server.process_messages() == HfiResult::Ok && w.events.trace_drains == 1);
  // An empty queue is fine.
  CHECK(w.server.process_messages() == HfiResult::Ok);

  // An unknown id, a malformed TS_RETIRE and ERR end the processing with their result; what follows stays queued.
  w.model.push(w.model.make_message(kHfiIssueCmd, {1}));
  w.model.push(w.model.make_message(kHfiTsRetire, {1, 2}));
  CHECK(w.server.process_messages() == HfiResult::Unexpected && w.server.last_unexpected_id() == kHfiIssueCmd);
  CHECK(w.server.process_messages() == HfiResult::RequestFailed && w.server.last_refusal() == AdrenoGmuHwschedServer::Refusal::Malformed);
  w.model.push(w.model.make_message(kHfiError, {5}));
  w.model.push(w.model.make_message(kHfiTsRetire, {0x21, 0x9a, 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 1}));
  CHECK(w.server.process_messages() == HfiResult::FirmwareError && w.events.errors.size() == 1 && w.events.retires.size() == 1);
  CHECK(w.server.process_messages() == HfiResult::Ok && w.events.retires.size() == 2);
  // A legacy-form CONTEXT_BAD on a legacy server, answered with the event's error word.
  World legacy(kA830, true);
  CHECK(legacy.start() == HfiResult::Ok);
  legacy.server.set_phase(AdrenoGmuHwschedServer::Phase::Running);
  legacy.events.context_bad_answer = 4;
  legacy.model.push(legacy.model.make_message(kHfiContextBad, {0x33, 1, 0x10, 7}));
  CHECK(legacy.server.process_messages() == HfiResult::Ok && legacy.events.faults_seen == Words({0x33}) &&
        legacy.model.replies.size() == 1 && legacy.model.replies[0].words[2] == 4 && legacy.clean());
  // Messages that arrive during a later send() are dispatched too, and the command is acknowledged.
  w.model.push(w.model.make_message(kHfiTsRetire, {0x22, 0x10, 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 1}));
  HfiPayload p;
  CHECK(build_context_timestamp(0x22, 0x10, &p) && w.channel.send(kHfiTsNotify, p) == HfiResult::Ok && w.events.retires.size() == 3);
  // Not bound: NotReady.
  AdrenoGmuHwschedServer unbound;
  CHECK(unbound.process_messages() == HfiResult::NotReady);
}

}  // namespace

int main() {
  test_parsers();
  test_windows();
  test_start_requests();
  test_start_request_failures();
  test_repeated_and_legacy();
  test_too_many();
  test_mem_alloc_bit_flips();
  test_dispatch();
  if (g_failed) {
    printf("AdrenoGmuHwschedServerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuHwschedServerTest: all passed\n");
  return 0;
}
