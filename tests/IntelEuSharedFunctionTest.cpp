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

// Host test of the pixel interpolator, the message gateway and the ray tracing messages (docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.7
// to 11.11.9; checklist items G10 to G12):
//   - pixel interpolator descriptor bits against the 11.11.7 table and the Encoding companion's pi_* positions, message data, lengths per
//     register size, every refusal, exhaustive descriptor round trips and hostile values, the run-time data code and the SEND;
//   - gateway codes per era (Gen4/5 open, close and forward with the documented descriptor values 0x03100000 to 0x03100002 and 0x02000000
//     to 0x02000002, Gen7 barrier, IGA's table), response lengths, the Xe2 active-only bit, exhaustive parser checks, barrier payloads
//     computed for sample r0 values against the formulas of 11.11.8, the waits, the Gen4/5 payloads;
//   - bindless thread dispatch and trace ray descriptors, lengths, header and payload code, SENDs, the Xe3P 64-bit descriptors.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuGateway.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInterpolator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuRayTracing.hpp"

using namespace hardware::intel_eu;
namespace e = hardware::intel_eu::enums;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

uint32_t desc_value(Generation g, const Optional<Descriptor>& d) {
  if (!d.has_value()) return 0xFFFFFFFFu;
  const Optional<uint32_t> v = make_descriptor(g, d.value());
  return v.has_value() ? v.value() : 0xFFFFFFFEu;
}

// Encodes, decodes and encodes again: the same word (SENDs also decode to the same instruction; ALU instructions decode to the
// decoder's canonical operands, for example a region for an immediate, so for them the word is what is compared).
bool round_trip(const DeviceTraits& d, const Instruction& inst) {
  Word128 w, again;
  if (encode(d, inst, w) != EncodeStatus::Ok) return false;
  Instruction back;
  if (decode(d, w, back) != DecodeStatus::Ok || encode(d, back, again) != EncodeStatus::Ok) return false;
  if (is_send(inst.op) && !(back == inst)) return false;
  return again.qw[0] == w.qw[0] && again.qw[1] == w.qw[1];
}

bool round_trip_all(const DeviceTraits& d, const InstructionSequence& s) {
  for (const Instruction& i : s.view())
    if (!round_trip(d, i)) return false;
  return true;
}

// A small interpreter of the one-channel UD ALU instructions the set-up code uses (MOV, AND, OR, SHL, SHR with a GRF scalar or an
// immediate), over registers of doublewords: it checks the values the code computes, not only its shape.
struct Machine {
  uint32_t reg[128][16] = {};
  uint32_t read(const Operand& o) const {
    if (o.file == RegFile::Immediate) return static_cast<uint32_t>(o.imm);
    return reg[o.nr][o.subnr / 4];
  }
  bool run(const InstructionSequence& s) {
    for (const Instruction& i : s.view()) {
      if (i.dst.file != RegFile::Grf) return false;
      const uint32_t channels = i.exec_size;
      for (uint32_t c = 0; c < channels; ++c) {
        const uint32_t idx = i.dst.subnr / 4 + c;
        auto src = [&](const Operand& o) {
          if (o.file == RegFile::Immediate) return static_cast<uint32_t>(o.imm);
          const uint32_t step = o.region.width == 1 && o.region.vstride == 0 ? 0 : 1;
          return reg[o.nr + (o.subnr / 4 + c * step) / 16][(o.subnr / 4 + c * step) % 16];
        };
        uint32_t v = 0;
        switch (i.op) {
          case Mnemonic::Mov: v = src(i.src[0]); break;
          case Mnemonic::And: v = src(i.src[0]) & src(i.src[1]); break;
          case Mnemonic::Or: v = src(i.src[0]) | src(i.src[1]); break;
          case Mnemonic::Shl: v = src(i.src[0]) << (src(i.src[1]) & 31); break;
          case Mnemonic::Shr: v = src(i.src[0]) >> (src(i.src[1]) & 31); break;
          default: return false;
        }
        reg[i.dst.nr + idx / 16][idx % 16] = v;
      }
    }
    return true;
  }
};

// --- Pixel interpolator ---------------------------------------------------------------------------------------------------------------

