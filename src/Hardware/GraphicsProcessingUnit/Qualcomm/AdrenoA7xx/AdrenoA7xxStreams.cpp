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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxStreams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a7xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
namespace op = adreno_cs::op;

namespace {

// Section 7.5, the A702 paragraph, in its order.
constexpr RegisterWrite kA702Static[kA702StaticRegisterCount] = {
    {0x09804, 0x0000000f},   // PC_MODE_CNTL
    {0x09805, 0x00000000},   // PC_POWER_CNTL (AdrenoA6xx.Tables.md offset)
    {0x0a0f8, 0x00000000},   // VFD_POWER_CNTL (AdrenoA6xx.Tables.md offset)
    {0x0b600, 0x00008000},   // TPL1_DBG_ECO_CNTL
    {0x08600, 0x00000000},   // GRAS_DBG_ECO_CNTL
    {0x0ae03, 0x00001400},   // SP_CHICKEN_BITS
    {0x0ae00, 0x00000000},   // SP_DBG_ECO_CNTL
    {0x0be04, 0x02000000},   // HLSQ_DBG_ECO_CNTL (AdrenoA6xx.Tables.md offset)
    {0x09600, 0x00000000},   // VPC_DBG_ECO_CNTL
    {0x00e12, 0x00000001},   // UCHE_UNKNOWN_0E12
    {0x08e01, 0x00000001},   // RB_RBP_CNTL
    {0x08e04, 0x00100000},   // RB_DBG_ECO_CNTL
};
static_assert(kA702StaticRegisterCount <= kMaxStaticRegisters);

// CP_COND_REG_EXEC dword 0 (AdrenoA7xx.Commands.md).
constexpr uint32_t kCondModeShift = 28;
constexpr uint32_t kCondPredTest = 1, kCondRegCompare = 2, kCondRenderMode = 3, kCondRegCompareImm = 4, kCondThreadMode = 5;
constexpr uint32_t kCondOnChip = 1u << 24;
constexpr uint32_t kCondBinning = 1u << 25, kCondGmem = 1u << 26, kCondSysmem = 1u << 27;   // RENDER_MODE
constexpr uint32_t kCondBv = 1u << 25, kCondBr = 1u << 26;                                     // THREAD_MODE
constexpr uint32_t kCondMaxDwords = (1u << 24) - 1;
constexpr uint32_t kRegisterMask = (1u << 18) - 1;

// CP_REG_TEST dword 0.
constexpr uint32_t kTestSourceOnChip = 1u << 18, kTestBitShift = 20, kTestSkipWaitForMe = 1u << 25, kTestPredBitShift = 26;
constexpr uint32_t kTestPredUpdate = 1u << 31;

// CP_WAIT_REG_MEM dword 0: FUNCTION[2:0], POLL[5:4].
constexpr uint32_t kPollOnChip = 3u << 4;
// CP_WAIT_TIMESTAMP dword 0: WAIT_VALUE_SRC[1:0], WAIT_DST[4].
constexpr uint32_t kWaitOnChip = 1u << 4;
// CP_SET_AMBLE dword 2: DWORDS[19:0], TYPE[21:20].
constexpr uint32_t kAmblePreamble = 0, kAmbleBinPreamble = 1, kAmblePostamble = 2;
constexpr uint32_t kAmbleMaxDwords = (1u << 20) - 1;

constexpr uint32_t bit(driver::RegisterField field) { return field.mask(); }

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- 7.5

bool static_registers(const ChipConfig& chip, const StaticRegisterOptions& options, ArrayView<RegisterWrite> out, uint32_t* count) {
  *count = 0;
  if (options.independent_icache_miss && !is_a750(chip)) [[unlikely]] return false;
  if (!chip.has_static_column) {
    if (out.size() < kA702StaticRegisterCount) [[unlikely]] return false;
    for (uint32_t i = 0; i < kA702StaticRegisterCount; ++i) out[i] = kA702Static[i];
    *count = kA702StaticRegisterCount;
    return true;
  }
  const uint32_t column = static_cast<uint32_t>(chip.static_column);
  uint32_t needed = 0;
  for (const tables::StaticRegister& entry : tables::kStaticRegisters) needed += (entry.written >> column) & 1u;
  if (out.size() < needed) [[unlikely]] return false;

  using namespace reg::gpu;
  // TP_UBWC_FLAG_HINT: gen1 (A730, A722) and X1-45 (the A740v3 is not a chip of this unit).
  const bool ubwc_hint = mesa_generation(chip) == 1 || chip.chip == Chip::X145;
  uint32_t n = 0;
  for (const tables::StaticRegister& entry : tables::kStaticRegisters) {
    if (((entry.written >> column) & 1u) == 0) continue;
    uint32_t value = entry.value[column];
    // Section 7.5, last paragraph: the adjustments user space makes before writing.
    if (entry.offset == kTpl1DbgEcoCntl) value |= bit(kTpl1DbgEcoCntl_LinearMipmapFallbackInBlocks);
    if (entry.offset == kTpl1DbgEcoCntl1 && ubwc_hint) value |= bit(kTpl1DbgEcoCntl1_TpUbwcFlagHint);
    if (entry.offset == kSpChickenBits) value |= bit(kSpChickenBits_EolmEnable);
    if (entry.offset == kSpChickenBits2 && options.independent_icache_miss) value |= bit(kSpChickenBits2_IndependentIcacheMiss);
    out[n++] = {entry.offset, value};
  }
  *count = n;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 7.6

const char* start_state_status_name(StartStateStatus status) {
  switch (status) {
    case StartStateStatus::Ok: return "ok";
    case StartStateStatus::NotA7xx: return "not an A7xx design";
    case StartStateStatus::BadArgument: return "bad argument";
    case StartStateStatus::NoCcuLayout: return "no CCU layout";
    case StartStateStatus::Writer: return "stream writer failed";
  }
  return "?";
}

namespace {

void set_amble(StreamWriter& out, uint64_t address, uint32_t dwords, uint32_t type) {
  out.packet(op::kCpSetAmble, {static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), dwords | (type << 20)});
}

bool amble_valid(uint64_t address, uint32_t dwords) {
  return (address & 3) == 0 && dwords <= kAmbleMaxDwords && ((address == 0) == (dwords == 0));
}

}  // namespace

StartStateStatus build_start_state(const ChipConfig& chip, const StartStateInput& input, StreamWriter& out) {
  using namespace reg::gpu;
  if (!has_bv_pipe(chip)) [[unlikely]] return StartStateStatus::NotA7xx;
  if (out.generation() != adreno_cs::Generation::A7xx) [[unlikely]] return StartStateStatus::BadArgument;
  if (input.visibility_streams == 0 || input.visibility_streams > 0xffff) [[unlikely]] return StartStateStatus::BadArgument;
  if (((input.gfx_border_color_base | input.cs_border_color_base) & 3) != 0) [[unlikely]] return StartStateStatus::BadArgument;
  if (!amble_valid(input.bin_preamble, input.bin_preamble_dwords)) [[unlikely]] return StartStateStatus::BadArgument;
  for (const RegisterWrite& write : input.tessellation) {
    if (write.offset > kRegisterMask) [[unlikely]] return StartStateStatus::BadArgument;
  }
  RegisterWrite statics[kMaxStaticRegisters];
  uint32_t static_count = 0;
  if (!static_registers(chip, input.statics, ArrayView<RegisterWrite>(statics, kMaxStaticRegisters), &static_count)) [[unlikely]] {
    return StartStateStatus::BadArgument;
  }
  CcuLayout ccu;
  uint32_t ccu_cache_cntl = 0;
  if (!ccu_layout(chip, false, &ccu) || !rb_ccu_cache_cntl(ccu, &ccu_cache_cntl)) [[unlikely]] return StartStateStatus::NoCcuLayout;

  // 1.
  out.thread_control(adreno_cs::kThreadBoth);
  // 2.
  out.event_write7_no_data(adreno_cs::event::kCcuInvalidateColor, 0);
  out.event_write7_no_data(adreno_cs::event::kCcuInvalidateDepth, 0);
  out.event_write7_no_data(adreno_cs::event::kLrzCacheInvalidate, 0);
  out.event_write7_no_data(adreno_cs::event::kCacheInvalidate7, 0);
  out.wait_for_idle();
  // 3.
  out.write_register(kSpUpdateCntl, kStartSpUpdateCntl);
  out.wait_for_idle();
  // 4.
  out.write_register(kRbCcuCntl, kStartRbCcuCntl);
  for (uint32_t i = 0; i < static_count; ++i) out.write_register(statics[i].offset, statics[i].value);
  out.write_registers(kGrasLrzQualityLookupTable, ArrayView<const uint32_t>(input.lrz_quality_lookup, kGrasLrzQualityLookupTableCount));
  out.write_register(kSpNcModeCntl2, 0);
  out.write_register(kSpPerfctrShaderMask, kStartSpPerfctrShaderMask);
  out.write_register(kSpModeCntl, kStartSpModeCntl);
  out.write_register(kVfdModeCntl, kStartVfdModeCntl);
  out.write_register(kRbModeCntl, kStartRbModeCntl);
  out.write_register(kGrasModeCntl, kStartGrasModeCntl);
  out.write_register(kTpl1ModeCntl, input.tpl1_mode_cntl);
  out.write_register(kSpRegProgId3, kStartSpRegProgId3);
  out.write_register64(kTpl1GfxBorderColorBase, input.gfx_border_color_base);
  out.write_register64(kTpl1CsBorderColorBase, input.cs_border_color_base);
  // The BR-only write: CP_COND_REG_EXEC THREAD_MODE with only BR set, over the two dwords of the register write that follows.
  out.packet(op::kCpCondRegExec, {(kCondThreadMode << kCondModeShift) | kCondBr, 2});
  out.write_register(kRbUnknown8e09, kStartRbUnknown8e09);
  out.write_registers(kTpl1BicubicWeightsTable, ArrayView<const uint32_t>(kBicubicWeights, kTpl1BicubicWeightsTableCount));
  for (const RegisterWrite& write : input.tessellation) out.write_register(write.offset, write.value);
  out.write_register(kSpPsCntl0, 0);
  // 5.
  out.write_register(kRbCcuCacheCntl, ccu_cache_cntl);
  if (is_a750(chip)) {
    out.write_register(kVpcAttrBufGmemSize, ccu.attr_bytes);
    out.write_register(kVpcAttrBufGmemBase, ccu.attr_offset);
    out.write_register(kPcAttrBufGmemSize, ccu.attr_bytes);
  }
  // 6.
  out.packet(op::kCpBvBrCountOps, {static_cast<uint32_t>(PipeCountOp::SetBrOffset), input.visibility_streams});
  // 7.
  out.thread_control(adreno_cs::kThreadBr);
  set_amble(out, input.bin_preamble, input.bin_preamble_dwords, kAmbleBinPreamble);
  out.thread_control(adreno_cs::kThreadBv);
  set_amble(out, input.bin_preamble, input.bin_preamble_dwords, kAmbleBinPreamble);
  out.thread_control(adreno_cs::kThreadBoth);
  set_amble(out, 0, 0, kAmblePreamble);
  set_amble(out, 0, 0, kAmblePostamble);
  if (!out.ok()) [[unlikely]] return StartStateStatus::Writer;
  return StartStateStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------- 11.1 - 11.3

bool concurrent_binning_allowed(const ConcurrentBinningConditions& c) {
  const bool blocked = c.transform_feedback | c.primitives_generated_query | c.vertex_statistics_query | !c.hardware_binning |
                       !c.lrz_fast_clear | c.lrz_fast_clear_partial | c.disabled_by_configuration;
  return !blocked;
}

void BinStream::select(uint32_t pipes, bool sync, bool concurrent_bin_disable) {
  if (!check(pipes >= adreno_cs::kThreadBr && pipes <= adreno_cs::kThreadBoth)) [[unlikely]] return;
  uint32_t value = pipes;
  if (sync) value |= adreno_cs::kThreadSync;
  if (concurrent_bin_disable) value |= adreno_cs::kThreadConcurrentBinDisable;
  out_.thread_control(value);
  if (out_.ok()) pipes_ = pipes;
}

void BinStream::modify_timestamp(TimestampOp op, uint32_t add) {
  if (!check(add <= 0xff && static_cast<uint32_t>(op) <= static_cast<uint32_t>(TimestampOp::AddLocal))) [[unlikely]] return;
  out_.packet(op::kCpModifyTimestamp, {add | (static_cast<uint32_t>(op) << 28)});
}

void BinStream::count_op(PipeCountOp op, uint32_t br_offset) {
  const uint32_t code = static_cast<uint32_t>(op);
  if (!check(code >= 1 && code <= 4)) [[unlikely]] return;
  if (op == PipeCountOp::SetBrOffset) {
    if (!check(br_offset <= 0xffff)) [[unlikely]] return;
    out_.packet(op::kCpBvBrCountOps, {code, br_offset});
    return;
  }
  if (!check(br_offset == 0)) [[unlikely]] return;
  if (op == PipeCountOp::BvWaitForBr && !check(pipes_ == adreno_cs::kThreadBv)) [[unlikely]] return;
  if (op == PipeCountOp::BrWaitForBv && !check(pipes_ == adreno_cs::kThreadBr)) [[unlikely]] return;
  out_.packet(op::kCpBvBrCountOps, {code});
}

void BinStream::event_to_on_chip(uint8_t event, EventSource source, uint32_t slot, ArrayView<const uint32_t> payload) {
  const uint32_t src = static_cast<uint32_t>(source);
  if (!check(slot < kOnChipSlots && src <= static_cast<uint32_t>(EventSource::Registers) && payload.size() <= 2)) [[unlikely]] return;
  // A user value needs its payload dwords (one for 32 bits, two for 64); the other sources carry none.
  const uint64_t wanted = source == EventSource::User32 ? 1 : source == EventSource::User64 ? 2 : 0;
  if (!check(payload.size() == wanted)) [[unlikely]] return;
  // The EV_DST_ONCHIP layout: ONCHIP_ADDR_0 in dword 1, dword 2 unused, PAYLOAD_0 and PAYLOAD_1 in dwords 3 and 4.
  uint32_t words[5] = {uint32_t{event} | adreno_cs::kEvent7WriteEnabled | adreno_cs::kEvent7DestinationOnChip |
                           (src << adreno_cs::kEvent7SourceShift),
                       slot, 0, 0, 0};
  for (uint64_t i = 0; i < payload.size(); ++i) words[3 + i] = payload[i];
  out_.packet(op::kCpEventWrite7, ArrayView<const uint32_t>(words, 3 + payload.size()));
}

void BinStream::memory_to_on_chip(uint64_t address, uint32_t slot, uint32_t dwords) {
  if (!check(slot < kOnChipSlots && dwords >= 1 && dwords <= kOnChipSlots - slot && (address & 3) == 0)) [[unlikely]] return;
  out_.packet(op::kCpMemToOcMem, {dwords, slot, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32)});
}

void BinStream::wait_on_chip(uint32_t slot, adreno_cs::Compare compare, uint32_t reference, uint32_t mask, uint32_t delay) {
  if (!check(slot < kOnChipSlots && static_cast<uint32_t>(compare) <= 6)) [[unlikely]] return;
  out_.packet(op::kCpWaitRegMem, {static_cast<uint32_t>(compare) | kPollOnChip, slot, 0, reference, mask, delay});
}

void BinStream::timestamp_wait(uint32_t destination, uint32_t address_low, uint32_t address_high, TimestampWait wait, uint32_t src0,
                               uint32_t src1) {
  if (!check(pipes_ != adreno_cs::kThreadBv && pipes_ != adreno_cs::kThreadBoth)) [[unlikely]] return;
  if (!check(static_cast<uint32_t>(wait) <= static_cast<uint32_t>(TimestampWait::GeTimestampSum))) [[unlikely]] return;
  out_.packet(op::kCpWaitTimestamp, {static_cast<uint32_t>(wait) | destination, address_low, address_high, src0, src1});
}

void BinStream::wait_timestamp_on_chip(uint32_t slot, TimestampWait wait, uint32_t src0, uint32_t src1) {
  if (!check(slot < kOnChipSlots)) [[unlikely]] return;
  timestamp_wait(kWaitOnChip, slot, 0, wait, src0, src1);
}

void BinStream::wait_timestamp_memory(uint64_t address, TimestampWait wait, uint32_t src0, uint32_t src1) {
  if (!check((address & 3) == 0)) [[unlikely]] return;
  timestamp_wait(0, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), wait, src0, src1);
}

