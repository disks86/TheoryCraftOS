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

// Motion estimation on the render engine (status file I3 step 1; Video companion section 7 step 1, ExecutionUnitIsa.Media.md section 3):
//
//  - the constants at the document's values: M0 / M1 of Media 3.3 and 3.4 in the CURBE, the Gen7 descriptors with the QP look-up index of
//    Media 3.1 for every QP, the VME state's entries, the Haswell cost table and search path at the Vme companion's positions, the
//    search path read as two's complement steps, the neighbour flags at picture and slice edges, the reference window kept inside the
//    picture;
//  - the batch: MEDIA_VFE_STATE (60 threads, 16 URB entries of 59 rows), the CURBE and descriptor loads, the descriptors, the binding
//    table, the second level of W x H + 1 entries of 64 bytes;
//  - the kernels decoded from their binary and run per MEDIA_OBJECT on a model of the media pipeline and the VME
//    (tests/FakeIntelGen7Eu.hpp), which checks what the kernels put in each message against the pictures; the records turned into PAK
//    objects: I pictures on Ivy Bridge, Bay Trail and Haswell (intra modes, the intra flag), P pictures against a shifted reference (the
//    vectors found, the inter choice, the vector offsets of the PAK objects), Y-tiled with and without the bit-6 swizzle, odd sizes;
//  - every refusal of the job, NoSpace with nothing written, records outside the buffer.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "FakeIntelGen7Eu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Vme.hpp"

using namespace hardware;
using namespace hardware::intel_gen7;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};
TestAllocator g_allocator;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}
constexpr uint16_t kIvb = 0x0166, kByt = 0x0f31, kHsw = 0x0416;

uint32_t rd32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// A GPU address space of host buffers.
struct Space {
  std::map<uint32_t, std::vector<uint8_t>> regions;
  uint32_t next = 0x10000;
  uint32_t add(uint64_t bytes, uint32_t align = 4096) {
    next = (next + align - 1) & ~(align - 1);
    const uint32_t at = next;
    regions[at] = std::vector<uint8_t>(bytes, 0);
    next += uint32_t((bytes + 4095) & ~4095ull) + 4096;
    return at;
  }
  uint8_t* host(uint64_t a, uint64_t bytes) {
    auto it = regions.upper_bound(uint32_t(a));
    if (it == regions.begin()) return nullptr;
    --it;
    if (a < it->first || a - it->first + bytes > it->second.size()) return nullptr;
    return it->second.data() + (a - it->first);
  }
};

// An NV12 picture, Y-tiled (pitch a multiple of 128, the chroma plane after whole tile rows).
struct Picture {
  uint32_t width = 0, height = 0, pitch = 0, chroma_row = 0, rows = 0;
  std::vector<uint8_t> y, uv;   // linear
};
Picture make_picture(uint32_t w, uint32_t h, uint32_t seed, int32_t dx = 0, int32_t dy = 0) {
  Picture p;
  p.width = w;
  p.height = h;
  p.pitch = (w + 127) / 128 * 128;
  p.chroma_row = (h + 31) / 32 * 32;
  p.rows = p.chroma_row + (h / 2 + 31) / 32 * 32;
  p.y.resize(size_t(w) * h);
  p.uv.resize(size_t(w) * h / 2);
  // A textured pattern: smooth gradients with a hash, so every block has a unique best match. (x, y) of the shifted copy reads
  // (x + dx, y + dy) of the original.
  auto luma = [&](int32_t x, int32_t yy) {
    uint32_t hsh = uint32_t(x) * 73856093u ^ uint32_t(yy) * 19349663u ^ seed;
    hsh ^= hsh >> 13;
    hsh *= 0x5bd1e995u;
    hsh ^= hsh >> 15;
    return uint8_t((x * 3 + yy * 2 + (hsh & 63)) & 0xFF);
  };
  for (uint32_t yy = 0; yy < h; ++yy)
    for (uint32_t x = 0; x < w; ++x) p.y[size_t(yy) * w + x] = luma(int32_t(x) + dx, int32_t(yy) + dy);
  for (uint32_t i = 0; i < p.uv.size(); ++i) p.uv[i] = uint8_t(128 + (i * 7 + seed) % 31);
  return p;
}
void tile(const Picture& p, uint8_t* base, bool swizzle) {
  for (uint32_t yy = 0; yy < p.height; ++yy)
    for (uint32_t x = 0; x < p.width; ++x) base[fake_gen7_eu::y_tile_offset(p.pitch, x, yy, swizzle)] = p.y[size_t(yy) * p.width + x];
  for (uint32_t yy = 0; yy < p.height / 2; ++yy)
    for (uint32_t x = 0; x < p.width; ++x)
      base[fake_gen7_eu::y_tile_offset(p.pitch, x, p.chroma_row + yy, swizzle)] = p.uv[size_t(yy) * p.width + x];
}

