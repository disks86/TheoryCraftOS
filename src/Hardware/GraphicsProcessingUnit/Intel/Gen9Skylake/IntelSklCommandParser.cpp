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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklCommandParser.hpp"

namespace hardware::intel_skl {

using intel_mem::ParseResult;
using intel_mem::ParserEngine;
using intel_mem::ParseVerdict;

bool needs_parser(Engine engine) { return engine == Engine::Bcs0; }

ParseResult parse_blitter_batch(const IntelSklIdentity& identity, ArrayView<const uint32_t> batch, uint64_t batch_address,
                                ArrayView<uint32_t> shadow, uint64_t shadow_address) {
  ParseResult result;
  const intel_mem::IntelMemDevice device = identity.mem_device();
  const ParserEngine engine = intel_mem::parser_engine(device, intel_mem::EngineClass::Copy);
  if (engine != ParserEngine::Gen9Blitter) [[unlikely]] return result;   // not a Gen9 device (Invalid)

  result = intel_mem::parse_batch(device, engine, batch, batch_address, shadow, shadow_address);
  if (result.verdict != ParseVerdict::Unprivileged) return result;

  // The shared parse accepted the copy: walk the same (kernel-owned, no longer user-writable) copy up to the command that ended it,
  // whose lengths it has checked, and refuse MI_UPDATE_GTT (10.7).
  const uint64_t end = result.offset;
  uint64_t at = 0;
  while (at < end) {
    const uint32_t header = shadow[at];
    if ((header & cmdparse::kMiOpcodeMask) == cmdparse::kMiUpdateGtt) [[unlikely]] {
      const intel_mem::ParsedCommand step = intel_mem::parser_lookup(engine, header);
      ParseResult denied;
      denied.verdict = ParseVerdict::Denied;
      denied.offset = static_cast<uint32_t>(at);
      denied.command = step.row ? step.row->name : "MI_UPDATE_GTT";
      return denied;
    }
    const intel_mem::ParsedCommand step = intel_mem::parser_lookup(engine, header);
    if (step.length == 0 || step.length > end - at) [[unlikely]] {
      // Cannot happen after the shared parse accepted the batch; refuse rather than run a copy this walk does not understand.
      ParseResult invalid;
      invalid.offset = static_cast<uint32_t>(at);
      return invalid;
    }
    at += step.length;
  }
  return result;
}

}  // namespace hardware::intel_skl