void BinStream::test_register(uint32_t reg, uint32_t bit_index, uint32_t pred_bit) {
  if (!check(reg <= kRegisterMask && bit_index < 32 && pred_bit < 32)) [[unlikely]] return;
  out_.packet(op::kCpRegTest, {reg | (bit_index << kTestBitShift) | (pred_bit << kTestPredBitShift)});
}

void BinStream::test_on_chip(uint32_t slot, uint32_t bit_index, uint32_t pred_bit) {
  if (!check(slot < kOnChipSlots && bit_index < 32 && pred_bit < 32)) [[unlikely]] return;
  out_.packet(op::kCpRegTest, {slot | kTestSourceOnChip | (bit_index << kTestBitShift) | (pred_bit << kTestPredBitShift)});
}

void BinStream::update_predicates(uint32_t mask, uint32_t value) {
  if (!check((value & ~mask) == 0)) [[unlikely]] return;
  out_.packet(op::kCpRegTest, {kTestPredUpdate | kTestSkipWaitForMe, mask, value});
}

void BinStream::conditional(uint32_t dword0, ArrayView<const uint32_t> middle, ArrayView<const uint32_t> body) {
  if (!check(body.size() <= kCondMaxDwords)) [[unlikely]] return;
  // The packet is the mode's dwords then DWORDS; the body follows the packet as ordinary stream content.
  uint32_t words[3] = {dword0, 0, 0};
  uint64_t n = 1;
  for (uint32_t word : middle) words[n++] = word;
  words[n++] = static_cast<uint32_t>(body.size());
  const uint64_t mark = stream_.count();
  out_.packet(op::kCpCondRegExec, ArrayView<const uint32_t>(words, n));
  if (!out_.ok()) [[unlikely]] return;
  if (body.empty()) return;
  if (!stream_.append(body)) [[unlikely]] {
    (void)stream_.resize(mark);
    out_.reject(WriterError::OutOfMemory);
  }
}

