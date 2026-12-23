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

// Helpers of the Sandy Bridge 3D-pipeline tests: a command buffer filled with a marker (to see that a failed emitter wrote nothing),
// a dword-by-dword comparison that prints the difference, a writer-size sweep, and a decoder that splits a command stream into
// commands by their headers (Gen6SandyBridge.Commands.md: length = bits 7:0 + 2 for 3D and PIPE_CONTROL, + 2 for MI commands with a
// length field, 1 for the one-dword MI commands).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace gen6_batch_test {

inline int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      ++gen6_batch_test::g_failed;                                     \
    }                                                                  \
  } while (0)

inline constexpr uint32_t kFill = 0xA5A5A5A5u;

struct Buffer {
  explicit Buffer(uint32_t size = 1024) : space(size, kFill), writer(ArrayView<uint32_t>(space.data(), size)) {}
  std::vector<uint32_t> written() const { return std::vector<uint32_t>(space.begin(), space.begin() + static_cast<long>(writer.count())); }
  bool untouched() const {
    for (uint32_t v : space)
      if (v != kFill) return false;
    return writer.count() == 0;
  }
  std::vector<uint32_t> space;
  hardware::intel_mem::IntelMemCommandWriter writer;
};

inline bool same(const std::vector<uint32_t>& got, const std::vector<uint32_t>& want) {
  if (got == want) return true;
  printf("  got %zu dwords, want %zu\n", got.size(), want.size());
  for (size_t i = 0; i < got.size() || i < want.size(); ++i)
    printf("   [%3zu] %08x %08x%s\n", i, i < got.size() ? got[i] : 0, i < want.size() ? want[i] : 0,
           (i < got.size() && i < want.size() && got[i] == want[i]) ? "" : "  <");
  return false;
}

inline std::vector<uint32_t> cat(std::vector<uint32_t> a, const std::vector<uint32_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

// `emit` against writers of every size below `need` must give NoSpace and write nothing; then exactly `need` dwords.
template <typename F>
void every_short_writer(uint32_t need, F emit) {
  for (uint32_t size = 0; size < need; ++size) {
    Buffer b(size);
    CHECK(emit(b.writer) == hardware::intel_mem::MemStatus::NoSpace);
    CHECK(b.untouched());
  }
  Buffer exact(need);
  CHECK(emit(exact.writer) == hardware::intel_mem::MemStatus::Ok && exact.writer.count() == need);
}

// The commands of a render-engine stream: their headers and lengths. Unknown or truncated commands end the walk with ok = false.
struct Command {
  uint32_t header;
  uint32_t offset;
  uint32_t length;
};
struct Decoded {
  std::vector<Command> commands;
  bool ok = true;
};
inline Decoded decode(const std::vector<uint32_t>& d) {
  Decoded out;
  uint32_t i = 0;
  while (i < d.size()) {
    const uint32_t h = d[i];
    const uint32_t type = h >> 29;
    uint32_t length = 0;
    if (type == 3) {
      const uint32_t sub = (h >> 27) & 3u, op = (h >> 24) & 7u;
      length = (sub == 1 && op == 1 && ((h >> 16) & 0xFFu) == 0x04) ? 1u    // PIPELINE_SELECT
               : (sub == 1 && op == 0 && ((h >> 16) & 0xFFu) == 0x0B) ? 1u   // 3DSTATE_VF_STATISTICS
                                                                       : (h & 0xFFu) + 2u;
    } else if (type == 0) {
      const uint32_t op = (h >> 23) & 0x3Fu;
      length = op < 0x10 ? 1u : (h & 0x3Fu) + 2u;
    } else {
      out.ok = false;
      return out;
    }
    if (i + length > d.size()) {
      out.ok = false;
      return out;
    }
    out.commands.push_back(Command{h, i, length});
    i += length;
  }
  return out;
}
// The opcode part of a header (bits 31:16), which names the command.
constexpr uint32_t opcode(uint32_t header) { return header >> 16; }
inline int find(const Decoded& d, uint32_t op, int from = 0) {
  for (size_t k = static_cast<size_t>(from); k < d.commands.size(); ++k)
    if (opcode(d.commands[k].header) == op) return static_cast<int>(k);
  return -1;
}

}  // namespace gen6_batch_test
