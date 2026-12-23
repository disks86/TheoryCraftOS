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

// Late binding (GuCHuC/IntelUcLateBind; docs/Hardware/Intel/GuCHuC.GscServices.md 3): the file name, the flash partition table checks with
// every truncation and bit flip, loading with the fan count, the version 1 and version 2 pushes (chunking and its flags) against the CSC
// model, the busy retries, the 20 s wait for the component, every reply check and allocation failure.
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcImages.hpp"
#include "FakeIntelUcServices.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLateBind.hpp"

using namespace hardware::intel_uc;
using namespace hardware::driver;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
const char* const kName = "xe/fan_control_8086_e20b_8086_1100.bin";

void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// A flash partition table: 32-byte header, 32-byte entries, then the LTES partition (a CPD with LTES.man), padded to `pad_to`.
Bytes make_fpt(bool with_ltes = true, bool with_manifest = true, uint32_t entries_before = 1, size_t pad_to = 0) {
  const uint32_t entries = entries_before + (with_ltes ? 1 : 0);
  Bytes f;
  put32(f, 0, 0x54504624);
  put32(f, 4, entries);
  f.resize(32, 0);
  f[8] = 0x20;   // header version
  f[9] = 0x10;   // entry version
  f[10] = 32;    // header length
  const size_t partition_at = 32 + 32 * entries;
  std::vector<CpdEntrySpec> cpd_entries;
  if (with_manifest) cpd_entries.push_back({"LTES.man", make_manifest(1, 2, 3, 4)});
  cpd_entries.push_back({"payload", Bytes(64, 0x5A)});
  const Bytes cpd = make_cpd(cpd_entries, 0x5345544C);
  for (uint32_t i = 0; i < entries; ++i) {
    const size_t e = 32 + 32 * i;
    f.resize(e + 32, 0);
    const bool ltes = with_ltes && i == entries - 1;
    const char* name = ltes ? "LTES" : "OTHR";
    for (int c = 0; c < 4; ++c) f[e + c] = static_cast<uint8_t>(name[c]);
    put32(f, e + 8, ltes ? static_cast<uint32_t>(partition_at) : 0);
    put32(f, e + 12, ltes ? static_cast<uint32_t>(cpd.size()) : 0);
  }
  f.resize(partition_at, 0);
  f.insert(f.end(), cpd.begin(), cpd.end());
  if (pad_to > f.size()) {
    // Grow the partition so that it still ends at the end of the file.
    const size_t extra = pad_to - f.size();
    f.resize(pad_to, 0);
    put32(f, 32 + 32 * (entries - 1) + 12, static_cast<uint32_t>(cpd.size() + extra));
  }
  return f;
}

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, Bytes bytes) {
    names.emplace_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
  }
  MemoryFirmwareSource source() const { return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size())); }
};

