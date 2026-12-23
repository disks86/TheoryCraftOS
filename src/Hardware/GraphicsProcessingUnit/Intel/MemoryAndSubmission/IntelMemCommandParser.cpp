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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParser.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_mem {

namespace {

using cmdparser::Command;
using cmdparser::CommandTable;
using cmdparser::Register;
using cmdparser::RegisterTable;

// The tables of an engine, in lookup order (the companion's "Which tables each engine uses"). The first matching row wins; where two
// tables of one engine list the same command (MI_SET_APPID on Haswell render) the rows are identical.
struct EngineTables {
  const CommandTable* commands[3];
  uint32_t command_tables;
  const RegisterTable* registers[2];
  uint32_t register_tables;
};

EngineTables tables_of(ParserEngine engine) {
  using namespace cmdparser;
  switch (engine) {
    case ParserEngine::IvyBridgeRender:
      return {{&kGen7CommonCommandTable, &kGen7RenderCommandTable, nullptr}, 2, {&kGen7RenderRegisterTable, nullptr}, 1};
    case ParserEngine::HaswellRender:
      return {{&kGen7CommonCommandTable, &kGen7RenderCommandTable, &kHaswellRenderCommandTable}, 3,
              {&kGen7RenderRegisterTable, &kHaswellRenderRegisterTable}, 2};
    case ParserEngine::Gen7Video:
      return {{&kGen7CommonCommandTable, &kGen7VideoCommandTable, nullptr}, 2, {nullptr, nullptr}, 0};
    case ParserEngine::HaswellVideoEnhance:
      return {{&kGen7CommonCommandTable, &kHaswellVideoEnhanceCommandTable, nullptr}, 2, {nullptr, nullptr}, 0};
    case ParserEngine::IvyBridgeBlitter:
      return {{&kGen7CommonCommandTable, &kGen7BlitterCommandTable, nullptr}, 2, {&kGen7BlitterRegisterTable, nullptr}, 1};
    case ParserEngine::HaswellBlitter:
      return {{&kGen7CommonCommandTable, &kGen7BlitterCommandTable, &kHaswellBlitterCommandTable}, 3,
              {&kGen7BlitterRegisterTable, nullptr}, 1};
    case ParserEngine::Gen9Blitter:
      return {{&kGen9BlitterCommandTable, nullptr, nullptr}, 1, {&kGen9BlitterRegisterTable, nullptr}, 1};
    case ParserEngine::None:
      break;
  }
  return {{nullptr, nullptr, nullptr}, 0, {nullptr, nullptr}, 0};
}

bool is_gen9(ParserEngine engine) { return engine == ParserEngine::Gen9Blitter; }

// The companion's "Default length masks for commands not in the tables". Client = header bits 31:29, sub-client = bits 28:27, media
// opcode = bits 26:24. 0: the engine does not know the client (EINVAL).
uint32_t default_length_mask(ParserEngine engine, uint32_t header) {
  const uint32_t client = header >> 29;
  const uint32_t sub_client = (header >> 27) & 3u;
  switch (engine) {
    case ParserEngine::IvyBridgeRender:
    case ParserEngine::HaswellRender:
      if (client == 0) return 0x3f;
      if (client == 3) return sub_client == 2 ? 0xffffu : 0xffu;
      return 0;
    case ParserEngine::Gen7Video:
    case ParserEngine::HaswellVideoEnhance:
      if (client == 0) return 0x3f;
      if (client == 3) {
        if (sub_client == 2) return ((header >> 24) & 7u) == 6 ? 0xffffu : 0xfffu;
        return 0xff;
      }
      return 0;
    case ParserEngine::IvyBridgeBlitter:
    case ParserEngine::HaswellBlitter:
      if (client == 0) return 0x3f;
      if (client == 2) return 0xff;
      return 0;
    case ParserEngine::Gen9Blitter:
      return client == 0 || client == 2 ? 0xffu : 0u;
    case ParserEngine::None:
      break;
  }
  return 0;
}

// A whitelist row for a register offset (the whitelists are sorted by offset: binary search), or null.
const Register* find_register(const EngineTables& tables, uint32_t offset) {
  for (uint32_t t = 0; t < tables.register_tables; ++t) {
    const RegisterTable& table = *tables.registers[t];
    uint32_t low = 0, high = table.count;
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      const uint32_t value = table.rows[middle].offset;
      if (value == offset) return &table.rows[middle];
      low = value < offset ? middle + 1 : low;
      high = value < offset ? high : middle;
    }
  }
  return nullptr;
}

// MI_LOAD_REGISTER_IMM is the only command that may write a restricted register (with a permitted value).
// (MI opcode 0x22 in bits 28:23: the companion's MI_LOAD_REGISTER_IMM(1) row value 0x11000000.)
constexpr uint32_t kLoadRegisterImmOpcode = 0x22u << 23;
bool is_load_register_imm(const Command& row) { return (row.value & 0xff800000u) == kLoadRegisterImmOpcode; }

// The register check of a row: from dword register_dword every register_step dwords (0: once), (dword & register_mask) must be on
// the engine's whitelist; a restricted register only through LRI with (data & write_mask) == write_value.
bool registers_allowed(const EngineTables& tables, const Command& row, ArrayView<const uint32_t> command) {
  const uint64_t length = command.size();
  for (uint64_t at = row.register_dword; at < length; at += row.register_step) {
    const Register* reg = find_register(tables, command[at] & row.register_mask);
    if (!reg) return false;
    if (reg->restricted) {
      if (!is_load_register_imm(row) || at + 1 >= length) return false;
      if ((command[at + 1] & reg->write_mask) != reg->write_value) return false;
    }
    if (row.register_step == 0) break;
  }
  return true;
}

// The field checks of a row. A check (or its condition) whose dword lies past the command fails.
bool fields_allowed(const Command& row, ArrayView<const uint32_t> command) {
  const uint64_t length = command.size();
  for (uint32_t i = 0; i < row.field_count && i < 3; ++i) {
    const cmdparser::FieldCheck& field = row.fields[i];
    if (field.condition_mask != 0) {
      if (field.condition_dword >= length) return false;
      if ((command[field.condition_dword] & field.condition_mask) == 0) continue;
    }
    if (field.dword >= length) return false;
    if ((command[field.dword] & field.mask) != field.expected) return false;
  }
  return true;
}

bool command_allowed(const EngineTables& tables, const Command& row, ArrayView<const uint32_t> command) {
  if (row.action == cmdparser::Action::Rejected) return false;
  if (row.register_check && !registers_allowed(tables, row, command)) return false;
  return row.field_count == 0 || fields_allowed(row, command);
}

ParsedCommand lookup(ParserEngine engine, const EngineTables& tables, uint32_t header) {
  for (uint32_t t = 0; t < tables.command_tables; ++t) {
    const CommandTable& table = *tables.commands[t];
    for (uint32_t i = 0; i < table.count; ++i) {
      const Command& row = table.rows[i];
      if (((header ^ row.value) & row.mask) != 0) continue;
      const uint32_t length = row.fixed_length != 0 ? row.fixed_length : (header & row.length_mask) + 2u;
      return {&row, length};
    }
  }
  const uint32_t mask = default_length_mask(engine, header);
  if (mask == 0) return {nullptr, 0};
  return {nullptr, (header & mask) + 2u};
}

// Gen 9: is `target` (a dword index below `current`) the start of a command the parser passed? The commands before `current` were
// all accepted, so walking them again from the start gives the same lengths.
bool is_command_boundary(ParserEngine engine, const EngineTables& tables, ArrayView<const uint32_t> shadow, uint64_t target,
                         uint64_t current) {
  uint64_t at = 0;
  while (at < target && at < current) {
    const ParsedCommand step = lookup(engine, tables, shadow[at]);
    if (step.length == 0) [[unlikely]] return false;
    at += step.length;
  }
  return at == target;
}

// Gen 9 MI_BATCH_BUFFER_START_GEN8 (3 dwords, checked by its field check): the jump must stay inside the batch and land on itself or
// on a command boundary already passed.
bool jump_allowed(ParserEngine engine, const EngineTables& tables, ArrayView<const uint32_t> shadow, uint64_t batch_dwords,
                  uint64_t current, ArrayView<const uint32_t> command, uint64_t batch_address) {
  if (command.size() < 3) [[unlikely]] return false;
  const uint64_t target = static_cast<uint64_t>(command[1]) | (static_cast<uint64_t>(command[2]) << 32);
  if (target < batch_address) [[unlikely]] return false;
  const uint64_t offset = target - batch_address;
  if (offset >= batch_dwords * 4u || (offset & 3u) != 0) [[unlikely]] return false;
  const uint64_t target_dword = offset / 4u;
  if (target_dword == current) return true;
  if (target_dword > current) [[unlikely]] return false;
  return is_command_boundary(engine, tables, shadow, target_dword, current);
}

bool engine_matches_device(const IntelMemDevice& device, ParserEngine engine) {
  return parser_engine(device, EngineClass::Render) == engine || parser_engine(device, EngineClass::Video) == engine ||
         parser_engine(device, EngineClass::VideoEnhance) == engine || parser_engine(device, EngineClass::Copy) == engine;
}

}  // namespace

