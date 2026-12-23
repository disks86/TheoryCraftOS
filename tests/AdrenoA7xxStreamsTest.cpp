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

// The user-space stream state of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md 7.5, 7.6, 11.1 to 11.3): the static-register
// lists per chip column with their adjustments and the A702 list; the exact dwords of the command-buffer start state on the A740 and A750 and
// its refusals and out-of-memory paths; the concurrent-binning protocol and every BinStream packet with its encoding and refusals.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxStreams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeA7xxAllocator;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA750 = 0x43051401, kA702 = 0x07000200, kA730 = 0x07030001, kX145 = 0x43030c00, kA722 = 0x43020100;

const ChipConfig& chip(uint32_t id) {
  const Identity identity = identify_chip_id(id);
  if (identity.chip == nullptr) {
    printf("no chip %08x\n", id);
    abort();
  }
  return *identity.chip;
}

struct Packet {
  bool reg = false;        // type 4
  uint32_t target = 0;     // register (type 4) or opcode (type 7)
  std::vector<uint32_t> payload;
};

// Splits a stream into packets; a header that does not decode ends the walk with an empty-target marker.
std::vector<Packet> parse(const List<uint32_t>& stream, uint64_t from = 0) {
  std::vector<Packet> packets;
  uint64_t i = from;
  while (i < stream.count()) {
    const adreno_cs::PacketHeader h = adreno_cs::decode_header(adreno_cs::Generation::A7xx, stream[i]);
    if (!h.ok() || i + h.total_dwords() > stream.count()) {
      packets.push_back({false, 0xffffffffu, {}});
      break;
    }
    Packet p;
    p.reg = h.is_register_write();
    p.target = p.reg ? h.reg : h.opcode;
    for (uint32_t k = 0; k < h.count; ++k) p.payload.push_back(stream[i + 1 + k]);
    packets.push_back(p);
    i += h.total_dwords();
  }
  return packets;
}

bool is_op(const Packet& p, uint8_t opcode, std::vector<uint32_t> payload) { return !p.reg && p.target == opcode && p.payload == payload; }
bool is_reg(const Packet& p, uint32_t reg, std::vector<uint32_t> payload) { return p.reg && p.target == reg && p.payload == payload; }

const RegisterWrite* find(const RegisterWrite* writes, uint32_t count, uint32_t offset) {
  for (uint32_t i = 0; i < count; ++i) {
    if (writes[i].offset == offset) return &writes[i];
  }
  return nullptr;
}

// ------------------------------------------------------------------------------------------------------------------- 7.5

