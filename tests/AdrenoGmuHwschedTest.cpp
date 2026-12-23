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

// The hardware-scheduling messages and the context queue of the Adreno GMU unit (AdrenoGmu/AdrenoGmuHwsched, AdrenoGmu/AdrenoGmuContextQueue,
// docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md sections 4, 6 and 9): every dword of each layout, every truncation and bit flip of the GMU's messages,
// replies on the command queue, ISSUE_CMD inline and indirect, the queue's wrap, padding and full rule, a corrupt read index, and a GMU thread
// consuming the queue while the host writes it.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuContextQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;
using Words = std::vector<uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Words payload_of(const HfiPayload& p) { return Words(p.word, p.word + p.count); }
ArrayView<const uint32_t> view(const Words& w) { return ArrayView<const uint32_t>(w.data(), w.size()); }
uint32_t header(uint32_t id, uint32_t dwords, uint32_t sequence = 7) { return HfiHeader::make(id, dwords, HfiHeader::kTypeCommand, sequence); }

void test_values_and_contexts() {
  HfiPayload p;
  CHECK(build_get_value(kValueGmuWarmboot, 0, &p) && payload_of(p) == Words({125, 0}));
  CHECK(build_set_value(kValueLogEventOn, 44, 0, &p) && payload_of(p) == Words({112, 44, 0}));
  ContextRegistration c;
  c.id = 0x21;
  c.flags = kContextNotify | kContextPerProcess | kContextSecure;
  c.priority = 9;
  c.type = ContextType::Vulkan;
  c.preemption = PreemptionStyle::FineGrain;
  c.page_table = 0x0005000123456000ull;
  c.context_bank = 3;
  uint32_t flags = 0;
  CHECK(context_flags_word(c, &flags) && flags == (0x21u | (1u << 17) | (9u << 12) | (5u << 20) | (2u << 25)));
  CHECK(build_register_context(c, &p) && payload_of(p) == Words({0x21, flags, 0x23456000, 0x00050001, 0x21, 3}));
  // A field that does not fit, or flags that use a field's bits, are refused.
  ContextRegistration bad = c;
  bad.priority = 16;
  CHECK(!context_flags_word(bad, &flags) && !build_register_context(bad, &p) && p.count == 0);
  bad = c;
  bad.flags |= 1u << 12;
  CHECK(!context_flags_word(bad, &flags));
  bad = c;
  bad.type = static_cast<ContextType>(32);
  CHECK(!context_flags_word(bad, &flags));
  bad = c;
  bad.preemption = static_cast<PreemptionStyle>(8);
  CHECK(!context_flags_word(bad, &flags));
  ContextPointers ptr{0x21, 0x1000000040ull, 0x1000000080ull, 0x2000003000ull, 0x60400000, 0x60401000};
  CHECK(build_context_pointers(ptr, &p) && payload_of(p) == Words({0x21, 0x40, 0x10, 0x80, 0x10, 0x3000, 0x20, 1, 0x60400000, 0x60401000}));
  CHECK(build_context_timestamp(0x21, 0x99, &p) && payload_of(p) == Words({0x21, 0x99}));
  CHECK(build_warmboot_cmd(1, WarmbootOp::QueryScratch, 0x60500000, 0x10000, &p) && payload_of(p) == Words({1, 2, 0x60500000, 0x10000}));
  CHECK(warmboot_never_recorded(kHfiStart) && warmboot_never_recorded(kHfiGetValue) && warmboot_never_recorded(kHfiGxBwPerfVote) &&
        warmboot_never_recorded(kHfiWarmbootCmd) && !warmboot_never_recorded(kHfiRegisterContext) && !warmboot_never_recorded(kHfiPerfTable));
  CHECK(kHfiHeaderNop == 0x40000 && kHfiHeaderRecord == 0x80000);
}