void test_pi_fields() {
  for (Generation g : kAll) {
    PixelInterpolatorMessage m;
    const bool has = g >= Generation::Gen7 && g <= Generation::Xe3;
    CHECK(pixel_interpolator_descriptor(g, m).has_value() == has);
    m.coarse = true;
    CHECK(pixel_interpolator_descriptor(g, m).has_value() == (has && g >= Generation::Gen11));
  }
  const Generation g = Generation::Gen9;
  // Encoding companion: pi_simd_mode 112, pi_nopersp 110, pi_message_type 109:108, pi_slot_group 107, pi_message_data 103:96 (minus 96),
  // and bit 15 for coarse (11.11.7).
  PixelInterpolatorMessage m;
  m.location = PiLocation::SharedOffset;
  m.x_offset = -8;
  m.y_offset = 7;
  m.linear = true;
  m.channels = 16;
  m.high_slot_group = true;
  const Descriptor d = pixel_interpolator_descriptor(g, m).value();
  CHECK(d.function_control == (0x78u | 1u << 11 | 0u << 12 | 1u << 14 | 1u << 16));
  CHECK(d.mlen == 1 && d.rlen == 4 && !d.header_present);
  CHECK(desc_value(g, pixel_interpolator_descriptor(g, m)) == (0x78u | 1u << 11 | 1u << 14 | 1u << 16 | 4u << 20 | 1u << 25));
  m.location = PiLocation::SamplePosition;
  m.x_offset = m.y_offset = 0;
  m.sample_index = 13;
  m.channels = 8;
  CHECK(pixel_interpolator_descriptor(g, m).value().function_control == (0xD0u | 1u << 11 | 1u << 12 | 1u << 14));
  CHECK(pixel_interpolator_descriptor(g, m).value().rlen == 2);
  m.sample_index = 16;
  CHECK(!pixel_interpolator_descriptor(g, m).has_value());
  m.sample_index = 1;
  m.x_offset = 1;   // offsets are not sample-position data
  CHECK(!pixel_interpolator_descriptor(g, m).has_value());
  // Per-slot offsets: two vectors of payload.
  PixelInterpolatorMessage p;
  p.location = PiLocation::PerSlotOffset;
  p.channels = 16;
  CHECK(pixel_interpolator_descriptor(g, p).value().mlen == 4 && pixel_interpolator_descriptor(g, p).value().rlen == 4);
  CHECK(pixel_interpolator_descriptor(Generation::Xe2, p).value().mlen == 2 && pixel_interpolator_descriptor(Generation::Xe2, p).value().rlen == 2);
  p.channels = 8;
  CHECK(pixel_interpolator_descriptor(g, p).value().mlen == 2 && pixel_interpolator_descriptor(g, p).value().function_control == (3u << 12));
  p.channels = 32;
  CHECK(!pixel_interpolator_descriptor(g, p).has_value());
  // Message data helpers.
  CHECK(pi_shared_offset_data(-1, -1).value() == 0xFF && pi_shared_offset_data(3, -2).value() == 0xE3 && !pi_shared_offset_data(8, 0).has_value() &&
        !pi_shared_offset_data(0, -9).has_value());
  CHECK(pi_sample_data(15).value() == 0xF0 && !pi_sample_data(16).has_value());
  // Dynamic data: only for the two types that carry data, and nothing in the immediate.
  PixelInterpolatorMessage dyn;
  dyn.location = PiLocation::SharedOffset;
  dyn.dynamic_data = true;
  CHECK((pixel_interpolator_descriptor(g, dyn).value().function_control & 0xFFu) == 0);
  dyn.x_offset = 1;
  CHECK(!pixel_interpolator_descriptor(g, dyn).has_value());
  dyn.x_offset = 0;
  dyn.location = PiLocation::Centroid;
  CHECK(!pixel_interpolator_descriptor(g, dyn).has_value());
}