void test_static_registers() {
  using namespace reg::gpu;
  RegisterWrite w[kMaxStaticRegisters];
  uint32_t n = 99;
  const ArrayView<RegisterWrite> all(w, kMaxStaticRegisters);
  {
    CHECK(static_registers(chip(kA740), {}, all, &n));
    CHECK(n == 38);   // every row but the three A750-only ones
    CHECK(w[0].offset == 0x00e17 && w[0].value == 0x00040004);   // table order
    CHECK(find(w, n, kTpl1DbgEcoCntl)->value == (0x11100000u | (1u << 25)));
    CHECK(find(w, n, kSpChickenBits)->value == (0x10001400u | 2u));
    CHECK(find(w, n, kTpl1DbgEcoCntl1)->value == 0x00040724);
    CHECK(find(w, n, kSpChickenBits2)->value == 0x00430800);
    CHECK(find(w, n, 0x08e79) != nullptr && find(w, n, 0x0960a) == nullptr);
    CHECK(w[n - 1].offset == 0x08e04);   // RB_DBG_ECO_CNTL last
  }
  {
    CHECK(static_registers(chip(kA750), {}, all, &n));
    CHECK(n == 39);   // TPL1_DBG_ECO_CNTL1 and RB_UNKNOWN_8E79 are "-" on the A750
    CHECK(find(w, n, kTpl1DbgEcoCntl1) == nullptr && find(w, n, 0x08e79) == nullptr);
    CHECK(find(w, n, 0x0960a)->value == 1 && find(w, n, 0x0aa02)->value == 0 && find(w, n, 0x0aa03)->value == 0);
    CHECK(find(w, n, kSpChickenBits)->value == 0x10000402);
    CHECK(find(w, n, kSpChickenBits2)->value == 0x00431800);
    CHECK(find(w, n, 0x00e12)->value == 0x40000000);
    CHECK(w[n - 1].offset == 0x0aa03);
    StaticRegisterOptions icache;
    icache.independent_icache_miss = true;
    CHECK(static_registers(chip(kA750), icache, all, &n));
    CHECK(find(w, n, kSpChickenBits2)->value == (0x00431800u | (1u << 30)));
    // The option exists only on the A750.
    n = 5;
    CHECK(!static_registers(chip(kA740), icache, all, &n) && n == 0);
  }
  {
    CHECK(static_registers(chip(kA730), {}, all, &n));
    CHECK(n == 38);
    CHECK(find(w, n, 0x00e17)->value == 0x00840004);
    CHECK(find(w, n, kTpl1DbgEcoCntl)->value == (0x01000000u | (1u << 25)));
    CHECK(find(w, n, kTpl1DbgEcoCntl1)->value == (0x00040724u | (1u << 18)));
    CHECK(find(w, n, 0x0ae6c)->value == 0x00008000);
    CHECK(static_registers(chip(kA722), {}, all, &n) && n == 38 && find(w, n, 0x00e17)->value == 0x00840004);
    CHECK(static_registers(chip(kX145), {}, all, &n) && n == 38);
    CHECK(find(w, n, 0x00e17)->value == 0 && find(w, n, 0x08e04)->value == 1);
  }
  {
    // A buffer one short of the list: nothing written.
    RegisterWrite small[38];
    n = 3;
    CHECK(!static_registers(chip(kA750), {}, ArrayView<RegisterWrite>(small, 38), &n) && n == 0);
    CHECK(!static_registers(chip(kA740), {}, ArrayView<RegisterWrite>(small, 37), &n) && n == 0);
    CHECK(static_registers(chip(kA740), {}, ArrayView<RegisterWrite>(small, 38), &n) && n == 38);
  }
  {
    // The A702: its own twelve writes, unadjusted.
    CHECK(static_registers(chip(kA702), {}, all, &n));
    CHECK(n == kA702StaticRegisterCount);
    CHECK(w[0].offset == 0x09804 && w[0].value == 0xf);
    CHECK(w[3].offset == 0x0b600 && w[3].value == 0x8000);
    CHECK(w[5].offset == 0x0ae03 && w[5].value == 0x1400);
    CHECK(w[7].offset == 0x0be04 && w[7].value == 0x02000000);
    CHECK(w[9].offset == 0x00e12 && w[9].value == 1);
    CHECK(w[11].offset == 0x08e04 && w[11].value == 0x100000);
    RegisterWrite small[11];
    CHECK(!static_registers(chip(kA702), {}, ArrayView<RegisterWrite>(small, 11), &n) && n == 0);
  }
}

// ------------------------------------------------------------------------------------------------------------------- 7.6

StartStateInput start_input(const RegisterWrite* tess, uint32_t tess_count) {
  StartStateInput in;
  in.visibility_streams = 3;
  in.gfx_border_color_base = 0x1'0000'1000;
  in.cs_border_color_base = 0x1'0000'2000;
  in.lrz_quality_lookup[0] = 0x11;
  in.lrz_quality_lookup[1] = 0x22;
  in.tpl1_mode_cntl = 0x5a;
  in.tessellation = ArrayView<const RegisterWrite>(tess, tess_count);
  in.bin_preamble = 0x2'0000'0040;
  in.bin_preamble_dwords = 12;
  return in;
}

