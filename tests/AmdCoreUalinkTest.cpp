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

// Host test of UALINK_HANDLE (AmdCoreUalink.hpp): EOPNOTSUPP without a UALink manager or with an inactive accelerator, export and
// import with the aliased input read before the output is written, the manager's errors passed through with nothing written, unknown
// operations, a short argument, and every bit of a request flipped.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUalink.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

using namespace hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;
namespace f = d::drm_amdgpu_ualink_handle;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Manager final : IAmdUalinkManager {
  bool is_active = true;
  int export_error = 0, import_error = 0;
  uint32_t exported_gem = 0;
  AmdUalinkHandle imported;
  int calls = 0;
  bool active() override { return is_active; }
  int export_handle(uint32_t gem, AmdUalinkHandle* out) override {
    ++calls;
    exported_gem = gem;
    if (export_error != 0) return export_error;
    out->low = 0x1111222233334444ull ^ gem;
    out->high = 0x5555666677778888ull;
    return 0;
  }
  int import_handle(const AmdUalinkHandle& h, int32_t* fd) override {
    ++calls;
    imported = h;
    if (import_error != 0) return import_error;
    *fd = 42;
    return 0;
  }
};

struct Args {
  uint8_t b[f::kSize] = {};
  ByteView v() { return ByteView(b, sizeof(b)); }
  uint64_t get(const hardware::amd_core::uapi::UapiField& field, uint32_t i = 0) { return uapi_get(v(), field, i).value_or(~0ull); }
  void put(const hardware::amd_core::uapi::UapiField& field, uint64_t value, uint32_t i = 0) { (void)uapi_put(v(), field, value, i); }
};

void test_ualink() {
  Manager m;
  Args a;
  a.put(f::in_op, d::kDrmAmdgpuUalinkHandleOpExport);
  a.put(f::in_gem_handle, 7);
  // No manager, an inactive one: EOPNOTSUPP, nothing touched.
  Args before = a;
  CHECK(amd_ualink_handle_ioctl(a.v(), nullptr) == -95 && memcmp(a.b, before.b, f::kSize) == 0);
  m.is_active = false;
  CHECK(amd_ualink_handle_ioctl(a.v(), &m) == -95 && m.calls == 0);
  m.is_active = true;
  CHECK(amd_ualink_handle_ioctl(ByteView(a.b, 23), &m) == -22);
  // Export.
  CHECK(amd_ualink_handle_ioctl(a.v(), &m) == 0 && m.exported_gem == 7);
  CHECK(a.get(f::out_export_ualink_handle, 0) == (0x1111222233334444ull ^ 7) && a.get(f::out_export_ualink_handle, 1) == 0x5555666677778888ull);
  // An error: nothing written back.
  Args e;
  e.put(f::in_op, d::kDrmAmdgpuUalinkHandleOpExport);
  e.put(f::in_gem_handle, 9);
  m.export_error = -2;
  Args e0 = e;
  CHECK(amd_ualink_handle_ioctl(e.v(), &m) == -2 && memcmp(e.b, e0.b, f::kSize) == 0);
  // Import: the handle (aliasing gem_handle's bytes) is read before the descriptor is written over it.
  Args im;
  im.put(f::in_op, d::kDrmAmdgpuUalinkHandleOpImport);
  im.put(f::in_import_ualink_handle, 0xAAAABBBBCCCCDDDDull, 0);
  im.put(f::in_import_ualink_handle, 0x0123456789ABCDEFull, 1);
  CHECK(amd_ualink_handle_ioctl(im.v(), &m) == 0 && m.imported.low == 0xAAAABBBBCCCCDDDDull && m.imported.high == 0x0123456789ABCDEFull);
  CHECK(im.get(f::out_import_dmabuf_handle) == 42);
  m.import_error = -5;
  Args im2;
  im2.put(f::in_op, d::kDrmAmdgpuUalinkHandleOpImport);
  Args im20 = im2;
  CHECK(amd_ualink_handle_ioctl(im2.v(), &m) == -5 && memcmp(im2.b, im20.b, f::kSize) == 0);
  m.import_error = 0;
  m.export_error = 0;
  // Unknown operations.
  Args bad;
  bad.put(f::in_op, 2);
  const int calls = m.calls;
  CHECK(amd_ualink_handle_ioctl(bad.v(), &m) == -22 && m.calls == calls);
  bad.put(f::in_op, 0xFFFFFFFF);
  CHECK(amd_ualink_handle_ioctl(bad.v(), &m) == -22);
  // Every bit flipped: 0, EINVAL or the manager's answer; an op other than 0/1 never reaches the manager.
  for (uint32_t bit = 0; bit < f::kSize * 8; ++bit) {
    Args x = a;
    x.put(f::in_op, d::kDrmAmdgpuUalinkHandleOpImport);
    x.b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const uint32_t op = static_cast<uint32_t>(x.get(f::in_op));
    const int before_calls = m.calls;
    const int r = amd_ualink_handle_ioctl(x.v(), &m);
    CHECK(op <= 1 ? (r == 0 && m.calls == before_calls + 1) : (r == -22 && m.calls == before_calls));
  }
}

}  // namespace

int main() {
  test_ualink();
  if (g_failed) {
    printf("AmdCoreUalinkTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreUalinkTest: all passed\n");
  return 0;
}