void test_names_and_parse() {
  UcLateBindName name;
  CHECK(uc_late_bind_file_name(UcLateBindType::FanControl, 0xE20B, 0x8086, 0x1100, &name) && name.view().equals(StringView(kName)));
  CHECK(uc_late_bind_file_name(UcLateBindType::FanControl, 0x0001, 0x00AB, 0xFFFF, &name) &&
        name.view().equals(StringView("xe/fan_control_8086_0001_00ab_ffff.bin")));
  CHECK(!uc_late_bind_file_name(UcLateBindType::Ocode, 1, 2, 3, &name));

  const Bytes good = make_fpt();
  UcLateBindImage image;
  CHECK(uc_parse_late_bind(ConstByteView(good.data(), good.size()), &image) == UcImageError::None);
  CHECK(image.version == (UcVersion{1, 2, 3, 4}) && image.ltes_offset == 32 + 64 && image.ltes_offset + image.ltes_size == good.size());
  CHECK(uc_parse_late_bind(ConstByteView(make_fpt(false).data(), make_fpt(false).size()), &image) == UcImageError::MissingPartition);
  {
    const Bytes f = make_fpt(true, false);
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::MissingEntry);
  }
  {
    Bytes f = good;
    f[10] = 31;
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::BadLayout);
    f = good;
    f[0] ^= 1;
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::BadLayout);
    f = good;
    put32(f, 4, 0x08000000);   // an entry table far beyond the file
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::Truncated);
    f = good;
    put32(f, 32 + 32 + 12, 0xFFFFFFF0u);   // LTES length beyond the file
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::Truncated);
    f = good;
    put32(f, 32 + 32 + 8, 0xFFFFFF00u);    // LTES offset beyond the file
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::Truncated);
    f = good;
    f[32 + 64] ^= 0x10;                    // the CPD marker
    CHECK(uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image) == UcImageError::BadCpd);
  }
  // Every truncated prefix fails; every bit flip is handled without reading outside the file, and the checked fields reject.
  for (size_t n = 0; n < good.size(); ++n) {
    Bytes cut(good.begin(), good.begin() + static_cast<long>(n));
    const UcImageError error = uc_parse_late_bind(ConstByteView(cut.data(), cut.size()), &image);
    CHECK(error != UcImageError::None);
  }
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    Bytes f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const UcImageError error = uc_parse_late_bind(ConstByteView(f.data(), f.size()), &image);
    const size_t byte = bit / 8;
    const bool checked = byte < 4 || (byte >= 64 && byte < 68);   // the FPT marker and the LTES name
    if (checked) CHECK(error != UcImageError::None);
  }
  for (uint32_t s = 0; s <= 25; ++s) CHECK(uc_late_bind_status_name(s)[0] != '\0');
  CHECK(std::strcmp(uc_late_bind_status_name(0x80000001u), "IP-specific error") == 0);
  for (int s = 0; s <= static_cast<int>(UcLateBindStatus::MtuTooSmall); ++s) CHECK(uc_late_bind_status_name(static_cast<UcLateBindStatus>(s))[0] != '?');
}

void test_reply_parsers() {
  // v1: header alone with a result; the full reply; truncations.
  const Bytes header_only = {0x30, 0x92, 0, 7};
  uint8_t result = 0;
  uint32_t status = 99;
  CHECK(uc_late_bind_read_v1(ConstByteView(header_only.data(), 4), &result, &status) && result == 7 && status == 99);
  Bytes full = {0x30, 0x92, 0, 0};
  for (uint32_t v : {1u, 0u, 0u, 5u}) svc_put32(full, v);
  CHECK(uc_late_bind_read_v1(ConstByteView(full.data(), full.size()), &result, &status) && result == 0 && status == 5);
  for (size_t n = 0; n < full.size(); ++n) CHECK(!uc_late_bind_read_v1(ConstByteView(full.data(), n), &result, &status));
  Bytes other = full;
  other[0] = 0x31;
  CHECK(!uc_late_bind_read_v1(ConstByteView(other.data(), other.size()), &result, &status));
  other = full;
  other[1] = 0x12;
  CHECK(!uc_late_bind_read_v1(ConstByteView(other.data(), other.size()), &result, &status));
  // v2.
  Bytes v2;
  svc_put32(v2, 1);
  v2.insert(v2.end(), {1, 0, 0, 0});
  svc_put32(v2, 0);
  for (uint32_t v : {1u, 0u, 0u}) svc_put32(v2, v);
  CHECK(uc_late_bind_read_v2(ConstByteView(v2.data(), v2.size()), &status) && status == 0);
  for (size_t n = 0; n < v2.size(); ++n) CHECK(!uc_late_bind_read_v2(ConstByteView(v2.data(), n), &status));
  Bytes failure(v2.begin(), v2.begin() + 12);
  failure[8] = 6;
  CHECK(uc_late_bind_read_v2(ConstByteView(failure.data(), failure.size()), &status) && status == 6);
  Bytes not_response = v2;
  not_response[4] = 0;
  CHECK(!uc_late_bind_read_v2(ConstByteView(not_response.data(), not_response.size()), &status));
  // Request bytes, v1 and v2.
  uint8_t buf[64];
  const uint8_t payload[3] = {7, 8, 9};
  ByteWriter w1{ByteView(buf)};
  CHECK(uc_late_bind_write_v1(w1, UcLateBindType::FanControl, 0, ConstByteView(payload)) && w1.position() == 27);
  const uint8_t want1[27] = {0x30, 0x12, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 7, 8, 9};
  CHECK(std::memcmp(buf, want1, 27) == 0);
  ByteWriter w2{ByteView(buf)};
  CHECK(uc_late_bind_write_v2(w2, UcLateBindType::FanControl, 6, 100, ConstByteView(payload)) && w2.position() == 31);
  const uint8_t want2[31] = {1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0, 3, 0, 0, 0, 7, 8, 9};
  CHECK(std::memcmp(buf, want2, 31) == 0);
}