void BinStream::if_pipes(uint32_t pipes, ArrayView<const uint32_t> body) {
  if (!check(pipes >= adreno_cs::kThreadBr && pipes <= adreno_cs::kThreadBoth)) [[unlikely]] return;
  uint32_t dword0 = kCondThreadMode << kCondModeShift;
  if (pipes & adreno_cs::kThreadBr) dword0 |= kCondBr;
  if (pipes & adreno_cs::kThreadBv) dword0 |= kCondBv;
  conditional(dword0, ArrayView<const uint32_t>(), body);
}

void BinStream::if_render_mode(bool binning, bool gmem, bool sysmem, ArrayView<const uint32_t> body) {
  if (!check(binning || gmem || sysmem)) [[unlikely]] return;
  uint32_t dword0 = kCondRenderMode << kCondModeShift;
  if (binning) dword0 |= kCondBinning;
  if (gmem) dword0 |= kCondGmem;
  if (sysmem) dword0 |= kCondSysmem;
  conditional(dword0, ArrayView<const uint32_t>(), body);
}

void BinStream::if_predicate(uint32_t pred_bit, ArrayView<const uint32_t> body) {
  if (!check(pred_bit < 32)) [[unlikely]] return;
  conditional((kCondPredTest << kCondModeShift) | (pred_bit << 18), ArrayView<const uint32_t>(), body);
}

