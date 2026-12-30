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

#include "AgxCodeHeap.hpp"

namespace hardware::agx {

namespace {

constexpr uint64_t page_round(uint64_t bytes) { return (bytes + uapi::kPageBytes - 1) & ~(uapi::kPageBytes - 1); }

}  // namespace

AgxCodeHeap::Chunk* AgxCodeHeap::chunk_of(uint64_t gpu) const {
  for (const UniquePointer<Chunk>& chunk : chunks_) {
    if (gpu >= chunk->buffer.gpu && gpu - chunk->buffer.gpu < chunk->buffer.mapped) return chunk.get();
  }
  return nullptr;
}

Status AgxCodeHeap::upload(ConstByteView code, AgxCode* out) {
  *out = AgxCode();
  if (code.size() == 0) [[unlikely]] return Status::Invalid;
  if (code.size() > (1ull << 32) - kAgxCodeTailBytes) [[unlikely]] return Status::OutOfMemory;
  const uint64_t bytes = code.size() + kAgxCodeTailBytes;
  Chunk* chunk = nullptr;
  uint64_t at = 0;
  for (UniquePointer<Chunk>& c : chunks_) {
    const Optional<uint64_t> range = c->ranges.allocate(bytes, kAgxCodeAlignment);
    if (!range) continue;
    chunk = c.get();
    at = *range;
    break;
  }
  if (chunk == nullptr) {
    if (chunks_.count() >= kAgxCodeChunks) [[unlikely]] return Status::OutOfMemory;
    const uint64_t size = bytes > chunk_bytes_ ? page_round(bytes) : chunk_bytes_;
    UniquePointer<Chunk> fresh = UniquePointer<Chunk>::make(allocator_);
    if (!fresh || !chunks_.reserve(chunks_.count() + 1)) [[unlikely]] return Status::OutOfMemory;
    Status status = client_.allocate(size, AgxHeapKind::Usc, true, &fresh->buffer);
    if (status != Status::Ok) [[unlikely]] return status;
    if (!fresh->ranges.reset(fresh->buffer.gpu, size)) [[unlikely]] {
      client_.release(fresh->buffer);
      return Status::Invalid;
    }
    const Optional<uint64_t> range = fresh->ranges.allocate(bytes, kAgxCodeAlignment);
    if (!range) [[unlikely]] {
      client_.release(fresh->buffer);
      return Status::OutOfMemory;
    }
    at = *range;
    (void)chunks_.push_back(util::move(fresh));   // reserved above
    chunk = chunks_[chunks_.count() - 1].get();
  }
  // The range was handed out zeroed (a fresh buffer) or holds an earlier program's bytes: the tail is cleared too.
  Status status = chunk->buffer.write(at - chunk->buffer.gpu, code);
  if (status == Status::Ok) status = agx_gem_fill(*chunk->buffer.gem, at - chunk->buffer.gpu + code.size(), kAgxCodeTailBytes, 0);
  uint32_t offset = 0;
  if (status == Status::Ok && !client_.usc_offset(at, &offset)) [[unlikely]] status = Status::Invalid;
  if (status != Status::Ok) [[unlikely]] {
    (void)chunk->ranges.release(at);
    return status;
  }
  ++chunk->programs;
  out->gpu = at;
  out->usc_offset = offset;
  out->bytes = static_cast<uint32_t>(code.size());
  return Status::Ok;
}

bool AgxCodeHeap::free(AgxCode& code) {
  if (!code.valid()) return true;
  Chunk* chunk = chunk_of(code.gpu);
  if (chunk == nullptr || !chunk->ranges.release(code.gpu)) [[unlikely]] return false;
  --chunk->programs;
  code = AgxCode();
  return true;
}

Status AgxCodeHeap::read(const AgxCode& code, uint64_t offset, ByteView out) const {
  if (!code.valid() || offset > code.bytes || out.size() > code.bytes - offset) [[unlikely]] return Status::Range;
  const Chunk* chunk = chunk_of(code.gpu);
  if (chunk == nullptr) [[unlikely]] return Status::Range;
  return chunk->buffer.read(code.gpu - chunk->buffer.gpu + offset, out);
}

void AgxCodeHeap::release_all() {
  for (UniquePointer<Chunk>& chunk : chunks_) client_.release(chunk->buffer);
  chunks_.clear();
}

uint32_t AgxCodeHeap::program_count() const {
  uint32_t total = 0;
  for (const UniquePointer<Chunk>& chunk : chunks_) total += chunk->programs;
  return total;
}

}  // namespace hardware::agx
