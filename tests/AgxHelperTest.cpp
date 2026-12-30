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

// The AGX helper program and scratch memory (Agx.md 10.7). The scratch plan and its header and block lists are checked against values
// worked by hand; the helper program is decoded with the G5a decoder and run on a one-thread model with the hardware's side of the
// protocol (doorbells, the helper special registers, the four stack slots of map/unmap) against scratch memory the unit wrote: allocate
// until refused, free LIFO until refused, ops 4 and 5, the per-size counters, op 15, the deliberate fault of an unknown op, a size
// argument past the buckets, several cores. Also the Spill size buckets, every refusal, truncated record reads and out of memory.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxHelper.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"

using namespace hardware::agx;
namespace gpu = hardware::gpu;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena;

constexpr uint64_t kScratchBase = 0x123400000ull;   // above 4 GiB (64-bit addresses), below 2^40, 4 MiB aligned

uint32_t rd32(const std::vector<uint8_t>& m, uint64_t at) {
  uint32_t v = 0;
  memcpy(&v, &m[at], 4);
  return v;
}
uint64_t rd64(const std::vector<uint8_t>& m, uint64_t at) {
  uint64_t v = 0;
  memcpy(&v, &m[at], 8);
  return v;
}

// ------------------------------------------------------------------------------------------------------------- the instruction model

// A request of one subgroup. A free names the words its stack slots hold (what the hardware left mapped for that subgroup); for
// anything else the requesting subgroup has nothing mapped.
struct Request {
  uint32_t op, arg;
  const uint32_t* slots = nullptr;
};

struct Machine {
  uint16_t h[256] = {};
  bool pending[256] = {};
  std::vector<uint8_t>* memory = nullptr;
  uint64_t base = 0;
  uint64_t data = 0;          // the command's helper data
  uint32_t core = 0;          // core_index
  std::vector<Request> requests;
  size_t next = 0;
  bool have_request = false;
  Request current = {0, 0};
  std::vector<uint32_t> answers;   // 48 or 49 per request
  uint32_t slots[4] = {};
  bool slot_mapped[4] = {};
  std::vector<uint32_t> map_log;   // every mapped word, in order
  std::vector<uint64_t> stray_stores;   // stores outside the scratch memory
  uint32_t fence_step = 0;
  bool fenced = false;
  bool skip_pending = false;  // a jmp_if_skipping_doorbell was seen: the next instruction must be the doorbell
  bool stopped = false;
  bool bad = false;
  const char* why = "";

  void fail(const char* reason) {
    if (!bad) why = reason;
    bad = true;
  }
  void touch(uint32_t half, uint32_t halves) {
    for (uint32_t k = 0; k < halves; ++k)
      if (half + k >= 256 || pending[half + k]) fail("a loaded register read before its wait");
  }
  uint64_t rd(const AgxOperand& o) {
    switch (o.kind) {
      case AgxValueKind::Reg:
        touch(o.value, o.size / 16);
        if (o.size == 16) return h[o.value];
        if (o.size == 32) return h[o.value] | static_cast<uint32_t>(h[o.value + 1]) << 16;
        return (h[o.value] | static_cast<uint64_t>(h[o.value + 1]) << 16) | (static_cast<uint64_t>(h[o.value + 2]) << 32) |
               (static_cast<uint64_t>(h[o.value + 3]) << 48);
      case AgxValueKind::Imm: return o.value;
      default: fail("an operand kind the model does not have"); return 0;
    }
  }
  void wr(const AgxOperand& o, uint64_t v) {
    if (o.kind != AgxValueKind::Reg || o.value + o.size / 16 > 256 || o.value < 2) {
      fail("a destination that is not a register past r0");
      return;
    }
    for (uint32_t k = 0; k < o.size / 16u; ++k) {
      h[o.value + k] = static_cast<uint16_t>(v >> (16 * k));
      pending[o.value + k] = false;
    }
  }
  uint32_t r32(uint32_t half) const { return h[half] | static_cast<uint32_t>(h[half + 1]) << 16; }
};

