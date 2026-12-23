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

// A firmware image through its run-time states (GuCHuC/IntelUcFirmware, docs/Hardware/Intel/GuCHuC.md 8.11, 8.1, 1.2): selection per GT and
// kind, files read through a MemoryFirmwareSource (newest name first, the exact-version fallbacks), parse and version failures, the GGTT
// copy and what the loader gets from it, retries after a missing file, memory failures, and every state change.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"

using namespace hardware::intel_uc;
using namespace hardware::driver;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  return p;
}
const UcPlatform kTgl = platform(UcPlatformId::TigerLake, 1200, 1200);
const UcPlatform kMtl = platform(UcPlatformId::MeteorLake, 1270, 1300);
const UcPlatform kMtlMedia = platform(UcPlatformId::MeteorLake, 1270, 1300, true);

uint32_t css_version(uint32_t major, uint32_t minor, uint32_t patch) { return major << 16 | minor << 8 | patch; }

struct Files {
  std::vector<const char*> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, std::vector<uint8_t> bytes) {
    names.push_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i]), ConstByteView(data[i].data(), data[i].size())});
  }
  MemoryFirmwareSource source() const { return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size())); }
};

void test_select() {
  DmaArena arena;
  UcFirmware guc(arena, UcFirmwareKind::Guc);
  CHECK(guc.state() == UcFirmwareState::NotSupported && guc.name() == nullptr);
  guc.select(kMtl, false);
  CHECK(guc.state() == UcFirmwareState::Selected && StringView(guc.name()).equals("i915/mtl_guc_70.bin"));
  guc.select(kMtl, true);
  CHECK(guc.state() == UcFirmwareState::Disabled);
  FakeIntelUcGgtt ggtt;
  CHECK(guc.fetch(nullptr, ggtt, kFloor, kTop) == UcFetchResult::NotSelected);
  UcFirmware huc(arena, UcFirmwareKind::Huc);
  huc.select(kMtl, false);
  CHECK(huc.state() == UcFirmwareState::NotSupported);   // the HuC is on the media GT
  huc.select(kMtlMedia, false);
  CHECK(huc.state() == UcFirmwareState::Selected && StringView(huc.name()).equals("i915/mtl_huc_gsc.bin"));
  huc.select(platform(UcPlatformId::Dg2, 1255, 1255), false);
  CHECK(huc.state() == UcFirmwareState::NotSupported && huc.candidates().huc_loaded_by_gsc);
  UcFirmware gsc(arena, UcFirmwareKind::Gsc);
  gsc.select(platform(UcPlatformId::Battlemage, 2001, 1301, true), false);
  CHECK(gsc.state() == UcFirmwareState::NotSupported && gsc.candidates().from_flash);
  gsc.select(kMtlMedia, false);
  CHECK(gsc.state() == UcFirmwareState::Selected);
  UcFirmware none(arena, UcFirmwareKind::Guc);
  none.select(platform(UcPlatformId::Pvc, 1260, 1260), false);
  CHECK(none.state() == UcFirmwareState::NotSupported);
}

void test_guc_fetch() {
  DmaArena arena;
  FakeIntelUcGgtt ggtt;
  UcFirmware guc(arena, UcFirmwareKind::Guc);
  guc.select(kTgl, false);
  // No source yet (x86-64 before the file system is mounted), then a source without the file.
  CHECK(guc.fetch(nullptr, ggtt, kFloor, kTop) == UcFetchResult::Missing && guc.state() == UcFirmwareState::Missing);
  Files empty;
  MemoryFirmwareSource nothing = empty.source();
  CHECK(guc.fetch(&nothing, ggtt, kFloor, kTop) == UcFetchResult::Missing);
  // The file arrives.
  Files files;
  files.add("i915/tgl_guc_70.bin", make_css());
  MemoryFirmwareSource source = files.source();
  CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok);
  CHECK(guc.state() == UcFirmwareState::Available && guc.verdict() == UcVersionVerdict::Accepted);
  CHECK(guc.release_version() == (UcVersion{70, 44, 1, 0}) && guc.submission_version() == (UcVersion{1, 14, 0, 0}));
  CHECK(guc.css().private_data_size == 0x8000);
  CHECK(StringView(guc.name()).equals("i915/tgl_guc_70.bin"));
  CHECK(guc.size() == files.data[0].size() && ggtt.live() == 1);
  CHECK(guc.image().equals(ConstByteView(files.data[0].data(), files.data[0].size())));
  const uint8_t* copy = ggtt.at(guc.ggtt(), guc.size());
  CHECK(copy && copy[0] == files.data[0][0] && copy[guc.size() - 1] == files.data[0].back());
  UcUpload upload;
  CHECK(guc.upload(&upload));
  CHECK(upload.ggtt == guc.ggtt() && upload.image.size() == guc.size() && upload.css.ucode_size == guc.css().ucode_size);
  CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::NotSelected);   // already there
  guc.release();
  CHECK(guc.state() == UcFirmwareState::Selected && ggtt.live() == 0 && guc.image().empty() && !guc.upload(&upload));
  CHECK(ggtt.violations().empty());
}