struct Rig {
  FakeDriverTime time;
  DmaArena arena;
  FakePcode pcode;
  FakeLateBindMei mei{time};
  Files files;
  UcLateBind lb{arena};
  UcLateBindStatus load(Bytes file) {
    files.add(kName, std::move(file));
    MemoryFirmwareSource source = files.source();
    return lb.load_fan_control(source, pcode, 0xE20B, 0x8086, 0x1100);
  }
};

void test_load() {
  {
    Rig r;
    r.pcode.fans = 0;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::NotApplicable && !r.lb.loaded() && r.lb.fan_count() == 0);
  }
  {
    Rig r;
    r.pcode.fails = true;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::NotApplicable && !r.lb.loaded());
  }
  {
    Rig r;
    MemoryFirmwareSource empty{ArrayView<const MemoryFirmwareSource::Image>()};
    CHECK(r.lb.load_fan_control(empty, r.pcode, 0xE20B, 0x8086, 0x1100) == UcLateBindStatus::NoFile && !r.lb.loaded());
    CHECK(r.lb.push(r.mei, r.time) == UcLateBindStatus::NotLoaded && r.mei.sent.empty());
  }
  {
    Rig r;
    CHECK(r.load(make_fpt(true, true, 1, 4097)) == UcLateBindStatus::TooLarge && !r.lb.loaded());
  }
  {
    Rig r;
    CHECK(r.load(make_fpt(true, true, 1, 4096)) == UcLateBindStatus::Ok && r.lb.loaded());
  }
  {
    Rig r;
    CHECK(r.load(make_fpt(false)) == UcLateBindStatus::BadImage && r.lb.image_error() == UcImageError::MissingPartition && !r.lb.loaded());
  }
  {
    Rig r;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.version() == (UcVersion{1, 2, 3, 4}) && r.lb.fan_count() == 2);
    CHECK(r.pcode.violations.empty());
  }
}

