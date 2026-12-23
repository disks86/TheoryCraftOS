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

// The PowerVR Rogue device queries (PowerVrRogue/PvrRogueQuery) against the tables of docs/Hardware/Imagination/PowerVrRogue.md sections 9 and 17:
// GPU_INFO (phantoms), HEAP_INFO (every heap, RGNHDR sized only on BRN63142, the page size), STATIC_DATA_AREAS, the obj_array rules (count 0 asks
// for the count and stride, a smaller stride truncates each element, a larger one zero-fills, a short count or buffer is refused), and the core
// model names.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueQuery.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t le64(const std::vector<uint8_t>& d, size_t at) {
  uint64_t v;
  memcpy(&v, d.data() + at, 8);
  return v;
}
uint32_t le32(const std::vector<uint8_t>& d, size_t at) {
  uint32_t v;
  memcpy(&v, d.data() + at, 4);
  return v;
}
uint16_t le16(const std::vector<uint8_t>& d, size_t at) {
  uint16_t v;
  memcpy(&v, d.data() + at, 2);
  return v;
}

void test_gpu_info() {
  PvrRogueDeviceInfo info;
  const Bvnc id{36, 53, 104, 796};
  CHECK(query_gpu_info(id, info).gpu_id == id.packed() && query_gpu_info(id, info).num_phantoms == 0);
  for (uint32_t clusters : {1u, 4u, 5u, 8u, 9u}) {
    info.set(Feature::NumClusters, clusters);
    CHECK(query_gpu_info(id, info).num_phantoms == (clusters + 3) / 4);
  }
  CHECK(std::string(core_model_name(Bvnc{33, 15, 11, 3})) == "AXE-1-16M" && std::string(core_model_name(Bvnc{36, 52, 104, 182})) == "BXM-4-64");
  CHECK(std::string(core_model_name(id)) == "BXS-4-64" && core_model_name(Bvnc{22, 68, 54, 30}) == nullptr);
}

void test_heaps() {
  PvrRogueDeviceInfo plain, brn;
  brn.set(Quirk::Brn63142);
  const uint64_t bases[6] = {0x80'0000'0000ull, 0xDA'0000'0000ull, 0xE0'0000'0000ull, 0xDB'F000'0000ull, 0xF2'0000'0000ull, 0xE4'0000'0000ull};
  const uint64_t sizes[6] = {128ull << 30, 4ull << 30, 4ull << 30, 256ull << 20, 2ull << 20, 16ull << 30};
  for (uint32_t i = 0; i < 6; ++i) {
    const HeapInfoQuery a = query_heap(plain, HeapId(i)), b = query_heap(brn, HeapId(i));
    CHECK(a.base == bases[i] && b.base == bases[i] && a.page_size_log2 == 12 && a.flags == 0);
    CHECK(b.size == sizes[i] && a.size == (i == 3 ? 0 : sizes[i]));
  }
  // Count and stride.
  uint32_t stride = 0, count = 0;
  CHECK(encode_heap_info(plain, ByteView(), &stride, &count) == GpuStatus::Ok && count == 6 && stride == 24);
  // Native stride.
  std::vector<uint8_t> out(6 * 24, 0xEE);
  CHECK(encode_heap_info(brn, ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Ok && count == 6);
  for (uint32_t i = 0; i < 6; ++i) {
    CHECK(le64(out, i * 24) == bases[i] && le64(out, i * 24 + 8) == sizes[i] && le32(out, i * 24 + 16) == 0 && le32(out, i * 24 + 20) == 12);
  }
  // A larger stride: zero-filled after each element.
  stride = 32;
  count = 6;
  out.assign(6 * 32, 0xEE);
  CHECK(encode_heap_info(plain, ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Ok);
  CHECK(le64(out, 32 * 3 + 8) == 0 && le64(out, 32 * 5) == bases[5] && le64(out, 32 * 5 + 24) == 0 && le64(out, 32 + 24) == 0);
  // A smaller one (an older user space): only the first 16 bytes of each.
  stride = 16;
  count = 6;
  out.assign(6 * 16, 0xEE);
  CHECK(encode_heap_info(plain, ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Ok);
  CHECK(le64(out, 16 * 2) == bases[2] && le64(out, 16 * 2 + 8) == sizes[2]);
  // Refused: a short count, a buffer too small, stride 0.
  stride = 24;
  count = 5;
  out.assign(6 * 24, 0);
  CHECK(encode_heap_info(plain, ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Invalid);
  count = 6;
  CHECK(encode_heap_info(plain, ByteView(out.data(), out.size() - 1), &stride, &count) == GpuStatus::Invalid);
  stride = 0;
  CHECK(encode_heap_info(plain, ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Invalid);
}

void test_static_data_areas() {
  uint32_t stride = 0, count = 0;
  CHECK(encode_static_data_areas(ByteView(), &stride, &count) == GpuStatus::Ok && count == 5 && stride == 16);
  std::vector<uint8_t> out(5 * 16, 0xEE);
  CHECK(encode_static_data_areas(ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Ok && count == 5);
  // {usage, heap, size, offset} in the document's order: FENCE/GENERAL/128/0, YUV_CSC/GENERAL/1024/128, VDM_SYNC/PDS/128/0, EOT/PDS/128/128,
  // VDM_SYNC/USC/128/0.
  const uint16_t usage[5] = {1, 3, 2, 0, 2}, heap[5] = {0, 0, 1, 1, 2};
  const uint32_t size[5] = {128, 1024, 128, 128, 128};
  const uint64_t offset[5] = {0, 128, 0, 128, 0};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK(le16(out, i * 16) == usage[i] && le16(out, i * 16 + 2) == heap[i] && le32(out, i * 16 + 4) == size[i] && le64(out, i * 16 + 8) == offset[i]);
  }
  stride = 8;
  count = 9;
  out.assign(9 * 8, 0xEE);
  CHECK(encode_static_data_areas(ByteView(out.data(), out.size()), &stride, &count) == GpuStatus::Ok && count == 5);
  CHECK(le32(out, 8 + 4) == 1024 && out[5 * 8] == 0xEE);   // nothing written past the five elements
}

}  // namespace

int main() {
  test_gpu_info();
  test_heaps();
  test_static_data_areas();
  if (g_failed) {
    printf("PvrRogueQueryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueQueryTest: all passed\n");
  return 0;
}