void test_pi_round_trip() {
  for (Generation g : {Generation::Gen7, Generation::Gen9, Generation::Gen11, Generation::Gen12_5, Generation::Xe2, Generation::Xe3}) {
    // Every value of the 17 defined bits, with each of the lengths the type implies.
    uint32_t accepted = 0;
    for (uint32_t fc = 0; fc < (1u << 17); ++fc) {
      Descriptor d;
      d.function_control = fc;
      const bool simd16 = (fc >> 16) & 1;
      const uint8_t vec = static_cast<uint8_t>(grf_bytes(g) == 64 ? 1 : (simd16 ? 2 : 1));
      d.mlen = ((fc >> 12) & 3) == 3 ? static_cast<uint8_t>(2 * vec) : 1;
      d.rlen = static_cast<uint8_t>(2 * vec);
      const uint32_t v = make_descriptor(g, d).value();
      const Optional<PixelInterpolatorMessage> m = parse_pixel_interpolator_descriptor(g, v);
      const bool reserved = (fc & 0x0700u) != 0 || (((fc >> 15) & 1) && g < Generation::Gen11) ||
                            (((fc >> 12) & 3) == 1 && (fc & 0xF)) || (((fc >> 12) & 3) >= 2 && (fc & 0xFF));
      CHECK(m.has_value() == !reserved);
      if (!m.has_value()) continue;
      ++accepted;
      CHECK(desc_value(g, pixel_interpolator_descriptor(g, m.value())) == v);
      // A wrong length is refused.
      Descriptor bad = d;
      bad.rlen = static_cast<uint8_t>(bad.rlen + 1);
      CHECK(!parse_pixel_interpolator_descriptor(g, make_descriptor(g, bad).value()).has_value());
    }
    CHECK(accepted > 1000);
    Descriptor hdr;
    hdr.mlen = 1;
    hdr.rlen = 2;
    hdr.header_present = true;
    CHECK(!parse_pixel_interpolator_descriptor(g, make_descriptor(g, hdr).value()).has_value());
  }
  CHECK(!parse_pixel_interpolator_descriptor(Generation::Xe3P, 0).has_value());
}

void test_pi_code_and_send() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const bool has = g >= Generation::Gen7 && g <= Generation::Xe3;
    PixelInterpolatorMessage m;
    m.location = PiLocation::SamplePosition;
    m.dynamic_data = true;
    m.channels = g >= Generation::Xe2 ? 16 : 8;
    const uint32_t static_desc = has ? desc_value(g, pixel_interpolator_descriptor(g, m)) : 0;
    const Optional<InstructionSequence> s = pixel_interpolator_dynamic_code(d, static_desc, grf(30, 0, Type::UD), grf(31, 0, Type::UD));
    CHECK(s.has_value() == has);
    if (!s.has_value()) continue;
    CHECK(s.value().count == 2 && s.value().items[0].op == Mnemonic::And && s.value().items[0].src[1].imm == 0xFF &&
          s.value().items[1].dst.file == RegFile::Arf && s.value().items[1].dst.nr == arf::kAddress && s.value().items[1].src[1].imm == static_desc);
    CHECK(round_trip_all(d, s.value()));
    CHECK(!pixel_interpolator_dynamic_code(d, static_desc | 1u, grf(30, 0, Type::UD), grf(31, 0, Type::UD)).has_value());
    CHECK(!pixel_interpolator_dynamic_code(d, static_desc, immediate(Type::UD, 1), grf(31, 0, Type::UD)).has_value());
    PixelInterpolatorSend send;
    send.message = m;
    send.payload = grf(10, 0, Type::UD);
    send.response = grf_dst(20, 0, Type::UD);
    send.register_descriptor = true;
    const Optional<Instruction> inst = build_pixel_interpolator_send(d, send);
    CHECK(inst.has_value() && inst.value().send.desc_is_reg && inst.value().send.sfid == 11 && inst.value().exec_size == m.channels);
    if (inst.has_value()) CHECK(round_trip(d, inst.value()));
    send.register_descriptor = false;
    CHECK(!build_pixel_interpolator_send(d, send).has_value());
    send.message.dynamic_data = false;
    send.message.sample_index = 3;
    const Optional<Instruction> imm = build_pixel_interpolator_send(d, send);
    CHECK(imm.has_value() && !imm.value().send.desc_is_reg);
    if (imm.has_value()) {
      CHECK(round_trip(d, imm.value()));
      const Optional<MessageLengths> l = message_lengths(g, imm.value());
      CHECK(l.has_value() && l.value().mlen == 1 && l.value().rlen == (g >= Generation::Xe2 ? 2u : 2u));
      const Optional<PixelInterpolatorMessage> back = parse_pixel_interpolator_descriptor(g, imm.value().send.desc);
      CHECK(back.has_value() && back.value() == send.message);
    }
  }
}