// ------------------------------------------------------------------------------------------------- constants

void test_constants() {
  // The search path: two's complement steps of a square spiral that ends where the doc's 56 steps lead.
  uint8_t path[vme::kSearchPathBytes];
  vme_search_path(path);
  int32_t x = 0, y = 0, min_x = 0, max_x = 0, min_y = 0, max_y = 0;
  for (uint8_t b : path) {
    const int32_t sx = int32_t(b & 0xF) >= 8 ? int32_t(b & 0xF) - 16 : int32_t(b & 0xF);
    const int32_t sy = int32_t(b >> 4) >= 8 ? int32_t(b >> 4) - 16 : int32_t(b >> 4);
    CHECK((sx == 0) != (sy == 0));
    CHECK(sx >= -1 && sx <= 1 && sy >= -1 && sy <= 1);
    x += sx;
    y += sy;
    min_x = x < min_x ? x : min_x, max_x = x > max_x ? x : max_x, min_y = y < min_y ? y : min_y, max_y = y > max_y ? y : max_y;
  }
  CHECK(path[0] == 0x01 && path[1] == 0x10 && path[2] == 0x0F && path[3] == 0x0F && path[4] == 0xF0 && path[5] == 0xF0);
  CHECK(min_x == -3 && max_x == 4 && min_y == -3 && max_y == 4);

  // Media 3.1: the Gen7 descriptors and their look-up index.
  const Gen7Variant ivb = variant(kIvb), hsw = variant(kHsw);
  for (uint32_t qp = 0; qp <= 51; ++qp) {
    const uint32_t index = ((qp & 0x38) << 5) + ((qp & 6) << 10);
    const Optional<uint32_t> intra = vme_gen7_descriptor(ivb, VmeKernel::Intra, qp);
    const Optional<uint32_t> mixed = vme_gen7_descriptor(ivb, VmeKernel::Inter, qp);
    CHECK(intra.has_value() && mixed.has_value());
    if (intra.has_value()) CHECK_EQ(intra.value(), 0x0A184000u + index);
    if (mixed.has_value()) CHECK_EQ(mixed.value(), 0x0A686000u + index);
  }
  CHECK(!vme_gen7_descriptor(ivb, VmeKernel::Intra, 52).has_value());
  CHECK(!vme_gen7_descriptor(hsw, VmeKernel::Intra, 26).has_value());

  // The CURBE: M0 DW3 the quarter-pixel search, DW5 the 48 x 40 window in bytes 22 and 23; M1 DW0 adaptive, byte 4 32 vectors, DW2 the path
  // lengths.
  VmePicture p;
  p.width_mbs = 4;
  p.height_mbs = 3;
  p.qp = 30;
  uint8_t curbe[vme::kCurbeBytes];
  CHECK(vme_curbe(ivb, p, ByteView(curbe, sizeof curbe)));
  CHECK_EQ(rd32(curbe + 12), 0x3000u);
  CHECK(curbe[22] == 0x30 && curbe[23] == 0x28);
  CHECK_EQ(rd32(curbe + 32), 2u);
  CHECK_EQ(rd32(curbe + 36), 0x20u);
  CHECK_EQ(rd32(curbe + 40), 0x30003030u);
  CHECK_EQ(rd32(curbe + 64), 0x0A184000u + ((30u & 0x38) << 5) + ((30u & 6) << 10));
  CHECK_EQ(rd32(curbe + 68), 0x0A686000u + ((30u & 0x38) << 5) + ((30u & 6) << 10));
  CHECK(!vme_curbe(ivb, p, ByteView(curbe, 100)));
  p.qp = 52;
  CHECK(!vme_curbe(ivb, p, ByteView(curbe, sizeof curbe)));
  p.qp = 30;
  // Haswell: the cost table in r3 (universal r2: Mode0Cost .. Mode9Cost, MV0Cost .. MV7Cost), the path in r4 and r5.
  CHECK(vme_curbe(hsw, p, ByteView(curbe, sizeof curbe)));
  using F = intel_eu::VmeUniInput;
  uint8_t universal[96] = {};
  memcpy(universal + 64, curbe + 64, 32);
  const ConstByteView u(universal, sizeof universal);
  for (F f : {F::Mode0Cost, F::Mode1Cost, F::Mode4Cost, F::Mode9Cost}) {
    const Optional<uint32_t> v = intel_eu::vme_read(intel_eu::Generation::Gen7_5, f, u);
    CHECK(v.has_value() && v.value() == 0x4A);
  }
  const uint8_t mv[8] = {0x00, 0x01, 0x11, 0x21, 0x31, 0x41, 0x51, 0x61};
  const F mvs[8] = {F::MV0Cost, F::MV1Cost, F::MV2Cost, F::MV3Cost, F::MV4Cost, F::MV5Cost, F::MV6Cost, F::MV7Cost};
  for (uint32_t i = 0; i < 8; ++i) {
    const Optional<uint32_t> v = intel_eu::vme_read(intel_eu::Generation::Gen7_5, mvs[i], u);
    CHECK(v.has_value() && v.value() == mv[i]);
  }
  for (uint32_t i = 0; i < vme::kSearchPathBytes; ++i) CHECK(curbe[96 + i] == path[i]);

  // The VME state: 8 entries, the path in DW0 to DW13, the cost sets after.
  uint32_t table[256];
  vme_state_table(ArrayView<uint32_t>(table));
  for (uint32_t e = 0; e < 8; ++e) {
    const uint32_t* t = table + 32 * e;
    CHECK_EQ(t[0], uint32_t(path[0]) | uint32_t(path[1]) << 8 | uint32_t(path[2]) << 16 | uint32_t(path[3]) << 24);
    CHECK_EQ(t[13], uint32_t(path[52]) | uint32_t(path[53]) << 8 | uint32_t(path[54]) << 16 | uint32_t(path[55]) << 24);
    CHECK_EQ(t[14], 0x4A4A4A4Au);
    CHECK_EQ(t[15], 0x4A4A4A4Au);
    for (uint32_t j = 0; j < 4; ++j) {
      CHECK_EQ(t[16 + 4 * j], 0x4A4A4A4Au);
      CHECK_EQ(t[18 + 4 * j], 0x21110100u);
      CHECK_EQ(t[19 + 4 * j], 0x61514131u);
    }
  }

  // Neighbour flags (Media 3.4 byte 29).
  CHECK_EQ(vme_neighbour_flags(0, 0, 4, 0), 0u);
  CHECK_EQ(vme_neighbour_flags(1, 0, 4, 0), 0x60u);
  CHECK_EQ(vme_neighbour_flags(0, 1, 4, 0), 0x18u);
  CHECK_EQ(vme_neighbour_flags(1, 1, 4, 0), 0x7Cu);
  CHECK_EQ(vme_neighbour_flags(3, 1, 4, 0), 0x74u);
  // A slice starting at macroblock 5 of a 4-wide picture (row 1, column 1).
  CHECK_EQ(vme_neighbour_flags(1, 1, 4, 5), 0x00u);   // its first macroblock: nothing
  CHECK_EQ(vme_neighbour_flags(2, 1, 4, 5), 0x60u);   // the rest of its first row: left only
  CHECK_EQ(vme_neighbour_flags(0, 2, 4, 5), 0x08u);   // row 2 column 0: top-right (macroblock 5) is in the slice, top is not
  CHECK_EQ(vme_neighbour_flags(1, 2, 4, 5), 0x78u);   // top (5) and top-right (6) in, top-left (4) not
  CHECK_EQ(vme_neighbour_flags(2, 2, 4, 5), 0x7Cu);

  // The window: (-16, -12) inside, moved in at the edges, as is when the picture is smaller than the window.
  auto origin = [](uint32_t x, uint32_t y, uint32_t w, uint32_t h, int16_t* ox, int16_t* oy) {
    const uint32_t o = vme_window_origin(x, y, w, h);
    *ox = int16_t(o & 0xFFFF);
    *oy = int16_t(o >> 16);
  };
  int16_t ox, oy;
  origin(3, 3, 8, 8, &ox, &oy);
  CHECK(ox == -16 && oy == -12);
  origin(0, 0, 8, 8, &ox, &oy);
  CHECK(ox == 0 && oy == 0);
  origin(7, 7, 8, 8, &ox, &oy);
  CHECK(ox == -32 && oy == -24);
  origin(0, 0, 1, 1, &ox, &oy);
  CHECK(ox == -16 && oy == -12);
}