Words mem_alloc_message(bool legacy) {
  Words m{header(kHfiMemAlloc, legacy ? 10u : 11u), legacy ? 0u : 2u, 0, 0, kMemGmuAccess | kMemGmuWritable | kMemGpuAccess,
          kMemKindRingBuffer, 0, 0xabc, 0, 0x8000};
  if (!legacy) m.push_back(12 | (16 << 8));
  return m;
}

void test_mem_alloc() {
  MemAllocRequest r;
  const Words m = mem_alloc_message(false);
  CHECK(parse_mem_alloc(view(m), false, &r) == HwschedParse::Ok);
  CHECK(r.header == m[0] && r.version == 2 && r.flags == 0x29 && r.kind == kMemKindRingBuffer && r.gmu_handle == 0xabc && r.bytes == 0x8000);
  CHECK(r.gmu_align_log2() == 12 && r.mapping_align_log2() == 16 && !r.legacy);
  HfiPayload p;
  CHECK(build_mem_alloc_reply(r, 0x1'2345'6000ull, 0x60600000, &p));
  CHECK(payload_of(p) == Words({m[0], 0x23456000, 0x1, 0x29, 1, 0xabc, 0xabc, 0x60600000, 0x8000, 12 | (16 << 8)}));
  // The legacy form: a padding dword, no align field, a 9-dword reply descriptor.
  const Words l = mem_alloc_message(true);
  CHECK(parse_mem_alloc(view(l), true, &r) == HwschedParse::Ok && r.legacy && r.align == 0 && r.version == 0);
  CHECK(build_mem_alloc_reply(r, 0x5000, 0x60700000, &p) && p.count == 9 && p.word[5] == 0xabc && p.word[6] == 0xabc && p.word[8] == 0x8000);
  // The current form read as legacy still parses (one word longer); the legacy form read as current is truncated.
  CHECK(parse_mem_alloc(view(l), false, &r) == HwschedParse::Truncated);
  // Bad fields.
  Words zero = m;
  zero[9] = 0;
  CHECK(parse_mem_alloc(view(zero), false, &r) == HwschedParse::BadField && r.bytes == 0);
  Words kind = m;
  kind[5] = kMemKindCount;
  CHECK(parse_mem_alloc(view(kind), false, &r) == HwschedParse::BadField);
  Words align = m;
  align[10] = 32;
  CHECK(parse_mem_alloc(view(align), false, &r) == HwschedParse::BadField);
  align[10] = 32 << 8;
  CHECK(parse_mem_alloc(view(align), false, &r) == HwschedParse::BadField);
  Words other = m;
  other[0] = header(kHfiTsRetire, 11);
  CHECK(parse_mem_alloc(view(other), false, &r) == HwschedParse::WrongId);
  CHECK(is_mmio_kind(kMemKindTcsrMmio) && is_mmio_kind(kMemKindIpccAossMmio) && !is_mmio_kind(kMemKindMemstore));
  // Every truncation, and a header that claims more than the message holds.
  for (size_t n = 0; n < m.size(); ++n) CHECK(parse_mem_alloc(ArrayView<const uint32_t>(m.data(), n), false, &r) != HwschedParse::Ok);
  Words longer = m;
  longer[0] = header(kHfiMemAlloc, 12);
  CHECK(parse_mem_alloc(view(longer), false, &r) == HwschedParse::Truncated);
  // Every bit flip: parsed or refused, never read past the message.
  for (size_t w = 0; w < m.size(); ++w) {
    for (uint32_t b = 0; b < 32; ++b) {
      Words f = m;
      f[w] ^= 1u << b;
      const HwschedParse s = parse_mem_alloc(view(f), false, &r);
      CHECK(s == HwschedParse::Ok || s == HwschedParse::WrongId || s == HwschedParse::Truncated || s == HwschedParse::BadField);
      if (s == HwschedParse::Ok) CHECK(r.bytes != 0 && r.kind < kMemKindCount);
    }
  }
}

