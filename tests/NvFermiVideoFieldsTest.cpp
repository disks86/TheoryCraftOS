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

// Interlaced H.264 on the Fermi video engines (status file L2: field pictures and MBAFF, NvFermiH264Decoder), with the engines' method
// interface modelled by FakeNvFermiVp.hpp, on the conformance-derived streams of tests/data (field pictures only, frames and fields per
// picture, MBAFF frames, MBAFF frames mixed with fields, memory management on fields):
//  - every picture (a field counts one) goes to the engines with the bytes of its slices, in decoding order;
//  - a field's VP parameters say field and parity; the second field of a pair has the second-field bit and decodes into its first field's
//    slot (and may name it as a reference, which the model allows only then); MBAFF frames carry the MBAFF bit, field pictures never;
//  - every frame comes out in the CPU decoder's display order (the same presentation times), its top field lines with the pixels of the
//    picture that decoded them and its bottom lines with those of the other (one picture for both when it was a frame);
//  - every hardware slot and buffer is given back.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiGpu.hpp"
#include "FakeNvFermi3d.hpp"
#include "FakeNvFermiVp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVideoSessions.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

using namespace hardware;
using namespace hardware::nv_fermi;
using nvfermitest::FakeFermiBar1Window;
using nvfermitest::FakeFermiBoard;
using nvfermitest::FakeFermiVp;

namespace {

std::vector<uint8_t> pattern(uint32_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
  return v;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

std::vector<uint8_t> vuc(uint32_t size, uint32_t length) {
  std::vector<uint8_t> f(size);
  for (uint32_t at = 0; at < size; at += 4) {
    const uint32_t w = at < length ? 0x3000 + at : 0x0badf00d;
    for (uint32_t k = 0; k < 4; ++k) f[at + k] = static_cast<uint8_t>(w >> (8 * k));
  }
  return f;
}

struct Firmware {
  explicit Firmware(uint16_t chipset) {
    char prefix[32];
    snprintf(prefix, sizeof prefix, "nouveau/nv%02x_fuc", chipset);
    const char* const suffix[4] = {"084", "085d", "085c", "086"};
    for (uint32_t i = 0; i < 4; ++i) names[i] = std::string(prefix) + suffix[i];
    const std::vector<uint8_t>* bytes[4] = {&vld, &pdec_data, &pdec_code, &ppp};
    for (uint32_t i = 0; i < 4; ++i) images[i] = {StringView(names[i].c_str()), view(*bytes[i])};
    images[4] = {StringView("nouveau/vuc-h264-0"), view(h264)};
  }
  Firmware(const Firmware&) = delete;
  std::string names[4];
  std::vector<uint8_t> vld = pattern(0x300, 0x10), pdec_data = pattern(0x80, 0x20), pdec_code = pattern(0x200, 0x30), ppp = pattern(0x180, 0x40);
  std::vector<uint8_t> h264 = vuc(0x600, 0x570);
  driver::MemoryFirmwareSource::Image images[5];
  driver::MemoryFirmwareSource all{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 5)};
};

NvFermiVdConfig vd_config(driver::IFirmwareSource* firmware) {
  NvFermiVdConfig c;
  c.bar1_start = kNvfBar1Window + kNvfScanoutBytes;
  c.bar1_bytes = 32ull << 20;
  c.wait_us = 50'000;
  c.firmware = firmware;
  return c;
}

struct Rig {
  Rig() : board(0xc0, 0x06c0), firmware(0xc0) {
    board.with_engines();
    board.host.device = &device;
    config = board.device_config();
    config.firmware = &firmware.all;
    vp.install();
  }
  [[nodiscard]] bool start() {
    if (device.start(config) != NvFermiStatus::Ok) return false;
    vram_before = device.vram_in_use();
    return true;
  }
  FakeFermiBoard board;
  NvFermiDevice device{board.arena, board.bar0, board.time};
  Firmware firmware;
  NvFermiDeviceConfig config;
  FakeFermiVp vp{board};
  FakeFermiBar1Window window{board, device};
  NvFermiVideoCodec codec{board.arena, device, window};
  uint64_t vram_before = 0;
};

std::vector<uint8_t> read_file(const std::string& path) {
  std::vector<uint8_t> data;
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) {
    printf("cannot open %s\n", path.c_str());
    return data;
  }
  uint8_t buffer[4096];
  size_t n = 0;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) data.insert(data.end(), buffer, buffer + n);
  fclose(f);
  return data;
}