// --- Gateway ---------------------------------------------------------------------------------------------------------------------------

void test_gateway_codes() {
  using F = GatewayFunction;
  // The documented full descriptors (with the SFID in bits 27:24 before Gen5).
  for (Generation g : {Generation::Gen4, Generation::G45}) {
    const F fs[] = {F::OpenGateway, F::CloseGateway, F::ForwardMessage};
    for (uint32_t i = 0; i < 3; ++i) {
      GatewayMessage m;
      m.function = fs[i];
      CHECK((desc_value(g, gateway_descriptor(g, m)) | 3u << 24) == 0x03100000u + i);
    }
  }
  {
    const F fs[] = {F::OpenGateway, F::CloseGateway, F::ForwardMessage};
    for (uint32_t i = 0; i < 3; ++i) {
      GatewayMessage m;
      m.function = fs[i];
      CHECK(desc_value(Generation::Gen5, gateway_descriptor(Generation::Gen5, m)) == 0x02000000u + i);
    }
  }
  GatewayMessage fwd;
  fwd.function = F::ForwardMessage;
  fwd.notify = true;
  CHECK(desc_value(Generation::Gen5, gateway_descriptor(Generation::Gen5, fwd)) == (0x02000002u | 1u << 15));
  fwd.function = F::CloseGateway;
  CHECK(!gateway_descriptor(Generation::Gen5, fwd).has_value());   // notify belongs to the forward message
  // Availability per era.
  for (Generation g : kAll) {
    for (uint32_t i = 0; i < kGatewayFunctionCount; ++i) {
      GatewayMessage m;
      m.function = static_cast<F>(i);
      bool expect;
      switch (m.function) {
        case F::OpenGateway: case F::CloseGateway: case F::ForwardMessage: expect = g <= Generation::Gen5; break;
        case F::Barrier: expect = g >= Generation::Gen7; break;
        case F::SignalEvent: case F::MonitorEvent: case F::MonitorNoEvent: case F::WaitForEvent: expect = g >= Generation::Gen7_5; break;
        case F::EndOfThread: expect = g >= Generation::Gen12_5; break;
        default: expect = g >= Generation::Xe2; break;
      }
      const Optional<Descriptor> d = gateway_descriptor(g, m);
      CHECK(d.has_value() == expect);
      if (!d.has_value()) continue;
      CHECK(d.value().mlen == 1 && !d.value().header_present);
      CHECK(d.value().rlen == ((m.function == F::SaveBarrierState || m.function == F::SystemRoutineBarrier) ? 1 : 0));
      const Optional<GatewayMessage> back = parse_gateway_descriptor(g, make_descriptor(g, d.value()).value());
      CHECK(back.has_value() && back.value() == m);
    }
  }
  // IGA's codes.
  const Generation x = Generation::Xe2;
  const F order[] = {F::EndOfThread, F::SignalEvent, F::MonitorEvent, F::MonitorNoEvent, F::Barrier, F::WaitForEvent, F::SaveBarrierState,
                     F::RestoreBarrierState, F::EndOfRestore, F::RestoreBtdStack, F::SystemRoutineBarrier};
  const uint8_t codes[] = {0, 1, 2, 3, 4, 6, 8, 9, 10, 11, 12};
  for (uint32_t i = 0; i < 11; ++i) CHECK(gateway_function_code(x, order[i]).value() == codes[i]);
  // The Xe2 active-only barrier, descriptor bit 11.
  GatewayMessage b;
  b.active_threads_only = true;
  CHECK(gateway_descriptor(x, b).value().function_control == (4u | 1u << 11));
  CHECK(!gateway_descriptor(Generation::Gen12_5, b).has_value());
  // Exhaustive: whatever the parser accepts re-encodes to the same descriptor.
  for (Generation g : kAll) {
    uint32_t accepted = 0;
    for (uint32_t fc = 0; fc < (1u << 16); ++fc) {
      for (uint8_t rlen = 0; rlen < 2; ++rlen) {
        Descriptor d;
        d.mlen = 1;
        d.rlen = rlen;
        d.function_control = fc;
        const Optional<uint32_t> v = make_descriptor(g, d);
        if (!v.has_value()) continue;
        const Optional<GatewayMessage> m = parse_gateway_descriptor(g, v.value());
        if (!m.has_value()) continue;
        ++accepted;
        CHECK(desc_value(g, gateway_descriptor(g, m.value())) == v.value());
      }
    }
    const uint32_t expected = g <= Generation::Gen5 ? 4u : (g == Generation::Gen6 ? 0u : (g == Generation::Gen7 ? 1u :
                              (g < Generation::Gen12_5 ? 5u : (g < Generation::Xe2 ? 6u : 12u))));
    CHECK(accepted == expected);
  }
}