void test_counters() {
  const Words m{header(kHfiGmuCntrRegister, 3), 4, 0x12};
  GmuCounterRequest r;
  CHECK(parse_gmu_counter(view(m), kHfiGmuCntrRegister, &r) == HwschedParse::Ok && r.group == 4 && r.countable == 0x12);
  HfiPayload p;
  CHECK(build_gmu_counter_reply(r, 0x1f844, 0x1f845, &p) && payload_of(p) == Words({m[0], 4, 0x12, 0x1f844 * 4, 0x1f845 * 4}));
  CHECK(build_gmu_counter_reply(r, 0, 0, &p) && p.word[3] == 0 && p.word[4] == 0);   // no counter: not fatal
  CHECK(!build_gmu_counter_reply(r, 0x40000000, 0, &p));
  CHECK(parse_gmu_counter(view(m), kHfiGmuCntrRelease, &r) == HwschedParse::WrongId);
  CHECK(parse_gmu_counter(view(m), kHfiTsRetire, &r) == HwschedParse::WrongId);
  const Words release{header(kHfiGmuCntrRelease, 3), 4, 0x12};
  CHECK(parse_gmu_counter(view(release), kHfiGmuCntrRelease, &r) == HwschedParse::Ok);
  for (size_t n = 0; n < m.size(); ++n) CHECK(parse_gmu_counter(ArrayView<const uint32_t>(m.data(), n), kHfiGmuCntrRegister, &r) != HwschedParse::Ok);
}

void test_ts_retire() {
  Words m{header(kHfiTsRetire, 15), 0x21, 0x99, 2};
  for (uint32_t i = 0; i < 10; ++i) m.push_back(0x100 + i);
  m.push_back(1);
  TsRetire r;
  CHECK(parse_ts_retire(view(m), &r) == HwschedParse::Ok);
  CHECK(r.context == 0x21 && r.timestamp == 0x99 && r.type == static_cast<uint32_t>(RetireType::Error) && r.version == 1);
  CHECK(r.submitted_to_ring == 0x0000010100000100ull && r.start_of_pipe == 0x0000010300000102ull && r.end_of_pipe == 0x0000010500000104ull);
  CHECK(r.retired_on_gmu == 0x0000010700000106ull && r.active == 0x0000010900000108ull);
  for (size_t n = 0; n < m.size(); ++n) CHECK(parse_ts_retire(ArrayView<const uint32_t>(m.data(), n), &r) == HwschedParse::Truncated);
  for (size_t w = 0; w < m.size(); ++w) {
    for (uint32_t b = 0; b < 32; ++b) {
      Words f = m;
      f[w] ^= 1u << b;
      const HwschedParse s = parse_ts_retire(view(f), &r);
      CHECK(s == HwschedParse::Ok || s == HwschedParse::WrongId || s == HwschedParse::Truncated);
    }
  }
}

Words context_bad_message() {
  Words m{0, 1, 0x21, 2, 0x99, 0x30, 0, 0x40, 0x0001000f};
  // Fault registers: CP opcode error 0x5, CP hardware fault 0x7. Ring buffer: ring 2, rptr 0x10, wptr 0x20.
  m.push_back(kSectionFaultRegisters | (4u << 16));
  for (uint32_t w : {1u, 5u, 3u, 7u}) m.push_back(w);
  m.push_back(kSectionRingBuffer | (6u << 16));
  for (uint32_t w : {1u, 2u, 2u, 0x10u, 3u, 0x20u}) m.push_back(w);
  m[0] = header(kHfiContextBad, static_cast<uint32_t>(m.size()));
  return m;
}