// ------------------------------------------------------------------------------------------------- the batch

struct Rig {
  Gen7Variant v;
  Space space;
  IntelGen7VmeKernels kernels{g_allocator};
  VmeJob job;
  std::vector<uint32_t> objects, batch;
  Picture source, reference;
  uint32_t batch_address = 0;
  bool swizzle = false;

  bool prepare(uint16_t device, uint32_t w_mbs, uint32_t h_mbs, bool inter, int32_t dx, int32_t dy, bool swz, uint32_t qp = 28,
               std::vector<uint32_t> slices = {}) {
    v = variant(device);
    swizzle = swz;
    if (!kernels.build(v)) {
      printf("kernels refused: kernel %u status %u\n", kernels.failed_kernel(), kernels.status());
      return false;
    }
    source = make_picture(w_mbs * 16, h_mbs * 16, 7);
    reference = make_picture(w_mbs * 16, h_mbs * 16, 7, dx, dy);
    job = VmeJob{};
    static std::vector<uint32_t> slice_store;
    slice_store = slices;
    job.picture.width_mbs = w_mbs;
    job.picture.height_mbs = h_mbs;
    job.picture.inter = inter;
    job.picture.qp = qp;
    job.picture.slice_first_mb = ArrayView<const uint32_t>(slice_store.data(), slice_store.size());
    job.width = source.width;
    job.height = source.height;
    job.source_layout_pitch = source.pitch;
    job.chroma_row = source.chroma_row;
    job.surface_rows = source.rows;
    const uint64_t surface_bytes = uint64_t(source.pitch) * source.rows;
    job.source = space.add(surface_bytes);
    job.reference = inter ? space.add(surface_bytes) : 0;
    tile(source, space.host(job.source, surface_bytes), swizzle);
    if (inter) tile(reference, space.host(job.reference, surface_bytes), swizzle);
    job.output = space.add(vme_output_bytes(job.picture));
    job.state = space.add(vme::kStateBytes);
    job.kernels_bytes = uint32_t(kernels.binary().size());
    job.kernels = space.add(job.kernels_bytes);
    memcpy(space.host(job.kernels, job.kernels_bytes), kernels.binary().data(), job.kernels_bytes);
    job.kernel_offset[0] = kernels.offset(VmeKernel::Intra);
    job.kernel_offset[1] = kernels.offset(VmeKernel::Inter);
    job.objects = space.add(vme_object_bytes(job.picture), 64);
    job.tlb_scratch_ggtt = 0x80;
    job.mocs = 1;
    batch_address = space.add(4096);
    return true;
  }
  MemStatus build() {
    uint32_t* obj = reinterpret_cast<uint32_t*>(space.host(job.objects, vme_object_bytes(job.picture)));
    uint32_t* b = reinterpret_cast<uint32_t*>(space.host(batch_address, 4096));
    IntelMemCommandWriter w(ArrayView<uint32_t>(b, 1024));
    const MemStatus s = build_vme_batch(v, job, ByteView(space.host(job.state, vme::kStateBytes), vme::kStateBytes),
                                        ArrayView<uint32_t>(obj, vme_object_bytes(job.picture) / 4), w);
    batch.assign(b, b + w.count());
    objects.assign(obj, obj + vme_object_bytes(job.picture) / 4);
    return s;
  }
};