void test_versions() {
  DmaArena arena;
  FakeIntelUcGgtt ggtt;
  {
    // A minor release below the recommended one: usable, flagged.
    CssSpec spec;
    spec.release = css_version(70, 40, 0);
    Files files;
    files.add("i915/tgl_guc_70.bin", make_css(spec));
    MemoryFirmwareSource source = files.source();
    UcFirmware guc(arena, UcFirmwareKind::Guc);
    guc.select(kTgl, false);
    CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok && guc.verdict() == UcVersionVerdict::BelowRecommended);
  }
  {
    CssSpec spec;
    spec.release = css_version(69, 0, 3);
    Files files;
    files.add("i915/tgl_guc_70.bin", make_css(spec));
    MemoryFirmwareSource source = files.source();
    UcFirmware guc(arena, UcFirmwareKind::Guc);
    guc.select(kTgl, false);
    CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::BadVersion);
    CHECK(guc.state() == UcFirmwareState::Error && guc.verdict() == UcVersionVerdict::WrongMajor);
  }
  {
    // Only the exact-version fallback is installed: it must hold exactly that version.
    CssSpec spec;
    spec.release = css_version(70, 1, 1);
    spec.submission = 0;   // (before 70.6.0 the header has none)
    Files files;
    files.add("i915/tgl_guc_70.1.1.bin", make_css(spec));
    MemoryFirmwareSource source = files.source();
    UcFirmware guc(arena, UcFirmwareKind::Guc);
    guc.select(kTgl, false);
    CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok);
    CHECK(StringView(guc.name()).equals("i915/tgl_guc_70.1.1.bin") && guc.submission_version() == (UcVersion{1, 0, 0, 0}));
    spec.release = css_version(70, 1, 2);
    Files wrong;
    wrong.add("i915/tgl_guc_70.1.1.bin", make_css(spec));
    MemoryFirmwareSource wrong_source = wrong.source();
    guc.select(kTgl, false);
    CHECK(guc.fetch(&wrong_source, ggtt, kFloor, kTop) == UcFetchResult::BadVersion && guc.verdict() == UcVersionVerdict::NotExact);
  }
  {
    CssSpec spec;
    spec.release = css_version(70, 20, 0);
    Files files;
    files.add("i915/mtl_guc_70.bin", make_css(spec));
    MemoryFirmwareSource source = files.source();
    UcFirmware guc(arena, UcFirmwareKind::Guc);
    guc.select(kMtl, false);
    CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::BadVersion && guc.verdict() == UcVersionVerdict::TooOld);
  }
  CHECK(ggtt.live() == 0);
}

void test_bad_images_and_retry() {
  DmaArena arena;
  FakeIntelUcGgtt ggtt;
  std::vector<uint8_t> good = make_css();
  Files files;
  files.add("i915/tgl_guc_70.bin", std::vector<uint8_t>(good.begin(), good.begin() + 100));
  MemoryFirmwareSource source = files.source();
  UcFirmware guc(arena, UcFirmwareKind::Guc);
  guc.select(kTgl, false);
  CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::BadImage);
  CHECK(guc.state() == UcFirmwareState::Error && guc.image_error() == UcImageError::Truncated && ggtt.live() == 0);
  // A fixed file is picked up by the next fetch.
  Files fixed;
  fixed.add("i915/tgl_guc_70.bin", good);
  MemoryFirmwareSource fixed_source = fixed.source();
  CHECK(guc.fetch(&fixed_source, ggtt, kFloor, kTop) == UcFetchResult::Ok && guc.image_error() == UcImageError::None);
  // Memory failures leave the state as it was.
  UcFirmware other(arena, UcFirmwareKind::Guc);
  other.select(kTgl, false);
  ggtt.fail_after(0);
  CHECK(other.fetch(&fixed_source, ggtt, kFloor, kTop) == UcFetchResult::OutOfMemory && other.state() == UcFirmwareState::Selected);
  ggtt.fail_after(-1);
  ggtt.below_floor = true;
  CHECK(other.fetch(&fixed_source, ggtt, kFloor, kTop) == UcFetchResult::OutOfMemory);
  ggtt.below_floor = false;
  const uint64_t heap = arena.live_heap_allocations();
  arena.fail_after(0);
  CHECK(other.fetch(&fixed_source, ggtt, kFloor, kTop) == UcFetchResult::Missing);   // the source cannot hand the file over
  arena.clear_failures();
  CHECK(arena.live_heap_allocations() == heap);
  CHECK(other.fetch(&fixed_source, ggtt, kFloor, kTop) == UcFetchResult::Ok);
  CHECK(ggtt.live() == 2);
}