void test_context_bad() {
  const Words m = context_bad_message();
  ContextBad bad;
  CHECK(parse_context_bad(view(m), false, &bad) == HwschedParse::Ok);
  CHECK(bad.version == 1 && bad.graphics.context == 0x21 && bad.graphics.policy == 2 && bad.graphics.timestamp == 0x99);
  CHECK(bad.lpac.context == 0x30 && bad.lpac.timestamp == 0x40 && bad.error == 0x0001000f && bad.section_count == 2 && bad.payload.size() == 12);
  uint32_t value = 0;
  CHECK(context_bad_value(bad, kSectionFaultRegisters, 3, &value) && value == 7);
  CHECK(context_bad_value(bad, kSectionRingBuffer, 3, &value) && value == 0x20);
  CHECK(!context_bad_value(bad, kSectionRingBuffer, 4, &value) && !context_bad_value(bad, kSectionResetPolicy, 1, &value));
  // The legacy form: context, policy, timestamp, error, then sections.
  Words l{0, 0x21, 2, 0x99, 0x5, kSectionResetPolicy | (2u << 16), 1, 3};
  l[0] = header(kHfiContextBad, 8);
  CHECK(parse_context_bad(view(l), true, &bad) == HwschedParse::Ok && bad.legacy && bad.graphics.context == 0x21 && bad.error == 5);
  CHECK(context_bad_value(bad, kSectionResetPolicy, 1, &value) && value == 3);
  // A section that runs past the message, an odd count, too many sections.
  Words past = m;
  past[9] = kSectionFaultRegisters | (12u << 16);
  CHECK(parse_context_bad(view(past), false, &bad) == HwschedParse::Truncated && bad.section_count == 0);
  Words odd = m;
  odd[9] = kSectionFaultRegisters | (3u << 16);
  CHECK(parse_context_bad(view(odd), false, &bad) == HwschedParse::BadField);
  Words many{0, 1, 0, 0, 0, 0, 0, 0, 0};
  for (uint32_t i = 0; i <= ContextBad::kMaxSections; ++i) many.push_back(kSectionResetPolicy);
  many[0] = header(kHfiContextBad, static_cast<uint32_t>(many.size()));
  CHECK(parse_context_bad(view(many), false, &bad) == HwschedParse::BadField);
  many.pop_back();
  many[0] = header(kHfiContextBad, static_cast<uint32_t>(many.size()));
  CHECK(parse_context_bad(view(many), false, &bad) == HwschedParse::Ok && bad.section_count == ContextBad::kMaxSections);
  // The header bounds the parse: words after it are not sections.
  Words trailing = m;
  trailing.push_back(0xffffffff);
  CHECK(parse_context_bad(view(trailing), false, &bad) == HwschedParse::Ok && bad.section_count == 2);
  for (size_t n = 0; n < m.size(); ++n) CHECK(parse_context_bad(ArrayView<const uint32_t>(m.data(), n), false, &bad) != HwschedParse::Ok);
  for (size_t w = 0; w < m.size(); ++w) {
    for (uint32_t b = 0; b < 32; ++b) {
      Words f = m;
      f[w] ^= 1u << b;
      const HwschedParse s = parse_context_bad(view(f), false, &bad);
      if (s != HwschedParse::Ok) continue;
      uint32_t words = 0;
      for (uint32_t i = 0; i < bad.section_count; ++i) words += 1 + static_cast<uint32_t>(bad.section[i].pairs.size());
      CHECK(words == bad.payload.size());
    }
  }
  HfiPayload p;
  CHECK(build_context_bad_reply(m[0], 0, &p) && payload_of(p) == Words({m[0], 0}));
}

