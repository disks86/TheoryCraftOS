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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7BatchScan.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandParserTables.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;
using intel_mem::ParserEngine;

namespace {

constexpr int32_t kPerm = 1, kInval = 22;   // Linux errno values

intel_mem::EngineClass engine_class(Engine engine) {
  constexpr intel_mem::EngineClass kClass[kEngineCount] = {intel_mem::EngineClass::Render, intel_mem::EngineClass::Video,
                                                           intel_mem::EngineClass::Copy, intel_mem::EngineClass::VideoEnhance};
  return kClass[static_cast<uint32_t>(engine) % kEngineCount];
}

bool same_name(const char* a, const char* b) {
  if (a == nullptr || b == nullptr) return false;
  uint32_t i = 0;
  for (; a[i] != 0 && b[i] != 0; ++i) {
    if (a[i] != b[i]) return false;
  }
  return a[i] == b[i];
}

// The parser's table that holds the rows of one companion table.
const intel_mem::cmdparser::CommandTable* parser_table(reg::ParserTable table) {
  using namespace intel_mem::cmdparser;
  switch (table) {
    case reg::ParserTable::Common: return &kGen7CommonCommandTable;
    case reg::ParserTable::Gen7Render: return &kGen7RenderCommandTable;
    case reg::ParserTable::HaswellRender: return &kHaswellRenderCommandTable;
    case reg::ParserTable::Gen7Video: return &kGen7VideoCommandTable;
    case reg::ParserTable::Gen7VideoEnhance: return &kHaswellVideoEnhanceCommandTable;
    case reg::ParserTable::Gen7Blitter: return &kGen7BlitterCommandTable;
    case reg::ParserTable::HaswellBlitter: return &kHaswellBlitterCommandTable;
  }
  return nullptr;
}

intel_mem::cmdparser::Action parser_action(reg::ParserAction action) {
  using intel_mem::cmdparser::Action;
  switch (action) {
    case reg::ParserAction::Allow: return Action::Allowed;
    case reg::ParserAction::Reject: return Action::Rejected;
    case reg::ParserAction::RegisterCheck: return Action::RegisterCheck;
    case reg::ParserAction::BitCheck: return Action::FieldCheck;
    case reg::ParserAction::RegisterAndBitCheck: return Action::RegisterAndFieldCheck;
  }
  return Action::Rejected;
}

bool row_matches(const reg::ParserRow& row, const intel_mem::cmdparser::Command& command) {
  const uint32_t mask = row.opcode_low_bit < 32 ? (0xffffffffu << row.opcode_low_bit) : 0u;
  const bool length_ok = row.fixed ? command.fixed_length == row.length : (command.fixed_length == 0 && command.length_mask == row.length);
  return command.mask == mask && length_ok && command.action == parser_action(row.action);
}

}  // namespace

int32_t plan_batch(const Gen7Variant& variant, const Gen7BatchRequest& request, Gen7BatchPlan* plan) {
  if (plan == nullptr || !has_engine(variant, request.engine)) [[unlikely]] return -kInval;
  Gen7BatchPlan p;
  if ((request.flags & kExecSecure) != 0) {
    if (!request.drm_master || !request.sys_admin) [[unlikely]] return -kPerm;
    p.path = Gen7BatchPath::Secure;
  }
  if ((request.flags & kExecSolReset) != 0) {
    if (request.engine != Engine::Render) [[unlikely]] return -kInval;
    p.sol_reset = true;
  }
  if (((request.start_offset | request.length) & 7u) != 0) [[unlikely]] return -kInval;
  p.bias = request.relocations && !request.pinned ? kRelocatedBatchBias : 0;
  p.parser = intel_mem::parser_engine(mem_device(variant), engine_class(request.engine));
  if (p.path != Gen7BatchPath::Secure) {
    p.path = intel_mem::parser_runs(p.parser, request.length) ? Gen7BatchPath::Scanned : Gen7BatchPath::Unscanned;
  }
  *plan = p;
  return 0;
}

