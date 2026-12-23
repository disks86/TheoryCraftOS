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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuRayTracing.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;

constexpr uint32_t kSimd16Bit = 1u << 8, kTypeShift = 14;
constexpr uint32_t kGlobalsAlignment = 64;
constexpr uint64_t kBtdClass64 = 1u << 4, kOpcodeMask64 = 0xFu, kClassMask64 = 0x30u;

bool channels_ok(uint8_t channels) { return channels == 8 || channels == 16; }
bool is_null(const Operand& o) { return o.file == RegFile::Arf && o.nr == arf::kNull; }

// Registers holding `bytes_per_channel` bytes for each of `channels` channels.
uint8_t registers_for(Generation g, uint8_t channels, uint32_t bytes_per_channel) {
  const uint32_t bytes = uint32_t(channels) * bytes_per_channel;
  return static_cast<uint8_t>((bytes + grf_bytes(g) - 1u) / grf_bytes(g));
}

Optional<Descriptor> rt_descriptor(Generation g, uint8_t channels, uint32_t type, uint8_t mlen) {
  if (!has_ray_tracing_messages(g) || !channels_ok(channels)) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = mlen;
  d.function_control = (type << kTypeShift) | (channels == 16 ? kSimd16Bit : 0u);
  return d;
}

// Zero `header`, then DW0 and DW1 from the address (or DW0 = 1 alone).
[[nodiscard]] bool push_globals(InstructionSequence& s, const DeviceTraits& device, const Operand& header, const Operand& low,
                                const Operand& high, bool release) {
  if (!s.push(zero_register(device, header))) [[unlikely]]
    return false;
  if (release) return s.push(set_header_dword(device, header, 0, 1));
  return s.push(set_header_dword_from(device, header, 0, low)) && s.push(set_header_dword_from(device, header, 1, high));
}

Optional<Instruction> rt_send(const DeviceTraits& device, uint8_t sfid, const Descriptor& desc, const Operand& src0, const Operand& src1,
                              uint8_t ex_mlen, uint8_t channels) {
  SendRequest req;
  req.sfid = sfid;
  req.desc = desc;
  req.payload.src0 = src0;
  req.payload.src1 = src1;
  req.payload.ex_mlen = ex_mlen;
  req.exec_size = channels;
  return build_send(device, req);
}

}  // namespace

// --- Bindless thread dispatch ----------------------------------------------------------------------------------------------------------

Optional<Descriptor> btd_spawn_descriptor(Generation g, uint8_t channels) { return rt_descriptor(g, channels, e::kRtBtdMessageSpawn, 2); }

Optional<uint8_t> btd_spawn_ex_mlen(Generation g, uint8_t channels) {
  if (!has_ray_tracing_messages(g) || !channels_ok(channels)) [[unlikely]]
    return {};
  return registers_for(g, channels, 8);
}

Optional<InstructionSequence> btd_header_code(const DeviceTraits& device, const Operand& header, const Operand& globals_low,
                                              const Operand& globals_high, bool stack_id_release) {
  const Generation g = device.generation;
  if (!has_ray_tracing_messages(g) || header.file != RegFile::Grf || header.nr + 1u >= register_limit(g, device.registers_per_thread)) [[unlikely]]
    return {};
  if (stack_id_release && (!is_null(globals_low) || !is_null(globals_high))) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!push_globals(s, device, header, globals_low, globals_high, stack_id_release)) [[unlikely]]
    return {};
  // Register 1: the stack IDs, copied whole from r1.
  Instruction copy;
  copy.op = Mnemonic::Mov;
  copy.exec_size = register_channels(g);
  copy.no_mask = true;
  copy.dst = grf_dst(static_cast<uint16_t>(header.nr + 1u), 0, Type::UD);
  copy.src[0] = grf(1, 0, Type::UD, Region{8, 8, 1});
  if (!s.push(if_encodable(device, copy))) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_btd_spawn(const DeviceTraits& device, const Operand& header, const Operand& records, uint8_t channels) {
  const Generation g = device.generation;
  const Optional<Descriptor> desc = btd_spawn_descriptor(g, channels);
  const Optional<uint8_t> ex = btd_spawn_ex_mlen(g, channels);
  if (!desc.has_value() || !ex.has_value() || records.file != RegFile::Grf) [[unlikely]]
    return {};
  return rt_send(device, static_cast<uint8_t>(e::kSfidBindlessThreadDispatch), desc.value(), header, records, ex.value(), channels);
}

// --- Trace ray -------------------------------------------------------------------------------------------------------------------------

Optional<Descriptor> trace_ray_descriptor(Generation g, uint8_t channels) { return rt_descriptor(g, channels, 0, 1); }

Optional<uint8_t> trace_ray_ex_mlen(Generation g, uint8_t channels) {
  if (!has_ray_tracing_messages(g) || !channels_ok(channels)) [[unlikely]]
    return {};
  return registers_for(g, channels, 4);
}

Optional<uint32_t> trace_ray_upper_half_globals_offset(uint32_t globals_size) {
  if (globals_size > 0xFFFFFFFFu - (kGlobalsAlignment - 1u)) [[unlikely]]
    return {};
  return (globals_size + kGlobalsAlignment - 1u) & ~(kGlobalsAlignment - 1u);
}