// The pictures of an Annex B stream (a field counts one): where each starts (its first slice, first_mb_in_slice 0, or the parameter sets
// in front of it) and the tag the model computes from the bytes the session sends (each slice NAL with the start code it adds).
std::vector<uint64_t> h264_pictures(const std::vector<uint8_t>& s, std::vector<uint32_t>* tags) {
  std::vector<uint64_t> cuts;
  std::vector<uint64_t> starts;
  for (uint64_t i = 0; i + 3 < s.size(); ++i) {
    if (s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1) {
      starts.push_back(i);
      i += 2;
    }
  }
  bool have_slice = false;
  uint32_t tag = 0;
  for (size_t k = 0; k < starts.size(); ++k) {
    const uint64_t nal = starts[k] + 3;
    uint64_t end = k + 1 < starts.size() ? starts[k + 1] : s.size();
    while (k + 1 < starts.size() && end > nal && s[end - 1] == 0) --end;   // (the zero bytes before the next start code are no slice data)
    const uint8_t type = s[nal] & 0x1f;
    const bool slice = type == 1 || type == 5;
    uint64_t cut = starts[k];
    if (cut > 0 && s[cut - 1] == 0) --cut;
    if ((slice && (s[nal + 1] & 0x80) != 0 && have_slice) || (!slice && have_slice)) {
      tags->push_back(tag & 0xff);
      cuts.push_back(cut);
      have_slice = false;
      tag = 0;
    }
    if (cuts.empty()) cuts.push_back(0);
    if (slice) {
      have_slice = true;
      tag += 1;
      for (uint64_t i = nal; i < end; ++i) tag += s[i];
    }
  }
  if (have_slice) tags->push_back(tag & 0xff);
  return cuts;
}

struct Frame {
  int64_t pts = 0;
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> y, u, v;
};

Frame copy_frame(const VideoFrame& f) {
  Frame out;
  out.pts = f.pts_us;
  out.width = f.format.width;
  out.height = f.format.height;
  for (uint32_t row = 0; row < out.height; ++row) out.y.insert(out.y.end(), f.plane[0] + uint64_t{row} * f.stride[0], f.plane[0] + uint64_t{row} * f.stride[0] + out.width);
  for (uint32_t row = 0; row < (out.height + 1) / 2; ++row) {
    out.u.insert(out.u.end(), f.plane[1] + uint64_t{row} * f.stride[1], f.plane[1] + uint64_t{row} * f.stride[1] + (out.width + 1) / 2);
    out.v.insert(out.v.end(), f.plane[2] + uint64_t{row} * f.stride[2], f.plane[2] + uint64_t{row} * f.stride[2] + (out.width + 1) / 2);
  }
  return out;
}

std::vector<int64_t> cpu_order(const std::vector<uint8_t>& s, const std::vector<uint64_t>& cuts) {
  drivertest::DmaArena arena(1ull << 20);
  H264Decoder dec(arena);
  std::vector<int64_t> pts;
  for (size_t k = 0; k < cuts.size(); ++k) {
    const uint64_t a = cuts[k], b = k + 1 < cuts.size() ? cuts[k + 1] : s.size();
    (void)dec.decode(ConstByteView(s.data() + a, b - a), static_cast<int64_t>(k));
    VideoFrame f;
    while (dec.receive(&f)) pts.push_back(f.pts_us);
  }
  dec.flush();
  VideoFrame f;
  while (dec.receive(&f)) pts.push_back(f.pts_us);
  return pts;
}

std::vector<Frame> feed(IVideoDecoder& d, const std::vector<uint8_t>& s, const std::vector<uint64_t>& cuts, uint32_t* refused) {
  std::vector<Frame> frames;
  for (size_t k = 0; k < cuts.size(); ++k) {
    const uint64_t a = cuts[k], b = k + 1 < cuts.size() ? cuts[k + 1] : s.size();
    VideoPacket p;
    p.data = ConstByteView(s.data() + a, b - a);
    p.pts_us = static_cast<int64_t>(k);
    for (int tries = 0; tries < 64; ++tries) {
      const SubmitResult r = d.submit(p);
      if (r == SubmitResult::Accepted) break;
      if (r == SubmitResult::Invalid) {
        ++*refused;
        break;
      }
      VideoFrame f;
      while (d.receive(&f)) frames.push_back(copy_frame(f));
    }
    VideoFrame f;
    while (d.receive(&f)) frames.push_back(copy_frame(f));
  }
  d.flush();
  VideoFrame f;
  while (d.receive(&f)) frames.push_back(copy_frame(f));
  return frames;
}

// The lines of one field (parity 0 top, 1 bottom) carry the model's pattern of `tag` (frame coordinates: no cropping in these streams).
bool field_has_tag(const Frame& f, uint32_t tag, uint32_t parity) {
  for (uint32_t y = parity; y < f.height; y += 2) {
    for (uint32_t x = 0; x < f.width; ++x) {
      if (f.y[uint64_t{y} * f.width + x] != static_cast<uint8_t>(tag + x + 3 * y)) return false;
    }
  }
  const uint32_t cw = (f.width + 1) / 2;
  for (uint32_t y = parity; y < (f.height + 1) / 2; y += 2) {
    for (uint32_t x = 0; x < cw; ++x) {
      if (f.u[uint64_t{y} * cw + x] != static_cast<uint8_t>(tag * 2 + x) || f.v[uint64_t{y} * cw + x] != static_cast<uint8_t>(tag * 3 + y)) return false;
    }
  }
  return true;
}