void check_start_state(uint32_t chip_id) {
  using namespace reg::gpu;
  const ChipConfig& c = chip(chip_id);
  FakeA7xxAllocator heap;
  List<uint32_t> stream(heap);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A7xx, stream);
  const RegisterWrite tess[2] = {{0x09811, 0x100}, {0x09812, 0x200}};
  CHECK(build_start_state(c, start_input(tess, 2), out) == StartStateStatus::Ok);
  CHECK(out.ok());
  const std::vector<Packet> p = parse(stream);
  RegisterWrite statics[kMaxStaticRegisters];
  uint32_t ns = 0;
  CHECK(static_registers(c, {}, ArrayView<RegisterWrite>(statics, kMaxStaticRegisters), &ns));
  CcuLayout ccu;
  uint32_t ccu_value = 0;
  CHECK(ccu_layout(c, false, &ccu) && rb_ccu_cache_cntl(ccu, &ccu_value));
  const size_t expected = 9 + ns + 26 + (is_a750(c) ? 3 : 0);
  CHECK(p.size() == expected);
  if (p.size() != expected) return;
  size_t i = 0;
  CHECK(is_op(p[i++], op::kCpThreadControl, {3}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x19}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x18}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x28}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x33}));
  CHECK(is_op(p[i++], op::kCpWaitForIdle, {}));
  CHECK(is_reg(p[i++], kSpUpdateCntl, {0x01fffeff}));
  CHECK(is_op(p[i++], op::kCpWaitForIdle, {}));
  CHECK(is_reg(p[i++], kRbCcuCntl, {0x68}));
  for (uint32_t k = 0; k < ns; ++k) CHECK(is_reg(p[i++], statics[k].offset, {statics[k].value}));
  CHECK(is_reg(p[i++], kGrasLrzQualityLookupTable, {0x11, 0x22}));
  CHECK(is_reg(p[i++], kSpNcModeCntl2, {0}));
  CHECK(is_reg(p[i++], kSpPerfctrShaderMask, {0x3f}));
  CHECK(is_reg(p[i++], kSpModeCntl, {5}));
  CHECK(is_reg(p[i++], kVfdModeCntl, {3}));
  CHECK(is_reg(p[i++], kRbModeCntl, {0x10}));
  CHECK(is_reg(p[i++], kGrasModeCntl, {2}));
  CHECK(is_reg(p[i++], kTpl1ModeCntl, {0x5a}));
  CHECK(is_reg(p[i++], kSpRegProgId3, {0xfc}));
  CHECK(is_reg(p[i++], kTpl1GfxBorderColorBase, {0x1000, 1}));
  CHECK(is_reg(p[i++], kTpl1CsBorderColorBase, {0x2000, 1}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x54000000, 2}));   // THREAD_MODE, BR only, over the next two dwords
  CHECK(is_reg(p[i++], kRbUnknown8e09, {7}));
  CHECK(is_reg(p[i++], kTpl1BicubicWeightsTable, {0, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0}));
  CHECK(is_reg(p[i++], 0x09811, {0x100}));
  CHECK(is_reg(p[i++], 0x09812, {0x200}));
  CHECK(is_reg(p[i++], kSpPsCntl0, {0}));
  CHECK(is_reg(p[i++], kRbCcuCacheCntl, {ccu_value}));
  if (is_a750(c)) {
    CHECK(ccu.attr_bytes == 6 * 0x20000u && ccu.attr_offset == 6 * (256u + 64u) * 1024u);
    CHECK(is_reg(p[i++], kVpcAttrBufGmemSize, {ccu.attr_bytes}));
    CHECK(is_reg(p[i++], kVpcAttrBufGmemBase, {ccu.attr_offset}));
    CHECK(is_reg(p[i++], kPcAttrBufGmemSize, {ccu.attr_bytes}));
  }
  CHECK(is_op(p[i++], op::kCpBvBrCountOps, {2, 3}));
  CHECK(is_op(p[i++], op::kCpThreadControl, {1}));
  CHECK(is_op(p[i++], op::kCpSetAmble, {0x40, 2, 12 | (1u << 20)}));
  CHECK(is_op(p[i++], op::kCpThreadControl, {2}));
  CHECK(is_op(p[i++], op::kCpSetAmble, {0x40, 2, 12 | (1u << 20)}));
  CHECK(is_op(p[i++], op::kCpThreadControl, {3}));
  CHECK(is_op(p[i++], op::kCpSetAmble, {0, 0, 0}));
  CHECK(is_op(p[i++], op::kCpSetAmble, {0, 0, 2u << 20}));
  CHECK(i == p.size());
}