Optional<InstructionSequence> trace_ray_header_code(const DeviceTraits& device, const Operand& header, const Operand& globals_low,
                                                    const Operand& globals_high, bool synchronous) {
  if (!has_ray_tracing_messages(device.generation) || header.file != RegFile::Grf) [[unlikely]]
    return {};
  InstructionSequence s;
  if (!push_globals(s, device, header, globals_low, globals_high, false)) [[unlikely]]
    return {};
  if (synchronous && !s.push(set_header_dword(device, header, 4, 1))) [[unlikely]]
    return {};
  return s;
}

Optional<uint32_t> trace_ray_payload_dword(Generation g, uint32_t bvh_level, uint32_t control, uint32_t stack_id, bool synchronous) {
  const uint32_t stack_limit = g >= Generation::Xe2 ? 0xFFFu : 0x7FFu;
  if (!has_ray_tracing_messages(g) || bvh_level > 0xFFu || control > e::kRtTraceRayContinue || stack_id > stack_limit ||
      (synchronous && stack_id != 0)) [[unlikely]]
    return {};
  return bvh_level | (control << 8) | (stack_id << 16);
}

Optional<InstructionSequence> trace_ray_payload_code(const DeviceTraits& device, const Operand& dst, const Operand& stack_ids, uint8_t channels,
                                                     uint32_t bvh_level, uint32_t control, bool synchronous) {
  const Generation g = device.generation;
  const Optional<uint32_t> fixed = trace_ray_payload_dword(g, bvh_level, control, 0, synchronous);
  if (!fixed.has_value() || !channels_ok(channels) || dst.file != RegFile::Grf || dst.subnr != 0) [[unlikely]]
    return {};
  const uint32_t stack_mask = g >= Generation::Xe2 ? 0xFFFu : 0x7FFu;
  auto op = [&](Mnemonic m, const Operand& src0, const Operand& src1) {
    Instruction inst;
    inst.op = m;
    inst.exec_size = channels;
    inst.dst = grf_dst(dst.nr, 0, Type::UD);
    inst.src[0] = src0;
    inst.src[1] = src1;
    return if_encodable(device, inst);
  };
  const Region dword_region{8, 8, 1};
  const Operand self = grf(dst.nr, 0, Type::UD, dword_region);
  InstructionSequence s;
  if (synchronous) {
    if (!s.push(op(Mnemonic::Mov, immediate(Type::UD, fixed.value()), null_operand()))) [[unlikely]]
      return {};
    return s;
  }
  if (stack_ids.file != RegFile::Grf || stack_ids.indirect || stack_ids.subnr != 0) [[unlikely]]
    return {};
  const Operand ids = grf(stack_ids.nr, 0, Type::UW, Region{channels, channels, 1});
  if (!s.push(op(Mnemonic::And, ids, immediate(Type::UW, stack_mask))) || !s.push(op(Mnemonic::Shl, self, immediate(Type::UD, 16))) ||
      !s.push(op(Mnemonic::Or, self, immediate(Type::UD, fixed.value())))) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_trace_ray(const DeviceTraits& device, const Operand& header, const Operand& payload, uint8_t channels) {
  const Generation g = device.generation;
  const Optional<Descriptor> desc = trace_ray_descriptor(g, channels);
  const Optional<uint8_t> ex = trace_ray_ex_mlen(g, channels);
  if (!desc.has_value() || !ex.has_value() || payload.file != RegFile::Grf) [[unlikely]]
    return {};
  return rt_send(device, static_cast<uint8_t>(e::kSfidRayTraceAccelerator), desc.value(), header, payload, ex.value(), channels);
}

// --- Xe3P ----------------------------------------------------------------------------------------------------------------------------

Optional<uint64_t> btd_descriptor64(Generation g, bool stack_id_release) {
  if (!has_sendg(g)) [[unlikely]]
    return {};
  return (stack_id_release ? uint64_t(e::kGfx35BtdMsgStackIdRelease) : uint64_t(e::kGfx35BtdMsgNormalBtdSpawn)) | kBtdClass64;
}

Optional<uint64_t> trace_ray_descriptor64(Generation g, bool synchronous) {
  if (!has_sendg(g)) [[unlikely]]
    return {};
  return synchronous ? uint64_t(e::kGfx35OpTraceRaySync) : uint64_t(e::kGfx35OpTraceRayAsync);
}

Optional<bool> parse_btd_descriptor64(uint64_t desc) {
  const uint64_t op = desc & kOpcodeMask64;
  if ((desc & ~(kOpcodeMask64 | kClassMask64)) != 0 || (desc & kClassMask64) != kBtdClass64 || op > e::kGfx35BtdMsgStackIdRelease) [[unlikely]]
    return {};
  return op == e::kGfx35BtdMsgStackIdRelease;
}

Optional<bool> parse_trace_ray_descriptor64(uint64_t desc) {
  const uint64_t op = desc & kOpcodeMask64;
  if ((desc & ~kOpcodeMask64) != 0 || op > e::kGfx35OpTraceRaySync) [[unlikely]]
    return {};
  return op == e::kGfx35OpTraceRaySync;
}

}  // namespace hardware::intel_eu