void test_batch(uint16_t device) {
  Rig rig;
  if (!rig.prepare(device, 5, 3, true, 2, 1, false)) {
    ++g_failed;
    return;
  }
  CHECK(rig.kernels.ready());
  CHECK(rig.kernels.offset(VmeKernel::Intra) % 64 == 0 && rig.kernels.offset(VmeKernel::Inter) % 64 == 0);
  CHECK(rig.kernels.size(VmeKernel::Intra) > 0 && rig.kernels.size(VmeKernel::Inter) > 0);
  CHECK(rig.build() == MemStatus::Ok);
  // The first level: MEDIA_VFE_STATE, MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, the jump.
  const std::vector<uint32_t>& b = rig.batch;
  size_t vfe = b.size();
  for (size_t i = 0; i < b.size(); ++i)
    if (b[i] == 0x70000006u) vfe = i;
  CHECK(vfe + 18 == b.size());
  if (vfe + 18 != b.size()) return;
  CHECK_EQ(b[vfe + 2], (59u << 16) | (16u << 8));
  CHECK_EQ(b[vfe + 4], (58u << 16) | 8u);
  CHECK_EQ(b[vfe + 8], 0x70010002u);
  CHECK_EQ(b[vfe + 10], 192u);
  CHECK_EQ(b[vfe + 11], 64u);
  CHECK_EQ(b[vfe + 12], 0x70020002u);
  CHECK_EQ(b[vfe + 14], 64u);
  CHECK_EQ(b[vfe + 15], 0u);
  const Gen7Variant v = variant(device);
  CHECK_EQ(b[vfe + 16], 0x18800000u | (1u << 8) | (v.hsw() ? 1u << 13 : 0u));
  CHECK_EQ(b[vfe + 17], rig.job.objects);
  // Before: PIPELINE_SELECT media, STATE_BASE_ADDRESS.
  bool select = false, base = false;
  for (size_t i = 0; i < vfe; ++i) {
    select |= b[i] == 0x69040001u;
    base |= (b[i] & 0xFFFF0000u) == 0x61010000u;
  }
  CHECK(select && base);
  // The second level: W x H MEDIA_OBJECTs of 16 dwords, the inter kernel, then the end.
  const std::vector<uint32_t>& o = rig.objects;
  CHECK_EQ(o.size(), (15u + 1u) * 16u);
  for (uint32_t m = 0; m < 15; ++m) {
    CHECK_EQ(o[16 * m], 0x7100000Eu);
    CHECK_EQ(o[16 * m + 1], 1u);
    CHECK(o[16 * m + 2] == 0 && o[16 * m + 3] == 0 && o[16 * m + 4] == 0 && o[16 * m + 5] == 0);
    uint32_t in[vme::kInlineDwords];
    vme_inline_data(rig.job, m % 5, m / 5, in);
    for (uint32_t i = 0; i < vme::kInlineDwords; ++i) CHECK_EQ(o[16 * m + 6 + i], in[i]);
    // [1] the position, [3] .. [8] the reads, [9] the record.
    CHECK_EQ(in[1], (m % 5) * 16u | ((m / 5) * 16u) << 16);
    CHECK_EQ(in[3], (m % 5) * 16u - 8u);
    CHECK_EQ(in[5], (m / 5) * 16u - 1u);
    CHECK_EQ(in[7], rig.job.chroma_row + (m / 5) * 8u - 1u);
    CHECK_EQ(in[9], (m % 5) * 160u | (m / 5) << 16);
    CHECK_EQ(in[2] & 0xFF, 0x2u);   // no 8x8 transform
  }
  CHECK(o[16 * 15] == 0 && o[16 * 15 + 1] == 0x05000000u);
  // The descriptors, the binding table and its surfaces.
  const uint8_t* st = rig.space.host(rig.job.state, vme::kStateBytes);
  for (uint32_t k = 0; k < 2; ++k) {
    const uint8_t* d = st + 4096 + 32 * k;
    CHECK_EQ(rd32(d), rig.job.kernel_offset[k]);
    CHECK_EQ(rd32(d + 8), v.hsw() ? 0u : 512u);
    CHECK_EQ(rd32(d + 12), 5u);
    CHECK_EQ(rd32(d + 16), 6u << 16);
  }
  for (uint32_t e = 0; e < 5; ++e) CHECK_EQ(rd32(st + 4 * e), 64u + 32u * e);
  const uint8_t* vs = st + 64;   // the source as a VME surface
  CHECK_EQ(rd32(vs), rig.job.source);
  CHECK_EQ(rd32(vs + 4), (47u << 18) | (79u << 4));
  CHECK_EQ(rd32(vs + 8), (4u << 28) | (1u << 27) | (1u << 22) | ((rig.job.source_layout_pitch - 1) << 3) | 3u);
  CHECK_EQ(rd32(vs + 12), rig.job.chroma_row);
  CHECK_EQ(rd32(st + 64 + 32 + 0), rig.job.reference);
  const uint8_t* out = st + 64 + 32 * 3;   // the record buffer: R32_UINT, 40 x 5 by 3
  CHECK_EQ(rd32(out) >> 29, 1u);
  CHECK_EQ((rd32(out) >> 18) & 0x1FF, 215u);
  CHECK_EQ(rd32(out + 4), rig.job.output);
  CHECK_EQ(rd32(out + 8), (2u << 16) | (199u));
  CHECK_EQ(rd32(out + 12), 799u);
  const uint8_t* media = st + 64 + 32 * 4;
  CHECK_EQ((rd32(media) >> 18) & 0x1FF, 320u);
  CHECK_EQ((rd32(media) >> 13) & 3, 3u);   // tiled, Y-major
  CHECK_EQ(rd32(media + 8), ((rig.job.surface_rows - 1) << 16) | 79u);
  if (!v.hsw()) {
    uint32_t table[256];
    vme_state_table(ArrayView<uint32_t>(table));
    for (uint32_t i = 0; i < 256; ++i) CHECK_EQ(rd32(st + 4096 + 512 + 4 * i), table[i]);
  }
  uint8_t curbe[vme::kCurbeBytes];
  CHECK(vme_curbe(v, rig.job.picture, ByteView(curbe, sizeof curbe)));
  CHECK(memcmp(st + 4096 + 64, curbe, sizeof curbe) == 0);
}