void test_start_state() {
  check_start_state(kA740);
  check_start_state(kA750);
  check_start_state(kA730);
  check_start_state(kX145);

  FakeA7xxAllocator heap;
  auto status_of = [&heap](uint32_t chip_id, const StartStateInput& in, adreno_cs::Generation generation = adreno_cs::Generation::A7xx) {
    List<uint32_t> stream(heap);
    adreno_cs::StreamWriter out(generation, stream);
    return build_start_state(chip(chip_id), in, out);
  };
  const StartStateInput good = start_input(nullptr, 0);
  CHECK(status_of(kA740, good) == StartStateStatus::Ok);
  CHECK(status_of(kA702, good) == StartStateStatus::NotA7xx);
  CHECK(status_of(kA740, good, adreno_cs::Generation::A6xx) == StartStateStatus::BadArgument);
  StartStateInput in = good;
  in.visibility_streams = 0;
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  in.visibility_streams = 0x10000;
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  in.visibility_streams = 0xffff;
  CHECK(status_of(kA740, in) == StartStateStatus::Ok);
  in = good;
  in.cs_border_color_base = 0x1002;
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  in = good;
  in.bin_preamble_dwords = 0;   // an address without a size
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  in.bin_preamble = 0;          // none at all: both cleared
  CHECK(status_of(kA740, in) == StartStateStatus::Ok);
  in = good;
  in.bin_preamble_dwords = 1u << 20;
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  in = good;
  in.bin_preamble = 0x42;
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  in = good;
  in.statics.independent_icache_miss = true;
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  CHECK(status_of(kA750, in) == StartStateStatus::Ok);
  const RegisterWrite bad_tess[1] = {{0x40000, 1}};
  in = good;
  in.tessellation = ArrayView<const RegisterWrite>(bad_tess, 1);
  CHECK(status_of(kA740, in) == StartStateStatus::BadArgument);
  // Out of memory at every allocation of the list's growth: Writer, never a crash; the first allocation that suffices gives Ok.
  bool reached_ok = false;
  for (int64_t fail = 0; fail < 64 && !reached_ok; ++fail) {
    FakeA7xxAllocator limited;
    limited.fail_at = fail;
    List<uint32_t> stream(limited);
    adreno_cs::StreamWriter out(adreno_cs::Generation::A7xx, stream);
    const StartStateStatus status = build_start_state(chip(kA750), good, out);
    CHECK(status == StartStateStatus::Ok || status == StartStateStatus::Writer);
    if (status == StartStateStatus::Writer) CHECK(out.error() == adreno_cs::WriterError::OutOfMemory);
    reached_ok = status == StartStateStatus::Ok;
  }
  CHECK(reached_ok);
  CHECK(start_state_status_name(StartStateStatus::NotA7xx)[0] != '?');
}

// ------------------------------------------------------------------------------------------------------------------- 11.1 - 11.3

void test_conditions() {
  ConcurrentBinningConditions c;
  CHECK(concurrent_binning_allowed(c));
  auto blocked = [](void (*set)(ConcurrentBinningConditions&)) {
    ConcurrentBinningConditions x;
    set(x);
    return !concurrent_binning_allowed(x);
  };
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.transform_feedback = true; }));
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.primitives_generated_query = true; }));
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.vertex_statistics_query = true; }));
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.hardware_binning = false; }));
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.lrz_fast_clear = false; }));
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.lrz_fast_clear_partial = true; }));
  CHECK(blocked([](ConcurrentBinningConditions& x) { x.disabled_by_configuration = true; }));
}