void test_barriers() {
  const Operand header = grf(40, 0, Type::UD);
  const Operand temp = grf(41, 0, Type::UD);
  const uint32_t r0_2 = 0xA5B3D7F1u;   // a busy r0.2 so that every mask shows
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    for (BarrierStage stage : {BarrierStage::Compute, BarrierStage::TessellationControl}) {
      const bool tcs = stage == BarrierStage::TessellationControl;
      const uint32_t count = tcs && g < Generation::Gen12_5 ? 5u : 0u;
      const Optional<InstructionSequence> s = barrier_payload_code(d, header, stage, count, temp);
      const bool expect = g >= Generation::Gen7 && (tcs || g >= Generation::Gen9);
      CHECK(s.has_value() == expect);
      if (!s.has_value()) continue;
      CHECK(round_trip_all(d, s.value()));
      Machine m;
      for (uint32_t i = 0; i < 16; ++i) {
        m.reg[0][i] = 0x11111111u * (i + 1);
        m.reg[40][i] = 0xDEADBEEFu;
      }
      m.reg[0][2] = r0_2;
      CHECK(m.run(s.value()));
      uint32_t expected;
      if (g >= Generation::Gen12_5) {
        const uint32_t id = r0_2 >> 24;
        expected = (id << 24) | (id << 16) | (g >= Generation::Xe2 ? 1u << 8 : 0u);
      } else if (!tcs) {
        expected = r0_2 & (g == Generation::Gen9 ? 0x8F000000u : 0x7F000000u);
      } else if (g >= Generation::Gen11) {
        expected = (r0_2 & 0x7F000000u) | (count << 8) | (1u << 15);
      } else if (g == Generation::Gen7) {
        expected = ((r0_2 & 0x0000F000u) << 12) | (count << 9) | (1u << 15);
      } else {
        expected = ((r0_2 & 0x0001E000u) << 11) | (count << 9) | (1u << 15);
      }
      CHECK(m.reg[40][2] == expected);
      for (uint32_t i = 0; i < grf_bytes(g) / 4u; ++i)
        if (i != 2) CHECK(m.reg[40][i] == 0);
    }
    if (g >= Generation::Gen7) {
      // Instance count limits, the temporary on Gen12.5 and later.
      const uint32_t limit = g >= Generation::Gen12_5 ? 0u : (g >= Generation::Gen11 ? 127u : 63u);
      CHECK(barrier_payload_code(d, header, BarrierStage::TessellationControl, limit, temp).has_value());
      CHECK(!barrier_payload_code(d, header, BarrierStage::TessellationControl, limit + 1, temp).has_value());
      if (g >= Generation::Gen12_5) CHECK(!barrier_payload_code(d, header, BarrierStage::Compute, 0, immediate(Type::UD, 0)).has_value());
      CHECK(!barrier_payload_code(d, grf(40, 4, Type::UD), BarrierStage::TessellationControl, 0, temp).has_value());
    }
    // The SEND and the wait.
    const Optional<Instruction> send = barrier_send(d, header);
    CHECK(send.has_value() == (g >= Generation::Gen7));
    if (send.has_value()) {
      CHECK(send.value().no_mask && send.value().send.sfid == 3 && send.value().dst.file == RegFile::Arf);
      const Optional<MessageLengths> l = message_lengths(g, send.value());
      CHECK(l.has_value() && l.value().mlen == 1 && l.value().rlen == 0);
      CHECK(round_trip(d, send.value()));
      CHECK(barrier_send(d, header, true).has_value() == (g >= Generation::Xe2));
    }
    const Optional<Instruction> w = barrier_wait(d);
    CHECK(w.has_value() == (g >= Generation::Gen7));
    if (w.has_value()) {
      if (g >= Generation::Gen12) CHECK(w.value().op == Mnemonic::Sync && w.value().sync_function == e::kSyncBar);
      else CHECK(w.value().op == Mnemonic::Wait && w.value().dst.nr == arf::kNotification && w.value().src[0].nr == arf::kNotification);
      CHECK(round_trip(d, w.value()) && w.value().exec_size == 1 && w.value().no_mask);
    }
  }
}