int32_t scan_batch(const Gen7Variant& variant, const Gen7BatchPlan& plan, ArrayView<const uint32_t> batch, uint32_t batch_address,
                   ArrayView<uint32_t> shadow, intel_mem::ParseResult* result) {
  if (result == nullptr || plan.path != Gen7BatchPath::Scanned || plan.parser == ParserEngine::None) [[unlikely]] return -kInval;
  if (batch.size() == 0 || shadow.size() != batch.size() + intel_mem::kParserTrampolineDwords) [[unlikely]] return -kInval;
  if ((batch_address & 7u) != 0) [[unlikely]] return -kInval;
  *result = intel_mem::parse_batch(mem_device(variant), plan.parser, batch, batch_address, shadow);
  if (result->verdict == intel_mem::ParseVerdict::Invalid || result->verdict == intel_mem::ParseVerdict::Denied) [[unlikely]] {
    return -kInval;
  }
  if (result->verdict == intel_mem::ParseVerdict::Unprivileged && variant.hsw()) {
    // Section 10 step 3: Haswell's chained start to the user's batch sets bit 13 alone (the parser of MemoryAndSubmission also sets
    // bit 8, the form of the ring's own non-secure start; see the status file's integration requests).
    shadow[batch.size()] = mi::kBatchBufferStart | mi::kBatchNonSecureHsw;
  }
  return 0;
}

uint32_t emit_batch_dwords(const Gen7BatchPlan& plan) {
  const uint32_t sol = plan.sol_reset ? 10u : 0u;   // MI_LOAD_REGISTER_IMM of four registers (9 dwords) and MI_NOOP
  return sol + (plan.path == Gen7BatchPath::Scanned ? 4u : 2u);
}

MemStatus emit_batch(const IntelGen7Commands& commands, const Gen7BatchPlan& plan, const Gen7BatchAddresses& a,
                     intel_mem::IntelMemCommandWriter& w) {
  if (plan.path == Gen7BatchPath::Scanned) {
    if (a.length == 0 || (a.length & 7u) != 0 || a.shadow_ppgtt > 0xffffffffu - a.length) [[unlikely]] return MemStatus::BadArgument;
  }
  if (!w.room(emit_batch_dwords(plan))) [[unlikely]] return MemStatus::NoSpace;
  if (plan.sol_reset) {
    const MemStatus st = commands.sol_reset(w, Engine::Render);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  switch (plan.path) {
    case Gen7BatchPath::Secure: return commands.batch_start(w, a.batch, intel_mem::BatchMode::Privileged);
    case Gen7BatchPath::Unscanned: return commands.batch_start(w, a.batch, intel_mem::BatchMode::User);
    case Gen7BatchPath::Scanned: break;
  }
  const MemStatus first = commands.batch_start(w, a.shadow_ggtt, intel_mem::BatchMode::Privileged);
  if (first != MemStatus::Ok) [[unlikely]] return first;
  return commands.batch_start(w, a.shadow_ppgtt + a.length, intel_mem::BatchMode::User);
}

uint32_t parser_table_mismatches(const char** first_bad) {
  uint32_t bad = 0;
  auto report = [&](const char* name) {
    if (bad++ == 0 && first_bad != nullptr) *first_bad = name;
  };
  // Every companion row is in the parser's table with the same form.
  for (const reg::ParserRow& row : reg::kParserRows) {
    const intel_mem::cmdparser::CommandTable* table = parser_table(row.table);
    bool found = false;
    for (uint32_t i = 0; table != nullptr && i < table->count && !found; ++i) {
      if (same_name(table->rows[i].name, row.command)) found = row_matches(row, table->rows[i]);
    }
    if (!found) report(row.command);
  }
  // Every parser row of the Gen7 tables is listed by the companion.
  constexpr reg::ParserTable kTables[] = {reg::ParserTable::Common,       reg::ParserTable::Gen7Render,      reg::ParserTable::HaswellRender,
                                          reg::ParserTable::Gen7Video,    reg::ParserTable::Gen7VideoEnhance, reg::ParserTable::Gen7Blitter,
                                          reg::ParserTable::HaswellBlitter};
  for (reg::ParserTable t : kTables) {
    const intel_mem::cmdparser::CommandTable* table = parser_table(t);
    for (uint32_t i = 0; table != nullptr && i < table->count; ++i) {
      bool listed = false;
      for (const reg::ParserRow& row : reg::kParserRows) listed |= row.table == t && same_name(row.command, table->rows[i].name);
      if (!listed) report(table->rows[i].name);
    }
  }
  return bad;
}

}  // namespace hardware::intel_gen7