void test_replies_on_the_command_queue() {
  RegisterModel gpu{"gpu", 0x90000}, gmu{"gmu", 0x30000}, rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> memory(AdrenoGmuHfiQueues::kBufferBytes / 4);
  const ChipInfo& chip = *find_chip(0x44050001, {});
  AdrenoGmuRegisterMap map;
  constexpr uint64_t kGmuOffset = 0x1a000 * 4;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
  CHECK(map.bind(chip, chip.power, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  AdrenoGmuHfiQueues queues;
  CHECK(queues.init(ByteView(reinterpret_cast<uint8_t*>(memory.data()), AdrenoGmuHfiQueues::kBufferBytes), 0x60010000, HfiVersion::V2));
  AdrenoGmuHfiChannel channel;
  HfiPayload p;
  CHECK(channel.send_reply(kHfiMemAlloc, p) == HfiResult::NotReady);
  channel.bind(map, queues, time);
  MemAllocRequest r;
  const Words m = mem_alloc_message(false);
  CHECK(parse_mem_alloc(view(m), false, &r) == HwschedParse::Ok && build_mem_alloc_reply(r, 0x1000, 0x60600000, &p));
  CHECK(channel.send_reply(kHfiMemAlloc, p) == HfiResult::Ok);
  uint32_t out[32], n = 0;
  CHECK(queues.read(AdrenoGmuHfiQueues::kCommand, ArrayView<uint32_t>(out), &n) == AdrenoGmuHfiQueues::Status::Ok && n == 11);
  CHECK(HfiHeader::id(out[0]) == kHfiMemAlloc && HfiHeader::type(out[0]) == HfiHeader::kTypeAck && HfiHeader::dwords(out[0]) == 11);
  CHECK(HfiHeader::sequence(out[0]) == 1 && out[1] == m[0] && out[7] == 0xabc && out[8] == 0x60600000);
  CHECK(gmu.writes_to(uint64_t{reg::gmu::kGmuHost2gmuIntrSet} * 4 - kGmuOffset) == std::vector<uint64_t>({1}));
  // Replies take sequence numbers from the same counter as commands.
  CHECK(build_context_bad_reply(0x1234, 0, &p) && channel.send_reply(kHfiContextBad, p) == HfiResult::Ok && channel.last_sequence() == 2);
  CHECK(queues.read(AdrenoGmuHfiQueues::kCommand, ArrayView<uint32_t>(out), &n) == AdrenoGmuHfiQueues::Status::Ok && n == 3 && out[1] == 0x1234);
  CHECK(channel.send_reply(0x100, p) == HfiResult::BadMessage);
}

void test_issue_cmd() {
  std::vector<HwschedIb> ibs;
  for (uint32_t i = 0; i < 3; ++i) ibs.push_back({0x1'0000'0000ull + i * 0x1000, 0x40 + i});
  IssueCmd c;
  c.context = 0x21;
  c.flags = kIssueEndOfFrame | kIssueProfiling;
  c.timestamp = 0x99;
  c.profile_address = 0x2'0000'4000ull;
  c.ibs = ArrayView<const HwschedIb>(ibs.data(), ibs.size());
  uint32_t out[kIssueCmdMaxDwords], n = 0;
  CHECK(build_issue_cmd(c, 5, ArrayView<uint32_t>(out), &n) && n == 17);
  CHECK(out[0] == HfiHeader::make(kHfiIssueCmd, 17, 0, 5) && out[1] == 0x21 && out[2] == (kIssueEndOfFrame | kIssueProfiling) && out[3] == 0x99);
  CHECK(out[4] == 0x4000 && out[5] == 2 && out[6] == 3 && out[7] == 0);
  CHECK(out[8] == 0 && out[9] == 1 && out[10] == 0x40 && out[14] == 0x2000 && out[15] == 1 && out[16] == 0x42);
  // 82 IBs still fit inline (254 dwords); 83 go to the big-IB list.
  std::vector<HwschedIb> many(kIssueCmdMaxInlineIbs + 1, HwschedIb{0x5000, 4});
  c.flags = 0;
  c.ibs = ArrayView<const HwschedIb>(many.data(), kIssueCmdMaxInlineIbs);
  CHECK(build_issue_cmd(c, 6, ArrayView<uint32_t>(out), &n) && n == 254 && (out[2] & kIssueIndirect) == 0);
  c.ibs = ArrayView<const HwschedIb>(many.data(), many.size());
  CHECK(!build_issue_cmd(c, 6, ArrayView<uint32_t>(out), &n));   // no list address
  c.big_ib_list = 0x60800000;
  CHECK(build_issue_cmd(c, 6, ArrayView<uint32_t>(out), &n) && n == 8 && (out[2] & kIssueIndirect) && out[6] == 83 && out[7] == 0x60800000);
  std::vector<uint8_t> list(83 * 12);
  CHECK(write_big_ib_list(ByteView(list.data(), list.size()), c.ibs) && list[0] == 0x00 && list[1] == 0x50 && list[8] == 4);
  CHECK(!write_big_ib_list(ByteView(list.data(), list.size() - 1), c.ibs));
  std::vector<HwschedIb> too_many(kBigIbMaxIbs + 1);
  c.ibs = ArrayView<const HwschedIb>(too_many.data(), too_many.size());
  CHECK(!build_issue_cmd(c, 6, ArrayView<uint32_t>(out), &n));
  // A profiling flag needs an address; an output that is too small is refused.
  c.ibs = ArrayView<const HwschedIb>(ibs.data(), ibs.size());
  c.flags = kIssueProfiling;
  c.profile_address = 0;
  CHECK(!build_issue_cmd(c, 6, ArrayView<uint32_t>(out), &n));
  c.flags = 0;
  CHECK(!build_issue_cmd(c, 6, ArrayView<uint32_t>(out, 16), &n) && build_issue_cmd(c, 6, ArrayView<uint32_t>(out, 17), &n));
  // Doorbells.
  uint32_t bit = 0;
  CHECK(submission_doorbell(0, false, &bit) && bit == 2 && submission_doorbell(1, false, &bit) && bit == 3);
  CHECK(submission_doorbell(3, true, &bit) && bit == 10 && submission_doorbell(4, false, &bit) && bit == 6 && !submission_doorbell(5, false, &bit));
}

struct QueueMemory {
  std::vector<uint32_t> words = std::vector<uint32_t>(AdrenoGmuContextQueue::kBytes / 4);
  ByteView bytes() { return ByteView(reinterpret_cast<uint8_t*>(words.data()), AdrenoGmuContextQueue::kBytes); }
  uint32_t load(uint32_t i) const { return __atomic_load_n(&words[i], __ATOMIC_ACQUIRE); }
  void store(uint32_t i, uint32_t v) { __atomic_store_n(&words[i], v, __ATOMIC_RELEASE); }
};

void test_context_queue() {
  using Q = AdrenoGmuContextQueue;
  QueueMemory memory;
  Q queue;
  const uint32_t message[] = {1, 2, 3, 4, 5};
  CHECK(queue.write(message) == Q::Status::NotReady);
  CHECK(!queue.init(ByteView(memory.bytes().data(), 4092), 0x60400000) && !queue.init(memory.bytes(), 0x60400002));
  CHECK(!queue.init(memory.bytes(), 0xfffff004));
  memory.words[100] = 0x1234;
  CHECK(queue.init(memory.bytes(), 0x60400000, 0x60410000, 0x2000) && queue.ready());
  CHECK(memory.words[0] == 0 && memory.words[1] == 0x60400030 && memory.words[2] == 1012 && memory.words[5] == 0 && memory.words[6] == 0);
  CHECK(memory.words[7] == 0x60410000 && memory.words[8] == 0x2000 && memory.words[100] == 0 && queue.gmu_address() == 0x60400000);
  // A message is padded to four dwords.
  CHECK(queue.write(message) == Q::Status::Ok && queue.field(Q::kWriteIndex) == 8);
  CHECK(queue.data_word(0) == 1 && queue.data_word(4) == 5 && queue.data_word(5) == Q::kPadding && queue.data_word(7) == Q::kPadding);
  uint32_t space = 0;
  CHECK(queue.free_dwords(&space) == Q::Status::Ok && space == 1004);
  CHECK(queue.write(ArrayView<const uint32_t>()) == Q::Status::TooLarge);
  std::vector<uint32_t> big(kIssueCmdMaxDwords + 1, 1);
  CHECK(queue.write(ArrayView<const uint32_t>(big.data(), big.size())) == Q::Status::TooLarge);
  // Fill: the queue keeps more than the padded size free, so 1004 free dwords take at most 1000 dwords of 4-dword messages.
  const uint32_t four[] = {9, 9, 9, 9};
  uint32_t written = 0;
  while (queue.write(four) == Q::Status::Ok) ++written;
  CHECK(written == 250 && queue.free_dwords(&space) == Q::Status::Ok && space == 4);
  // The GMU consumes: the write wraps around the end of the data area.
  memory.store(5, 1000);
  CHECK(queue.write(message) == Q::Status::Ok && queue.field(Q::kWriteIndex) == 4);
  CHECK(queue.data_word(1008) == 1 && queue.data_word(1011) == 4 && queue.data_word(0) == 5 && queue.data_word(1) == Q::kPadding);
  // A read index out of range is corruption.
  memory.store(5, 1012);
  CHECK(queue.write(message) == Q::Status::Corrupt && queue.free_dwords(&space) == Q::Status::Corrupt);
}

// The host writes ISSUE_CMD messages while a GMU thread consumes them: every message arrives once, whole, padded and in order.
void test_queue_threads() {
  using Q = AdrenoGmuContextQueue;
  QueueMemory memory;
  Q queue;
  CHECK(queue.init(memory.bytes(), 0x60400000));
  constexpr uint32_t kMessages = 20000;
  std::atomic<bool> failed{false};
  std::thread gmu([&] {
    uint32_t read = 0, seen = 0;
    while (seen < kMessages && !failed.load()) {
      const uint32_t write = memory.load(Q::kWriteIndex);
      if (write == read) {
        std::this_thread::yield();
        continue;
      }
      const uint32_t first = memory.load(Q::kHeaderDwords + read);
      const uint32_t length = HfiHeader::dwords(first);
      const uint32_t padded = (length + 3) & ~3u;
      bool ok = HfiHeader::id(first) == kHfiIssueCmd && HfiHeader::sequence(first) == (seen & 0xfff);
      for (uint32_t i = 0; i < padded && ok; ++i) {
        const uint32_t word = memory.load(Q::kHeaderDwords + (read + i) % Q::kDataDwords);
        if (i >= length) ok = word == Q::kPadding;
        else if (i == 1) ok = word == seen;
      }
      if (!ok) {
        failed = true;
        break;
      }
      read = (read + padded) % Q::kDataDwords;
      memory.store(Q::kReadIndex, read);
      ++seen;
    }
  });
  std::vector<HwschedIb> ibs(16, HwschedIb{0x1000, 8});
  uint32_t message[kIssueCmdMaxDwords];
  for (uint32_t i = 0; i < kMessages && !failed.load();) {
    IssueCmd c;
    c.context = i;
    c.ibs = ArrayView<const HwschedIb>(ibs.data(), i % 17);
    uint32_t n = 0;
    if (!build_issue_cmd(c, i & 0xfff, ArrayView<uint32_t>(message), &n)) {
      failed = true;
      break;
    }
    const Q::Status status = queue.write(ArrayView<const uint32_t>(message, n));
    if (status == Q::Status::Ok) {
      ++i;
    } else if (status == Q::Status::Full) {
      std::this_thread::yield();
    } else {
      failed = true;
    }
  }
  gmu.join();
  CHECK(!failed.load());
}

}  // namespace

// The other host messages of Hfi.md section 4 and 9.5, dword by dword.
void test_other_host_messages() {
  HfiPayload p;
  CHECK(build_fw_halt(true, &p) && payload_of(p) == Words({1}));
  CHECK(build_fw_halt(false, &p) && payload_of(p) == Words({0}));
  CHECK(build_context_rule(0x21, 2, 7, &p) && payload_of(p) == Words({0x21, 2, 7}));
  CHECK(build_context_priority_update(1, 0x21, 5, 0x0000000300000004ull, &p) && payload_of(p) == Words({1, 0x21, 5, 4, 3}));
  HwFenceInfo fence;
  fence.version = 1;
  fence.gmu_context = 0x21;
  fence.error = 0;
  fence.context = 0x1122334455667788ull;
  fence.timestamp = 0x0000000a0000000bull;
  fence.flags = kHwFenceNoMemstoreCheck;
  fence.hash_index = 0x77;
  CHECK(build_hw_fence_info(fence, &p) && payload_of(p) == Words({1, 0x21, 0, 0x55667788, 0x11223344, 0xb, 0xa, 1, 0, 0x77, 0}));
  SyncObject objects[kMaxSyncObjects + 1];
  for (uint32_t i = 0; i < kMaxSyncObjects + 1; ++i) {
    objects[i].version = 1;
    objects[i].hash_index = i;
    objects[i].context = 0x100000000ull | i;
    objects[i].sequence = 0x200 + i;
    objects[i].flags = kSyncObjectKgslFence | kSyncObjectSoftwarePending;
  }
  CHECK(build_issue_syncobj(1, 0, 0x99, ArrayView<const SyncObject>(objects, 2), &p));
  CHECK(payload_of(p) == Words({1, 0, 0x99, 2, 0x10008, 0, 0, 1, 0x200, 0, 0x11, 0, 0x10008, 1, 1, 1, 0x201, 0, 0x11, 0}));
  CHECK(kMaxSyncObjects == 31);
  CHECK(build_issue_syncobj(1, 0, 0x99, ArrayView<const SyncObject>(objects, kMaxSyncObjects), &p) && p.count == 4 + 8 * kMaxSyncObjects);
  CHECK(!build_issue_syncobj(1, 0, 0x99, ArrayView<const SyncObject>(objects, kMaxSyncObjects + 1), &p) && p.count == 0);
  objects[1].version = 0x100;
  CHECK(!build_issue_syncobj(1, 0, 0x99, ArrayView<const SyncObject>(objects, 2), &p) && p.count == 0);
  CHECK(build_profile_register(2, 0x60600000, 0x60601000, &p) && payload_of(p) == Words({0, 2, 0x60600000, 0x60601000}));
  CHECK(kHfiPlatformLaHost == 201 && kHfiFwHalt == 32 && kHfiContextRule == 140 && kHfiContextPriUpdate == 156 && kHfiHwFenceInfo == 151 &&
        kHfiIssueSyncobj == 152 && kHfiIssueCmdRaw == 131 && kHfiIssueLpacCmdRaw == 135);
  uint32_t pm4[HfiPayload::kMaxDwords + 1] = {0x70268000, 0x1};
  CHECK(build_issue_cmd_raw(ArrayView<const uint32_t>(pm4, 2), &p) && payload_of(p) == Words({0x70268000, 1}));
  CHECK(build_issue_cmd_raw(ArrayView<const uint32_t>(pm4, HfiPayload::kMaxDwords), &p) && p.count == HfiPayload::kMaxDwords);
  CHECK(!build_issue_cmd_raw(ArrayView<const uint32_t>(pm4, HfiPayload::kMaxDwords + 1), &p) && p.count == 0);
  CHECK(!build_issue_cmd_raw(ArrayView<const uint32_t>(), &p));
}

int main() {
  test_other_host_messages();
  test_values_and_contexts();
  test_mem_alloc();
  test_counters();
  test_ts_retire();
  test_context_bad();
  test_replies_on_the_command_queue();
  test_issue_cmd();
  test_context_queue();
  test_queue_threads();
  if (g_failed == 0) printf("AdrenoGmuHwschedTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