void test_render_pass_protocol() {
  FakeA7xxAllocator heap;
  List<uint32_t> body_list(heap);
  adreno_cs::StreamWriter body_writer(adreno_cs::Generation::A7xx, body_list);
  body_writer.write_register(0x08e07, 0x68);
  body_writer.wait_for_idle();
  CHECK(body_writer.ok() && body_list.count() == 3);
  const ArrayView<const uint32_t> body(&body_list[0], body_list.count());

  {
    List<uint32_t> stream(heap);
    BinStream s(stream);
    CHECK(s.pipes() == adreno_cs::kThreadBoth);
    s.begin_render_pass(true);
    CHECK(s.pipes() == adreno_cs::kThreadBv);
    s.bv_binning_pass(body, 0x31);
    s.br_wait_for_binning();
    CHECK(s.pipes() == adreno_cs::kThreadBr);
    CHECK(s.ok());
    const std::vector<Packet> p = parse(stream);
    CHECK(p.size() == 11);
    if (p.size() == 11) {
      CHECK(is_op(p[0], op::kCpThreadControl, {3}));
      CHECK(is_op(p[1], op::kCpModifyTimestamp, {0x20000001}));            // ADD_LOCAL 1
      CHECK(is_op(p[2], op::kCpRegTest, {0x82000000, 4, 4}));             // PRED_UPDATE | SKIP_WAIT_FOR_ME, bit 2 set
      CHECK(is_op(p[3], op::kCpThreadControl, {2}));
      CHECK(is_op(p[4], op::kCpWaitRegMem, {0x33, 5, 0, 0, 0xffffffff, 0}));   // EQ, POLL_ON_CHIP, slot 5 == 0
      CHECK(is_op(p[5], op::kCpBvBrCountOps, {4}));                       // PIPE_BV_WAIT_FOR_BR
      CHECK(is_reg(p[6], 0x08e07, {0x68}));
      CHECK(is_op(p[7], op::kCpWaitForIdle, {}));
      CHECK(is_op(p[8], op::kCpEventWrite7, {0x31u | (1u << 27) | (1u << 24) | (2u << 20), 1, 0}));
      CHECK(is_op(p[9], op::kCpThreadControl, {1}));
      CHECK(is_op(p[10], op::kCpBvBrCountOps, {3}));                      // PIPE_BR_WAIT_FOR_BV
    }
  }
  {
    // Concurrent binning off for this pass: predicate bit 2 cleared, BR with CONCURRENT_BIN_DISABLE.
    List<uint32_t> stream(heap);
    BinStream s(stream);
    s.begin_render_pass(false);
    s.disable_concurrent_binning();
    CHECK(s.ok() && s.pipes() == adreno_cs::kThreadBr);
    const std::vector<Packet> p = parse(stream);
    CHECK(p.size() == 6 && is_op(p[2], op::kCpRegTest, {0x82000000, 4, 0}) && is_op(p[5], op::kCpThreadControl, {1u | (1u << 27)}));
  }
  {
    // The binning pass outside BV is refused.
    List<uint32_t> stream(heap);
    BinStream s(stream);
    s.bv_binning_pass(body, 0x31);
    CHECK(!s.ok() && s.error() == adreno_cs::WriterError::BadArgument && stream.count() == 0);
  }
}