bool icond(uint32_t cond, uint32_t a, uint32_t b) {
  bool v;
  switch (cond & 7) {
    case 0: v = a == b; break;
    case 1: v = a < b; break;
    case 2: v = a > b; break;
    default: v = false; break;
  }
  return (cond & 8) ? !v : v;
}

bool run(Machine& m, ConstByteView code) {
  uint32_t pc = 0;
  for (uint32_t steps = 0; pc < code.size() && steps < 200000; ++steps) {
    AgxDecoded d;
    if (!agx_decode(code.subview(pc), d)) return false;
    const AgxOpcodeInfo& info = agx_opcode(d.op);
    AgxOperand ops[8];
    uint32_t n = 0;
    for (uint32_t f = 0; f < info.field_count; ++f) {
      const AgxInstructionField& field = kAgxInstructionFields[info.field_first + f];
      if (field.role != AgxFieldRole::Dest && field.role != AgxFieldRole::Src) continue;
      if (!agx_decode_operand(static_cast<AgxOperandEncoding>(field.detail), d.raw[f], ops[n])) return false;
      ++n;
    }
    auto fv = [&](AgxField which) {
      uint32_t v = 0;
      (void)agx_decoded_field(d, which, v);
      return v;
    };
    const uint32_t here = pc;
    pc += d.length;
    const uint32_t r0l = m.h[0];
    const bool active = r0l == 0;
    if (m.skip_pending && d.op != AgxOp::Doorbell) m.fail("jmp_if_skipping_doorbell not followed by its doorbell");
    // The fence: Mesa's five barriers in order.
    static const AgxOp kFence[] = {AgxOp::MemoryBarrier, AgxOp::UnknownBarrier1, AgxOp::MemoryBarrier2, AgxOp::UnknownBarrier2, AgxOp::MemoryBarrier3};
    switch (d.op) {
      case AgxOp::IfIcmp: {
        const uint32_t nest = fv(AgxField::Nest), cond = fv(AgxField::Cond);
        if (!active) m.h[0] = static_cast<uint16_t>(r0l + nest);
        else if (!icond(cond, static_cast<uint32_t>(m.rd(ops[0])), static_cast<uint32_t>(m.rd(ops[1])))) m.h[0] = static_cast<uint16_t>(nest);
        continue;
      }
      case AgxOp::PopExec: {
        const uint32_t nest = fv(AgxField::Nest);
        m.h[0] = static_cast<uint16_t>(r0l > nest ? r0l - nest : 0);
        continue;
      }
      case AgxOp::JmpNone: case AgxOp::JmpAny: {
        uint32_t offset = 0;
        (void)agx_decoded_field(d, AgxField::Offset, offset);
        if ((d.op == AgxOp::JmpAny) == active) pc = here + offset;
        continue;
      }
      case AgxOp::Stop:
        m.stopped = true;
        return !m.bad;
      case AgxOp::Trap:
        return false;
      default:
        break;
    }
    if (!active) continue;
    switch (d.op) {
      case AgxOp::Ldimm32: m.wr(ops[0], fv(AgxField::Imm)); break;
      case AgxOp::Mov: m.wr(ops[0], m.rd(ops[1])); break;
      case AgxOp::And: m.wr(ops[0], m.rd(ops[1]) & m.rd(ops[2])); break;
      case AgxOp::Or: m.wr(ops[0], m.rd(ops[1]) | m.rd(ops[2])); break;
      case AgxOp::Shl: m.wr(ops[0], static_cast<uint32_t>(m.rd(ops[1]) << (m.rd(ops[2]) & 31))); break;
      case AgxOp::Shr: m.wr(ops[0], static_cast<uint32_t>(m.rd(ops[1])) >> (m.rd(ops[2]) & 31)); break;
      case AgxOp::Iadd: case AgxOp::Isub: {
        auto ext = [&](const AgxOperand& o) {
          const uint64_t v = m.rd(o);
          return ops[0].size == 64 && o.size == 32 ? v & 0xFFFFFFFFu : v;
        };
        const uint64_t a = ext(ops[1]), b = ext(ops[2]);
        m.wr(ops[0], d.op == AgxOp::Iadd ? a + b : a - b);
        break;
      }
      case AgxOp::Imul: m.wr(ops[0], static_cast<uint64_t>(static_cast<uint32_t>(m.rd(ops[1]))) * static_cast<uint32_t>(m.rd(ops[2]))); break;
      case AgxOp::Icsel: {
        const bool c = icond(fv(AgxField::Condition), static_cast<uint32_t>(m.rd(ops[1])), static_cast<uint32_t>(m.rd(ops[2])));
        const uint64_t x = m.rd(ops[3]), y = m.rd(ops[4]);
        m.wr(ops[0], c ? x : y);
        break;
      }
      case AgxOp::Mfsr: {
        if (ops[0].size != 32) m.fail("a 16-bit special register read");
        switch (static_cast<AgxSr>(fv(AgxField::Sr))) {
          case AgxSr::HelperArgL: m.wr(ops[0], m.have_request ? m.current.arg : static_cast<uint32_t>(m.data)); break;
          case AgxSr::HelperArgH: m.wr(ops[0], m.have_request ? 0 : static_cast<uint32_t>(m.data >> 32)); break;
          case AgxSr::HelperOp: if (!m.have_request) m.fail("helper_op read before a request"); m.wr(ops[0], m.current.op); break;
          case AgxSr::CoreIndex: m.wr(ops[0], m.core); break;
          default: m.fail("a special register the helper should not read"); break;
        }
        break;
      }
      case AgxOp::JmpIfSkippingDoorbell:
        if (fv(AgxField::Offset) != 6) m.fail("a skip offset other than the doorbell's length");
        m.skip_pending = true;   // the model never skips
        break;
      case AgxOp::Doorbell: {
        if (!m.skip_pending) m.fail("a doorbell without its skip jump");
        m.skip_pending = false;
        const uint32_t n2 = fv(AgxField::Imm);
        if (n2 == kAgxHelperDoorbellNext) {
          if (m.have_request) m.fail("asked for a request without answering the last");
          if (m.next == m.requests.size()) return false;   // the script ran out: the program never ended
          m.current = m.requests[m.next++];
          m.have_request = true;
          for (uint32_t k = 0; k < 4; ++k) {
            m.slot_mapped[k] = m.current.slots != nullptr;
            m.slots[k] = m.current.slots ? m.current.slots[k] : 0;
          }
        } else if (n2 == kAgxHelperDoorbellAccept || n2 == kAgxHelperDoorbellRefuse) {
          if (!m.have_request) m.fail("an answer without a request");
          m.answers.push_back(n2);
          m.have_request = false;
        } else {
          m.fail("an unknown doorbell");
        }
        break;
      }
      case AgxOp::Map: case AgxOp::Unmap: {
        const uint32_t slot = fv(AgxField::V);
        if (slot > 3 || fv(AgxField::Target) != 0 || ops[0].size != 32) {
          m.fail("a stack slot past 3");
          break;
        }
        if (d.op == AgxOp::Map) {
          if (m.slot_mapped[slot]) m.fail("a slot mapped twice");
          m.slots[slot] = static_cast<uint32_t>(m.rd(ops[0]));
          m.map_log.push_back(m.slots[slot]);
          m.slot_mapped[slot] = true;
        } else {
          if (!m.slot_mapped[slot]) m.fail("an unmap of a free slot");
          m.wr(ops[0], m.slots[slot]);
          m.slot_mapped[slot] = false;
        }
        break;
      }
      case AgxOp::Load: case AgxOp::Store: {
        const uint32_t mask = fv(AgxField::Mask);
        if (fv(AgxField::Format) != static_cast<uint32_t>(AgxFormat::I32) || ops[1].size != 64 || ops[2].kind != AgxValueKind::Imm ||
            ops[2].value != 0 || mask == 0 || (mask & (mask + 1)) != 0 || ops[0].size != 32) {
          m.fail("a memory access the helper should not emit");
          break;
        }
        const uint64_t address = m.rd(ops[1]);
        const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
        const bool inside = address >= m.base && address - m.base + 4ull * count <= m.memory->size() && address % 4 == 0;
        if (d.op == AgxOp::Store) {
          if (!inside) {
            m.stray_stores.push_back(address);
            break;
          }
          for (uint32_t c = 0; c < count; ++c) {
            const uint32_t v = static_cast<uint32_t>(m.rd(AgxOperand::reg(ops[0].value + 2 * c, 32)));
            memcpy(&(*m.memory)[address - m.base + 4 * c], &v, 4);
          }
        } else {
          if (!inside) {
            m.fail("a load outside the scratch memory");
            break;
          }
          for (uint32_t c = 0; c < count; ++c) {
            const uint32_t half = ops[0].value + 2 * c;
            m.wr(AgxOperand::reg(half, 32), rd32(*m.memory, address - m.base + 4 * c));
            m.pending[half] = m.pending[half + 1] = true;
          }
        }
        break;
      }
      case AgxOp::Wait:
        for (bool& p : m.pending) p = false;
        break;
      case AgxOp::MemoryBarrier: case AgxOp::UnknownBarrier1: case AgxOp::MemoryBarrier2: case AgxOp::UnknownBarrier2:
      case AgxOp::MemoryBarrier3:
        if (kFence[m.fence_step] != d.op) m.fail("the fence out of order");
        if (++m.fence_step == 5) {
          m.fenced = true;
          m.fence_step = 0;
        }
        break;
      default:
        printf("  model: no %s\n", info.mnemonic);
        return false;
    }
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------------------------ tests

struct Scratch {
  AgxScratchConfig config;
  AgxScratchLayout layout;
  std::vector<uint8_t> memory;
  uint32_t masks[2] = {0x7, 0x5};
};

void make_scratch(Scratch& s, uint32_t subgroups, uint32_t dwords) {
  s.config.clusters = 2;
  s.config.cores_per_cluster = 3;
  s.config.core_masks = ArrayView<const uint32_t>(s.masks, 2);
  s.config.subgroups = subgroups;
  s.config.dwords = dwords;
  CHECK(agx_scratch_plan(s.config, s.layout) == Status::Ok);
  s.memory.assign(s.layout.total_bytes, 0xEE);
  CHECK(agx_scratch_write(s.config, s.layout, kScratchBase, ByteView(s.memory.data(), s.memory.size())) == Status::Ok);
}

void test_buckets() {
  CHECK(agx_spill_size_bucket(0) == 0);
  CHECK(agx_spill_size_bucket(1) == 1);
  CHECK(agx_spill_size_bucket(8) == 1);
  CHECK(agx_spill_size_bucket(9) == 2);
  CHECK(agx_spill_size_bucket(16) == 2);
  CHECK(agx_spill_size_bucket(17) == 3);
  CHECK(agx_spill_size_bucket(40) == 4);     // ceil(40 / 8) = 5, ceil(log2 5) = 3
  CHECK(agx_spill_size_bucket(65536) == 14);  // 8192 units = 2^13
  CHECK(agx_spill_size_bucket(65537) == 15);
  CHECK(agx_spill_size_bucket(1u << 20) == 15);
  CHECK(agx_spill_size_bucket(0xFFFFFFFFu) == 15);
}

void test_plan() {
  Scratch s;
  make_scratch(s, 3, 40);
  // 40 dwords: 4 blocks of 8 are too few, so log4 = 1 (32 dwords a block) and two blocks; 32 x 4 x 32 = 4096 bytes a block.
  CHECK(s.layout.log4 == 1 && s.layout.blocks == 2 && s.layout.block_bytes == 4096 && s.layout.dwords == 64 && s.layout.bucket == 4);
  // Cores 0, 1, 2 of cluster 0 and 0, 2 of cluster 1: ids 0, 1, 2, 4, 6.
  CHECK(s.layout.cores == 5);
  CHECK(s.layout.lists_offset == 11272);
  CHECK(s.layout.blocks_offset == 12288);   // 11272 + 5 x 3 x 16 = 11512, aligned to 4096
  CHECK(s.layout.total_bytes == 12288 + 5 * 3 * 2 * 4096);
  CHECK(s.layout.alignment == 0x4000);

  CHECK(rd32(s.memory, 0) == 3 && rd32(s.memory, 4) == 0);
  const uint32_t ids[] = {0, 1, 2, 4, 6};
  uint64_t list = 11272, block = kScratchBase + 12288;
  for (uint32_t id = 0; id < 128; ++id) {
    const uint64_t rec = 8 + 88ull * id;
    bool present = false;
    for (uint32_t k : ids) present |= k == id;
    if (!present) {
      for (uint32_t b = 0; b < 88; b += 4) CHECK(rd32(s.memory, rec + b) == 0);
      continue;
    }
    CHECK(rd64(s.memory, rec) == kScratchBase + list);
    for (uint32_t b = 8; b < 88; b += 4) CHECK(rd32(s.memory, rec + b) == 0);
    for (uint32_t sg = 0; sg < 3; ++sg) {
      const uint64_t entry = list + 16 * sg;
      CHECK(rd32(s.memory, entry) == (static_cast<uint32_t>(block >> 8) | 3u));        // (1 << (log4 + 1)) - 1
      CHECK(rd32(s.memory, entry + 4) == (static_cast<uint32_t>((block + 4096) >> 8) | 1u));
      CHECK(rd32(s.memory, entry + 8) == 0 && rd32(s.memory, entry + 12) == 0);
      CHECK(block % 4096 == 0);
      block += 2 * 4096;
    }
    list += 48;
  }
  CHECK(block == kScratchBase + s.layout.total_bytes);

  // Four blocks of the largest size; one dword more is out of range.
  AgxScratchConfig big = s.config;
  AgxScratchLayout l;
  big.dwords = 4 * 8 * 4096;
  CHECK(agx_scratch_plan(big, l) == Status::Ok && l.log4 == 6 && l.blocks == 4 && l.block_bytes == 32ull * 4 * 32768 && l.alignment == l.block_bytes);
  big.dwords += 1;
  CHECK(agx_scratch_plan(big, l) == Status::Range);
  // Exactly four blocks of a size: no larger block.
  big.dwords = 32;
  CHECK(agx_scratch_plan(big, l) == Status::Ok && l.log4 == 0 && l.blocks == 4);
  big.dwords = 33;
  CHECK(agx_scratch_plan(big, l) == Status::Ok && l.log4 == 1 && l.blocks == 2);
}

void test_refusals() {
  Scratch s;
  make_scratch(s, 2, 8);
  AgxScratchLayout l;
  AgxScratchConfig c = s.config;
  c.clusters = 0;
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  c = s.config;
  c.subgroups = 0;
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  c.subgroups = 129;
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  c = s.config;
  c.dwords = 0;
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  c = s.config;
  c.cores_per_cluster = 0;
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  c = s.config;
  c.clusters = 3;   // more clusters than masks
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  uint32_t bad_mask[2] = {0x8, 0};   // core 3 of a three-core cluster
  c = s.config;
  c.core_masks = ArrayView<const uint32_t>(bad_mask, 2);
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  uint32_t none[2] = {0, 0};
  c.core_masks = ArrayView<const uint32_t>(none, 2);
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  // Core ids past 127: 9 clusters of 16 cores.
  uint32_t many[9];
  for (uint32_t& m : many) m = 0xFFFF;
  c = s.config;
  c.clusters = 9;
  c.cores_per_cluster = 16;
  c.core_masks = ArrayView<const uint32_t>(many, 9);
  CHECK(agx_scratch_plan(c, l) == Status::Invalid);
  c.clusters = 8;
  CHECK(agx_scratch_plan(c, l) == Status::Ok && l.cores == 128);

  // Writes: too small, misaligned, above 2^40, a layout of another configuration.
  std::vector<uint8_t> mem(s.layout.total_bytes);
  CHECK(agx_scratch_write(s.config, s.layout, kScratchBase, ByteView(mem.data(), mem.size() - 1)) == Status::Invalid);
  CHECK(agx_scratch_write(s.config, s.layout, kScratchBase + 0x2000, ByteView(mem.data(), mem.size())) == Status::Invalid);
  CHECK(agx_scratch_write(s.config, s.layout, 1ull << 40, ByteView(mem.data(), mem.size())) == Status::Invalid);
  CHECK(agx_scratch_write(s.config, s.layout, (1ull << 40) - 0x4000, ByteView(mem.data(), mem.size())) == Status::Invalid);
  c = s.config;
  c.subgroups = 3;
  CHECK(agx_scratch_write(c, s.layout, kScratchBase, ByteView(mem.data(), mem.size())) == Status::Invalid);
  CHECK(agx_scratch_write(s.config, AgxScratchLayout{}, kScratchBase, ByteView(mem.data(), mem.size())) == Status::Invalid);

  // Helper fields.
  AgxHelperProgram p;
  CHECK(agx_helper_fields(0x4000, true, 0x1234000, p) && p.binary == 0x4001 && p.cfg == (1u << 16) && p.data == 0x1234000);
  CHECK(agx_helper_fields(0x4000, false, 0x1234000, p) && p.cfg == 0);
  CHECK(!agx_helper_fields(0, false, 0x1234000, p) && p.binary == 0);
  CHECK(!agx_helper_fields(0x4001, false, 0x1234000, p));
  CHECK(!agx_helper_fields(0x100000000ull, false, 0x1234000, p));
  CHECK(!agx_helper_fields(0x4000, false, 0, p));

  // Record reads: truncated views and every core id.
  AgxScratchCoreState st;
  CHECK(agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), 6, st) && st.block_list != 0);
  CHECK(!agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), 128, st));
  for (uint32_t cut = 0; cut < 8 + 88 * 7; cut += 13)
    CHECK(!agx_scratch_core_state(ConstByteView(s.memory.data(), cut), 6, st) && st.block_list == 0);
}