// The kernels on the media pipeline model.
void run_picture(uint16_t device, uint32_t w, uint32_t h, bool inter, int32_t dx, int32_t dy, bool swizzle, bool transform_8x8 = false,
                 std::vector<uint32_t> slices = {}) {
  Rig rig;
  if (!rig.prepare(device, w, h, inter, dx, dy, swizzle, 28, slices)) {
    ++g_failed;
    return;
  }
  rig.job.picture.transform_8x8 = transform_8x8;
  CHECK(rig.build() == MemStatus::Ok);
  fake_gen7_eu::MediaEngine engine(rig.v.hsw() ? intel_eu::Generation::Gen7_5 : intel_eu::Generation::Gen7);
  engine.host = [&](uint64_t a, uint64_t n) { return rig.space.host(a, n); };
  engine.swizzle = swizzle;
  const bool ran = engine.run(rig.batch_address);
  if (!ran || engine.stats.problems != 0) printf("device %04x %ux%u %s: %s\n", device, w, h, inter ? "P" : "I", engine.stats.first_problem.c_str());
  CHECK(ran);
  CHECK_EQ(engine.stats.problems, 0u);
  CHECK_EQ(engine.objects, w * h);
  CHECK_EQ(engine.stats.eots, w * h);
  CHECK(engine.media_selected);
  CHECK_EQ(engine.surface_base, rig.job.state);
  CHECK_EQ(engine.dynamic_base, rig.job.state + 4096);
  CHECK_EQ(engine.instruction_base, rig.job.kernels);
  if (rig.v.hsw()) {
    CHECK_EQ(engine.stats.sic, w * h);
    CHECK_EQ(engine.stats.ime, inter ? w * h : 0u);
  } else {
    CHECK_EQ(inter ? engine.stats.mixed : engine.stats.intra, w * h);
  }
  CHECK_EQ(engine.stats.writes, (inter ? 3u : 1u) * w * h);
  const uint64_t bytes = vme_output_bytes(rig.job.picture);
  const ConstByteView records(rig.space.host(rig.job.output, bytes), bytes);
  uint32_t inter_count = 0, checked = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const Optional<AvcPakMacroblock> mb = vme_macroblock(rig.v, rig.job.picture, records, x, y);
      CHECK(mb.has_value());
      if (!mb.has_value()) continue;
      CHECK(mb.value().x == x && mb.value().y == y && mb.value().qp == 28);
      if (!inter) {
        CHECK(mb.value().intra);
        CHECK((mb.value().mode & (1u << 13)) != 0);   // the model's intra flag
        const uint32_t mode = mb.value().intra_modes[0];
        CHECK(mode < 4);
        // The model allows only the predictions of the available neighbours: none at (0, 0) but DC.
        if (x == 0 && y == 0) CHECK_EQ(mode, 2u);
        if (y == 0) CHECK(mode != 0 && mode != 3);
        if (x == 0) CHECK(mode != 1 && mode != 3);
        continue;
      }
      inter_count += !mb.value().intra;
      // Interior macroblocks, whose window holds the true vector: the vector (-dx, -dy) in quarter pixels, inter chosen.
      const bool interior = x > 0 && y > 0 && x + 1 < w && y + 1 < h;
      if (!interior) continue;
      ++checked;
      CHECK(!mb.value().intra);
      CHECK_EQ(mb.value().mv_count, 32u);
      CHECK_EQ(mb.value().mv_offset, (y * w + x) * 160u);
      const uint8_t* r = records.data() + (y * w + x) * 160u;
      int16_t vx, vy;
      memcpy(&vx, r, 2);
      memcpy(&vy, r + 2, 2);
      CHECK(vx == -4 * dx && vy == -4 * dy);
      CHECK_EQ(rd32(r + 128 + 12), 0u);   // an exact match
    }
  if (inter) CHECK(checked == 0 || inter_count >= checked);
}