void test_packets() {
  FakeA7xxAllocator heap;
  List<uint32_t> body_list(heap);
  adreno_cs::StreamWriter body_writer(adreno_cs::Generation::A7xx, body_list);
  body_writer.write_register(0x08e09, 7);
  const ArrayView<const uint32_t> body(&body_list[0], body_list.count());

  List<uint32_t> stream(heap);
  BinStream s(stream);
  s.select(adreno_cs::kThreadBr, true);
  s.modify_timestamp(TimestampOp::Clear, 0);
  s.modify_timestamp(TimestampOp::AddGlobal, 255);
  s.count_op(PipeCountOp::ClearBvBr);
  s.count_op(PipeCountOp::SetBrOffset, 0xffff);
  const uint32_t pay[2] = {0xaaaa, 0xbbbb};
  s.event_to_on_chip(0x1d, EventSource::User32, 8, ArrayView<const uint32_t>(pay, 1));
  s.event_to_on_chip(0x1d, EventSource::User64, 15, ArrayView<const uint32_t>(pay, 2));
  s.event_to_on_chip(0x1d, EventSource::AlwaysOn, 0, ArrayView<const uint32_t>());
  s.memory_to_on_chip(0x3'0000'0100, 0, 16);
  s.wait_on_chip(4, adreno_cs::Compare::GreaterEqual, 9, 0xff, 16);
  s.wait_timestamp_on_chip(0, TimestampWait::GeTimestampSum, 5);
  s.wait_timestamp_memory(0x4'0000'0008, TimestampWait::Ge64, 1, 2);
  s.test_register(0x0821, 3, 1);
  s.test_on_chip(6, 0, 7);
  s.update_predicates(0x6, 0x2);
  s.if_pipes(adreno_cs::kThreadBr, body);
  s.if_pipes(adreno_cs::kThreadBoth, body);
  s.if_render_mode(true, false, true, body);
  s.if_predicate(2, body);
  s.if_on_chip_compare(0, 1, body);
  s.if_register_compare(0x100, 0x101, body);
  s.if_register_immediate(0x102, 0xdead, body);
  s.if_pipes(adreno_cs::kThreadBv, ArrayView<const uint32_t>());
  CHECK(s.ok());
  const std::vector<Packet> p = parse(stream);
  CHECK(p.size() == 30);
  if (p.size() != 30) return;
  size_t i = 0;
  CHECK(is_op(p[i++], op::kCpThreadControl, {1u | (1u << 31)}));
  CHECK(is_op(p[i++], op::kCpModifyTimestamp, {0}));
  CHECK(is_op(p[i++], op::kCpModifyTimestamp, {0x100000ff}));
  CHECK(is_op(p[i++], op::kCpBvBrCountOps, {1}));
  CHECK(is_op(p[i++], op::kCpBvBrCountOps, {2, 0xffff}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x1du | (1u << 27) | (1u << 24), 8, 0, 0xaaaa}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x1du | (1u << 27) | (1u << 24) | (1u << 20), 15, 0, 0xaaaa, 0xbbbb}));
  CHECK(is_op(p[i++], op::kCpEventWrite7, {0x1du | (1u << 27) | (1u << 24) | (3u << 20), 0, 0}));
  CHECK(is_op(p[i++], op::kCpMemToOcMem, {16, 0, 0x100, 3}));
  CHECK(is_op(p[i++], op::kCpWaitRegMem, {5u | (3u << 4), 4, 0, 9, 0xff, 16}));
  CHECK(is_op(p[i++], op::kCpWaitTimestamp, {2u | (1u << 4), 0, 0, 5, 0}));
  CHECK(is_op(p[i++], op::kCpWaitTimestamp, {1, 8, 4, 1, 2}));
  CHECK(is_op(p[i++], op::kCpRegTest, {0x0821u | (3u << 20) | (1u << 26)}));
  CHECK(is_op(p[i++], op::kCpRegTest, {6u | (1u << 18) | (7u << 26)}));
  CHECK(is_op(p[i++], op::kCpRegTest, {0x82000000, 6, 2}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x54000000, 2}));
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x56000000, 2}));
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x3a000000, 2}));        // RENDER_MODE, BINNING | SYSMEM
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x10000000u | (2u << 18), 2}));
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x21000000, 0x01000001, 2}));
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x20000100, 0x101, 2}));
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x40000102, 0xdead, 2}));
  CHECK(is_reg(p[i++], 0x08e09, {7}));
  CHECK(is_op(p[i++], op::kCpCondRegExec, {0x52000000, 0}));
}