ParserEngine parser_engine(const IntelMemDevice& device, EngineClass engine_class) {
  const bool haswell = device.platform == Platform::Haswell;
  const bool ivybridge = device.platform == Platform::IvyBridge || device.platform == Platform::Valleyview;
  if (haswell || ivybridge) {
    switch (engine_class) {
      case EngineClass::Render: return haswell ? ParserEngine::HaswellRender : ParserEngine::IvyBridgeRender;
      case EngineClass::Video: return ParserEngine::Gen7Video;
      case EngineClass::VideoEnhance: return haswell ? ParserEngine::HaswellVideoEnhance : ParserEngine::None;
      case EngineClass::Copy: return haswell ? ParserEngine::HaswellBlitter : ParserEngine::IvyBridgeBlitter;
      default: return ParserEngine::None;
    }
  }
  if (device.graphics_version == 900 && engine_class == EngineClass::Copy) return ParserEngine::Gen9Blitter;
  return ParserEngine::None;
}

int32_t command_parser_version(const IntelMemDevice& device) {
  return parser_engine(device, EngineClass::Render) != ParserEngine::None ||
                 parser_engine(device, EngineClass::Copy) != ParserEngine::None
             ? 10
             : 0;
}

bool parser_runs(ParserEngine engine, uint32_t batch_len) {
  if (engine == ParserEngine::None) return false;
  return is_gen9(engine) || batch_len != 0;
}

