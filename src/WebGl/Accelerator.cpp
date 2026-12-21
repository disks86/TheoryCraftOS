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

#include "WebGl/Accelerator.hpp"
#include "WebGl/KernelClient.hpp"

namespace webgl {
namespace {
IAccelerator* g_accelerator = nullptr;
AcceleratorLog g_log = nullptr;
FallbackLog g_fallback_log = nullptr;
WindowPicturePresent g_window_picture_present = nullptr;
KernelClientOpen g_kernel_client_open = nullptr;
KernelClientClose g_kernel_client_close = nullptr;
}

uint32_t AccelTextureCache::get(IAccelerator& acc, uint64_t key, uint32_t w, uint32_t h, ConstByteView rgba, bool floats) {
  const uint64_t bytes = uint64_t{w} * h * (floats ? 16 : 4);
  if (rgba.size() != bytes) return 0;
  // FNV-1a over the texels, a word at a time
  uint64_t hash = 0xcbf29ce484222325ull;
  uint64_t i = 0;
  for (; i + 8 <= bytes; i += 8) {
    uint64_t word;
    __builtin_memcpy(&word, rgba.data() + i, 8);   // (unaligned reads of a byte buffer: memcpy is the defined way)
    hash = (hash ^ word) * 0x100000001b3ull;
    hash ^= hash >> 29;
  }
  for (; i < bytes; ++i) hash = (hash ^ rgba[i]) * 0x100000001b3ull;
  for (uint64_t k = 0; k < entries_.count(); ++k) {
    Entry& e = entries_[k];
    if (e.key != key) continue;
    if (e.w == w && e.h == h && e.floats == floats) {
      if (e.hash != hash) {
        if (!(floats ? acc.write_texture_float(e.handle, rgba) : acc.write_texture(e.handle, rgba))) return 0;
        e.hash = hash;
      }
      return e.handle;
    }
    acc.destroy_texture(e.handle);   // another size or kind: a new texture
    entries_.remove_at(k);
    break;
  }
  if (entries_.count() >= kMaxEntries) {
    acc.destroy_texture(entries_[0].handle);
    entries_.remove_at(0);
  }
  const uint32_t handle = floats ? acc.create_texture_float(w, h) : acc.create_texture(w, h);
  if (!handle) return 0;
  if (!(floats ? acc.write_texture_float(handle, rgba) : acc.write_texture(handle, rgba)) || !entries_.push_back(Entry{key, hash, handle, w, h, floats})) {
    acc.destroy_texture(handle);
    return 0;
  }
  return handle;
}

void AccelTextureCache::forget(IAccelerator& acc, uint64_t key) {
  for (uint64_t k = 0; k < entries_.count(); ++k)
    if (entries_[k].key == key) {
      acc.destroy_texture(entries_[k].handle);
      entries_.remove_at(k);
      return;
    }
}

void AccelTextureCache::release(IAccelerator& acc) {
  for (const Entry& e : entries_) acc.destroy_texture(e.handle);
  entries_.clear();
}

void set_accelerator(IAccelerator* accelerator) { g_accelerator = accelerator; }
IAccelerator* accelerator() { return g_accelerator; }
void set_accelerator_log(AcceleratorLog log) { g_log = log; }
AcceleratorLog accelerator_log() { return g_log; }
void set_fallback_log(FallbackLog log) { g_fallback_log = log; }
void fallback_log(uint64_t pid, const char* reason) {
  if (g_fallback_log && reason) g_fallback_log(pid, reason);
}
void set_window_picture_present(WindowPicturePresent present) { g_window_picture_present = present; }
WindowPicturePresent window_picture_present() { return g_window_picture_present; }

void set_kernel_client_hooks(KernelClientOpen open, KernelClientClose close) {
  g_kernel_client_open = open;
  g_kernel_client_close = close;
}

uint64_t open_kernel_client() {
  uint64_t pid = 0;
  return g_kernel_client_open && g_kernel_client_open(&pid) ? pid : 0;
}

void close_kernel_client(uint64_t pid) {
  if (pid && g_kernel_client_close) g_kernel_client_close(pid);
}

}  // namespace webgl