// ------------------------------------------------------------------------------------------------- refusals

void test_refusals() {
  Rig rig;
  if (!rig.prepare(kIvb, 3, 2, true, 1, 1, false)) {
    ++g_failed;
    return;
  }
  const VmeJob good = rig.job;
  const Gen7Variant v = rig.v;
  CHECK(vme_job_ok(v, good));
  auto refused = [&](auto change) {
    VmeJob j = good;
    change(j);
    return !vme_job_ok(v, j);
  };
  static const uint32_t bad_slices[] = {1, 2};
  static const uint32_t unsorted[] = {0, 3, 2};
  static const uint32_t outside[] = {0, 6};
  CHECK(refused([](VmeJob& j) { j.picture.width_mbs = 0; }));
  CHECK(refused([](VmeJob& j) { j.picture.height_mbs = 257; }));
  CHECK(refused([](VmeJob& j) { j.picture.qp = 52; }));
  CHECK(refused([](VmeJob& j) { j.width = 40; }));
  CHECK(refused([](VmeJob& j) { j.source_layout_pitch = 100; }));
  CHECK(refused([](VmeJob& j) { j.source_layout_pitch = 0; }));
  CHECK(refused([](VmeJob& j) { j.chroma_row = 16; }));
  CHECK(refused([](VmeJob& j) { j.surface_rows = j.chroma_row; }));
  CHECK(refused([](VmeJob& j) { j.source = 0; }));
  CHECK(refused([](VmeJob& j) { j.source += 64; }));
  CHECK(refused([](VmeJob& j) { j.reference = 0; }));
  CHECK(refused([](VmeJob& j) { j.output += 4; }));
  CHECK(refused([](VmeJob& j) { j.state += 1024; }));
  CHECK(refused([](VmeJob& j) { j.kernels = 0; }));
  CHECK(refused([](VmeJob& j) { j.objects += 4; }));
  CHECK(refused([](VmeJob& j) { j.kernel_offset[1] += 4; }));
  CHECK(refused([](VmeJob& j) { j.kernel_offset[0] = j.kernels_bytes; }));
  CHECK(refused([](VmeJob& j) { j.picture.slice_first_mb = ArrayView<const uint32_t>(bad_slices, 2); }));
  CHECK(refused([](VmeJob& j) { j.picture.slice_first_mb = ArrayView<const uint32_t>(unsorted, 3); }));
  CHECK(refused([](VmeJob& j) { j.picture.slice_first_mb = ArrayView<const uint32_t>(outside, 2); }));
  CHECK(!refused([](VmeJob& j) { j.picture.inter = false, j.reference = 0; }));

  // NoSpace and BadArgument write nothing.
  std::vector<uint8_t> state(vme::kStateBytes, 0xAB);
  std::vector<uint32_t> objects(vme_object_bytes(good.picture) / 4, 0xDEADBEEFu);
  std::vector<uint32_t> batch(1024, 0xDEADBEEFu);
  auto untouched = [&]() {
    for (uint8_t b : state)
      if (b != 0xAB) return false;
    for (uint32_t d : objects)
      if (d != 0xDEADBEEFu) return false;
    for (uint32_t d : batch)
      if (d != 0xDEADBEEFu) return false;
    return true;
  };
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(batch.data(), batch.size()));
    CHECK(build_vme_batch(v, good, ByteView(state.data(), state.size() - 1), ArrayView<uint32_t>(objects.data(), objects.size()), w) ==
          MemStatus::NoSpace);
    CHECK(w.count() == 0 && untouched());
  }
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(batch.data(), batch.size()));
    CHECK(build_vme_batch(v, good, ByteView(state.data(), state.size()), ArrayView<uint32_t>(objects.data(), objects.size() - 1), w) ==
          MemStatus::NoSpace);
    CHECK(w.count() == 0 && untouched());
  }
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(batch.data(), 64));
    CHECK(build_vme_batch(v, good, ByteView(state.data(), state.size()), ArrayView<uint32_t>(objects.data(), objects.size()), w) ==
          MemStatus::NoSpace);
    CHECK(w.count() == 0 && untouched());
  }
  {
    VmeJob j = good;
    j.picture.qp = 99;
    IntelMemCommandWriter w(ArrayView<uint32_t>(batch.data(), batch.size()));
    CHECK(build_vme_batch(v, j, ByteView(state.data(), state.size()), ArrayView<uint32_t>(objects.data(), objects.size()), w) ==
          MemStatus::BadArgument);
    CHECK(w.count() == 0 && untouched());
  }
  // Records outside the buffer.
  std::vector<uint8_t> records(vme_output_bytes(good.picture), 0);
  CHECK(vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size()), 2, 1).has_value());
  CHECK(!vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size()), 3, 0).has_value());
  CHECK(!vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size()), 0, 2).has_value());
  CHECK(!vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size() - 1), 2, 1).has_value());
  // The intra / inter choice from the record's two costs.
  uint8_t* r = records.data() + 160 * 4;
  const uint32_t intra_cost = 100, inter_cost = 99;
  memcpy(r + 128 + 8, &intra_cost, 4);
  memcpy(r + 128 + 12, &inter_cost, 4);
  Optional<AvcPakMacroblock> mb = vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size()), 1, 1);
  CHECK(mb.has_value() && !mb.value().intra && mb.value().mv_offset == 640u && mb.value().mv_count == 32u);
  const uint32_t equal = 100, modes[4] = {0x2000u, 0x11u, 0x22u, 0x33u};
  memcpy(r + 128 + 12, &equal, 4);
  memcpy(r + 128 + 16, &modes[1], 12);
  memcpy(r + 128 + 28, &modes[0], 4);
  mb = vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size()), 1, 1);
  CHECK(mb.has_value() && mb.value().intra && mb.value().mode == 0x2000u && mb.value().intra_modes[0] == 0x11u &&
        mb.value().intra_modes[2] == 0x33u);
  // Haswell reads only the low 16 bits of the inter cost.
  const uint32_t high = 0x10000u | 50u;
  memcpy(r + 128 + 12, &high, 4);
  mb = vme_macroblock(variant(kHsw), good.picture, ConstByteView(records.data(), records.size()), 1, 1);
  CHECK(mb.has_value() && !mb.value().intra);
  mb = vme_macroblock(v, good.picture, ConstByteView(records.data(), records.size()), 1, 1);
  CHECK(mb.has_value() && mb.value().intra);
}

}  // namespace

int main() {
  test_constants();
  for (uint16_t d : {kIvb, kByt, kHsw}) test_batch(d);
  for (uint16_t d : {kIvb, kByt, kHsw}) {
    run_picture(d, 4, 3, false, 0, 0, false);
    run_picture(d, 7, 5, true, 3, -2, false);
    run_picture(d, 7, 5, true, -5, 4, true);
    run_picture(d, 1, 1, false, 0, 0, true, true);
    run_picture(d, 9, 2, false, 0, 0, false, false, {0, 5, 11});
  }
  run_picture(kHsw, 20, 9, true, 7, 6, true);
  test_refusals();
  if (g_failed != 0) {
    printf("IntelGen7VmeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7VmeTest: all passed\n");
  return 0;
}