void test_root_child() {
  const Operand header = grf(30, 0, Type::UD);
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const bool legacy = g <= Generation::Gen5;
    const Optional<InstructionSequence> open = open_gateway_code(d, header, 0x40, 4, 0x1212);
    CHECK(open.has_value() == legacy);
    if (open.has_value()) {
      CHECK(round_trip_all(d, open.value()));
      Machine m;
      for (uint32_t i = 0; i < 8; ++i) m.reg[0][i] = 0x01020304u * (i + 1);
      m.reg[0][5] = 0xFFFFFF37u;
      m.reg[0][4] = 0xABCD9999u;
      CHECK(m.run(open.value()));
      CHECK(m.reg[30][5] == ((0x40u << 21) | (4u << 8) | 0x37u));
      CHECK(m.reg[30][4] == 0xABCD1212u);
      CHECK(m.reg[30][0] == m.reg[0][0] && m.reg[30][7] == m.reg[0][7]);
      CHECK(!open_gateway_code(d, header, 0x40, 8, 0x1212).has_value());
      CHECK(open_gateway_code(d, header, 0, 7, 0).has_value() && !open_gateway_code(d, grf(30, 4, Type::UD), 0, 7, 0).has_value());
    }
    const Optional<InstructionSequence> fwd = forward_message_code(d, header, 0x5A, 0x1212, grf(31, 0, Type::UD), 0x1ABC, 0, grf(32, 0, Type::UD));
    CHECK(fwd.has_value() == legacy);
    if (fwd.has_value()) {
      CHECK(round_trip_all(d, fwd.value()));
      Machine m;
      m.reg[31][0] = 0x00000123u;
      CHECK(m.run(fwd.value()));
      CHECK(m.reg[30][0] == 0x5A5A5A5Au && m.reg[30][4] == (0x1212u | 0x0123u << 16) && m.reg[30][5] == (0x1ABCu << 16));
      CHECK(!forward_message_code(d, header, 0, 0, grf(31, 0, Type::UD), 0x2000, 0, grf(32, 0, Type::UD)).has_value());
      CHECK(!forward_message_code(d, header, 0, 0, grf(31, 0, Type::UD), 0, 8, grf(32, 0, Type::UD)).has_value());
      CHECK(!forward_message_code(d, header, 0, 0, immediate(Type::UD, 1), 0, 0, grf(32, 0, Type::UD)).has_value());
      // The SENDs: the open with a response register, close and forward without; Gen5 children end with the forward.
      GatewaySend s;
      s.message.function = GatewayFunction::OpenGateway;
      s.payload = header;
      s.response = grf_dst(50, 0, Type::UD);
      s.base_mrf = 1;
      const Optional<Instruction> o = build_gateway_send(d, s);
      CHECK(o.has_value() && round_trip(d, o.value()));
      s.message.function = GatewayFunction::CloseGateway;
      CHECK(!build_gateway_send(d, s).has_value());
      s.response = null_operand(Type::UW);
      CHECK(build_gateway_send(d, s).has_value());
      s.message.function = GatewayFunction::ForwardMessage;
      s.message.notify = true;
      s.eot = g == Generation::Gen5;
      const Optional<Instruction> f = build_gateway_send(d, s);
      CHECK(f.has_value() && round_trip(d, f.value()) && f.value().send.eot == (g == Generation::Gen5));
    }
  }
}

// --- Ray tracing -----------------------------------------------------------------------------------------------------------------------