void test_huc_and_gsc() {
  DmaArena arena;
  FakeIntelUcGgtt ggtt;
  Files files;
  files.add("i915/mtl_huc_gsc.bin", make_huc_cpd());
  files.add("i915/mtl_gsc_1.bin", make_gsc());
  MemoryFirmwareSource source = files.source();
  UcFirmware huc(arena, UcFirmwareKind::Huc);
  huc.select(kMtlMedia, false);
  CHECK(huc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok);
  CHECK(huc.huc().format == UcHucFormat::CpdWithCss && huc.release_version().major == 8);
  UcUpload upload;
  CHECK(huc.upload(&upload) && upload.css.ucode_size == huc.huc().css.ucode_size);
  UcFirmware gsc(arena, UcFirmwareKind::Gsc);
  gsc.select(kMtlMedia, false);
  CHECK(gsc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok);
  CHECK(gsc.release_version().major == 102 && gsc.gsc().security_version == 7 && !gsc.upload(&upload));
  // A HuC of bare code where only a CSS image can be loaded by DMA.
  Files bare;
  bare.add("i915/mtl_huc_gsc.bin", make_huc_cpd(true));
  MemoryFirmwareSource bare_source = bare.source();
  UcFirmware code_only(arena, UcFirmwareKind::Huc);
  code_only.select(kMtlMedia, false);
  CHECK(code_only.fetch(&bare_source, ggtt, kFloor, kTop) == UcFetchResult::BadImage && code_only.state() == UcFirmwareState::Error);
}

void test_states() {
  DmaArena arena;
  FakeIntelUcGgtt ggtt;
  Files files;
  files.add("i915/tgl_guc_70.bin", make_css());
  MemoryFirmwareSource source = files.source();
  UcFirmware guc(arena, UcFirmwareKind::Guc);
  guc.select(kTgl, false);
  CHECK(!guc.mark_loadable() && !guc.mark_transferred() && !guc.mark_running() && !guc.mark_load_failed());
  CHECK(guc.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok);
  CHECK(!guc.mark_transferred() && !guc.mark_running());
  CHECK(guc.mark_loadable() && guc.state() == UcFirmwareState::Loadable);
  CHECK(!guc.mark_running());
  CHECK(guc.mark_transferred() && guc.state() == UcFirmwareState::Transferred);
  CHECK(guc.mark_running() && guc.state() == UcFirmwareState::Running);
  CHECK(!guc.mark_load_failed() && !guc.mark_loadable());
  guc.guc_was_reset();
  CHECK(guc.state() == UcFirmwareState::Loadable && ggtt.live() == 1);   // the copy stays for the reload
  CHECK(guc.mark_load_failed() && guc.state() == UcFirmwareState::LoadFailed);
  guc.guc_was_reset();
  CHECK(guc.state() == UcFirmwareState::Loadable);
  CHECK(guc.mark_transferred() && guc.mark_load_failed());
  guc.guc_was_reset();
  CHECK(guc.state() == UcFirmwareState::Loadable);
  // A reset does not touch images that were never loaded.
  UcFirmware other(arena, UcFirmwareKind::Guc);
  other.select(kTgl, false);
  other.guc_was_reset();
  CHECK(other.state() == UcFirmwareState::Selected);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(UcFirmwareState::Running); ++s)
    CHECK(StringView(uc_firmware_state_name(static_cast<UcFirmwareState>(s))).size() > 0);
  // select() again gives the copy back.
  guc.select(kTgl, false);
  CHECK(guc.state() == UcFirmwareState::Selected && ggtt.live() == 0);
}

}  // namespace

int main() {
  test_select();
  test_guc_fetch();
  test_versions();
  test_bad_images_and_retry();
  test_huc_and_gsc();
  test_states();
  if (g_failed) {
    printf("IntelUcFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcFirmwareTest: all passed\n");
  return 0;
}