Machine machine_for(Scratch& s, uint32_t core) {
  Machine m;
  m.memory = &s.memory;
  m.base = kScratchBase;
  m.data = kScratchBase;
  m.core = core;
  return m;
}

bool program(ByteBuffer& code) {
  uint32_t halves = 0;
  const char* message = nullptr;
  const ShaderError e = agx_helper_program(code, &halves, &message);
  if (e != ShaderError::None) printf("  helper: %s\n", message);
  return e == ShaderError::None && halves == 56;
}

void test_stack() {
  Scratch s;
  make_scratch(s, 3, 40);
  ByteBuffer code(g_arena);
  CHECK(program(code));
  const ConstByteView view = code.view();

  // Core id 4 (cluster 1, core 0): three allocations fit, the fourth is refused; frees come back LIFO; a fifth free underflows.
  Machine m = machine_for(s, 4);
  m.requests = {{0, 4}, {0, 4}, {0, 2}, {0, 9}};
  CHECK(!run(m, view));   // the script runs out while the helper waits for the next request
  CHECK(!m.bad);
  if (m.bad) printf("  model: %s\n", m.why);
  CHECK(m.answers == std::vector<uint32_t>({48, 48, 48, 49}));
  // The accepted requests mapped lists 0, 1 and 2 of core 4 into slots 0 to 3; the refused one mapped nothing.
  AgxScratchCoreState st;
  CHECK(agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), 4, st));
  const uint64_t list = st.block_list - kScratchBase;
  CHECK(list == 11272 + 3 * 48);   // core 4 is the fourth present core
  CHECK(st.current == 3 && st.maximum == 3 && st.failures == 1);
  CHECK(st.counters[4] == 2 && st.counters[2] == 1 && st.counters[9] == 0);
  CHECK(m.map_log.size() == 12);
  for (uint32_t k = 0; k < 12 && k < m.map_log.size(); ++k) CHECK(m.map_log[k] == rd32(s.memory, list + 4 * k));
  for (uint32_t k = 0; k < 4; ++k) CHECK(!m.slot_mapped[k]);
  CHECK(m.stray_stores.empty() && !m.stopped);

  // Free them: each subgroup's slots hold words of its own (changed here so the LIFO order is visible in the lists).
  const uint32_t words[3][4] = {{0x111, 0x112, 0x113, 0x114}, {0x221, 0x222, 0, 0}, {0x331, 0, 0, 0}};
  Machine f = machine_for(s, 4);
  f.requests = {{1, 0, words[0]}, {1, 0, words[1]}, {1, 0, words[2]}};
  CHECK(!run(f, view) && !f.bad && f.answers == std::vector<uint32_t>({48, 48, 48}));
  if (f.bad) printf("  model: %s\n", f.why);
  for (uint32_t round = 0; round < 3; ++round) {
    for (uint32_t k = 0; k < 4; ++k) CHECK(rd32(s.memory, list + 32 - 16 * round + 4 * k) == words[round][k]);
  }
  for (uint32_t k = 0; k < 4; ++k) CHECK(!f.slot_mapped[k]);
  CHECK(agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), 4, st));
  CHECK(st.current == 0 && st.maximum == 3 && st.failures == 1);

  Machine e = machine_for(s, 4);
  e.requests = {{1, 0}, {4, 0}, {5, 0}, {0, 1}, {15, 0}};
  CHECK(run(e, view) && e.stopped && e.fenced && !e.bad);
  CHECK(e.answers == std::vector<uint32_t>({49, 49, 49, 48}));
  CHECK(e.stray_stores.empty());
  // The allocation after the frees maps list 0, which the last free filled.
  CHECK(e.map_log.size() == 4);
  for (uint32_t k = 0; k < 4 && k < e.map_log.size(); ++k) CHECK(e.map_log[k] == words[2][k]);
  CHECK(agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), 4, st));
  CHECK(st.current == 1 && st.counters[1] == 1 && st.failures == 1);
  // Other cores' records were not touched.
  for (uint32_t id : {0u, 1u, 2u, 6u}) {
    CHECK(agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), id, st));
    CHECK(st.current == 0 && st.maximum == 0 && st.failures == 0);
  }
}