void test_ray_tracing() {
  for (Generation g : kAll) {
    const DeviceTraits d = default_device_traits(g);
    const bool has = g >= Generation::Gen12_5;
    CHECK(btd_spawn_descriptor(g, 8).has_value() == has && trace_ray_descriptor(g, 16).has_value() == has);
    if (!has) {
      CHECK(!btd_header_code(d, grf(10, 0, Type::UD), immediate(Type::UD, 0), immediate(Type::UD, 0), false).has_value());
      CHECK(!trace_ray_payload_dword(g, 0, 0, 0, true).has_value());
      continue;
    }
    // Spawn: bits 17:14 = 1, bit 8 SIMD16, mlen 2, rlen 0, no header.
    const Descriptor b = btd_spawn_descriptor(g, 16).value();
    CHECK(b.function_control == (1u << 14 | 1u << 8) && b.mlen == 2 && b.rlen == 0 && !b.header_present);
    CHECK(btd_spawn_descriptor(g, 8).value().function_control == (1u << 14));
    CHECK(!btd_spawn_descriptor(g, 32).has_value());
    const bool wide = grf_bytes(g) == 64;
    CHECK(btd_spawn_ex_mlen(g, 8).value() == (wide ? 1 : 2) && btd_spawn_ex_mlen(g, 16).value() == (wide ? 2 : 4));
    const Descriptor t = trace_ray_descriptor(g, 8).value();
    CHECK(t.function_control == 0 && t.mlen == 1 && t.rlen == 0 && !t.header_present);
    CHECK(trace_ray_descriptor(g, 16).value().function_control == (1u << 8));
    CHECK(trace_ray_ex_mlen(g, 8).value() == 1 && trace_ray_ex_mlen(g, 16).value() == (wide ? 1 : 2));
    // Source 0 of the spawn: globals address, stack IDs copied from r1.
    const Operand header = grf(10, 0, Type::UD);
    const Optional<InstructionSequence> bh = btd_header_code(d, header, immediate(Type::UD, 0x12345000u), immediate(Type::UD, 0x7Fu), false);
    CHECK(bh.has_value());
    if (bh.has_value()) {
      CHECK(round_trip_all(d, bh.value()));
      Machine m;
      for (uint32_t i = 0; i < 16; ++i) {
        m.reg[1][i] = 0x00010002u * (i + 1);
        m.reg[10][i] = m.reg[11][i] = 0xFFFFFFFFu;
      }
      CHECK(m.run(bh.value()));
      CHECK(m.reg[10][0] == 0x12345000u && m.reg[10][1] == 0x7Fu && m.reg[10][2] == 0 && m.reg[10][grf_bytes(g) / 4 - 1] == 0);
      for (uint32_t i = 0; i < grf_bytes(g) / 4; ++i) CHECK(m.reg[11][i] == m.reg[1][i]);
    }
    const Optional<InstructionSequence> rel = btd_header_code(d, header, null_operand(), null_operand(), true);
    CHECK(rel.has_value());
    if (rel.has_value()) {
      Machine m;
      m.reg[10][1] = 5;
      CHECK(m.run(rel.value()) && m.reg[10][0] == 1 && m.reg[10][1] == 0);
    }
    CHECK(!btd_header_code(d, header, immediate(Type::UD, 1), null_operand(), true).has_value());
    CHECK(!btd_header_code(d, grf(static_cast<uint16_t>(register_limit(g, 0) - 1), 0, Type::UD), immediate(Type::UD, 0), immediate(Type::UD, 0),
                           false).has_value());
    const Optional<Instruction> spawn = build_btd_spawn(d, header, grf(20, 0, Type::UD), 16);
    CHECK(spawn.has_value() && spawn.value().send.sfid == 7 && round_trip(d, spawn.value()));
    if (spawn.has_value()) {
      const Optional<MessageLengths> l = message_lengths(g, spawn.value());
      CHECK(l.has_value() && l.value().mlen == 2 && l.value().ex_mlen == (wide ? 2u : 4u) && l.value().rlen == 0);
    }
    // Trace ray: source 0, the upper-half globals offset, source 1.
    const Optional<InstructionSequence> th = trace_ray_header_code(d, header, grf(30, 0, Type::UD), grf(30, 4, Type::UD), true);
    CHECK(th.has_value());
    if (th.has_value()) {
      CHECK(round_trip_all(d, th.value()));
      Machine m;
      m.reg[30][0] = 0xAAAA0000u;
      m.reg[30][1] = 0x1u;
      m.reg[10][4] = 7;
      CHECK(m.run(th.value()) && m.reg[10][0] == 0xAAAA0000u && m.reg[10][1] == 1 && m.reg[10][4] == 1 && m.reg[10][3] == 0);
    }
    CHECK(trace_ray_header_code(d, header, grf(30, 0, Type::UD), grf(30, 4, Type::UD), false).value().count == 3);
    CHECK(trace_ray_upper_half_globals_offset(0).value() == 0 && trace_ray_upper_half_globals_offset(65).value() == 128 &&
          trace_ray_upper_half_globals_offset(64).value() == 64 && !trace_ray_upper_half_globals_offset(0xFFFFFFF0u).has_value());
    const uint32_t stack_bits = g >= Generation::Xe2 ? 12 : 11;
    CHECK(trace_ray_payload_dword(g, 0xFF, e::kRtTraceRayContinue, (1u << stack_bits) - 1, false).value() ==
          (0xFFu | 3u << 8 | ((1u << stack_bits) - 1) << 16));
    CHECK(!trace_ray_payload_dword(g, 0, 0, 1u << stack_bits, false).has_value());
    CHECK(!trace_ray_payload_dword(g, 0x100, 0, 0, false).has_value());
    CHECK(!trace_ray_payload_dword(g, 0, 4, 0, false).has_value());
    CHECK(!trace_ray_payload_dword(g, 0, 0, 1, true).has_value());
    CHECK(trace_ray_payload_dword(g, 1, e::kRtTraceRayInitial, 0, true).value() == 1u);
    for (uint8_t channels : {uint8_t(8), uint8_t(16)}) {
      const Optional<InstructionSequence> pc = trace_ray_payload_code(d, grf(50, 0, Type::UD), grf(1, 0, Type::UW), channels, 2, 1, false);
      CHECK(pc.has_value());
      if (!pc.has_value()) continue;
      CHECK(round_trip_all(d, pc.value()) && pc.value().count == 3 && pc.value().items[0].exec_size == channels);
      const Optional<InstructionSequence> sc = trace_ray_payload_code(d, grf(50, 0, Type::UD), null_operand(), channels, 2, 1, true);
      CHECK(sc.has_value() && sc.value().count == 1 && sc.value().items[0].src[0].imm == (2u | 1u << 8) && round_trip_all(d, sc.value()));
    }
    const Optional<Instruction> tr = build_trace_ray(d, header, grf(50, 0, Type::UD), 16);
    CHECK(tr.has_value() && tr.value().send.sfid == 8 && round_trip(d, tr.value()));
    if (tr.has_value()) {
      const Optional<MessageLengths> l = message_lengths(g, tr.value());
      CHECK(l.has_value() && l.value().mlen == 1 && l.value().ex_mlen == (wide ? 1u : 2u) && l.value().rlen == 0);
    }
    // Xe3P 64-bit descriptors.
    CHECK(btd_descriptor64(g, false).has_value() == (g == Generation::Xe3P));
    if (g == Generation::Xe3P) {
      CHECK(btd_descriptor64(g, false).value() == 0x10 && btd_descriptor64(g, true).value() == 0x11);
      CHECK(trace_ray_descriptor64(g, false).value() == 0 && trace_ray_descriptor64(g, true).value() == 1);
      for (uint64_t v = 0; v < 256; ++v) {
        const Optional<bool> pb = parse_btd_descriptor64(v);
        CHECK(pb.has_value() == (v == 0x10 || v == 0x11));
        const Optional<bool> pt = parse_trace_ray_descriptor64(v);
        CHECK(pt.has_value() == (v <= 1));
      }
      CHECK(!parse_btd_descriptor64(0x10 | (1ull << 40)).has_value());
    }
  }
}

}  // namespace

int main() {
  test_pi_fields();
  test_pi_round_trip();
  test_pi_code_and_send();
  test_gateway_codes();
  test_barriers();
  test_root_child();
  test_ray_tracing();
  if (g_failed) {
    printf("IntelEuSharedFunctionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuSharedFunctionTest: all passed\n");
  return 0;
}