// Each refused call: nothing appended, BadArgument kept.
void test_refusals() {
  FakeA7xxAllocator heap;
  auto refused = [&heap](void (*call)(BinStream&)) {
    List<uint32_t> stream(heap);
    BinStream s(stream);
    const uint64_t before = stream.count();
    call(s);
    const bool ok = !s.ok() && s.error() == adreno_cs::WriterError::BadArgument && stream.count() == before;
    return ok;
  };
  CHECK(refused([](BinStream& s) { s.select(0); }));
  CHECK(refused([](BinStream& s) { s.select(4); }));
  CHECK(refused([](BinStream& s) { s.modify_timestamp(TimestampOp::AddLocal, 256); }));
  CHECK(refused([](BinStream& s) { s.count_op(PipeCountOp::SetBrOffset, 0x10000); }));
  CHECK(refused([](BinStream& s) { s.count_op(static_cast<PipeCountOp>(5)); }));
  CHECK(refused([](BinStream& s) { s.count_op(PipeCountOp::ClearBvBr, 1); }));
  // BV_WAIT_FOR_BR only on BV alone, BR_WAIT_FOR_BV only on BR alone (both pipes are selected at the start).
  CHECK(refused([](BinStream& s) { s.count_op(PipeCountOp::BvWaitForBr); }));
  CHECK(refused([](BinStream& s) { s.count_op(PipeCountOp::BrWaitForBv); }));
  // A timestamp wait while BV runs: both pipes, then BV alone.
  CHECK(refused([](BinStream& s) { s.wait_timestamp_on_chip(0, TimestampWait::Ge32, 1); }));
  CHECK(refused([](BinStream& s) { s.wait_timestamp_memory(0x1000, TimestampWait::Ge32, 1); }));
  {
    List<uint32_t> stream(heap);
    BinStream s(stream);
    s.select(adreno_cs::kThreadBv);
    const uint64_t before = stream.count();
    s.wait_timestamp_memory(0x1000, TimestampWait::Ge32, 1);
    CHECK(!s.ok() && stream.count() == before);
  }
  {
    List<uint32_t> stream(heap);
    BinStream s(stream);
    s.select(adreno_cs::kThreadBr);
    const uint64_t before = stream.count();
    s.wait_timestamp_memory(0x1002, TimestampWait::Ge32, 1);
    CHECK(!s.ok() && s.error() == adreno_cs::WriterError::BadArgument && stream.count() == before);
    // After an error nothing more is appended.
    s.select(adreno_cs::kThreadBoth);
    CHECK(stream.count() == before && s.pipes() == adreno_cs::kThreadBr);
  }
  CHECK(refused([](BinStream& s) {
    const uint32_t v = 1;
    s.event_to_on_chip(0x1d, EventSource::User32, 16, ArrayView<const uint32_t>(&v, 1));
  }));
  CHECK(refused([](BinStream& s) { s.event_to_on_chip(0x1d, EventSource::User32, 0, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) {
    const uint32_t v = 1;
    s.event_to_on_chip(0x1d, EventSource::TimestampSum, 0, ArrayView<const uint32_t>(&v, 1));
  }));
  CHECK(refused([](BinStream& s) { s.event_to_on_chip(0x1d, static_cast<EventSource>(5), 0, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) { s.memory_to_on_chip(0x1000, 14, 3); }));
  CHECK(refused([](BinStream& s) { s.memory_to_on_chip(0x1000, 0, 0); }));
  CHECK(refused([](BinStream& s) { s.memory_to_on_chip(0x1001, 0, 1); }));
  CHECK(refused([](BinStream& s) { s.wait_on_chip(16, adreno_cs::Compare::Equal, 0); }));
  CHECK(refused([](BinStream& s) { s.wait_on_chip(0, static_cast<adreno_cs::Compare>(7), 0); }));
  CHECK(refused([](BinStream& s) { s.test_register(0x40000, 0, 0); }));
  CHECK(refused([](BinStream& s) { s.test_register(0x100, 32, 0); }));
  CHECK(refused([](BinStream& s) { s.test_on_chip(16, 0, 0); }));
  CHECK(refused([](BinStream& s) { s.test_on_chip(0, 0, 32); }));
  CHECK(refused([](BinStream& s) { s.update_predicates(0x4, 0x8); }));
  CHECK(refused([](BinStream& s) { s.if_pipes(0, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) { s.if_render_mode(false, false, false, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) { s.if_predicate(32, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) { s.if_on_chip_compare(0, 16, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) { s.if_register_compare(0x40000, 0, ArrayView<const uint32_t>()); }));
  CHECK(refused([](BinStream& s) { s.if_register_immediate(0x40000, 0, ArrayView<const uint32_t>()); }));
}

// A conditional whose body cannot be appended: the packet is taken back and OutOfMemory kept.
void test_out_of_memory() {
  FakeA7xxAllocator body_heap;
  List<uint32_t> body_list(body_heap);
  for (uint32_t i = 0; i < 4096; ++i) CHECK(body_list.push_back(adreno_cs::pkt7(op::kCpNop, 0)));
  const ArrayView<const uint32_t> body(&body_list[0], body_list.count());
  bool saw_rollback = false;
  for (int64_t fail = 0; fail < 16; ++fail) {
    FakeA7xxAllocator heap;
    heap.fail_at = fail;
    List<uint32_t> stream(heap);
    BinStream s(stream);
    s.if_pipes(adreno_cs::kThreadBr, body);
    if (s.ok()) {
      CHECK(stream.count() == 3 + body.size());
      continue;
    }
    CHECK(s.error() == adreno_cs::WriterError::OutOfMemory);
    CHECK(stream.count() == 0);
    saw_rollback = true;
  }
  CHECK(saw_rollback);
}

}  // namespace

int main() {
  test_static_registers();
  test_start_state();
  test_conditions();
  test_render_pass_protocol();
  test_packets();
  test_refusals();
  test_out_of_memory();
  if (g_failed != 0) {
    printf("AdrenoA7xxStreamsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxStreamsTest: all passed\n");
  return 0;
}