void test_other_ops() {
  Scratch s;
  make_scratch(s, 2, 8);
  ByteBuffer code(g_arena);
  CHECK(program(code));
  for (uint32_t op : {2u, 3u, 6u, 7u, 14u, 16u, 0x104u, 0xFFFFFFFFu}) {
    Machine m = machine_for(s, 6);
    m.requests = {{op, 0}};
    CHECK(run(m, code.view()) && m.stopped && m.fenced && m.answers.empty());
    CHECK(m.stray_stores.size() == 1 && m.stray_stores[0] == ((kAgxHelperFaultBase | (op << 8)) & 0xFFFFFFFFull));
  }
  // A bucket past 15 is masked: the counter of bucket 20 & 15 = 4.
  Machine m = machine_for(s, 1);
  m.requests = {{0, 20}, {15, 0}};
  CHECK(run(m, code.view()) && m.answers == std::vector<uint32_t>({48}));
  AgxScratchCoreState st;
  CHECK(agx_scratch_core_state(ConstByteView(s.memory.data(), s.memory.size()), 1, st) && st.counters[4] == 1 && st.current == 1);
  // A single subgroup: the second allocation on the same core is refused.
  Scratch one;
  make_scratch(one, 1, 8);
  Machine o = machine_for(one, 0);
  o.requests = {{0, 1}, {0, 1}, {15, 0}};
  CHECK(run(o, code.view()) && o.answers == std::vector<uint32_t>({48, 49}));
  CHECK(agx_scratch_core_state(ConstByteView(one.memory.data(), one.memory.size()), 0, st) && st.failures == 1 && st.maximum == 1);
}

void test_out_of_memory() {
  for (uint32_t n = 0; n < 32; ++n) {
    ByteBuffer code(g_arena);
    uint32_t halves = 0;
    const char* message = nullptr;
    g_arena.fail_after(n);
    const ShaderError e = agx_helper_program(code, &halves, &message);
    g_arena.clear_failures();
    CHECK(e == ShaderError::None || e == ShaderError::OutOfMemory);
    if (e == ShaderError::OutOfMemory) CHECK(halves == 0);
  }
}

}  // namespace

int main() {
  test_buckets();
  test_plan();
  test_refusals();
  test_stack();
  test_other_ops();
  test_out_of_memory();
  if (g_failed) {
    printf("AgxHelperTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxHelperTest: all passed\n");
  return 0;
}