void test_push() {
  // Version 2 in chunks of MTU - 28 bytes, each answered before the next.
  {
    Rig r;
    const Bytes file = make_fpt(true, true, 1, 1000);
    CHECK(r.load(file) == UcLateBindStatus::Ok);
    CHECK(r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok);
    CHECK(r.mei.sent.size() == 3 && r.mei.sent[0].size() == 512 && r.mei.sent[2].size() == 28 + 1000 - 2 * 484);
    CHECK(r.mei.assembled == file && r.mei.violations.empty());
    // Pushed again after resume.
    r.mei.assembled.clear();
    CHECK(r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok && r.mei.sent.size() == 6 && r.mei.assembled == file);
  }
  // One chunk: first and last together.
  {
    Rig r;
    r.mei.mtu_v2 = 4096 + 28;
    const Bytes file = make_fpt(true, true, 1, 4096);
    CHECK(r.load(file) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok);
    CHECK(r.mei.sent.size() == 1 && svc_get32(r.mei.sent[0].data() + 12) == 6 && r.mei.assembled == file && r.mei.violations.empty());
  }
  // Version 1: one MKHI message.
  {
    Rig r;
    r.mei.v2 = false;
    const Bytes file = make_fpt();
    CHECK(r.load(file) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok);
    CHECK(r.mei.sent.size() == 1 && r.mei.sent[0].size() == 24 + file.size() && r.mei.assembled == file && r.mei.violations.empty());
    r.mei.mtu_v1 = static_cast<uint32_t>(23 + file.size());
    Rig small;
    small.mei.v2 = false;
    small.mei.mtu_v1 = 100;
    CHECK(small.load(file) == UcLateBindStatus::Ok && small.lb.push(small.mei, small.time) == UcLateBindStatus::MtuTooSmall);
  }
  {
    Rig r;
    r.mei.mtu_v2 = 28;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::MtuTooSmall && r.mei.sent.empty());
  }
  // Busy: retried 200 ms apart, up to 30 times.
  {
    Rig r;
    r.mei.busy_sends = 5;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok);
    CHECK(r.mei.send_times.size() == 6 && r.mei.send_times[5] - r.mei.send_times[0] == 5 * 200'000);
  }
  {
    Rig r;
    r.mei.busy_sends = 1000;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Busy && r.mei.send_times.size() == 30);
    CHECK(r.lb.push(r.mei, r.time) == UcLateBindStatus::NotLoaded && r.mei.send_times.size() == 30);   // given up for this boot
    // A new load starts over.
    r.mei.busy_sends = 0;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok);
  }
  // The component appears late, or never.
  {
    Rig r;
    r.mei.bound_after_us = 5'000'000;
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Ok && r.time.now_us() >= 5'000'000);
  }
  {
    Rig r;
    r.mei.bound_after_us = 30'000'000;
    const uint64_t start = r.time.now_us();
    CHECK(r.load(make_fpt()) == UcLateBindStatus::Ok && r.lb.push(r.mei, r.time) == UcLateBindStatus::Unavailable);
    CHECK(r.time.now_us() - start >= 20'000'000 && r.time.now_us() - start < 20'200'000 && r.mei.sent.empty());
  }
  // Failures that end pushing for this boot.
  for (int f = 0; f < 9; ++f) {
    Rig r;
    UcLateBindStatus want = UcLateBindStatus::Ok;
    uint32_t firmware = 0;
    switch (f) {
      case 0: r.mei.status = 5, want = UcLateBindStatus::FirmwareStatus, firmware = 5; break;
      case 1: r.mei.status = 10, r.mei.header_only = true, want = UcLateBindStatus::FirmwareStatus, firmware = 10; break;
      case 2: r.mei.not_response = true, want = UcLateBindStatus::BadReply; break;
      case 3: r.mei.wrong_command = true, want = UcLateBindStatus::BadReply; break;
      case 4: r.mei.receive_timeout = true, want = UcLateBindStatus::TransportError; break;
      case 5: r.mei.send_error = true, want = UcLateBindStatus::TransportError; break;
      case 6: r.mei.v2 = false, r.mei.mkhi_result = 3, r.mei.header_only = true, want = UcLateBindStatus::FirmwareStatus, firmware = 3; break;
      case 7: r.mei.v2 = false, r.mei.status = 0x80000002u, want = UcLateBindStatus::FirmwareStatus, firmware = 0x80000002u; break;
      case 8: r.mei.status = 6, r.mei.fail_chunk = 1, want = UcLateBindStatus::FirmwareStatus, firmware = 6; break;
    }
    CHECK(r.load(make_fpt(true, true, 1, 1000)) == UcLateBindStatus::Ok);
    CHECK(r.lb.push(r.mei, r.time) == want);
    if (firmware) CHECK(r.lb.firmware_status() == firmware);
    if (f == 8) CHECK(r.mei.sent.size() == 2);   // nothing after the failed chunk
    CHECK(r.lb.push(r.mei, r.time) == UcLateBindStatus::NotLoaded);
  }
}

void test_allocation_failures() {
  for (uint32_t n = 0;; ++n) {
    Rig r;
    r.arena.fail_after(n);
    UcLateBindStatus status = r.load(make_fpt(true, true, 1, 1000));
    if (status == UcLateBindStatus::Ok) status = r.lb.push(r.mei, r.time);
    r.arena.clear_failures();
    if (status == UcLateBindStatus::Ok) {
      CHECK(r.mei.assembled.size() == 1000);
      break;
    }
    CHECK(status == UcLateBindStatus::NoFile || status == UcLateBindStatus::OutOfMemory);
    if (n > 50) {
      CHECK(false);
      break;
    }
  }
}

}  // namespace

int main() {
  test_names_and_parse();
  test_reply_parsers();
  test_load();
  test_push();
  test_allocation_failures();
  if (g_failed) {
    printf("IntelUcLateBindTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcLateBindTest: all passed\n");
  return 0;
}