ParsedCommand parser_lookup(ParserEngine engine, uint32_t header) { return lookup(engine, tables_of(engine), header); }

ParseResult parse_batch(const IntelMemDevice& device, ParserEngine engine, ArrayView<const uint32_t> batch, uint64_t batch_address,
                        ArrayView<uint32_t> shadow) {
  return parse_batch(device, engine, batch, batch_address, shadow, batch_address);
}

ParseResult parse_batch(const IntelMemDevice& device, ParserEngine engine, ArrayView<const uint32_t> batch, uint64_t batch_address,
                        ArrayView<uint32_t> shadow, uint64_t shadow_address) {
  ParseResult result;
  if (engine == ParserEngine::None || !engine_matches_device(device, engine)) [[unlikely]] return result;
  const bool gen9 = is_gen9(engine);
  const uint64_t n = batch.size();
  if (gen9 ? shadow.size() < n : shadow.size() != n + kParserTrampolineDwords) [[unlikely]] return result;
  if ((batch_address & 3u) != 0) [[unlikely]] return result;

  // Parse the copy, never the user's memory.
  if (!shadow.copy_from(batch)) [[unlikely]] return result;
  const ArrayView<const uint32_t> copy(shadow.data(), n);
  if (!gen9) {
    shadow[n] = cmd::kMiBatchBufferEnd;
    shadow[n + 1] = cmd::kMiNoop;
  }

  const EngineTables tables = tables_of(engine);
  uint64_t at = 0;
  while (at < n) {
    const uint32_t header = copy[at];
    result.offset = static_cast<uint32_t>(at);
    result.command = nullptr;
    if (header == cmd::kMiBatchBufferEnd) {
      result.verdict = gen9 ? ParseVerdict::Unprivileged : ParseVerdict::Privileged;
      return result;
    }
    const ParsedCommand step = lookup(engine, tables, header);
    if (step.length == 0) [[unlikely]] {
      result.verdict = ParseVerdict::Invalid;   // a client the engine does not know
      return result;
    }
    result.command = step.row ? step.row->name : nullptr;
    if (step.length > n - at) [[unlikely]] {
      result.verdict = ParseVerdict::Invalid;   // runs past the batch
      return result;
    }
    const ArrayView<const uint32_t> command = copy.subview(at, step.length);
    bool allowed = !step.row || command_allowed(tables, *step.row, command);
    if (gen9 && step.row && step.row->jump && !allowed) [[unlikely]] {
      result.verdict = ParseVerdict::Invalid;   // 17.1: a gen 9 MI_BATCH_BUFFER_START that is not the 3-dword PPGTT form is EINVAL
      return result;
    }
    if (allowed && step.row && step.row->jump) {
      if (!gen9) {
        allowed = false;   // gen 7: any MI_BATCH_BUFFER_START inside a batch is disallowed
      } else {
        if (!jump_allowed(engine, tables, copy, n, at, command, batch_address)) [[unlikely]] {
          result.verdict = ParseVerdict::Invalid;
          return result;
        }
        // The shadow is what runs: the jump goes to the same place in the shadow, never back into the user's (writable) batch.
        const uint64_t target = (static_cast<uint64_t>(command[1]) | (static_cast<uint64_t>(command[2]) << 32)) - batch_address + shadow_address;
        shadow[at + 1] = static_cast<uint32_t>(target);
        shadow[at + 2] = static_cast<uint32_t>(target >> 32);
        result.verdict = ParseVerdict::Unprivileged;   // the jump ends the batch
        return result;
      }
    }
    if (!allowed) {
      if (gen9) {
        result.verdict = ParseVerdict::Denied;
        return result;
      }
      // Gen 7: the privileged pass does nothing, the trampoline runs the user's batch unprivileged.
      IntelMemCommandWriter trampoline(shadow.subview(n, kParserTrampolineDwords));
      if (IntelMemCommands(device).batch_buffer_start(trampoline, batch_address, BatchMode::User) != MemStatus::Ok ||
          trampoline.count() != kParserTrampolineDwords) [[unlikely]] {
        shadow[n] = cmd::kMiBatchBufferEnd;
        shadow[n + 1] = cmd::kMiNoop;
        result.verdict = ParseVerdict::Invalid;   // the user batch cannot be started from here (above 4 GiB)
        return result;
      }
      shadow[0] = cmd::kMiBatchBufferEnd;
      result.verdict = ParseVerdict::Unprivileged;
      return result;
    }
    at += step.length;
  }
  result.offset = static_cast<uint32_t>(n);
  result.command = nullptr;
  result.verdict = ParseVerdict::Invalid;   // no MI_BATCH_BUFFER_END
  return result;
}

}  // namespace hardware::intel_mem