constexpr uint32_t kFieldPic = 1u << 5, kBottom = 1u << 6, kSecond = 1u << 7, kMbaff = 1u << 0;

void stream(const char* name, bool expect_fields, bool expect_mbaff) {
  const std::vector<uint8_t> s = read_file(std::string("tests/data/") + name);
  CHECK(!s.empty());
  std::vector<uint32_t> tags;
  const std::vector<uint64_t> cuts = h264_pictures(s, &tags);
  const std::vector<int64_t> order = cpu_order(s, cuts);
  CHECK(tags.size() >= 2 && !order.empty());
  Rig rig;
  CHECK(rig.start());
  CHECK(rig.codec.initialize(vd_config(&rig.firmware.all)));
  DecoderConfig c;
  c.codec = VideoCodec::H264;
  c.output = PixelFormat::I420;
  UniquePointer<IVideoDecoder> d = rig.codec.create_decoder(c);
  CHECK(d);
  if (!d) return;
  NvFermiH264Decoder& h = static_cast<NvFermiH264Decoder&>(*d);
  uint32_t refused = 0;
  const std::vector<Frame> frames = feed(*d, s, cuts, &refused);
  CHECK(refused == 0 && d->statistics().errors == 0);
  CHECK(h.pictures_decoded() == tags.size());
  CHECK(rig.vp.errors == 0 && rig.vp.out_of_order == 0 && rig.vp.runs.size() == tags.size());
  // The runs: their bytes, field and parity bits, pairs in one slot, MBAFF only on frames.
  std::vector<std::pair<uint32_t, uint32_t>> expected;   // (top tag, bottom tag) of each frame made
  bool fields = false, mbaff = false;
  for (size_t k = 0; k < rig.vp.runs.size() && k < tags.size(); ++k) {
    const nvfermitest::FakeFermiVpRun& r = rig.vp.runs[k];
    CHECK(r.tag == tags[k]);
    const bool field = (r.h264_flags & kFieldPic) != 0;
    fields |= field;
    mbaff |= (r.h264_flags & kMbaff) != 0;
    if (field) CHECK((r.h264_flags & kMbaff) == 0);
    if (!field) {
      CHECK((r.h264_flags & (kBottom | kSecond)) == 0);
      expected.push_back({r.tag, r.tag});
      continue;
    }
    if ((r.h264_flags & kSecond) == 0) continue;   // a first field: its frame is complete with the second
    CHECK(k > 0);
    if (k == 0) continue;
    const nvfermitest::FakeFermiVpRun& first = rig.vp.runs[k - 1];
    CHECK((first.h264_flags & kFieldPic) != 0 && (first.h264_flags & kSecond) == 0);
    CHECK(((first.h264_flags ^ r.h264_flags) & kBottom) != 0 && first.target == r.target);
    const bool bottom_second = (r.h264_flags & kBottom) != 0;
    expected.push_back(bottom_second ? std::make_pair(first.tag, r.tag) : std::make_pair(r.tag, first.tag));
  }
  CHECK(fields == expect_fields && mbaff == expect_mbaff);
  // The frames: the CPU decoder's display order, each field with the pixels of its picture.
  CHECK(frames.size() == order.size() && frames.size() == expected.size());
  std::vector<std::pair<uint32_t, uint32_t>> seen;
  for (size_t k = 0; k < frames.size(); ++k) {
    const Frame& f = frames[k];
    if (k < order.size()) CHECK(f.pts == order[k]);
    if (f.height < 2 || f.width < 1) {
      CHECK(false);
      continue;
    }
    const uint32_t top = f.y[0], bottom = static_cast<uint8_t>(f.y[f.width] - 3);
    CHECK(field_has_tag(f, top, 0) && field_has_tag(f, bottom, 1));
    seen.push_back({top, bottom});
  }
  std::sort(expected.begin(), expected.end());
  std::sort(seen.begin(), seen.end());
  CHECK(seen == expected);
  if (getenv("NVF_VERBOSE") != nullptr) printf("%s: %zu pictures, %zu frames\n", name, tags.size(), frames.size());
  d.reset();
  CHECK(rig.device.vram_in_use() == rig.vram_before);
}

}  // namespace

int main() {
  stream("h264_fields_cavlc.h264", true, false);
  stream("h264_fields_mmco.h264", true, false);
  stream("h264_picaff_cabac.h264", true, false);
  stream("h264_mbaff_cavlc.h264", false, true);
  stream("h264_mbaff_ci.h264", false, true);
  stream("h264_paff_mbaff_cabac.h264", true, true);
  return nvfermitest::report("NvFermiVideoFieldsTest");
}