void BinStream::if_on_chip_compare(uint32_t slot0, uint32_t slot1, ArrayView<const uint32_t> body) {
  if (!check(slot0 < kOnChipSlots && slot1 < kOnChipSlots)) [[unlikely]] return;
  const uint32_t reg1 = slot1 | kCondOnChip;
  conditional((kCondRegCompare << kCondModeShift) | kCondOnChip | slot0, ArrayView<const uint32_t>(&reg1, 1), body);
}

void BinStream::if_register_compare(uint32_t reg0, uint32_t reg1, ArrayView<const uint32_t> body) {
  if (!check(reg0 <= kRegisterMask && reg1 <= kRegisterMask)) [[unlikely]] return;
  conditional((kCondRegCompare << kCondModeShift) | reg0, ArrayView<const uint32_t>(&reg1, 1), body);
}

void BinStream::if_register_immediate(uint32_t reg, uint32_t immediate, ArrayView<const uint32_t> body) {
  if (!check(reg <= kRegisterMask)) [[unlikely]] return;
  conditional((kCondRegCompareImm << kCondModeShift) | reg, ArrayView<const uint32_t>(&immediate, 1), body);
}

void BinStream::begin_render_pass(bool concurrent) {
  select(adreno_cs::kThreadBoth);
  modify_timestamp(TimestampOp::AddLocal, 1);
  const uint32_t mask = 1u << kPredicateCbEnabled;
  update_predicates(mask, concurrent ? mask : 0);
  select(adreno_cs::kThreadBv);
  wait_on_chip(static_cast<uint32_t>(OnChipSlot::ResourceListOverflow), adreno_cs::Compare::Equal, 0);
}

void BinStream::bv_binning_pass(ArrayView<const uint32_t> binning, uint8_t timestamp_event) {
  if (!check(pipes_ == adreno_cs::kThreadBv)) [[unlikely]] return;
  count_op(PipeCountOp::BvWaitForBr);
  if (!out_.ok()) [[unlikely]] return;
  if (!binning.empty() && !stream_.append(binning)) [[unlikely]] {
    out_.reject(WriterError::OutOfMemory);
    return;
  }
  event_to_on_chip(timestamp_event, EventSource::TimestampSum, static_cast<uint32_t>(OnChipSlot::BvCbTimestamp), ArrayView<const uint32_t>());
}

void BinStream::br_wait_for_binning() {
  select(adreno_cs::kThreadBr);
  count_op(PipeCountOp::BrWaitForBv);
}

void BinStream::disable_concurrent_binning() { select(adreno_cs::kThreadBr, false, true); }

}  // namespace hardware::adreno_a7xx
