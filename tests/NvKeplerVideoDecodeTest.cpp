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

// The VP5 decode pipeline (status file L3) on a whole NvKeplerDevice: the board model of NvKeplerDeviceAuxTest with its three video
// falcons running NVIDIA's (stand-in) firmware, FakeNvKeplerHost running the core's three channels while the driver waits (the BAR1
// pages of the core's VRAM synced both ways, as NvKeplerGraphicsDeviceTest does), and FakeNvKeplerVp standing in for the firmware's
// protocol. Checked: the core's bring-up (three channels on the MSVLD, MSPDEC and MSPPP runlists, the class bound on subchannel 2, the
// release-only probe answered); H.264 streams with B frames and with field pictures decoded through the codec device in the order the CPU
// decoder gives (the same timestamps in the same order), every picture's references holding the pictures (order counts) the DPB says,
// each output frame carrying the order counts of its two fields in its two field rows, BSP before VP before PPP for every picture (host
// acquires), every buffer of kind 0xfe; close and reopen under a session (pictures in between grey and counted, decoding again from
// the next IDR picture); an engine that stops answering (the core is lost, pictures grey); refusals (no firmware, a configuration out of
// range, codecs and encoders not offered); nothing left allocated.
#include <stdio.h>
#include <string.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFalcon.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVdRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoDecode.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::DecoderConfig;
using hardware::PixelFormat;
using hardware::SubmitResult;
using hardware::VideoCodec;
using hardware::VideoFrame;
using hardware::VideoPacket;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFalcon;
using nvktest::FakeNvKeplerFecs;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVp;
using nvktest::FakeNvKeplerVram;
using namespace nvkvd;

namespace {

// The access units of an Annex B stream: a new one at a slice with first_mb_in_slice 0 (its first bit set), or at a parameter set,
// SEI or delimiter after a slice.
std::vector<std::vector<uint8_t>> access_units(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 < d.size(); ++i)
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) starts.push_back(i);
  std::vector<std::vector<uint8_t>> out;
  size_t begin = starts.empty() ? d.size() : starts[0];
  bool has_slice = false;
  for (size_t k = 0; k < starts.size(); ++k) {
    const size_t at = starts[k];
    const int type = d[at + 3] & 31;
    const bool slice = type == 1 || type == 5;
    const bool first = slice && at + 4 < d.size() && (d[at + 4] & 0x80) != 0;
    if (at != begin && has_slice && (first || type == 6 || type == 7 || type == 8 || type == 9)) {
      out.emplace_back(d.begin() + static_cast<long>(begin), d.begin() + static_cast<long>(at));
      begin = at;
      has_slice = false;
    }
    has_slice = has_slice || slice;
  }
  if (begin < d.size()) out.emplace_back(d.begin() + static_cast<long>(begin), d.end());
  return out;
}

// The CPU decoder's output order (timestamps) and frame sizes.
std::vector<int64_t> software_order(DmaArena& arena, const std::vector<std::vector<uint8_t>>& aus, uint32_t* width, uint32_t* height) {
  std::vector<int64_t> order;
  hardware::H264Decoder dec(arena);
  auto take = [&] {
    VideoFrame f;
    while (dec.receive(&f)) {
      order.push_back(f.pts_us);
      *width = f.format.width;
      *height = f.format.height;
    }
  };
  int64_t pts = 0;
  for (const auto& au : aus) {
    take();
    (void)dec.decode(ConstByteView(au.data(), au.size()), pts);
    pts += 1000;
    take();
  }
  dec.flush();
  take();
  return order;
}

// A decoded frame's field order counts: the first four luma bytes of its top and bottom rows (FakeNvKeplerVp's mark).
std::pair<int32_t, int32_t> field_pocs(const VideoFrame& f) {
  auto at = [&](uint32_t row) {
    const uint8_t* p = f.plane[0] + uint64_t{row} * f.stride[0];
    return static_cast<int32_t>(p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24);
  };
  return {at(0), at(1)};
}

struct Decoded {
  std::vector<int64_t> pts;
  std::vector<std::pair<int32_t, int32_t>> pocs;
  int grey = 0, unmarked = 0;
};

void take(hardware::IVideoDecoder& dec, Decoded* out) {
  VideoFrame f;
  while (dec.receive(&f)) {
    out->pts.push_back(f.pts_us);
    if (f.plane[0][4] == 128 && f.plane[0][f.stride[0] + 4] == 128) {
      ++out->grey;
      out->pocs.emplace_back(0, 0);
      continue;
    }
    const std::pair<int32_t, int32_t> poc = field_pocs(f);
    out->pocs.push_back(poc);
    // Every other byte of a row carries the value of its field's order count (rows alternate between the fields), chroma too.
    bool marked = true;
    for (uint32_t y = 0; y < f.format.height; ++y) {
      const uint8_t v = FakeNvKeplerVp::value((y & 1) ? poc.second : poc.first);
      const uint8_t* row = f.plane[0] + uint64_t{y} * f.stride[0];
      for (uint32_t x = (y < 2 ? 4 : 0); x < f.format.width; ++x) marked = marked && row[x] == v;
    }
    for (uint32_t y = 0; y < f.format.height / 2; ++y) {
      const uint8_t v = FakeNvKeplerVp::value((y & 1) ? poc.second : poc.first);
      const uint8_t* row = f.plane[1] + uint64_t{y} * f.stride[1];
      marked = marked && row[0] == static_cast<uint8_t>(v ^ 0x5a) && row[1] == static_cast<uint8_t>(v ^ 0x3c);
    }
    if (!marked) ++out->unmarked;
  }
}

Decoded run_stream(hardware::IVideoDecoder& dec, const std::vector<std::vector<uint8_t>>& aus, size_t first = 0, size_t count = SIZE_MAX) {
  Decoded out;
  int64_t pts = static_cast<int64_t>(first) * 1000;
  for (size_t i = first; i < aus.size() && i - first < count; ++i) {
    VideoPacket packet;
    packet.data = ConstByteView(aus[i].data(), aus[i].size());
    packet.pts_us = pts;
    for (int tries = 0; tries < 64; ++tries) {
      const SubmitResult r = dec.submit(packet);
      if (r != SubmitResult::Full) break;
      take(dec, &out);
    }
    pts += 1000;
    take(dec, &out);
  }
  dec.flush();
  take(dec, &out);
  return out;
}

void bring_up() {
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  CHECK(!rig.core->is_open() && std::string(rig.core->status()) == "not open");
  CHECK(rig.core->open(rig.device, vd_config()));
  if (!rig.core->is_open()) printf("  open: %s\n", rig.core->status());
  CHECK(std::string(rig.core->status()) == "ready" && rig.core->generation() == 1);
  // One channel on each video runlist (kepler_board: MSVLD 3, MSPDEC 4, MSPPP 5), its class on subchannel 2, the probe answered.
  CHECK(rig.gpu.vp.probes == 3 && rig.gpu.errors() == 0);
  CHECK((rig.gpu.classes == std::vector<uint32_t>{0x95b1, 0x95b2, 0x90b3}));
  CHECK(rig.core->channel(NvKeplerVpStage::Bsp)->runlist() == 3 && rig.core->channel(NvKeplerVpStage::Vp)->runlist() == 4 &&
        rig.core->channel(NvKeplerVpStage::Ppp)->runlist() == 5);
  CHECK(rig.core->open(rig.device, vd_config()));   // open already: nothing happens
  CHECK(rig.core->generation() == 1);
  // Areas: kind 0xfe in VRAM, big-page aligned; refused past the range.
  {
    NvKeplerVdCore::Lease lease(*rig.core);
    NvKeplerVdArea a;
    CHECK(rig.core->allocate(0x1234, true, a) && a.bytes == 0x20000 && a.vram >= kRangeStart && a.cpu.size() == a.bytes);
    NvKeplerVdArea huge;
    CHECK(!rig.core->allocate(kRangeBytes, false, huge) && !huge.valid());
    rig.core->release(a);
    CHECK(!a.valid());
  }
  rig.core->close();
  CHECK(!rig.core->is_open() && std::string(rig.core->status()) == "closed");
  CHECK(rig.core->channel(NvKeplerVpStage::Bsp) == nullptr);
  CHECK(rig.board.arena.live_heap_allocations() == rig.after_device);
  // Opened again: a new generation.
  CHECK(rig.core->open(rig.device, vd_config()) && rig.core->generation() == 2);
  rig.core->close();
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

void refusals() {
  {
    Rig rig(false);   // no video firmware: the falcons stay off
    if (!rig.start()) {
      CHECK(false);
      return;
    }
    CHECK(!rig.core->open(rig.device, vd_config()));
    CHECK(std::string(rig.core->status()) == "a video engine does not run (no firmware)");
    rig.gpu.core = nullptr;
    rig.core.reset();
    rig.device.stop();
    CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
  }
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  NvKeplerVdConfig c = vd_config();
  c.vram_bytes = 8 * kMiB;
  CHECK(!rig.core->open(rig.device, c) && std::string(rig.core->status()) == "configuration out of range");
  c = vd_config();
  c.vram_start += 0x1000;
  CHECK(!rig.core->open(rig.device, c));
  c = vd_config();
  c.vram_start = 120 * kMiB;   // reaches the instance heap at the top of VRAM
  CHECK(!rig.core->open(rig.device, c));
  c = vd_config();
  c.push_words = 16;
  CHECK(!rig.core->open(rig.device, c));
  CHECK(rig.board.arena.live_heap_allocations() == rig.after_device);
  // The codec device offers H.264, MPEG-1/2 and VC-1 decode, no encode.
  CHECK(rig.core->open(rig.device, vd_config()));
  NvKeplerVideoCodec codec(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
  CHECK(codec.can_decode(VideoCodec::H264) && codec.can_decode(VideoCodec::Mpeg2) && codec.can_decode(VideoCodec::Vc1));
  CHECK(!codec.can_decode(VideoCodec::Vp9) && !codec.can_decode(VideoCodec::Hevc) && !codec.can_encode(VideoCodec::H264));
  CHECK(codec.info().max_width == 4032 && codec.info().max_height == 4080 && codec.initialize());
  DecoderConfig dc;
  dc.codec = VideoCodec::Vp9;
  CHECK(!codec.create_decoder(dc));
  dc.codec = VideoCodec::H264;
  dc.width = 4096;
  CHECK(!codec.create_decoder(dc));
  dc.width = 0;
  dc.output = PixelFormat::P010;
  CHECK(!codec.create_decoder(dc));
  hardware::EncoderConfig ec;
  ec.codec = VideoCodec::H264;
  CHECK(!codec.create_encoder(ec));
  hardware::PciAddress where{};
  CHECK(codec.gpu_location(&where) && where.bus == 1 && codec.gpu_memory_bytes() == 128 * kMiB);
  CHECK(std::string(codec.firmware_status()) == "NVIDIA video firmware running");
  codec.shutdown();
  CHECK(!codec.initialize() && !rig.core->is_open());
  dc.output = PixelFormat::Nv12;
  CHECK(!codec.create_decoder(dc));   // closed
  rig.gpu.core = nullptr;
  rig.core.reset();
}

void decode_stream(const char* name, bool fields) {
  const std::vector<uint8_t> file = read_file((std::string("tests/data/") + name).c_str());
  CHECK(!file.empty());
  if (file.empty()) return;
  const std::vector<std::vector<uint8_t>> aus = access_units(file);
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  uint32_t width = 0, height = 0;
  const std::vector<int64_t> reference = software_order(rig.board.arena, aus, &width, &height);
  CHECK(rig.core->open(rig.device, vd_config()));
  std::optional<NvKeplerVideoCodec> holder;
  holder.emplace(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
  NvKeplerVideoCodec& codec = *holder;
  DecoderConfig dc;
  dc.codec = VideoCodec::H264;
  dc.output = PixelFormat::Nv12;
  {
    UniquePointer<hardware::IVideoDecoder> dec = codec.create_decoder(dc);
    CHECK(static_cast<bool>(dec));
    if (!dec) return;
    const Decoded got = run_stream(*dec, aus);
    if (got.pts != reference) printf("  %s: %zu frames, the CPU decoder %zu\n", name, got.pts.size(), reference.size());
    CHECK(!reference.empty() && got.pts == reference);
    CHECK(got.grey == 0 && got.unmarked == 0);
    CHECK(dec->output_format().width == width && dec->output_format().height == height);
    const FakeNvKeplerVp& vp = rig.gpu.vp;
    if (vp.missing_references || vp.bad_references || vp.order_errors || vp.slice_mismatches || vp.bad_streams || vp.wrong_kind ||
        vp.missing_fields || vp.unknown)
      printf("  %s: refs missing %d bad %d, order %d, slices %d, streams %d, kind %d, fields %d, unknown %d\n", name, vp.missing_references,
             vp.bad_references, vp.order_errors, vp.slice_mismatches, vp.bad_streams, vp.wrong_kind, vp.missing_fields, vp.unknown);
    CHECK(vp.missing_references == 0 && vp.bad_references == 0 && vp.order_errors == 0 && vp.slice_mismatches == 0);
    CHECK(vp.bad_streams == 0 && vp.wrong_kind == 0 && vp.missing_fields == 0 && vp.unknown == 0 && rig.gpu.errors() == 0);
    CHECK(vp.bsp_jobs == vp.vp_jobs && vp.ppp_jobs == static_cast<int>(reference.size()));
    printf("  %s: %zu frames, %d VP jobs, %d reference fields checked\n", name, reference.size(), vp.vp_jobs, vp.references_checked);
    CHECK(vp.references_checked > vp.vp_jobs);   // P and B pictures with their references
    const NvKeplerH264Decoder& h = static_cast<const NvKeplerH264Decoder&>(*dec);
    CHECK(h.pictures_failed() == 0 && h.error_reports() == 0 && h.pictures_decoded() == static_cast<uint64_t>(vp.vp_jobs));
    CHECK(dec->statistics().errors == 0 && dec->statistics().frames == reference.size());
    // Display order: within each run between IDR pictures (order count 0) the counts rise.
    bool rising = true;
    for (size_t i = 1; i < got.pocs.size(); ++i) {
      const int32_t a = got.pocs[i - 1].first < got.pocs[i - 1].second ? got.pocs[i - 1].first : got.pocs[i - 1].second;
      const int32_t b = got.pocs[i].first < got.pocs[i].second ? got.pocs[i].first : got.pocs[i].second;
      rising = rising && (b > a || b == 0);
    }
    CHECK(rising);
    if (fields) {
      // Field pictures: two VP jobs for most frames, each painting one field.
      CHECK(vp.vp_jobs > static_cast<int>(reference.size()));
    } else {
      CHECK(vp.vp_jobs == static_cast<int>(reference.size()));
    }
  }
  rig.core->close();
  holder.reset();
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

// Closed under a session: what comes before the reopen is grey (and counted); after it, decoding restarts at the next IDR picture.
void close_and_reopen() {
  const std::vector<uint8_t> file = read_file("tests/data/h264_bframes.h264");
  const std::vector<std::vector<uint8_t>> aus = access_units(file);
  Rig rig;
  if (!rig.start() || aus.size() < 4) {
    CHECK(false);
    return;
  }
  CHECK(rig.core->open(rig.device, vd_config()));
  std::optional<NvKeplerVideoCodec> holder;
  holder.emplace(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
  NvKeplerVideoCodec& codec = *holder;
  DecoderConfig dc;
  dc.codec = VideoCodec::H264;
  dc.output = PixelFormat::Nv12;
  UniquePointer<hardware::IVideoDecoder> dec = codec.create_decoder(dc);
  CHECK(static_cast<bool>(dec));
  if (!dec) return;
  const Decoded first = run_stream(*dec, aus, 0, 3);
  CHECK(!first.pts.empty() && first.grey == 0);
  const uint64_t before = rig.gpu.vp.vp_jobs;
  codec.shutdown();
  CHECK(!rig.core->is_open());
  CHECK(rig.board.arena.live_heap_allocations() > rig.after_device);   // the session itself is still there
  // Closed: the session parses on, its pictures come out grey.
  dec->reset();
  const Decoded closed = run_stream(*dec, aus, 0, 2);
  CHECK(!closed.pts.empty() && closed.grey == static_cast<int>(closed.pts.size()) && rig.gpu.vp.vp_jobs == static_cast<int>(before));
  const uint64_t errors = dec->statistics().errors;
  CHECK(errors >= closed.pts.size());
  // Reopened: from the stream's start (an IDR picture) the engines decode again.
  CHECK(rig.core->open(rig.device, vd_config()) && rig.core->generation() == 2);
  dec->reset();
  const Decoded again = run_stream(*dec, aus);
  if (again.grey != 0 || again.unmarked != 0 || dec->statistics().errors != errors)
    printf("  reopened: %zu frames, %d grey, %d unmarked, errors %llu (before %llu)\n", again.pts.size(), again.grey, again.unmarked,
           static_cast<unsigned long long>(dec->statistics().errors), static_cast<unsigned long long>(errors));
  CHECK(again.grey == 0 && !again.pts.empty() && again.unmarked == 0 && dec->statistics().errors == errors);
  dec.reset();
  rig.core->close();
  holder.reset();
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

// The engines stop answering: the first wait for a fence times out, the core is lost, the rest is grey.
void hang() {
  const std::vector<uint8_t> file = read_file("tests/data/h264_bframes.h264");
  const std::vector<std::vector<uint8_t>> aus = access_units(file);
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  NvKeplerVdConfig c = vd_config();
  c.wait_us = 5000;
  CHECK(rig.core->open(rig.device, c));
  std::optional<NvKeplerVideoCodec> holder;
  holder.emplace(rig.board.arena, rig.core, hardware::PciAddress{1, 0, 0}, 128 * kMiB);
  NvKeplerVideoCodec& codec = *holder;
  DecoderConfig dc;
  dc.codec = VideoCodec::H264;
  dc.output = PixelFormat::Bgra8888;
  UniquePointer<hardware::IVideoDecoder> dec = codec.create_decoder(dc);
  CHECK(static_cast<bool>(dec));
  if (!dec) return;
  rig.gpu.hang = true;
  VideoPacket packet;
  int frames = 0;
  for (size_t i = 0; i < aus.size(); ++i) {
    packet.data = ConstByteView(aus[i].data(), aus[i].size());
    packet.pts_us = static_cast<int64_t>(i);
    while (dec->submit(packet) == SubmitResult::Full) {
      VideoFrame f;
      while (dec->receive(&f)) ++frames;
    }
    VideoFrame f;
    while (dec->receive(&f)) ++frames;
  }
  dec->flush();
  VideoFrame f;
  while (dec->receive(&f)) {
    ++frames;
    CHECK(f.format.pixel_format == PixelFormat::Bgra8888);
  }
  CHECK(frames > 0 && std::string(rig.core->status()).find("fence did not arrive") != std::string::npos);
  CHECK(dec->statistics().errors > 0 && rig.core->is_open());   // lost, still open until closed
  dec.reset();
  rig.gpu.hang = false;
  rig.core->close();
  holder.reset();
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

}  // namespace

// open() with the n-th heap allocation failing, for every n until it succeeds: refused, nothing left (heap, instance memory, FIFO
// channels), and the core opens afterwards.
void open_failures() {
  Rig rig;
  if (!rig.start()) {
    CHECK(false);
    return;
  }
  const uint32_t instmem_before = rig.device.instmem()->allocation_count();
  const uint32_t channels_before = rig.device.fifo()->channels_in_use();
  bool opened = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 400 && !opened; ++n) {
    rig.board.arena.fail_after(n);
    opened = rig.core->open(rig.device, vd_config());
    rig.board.arena.clear_failures();
    if (opened) break;
    ++failures;
    CHECK(!rig.core->is_open());
    CHECK(rig.board.arena.live_heap_allocations() == rig.after_device);
    CHECK(rig.device.instmem()->allocation_count() == instmem_before);
    CHECK(rig.device.fifo()->channels_in_use() == channels_before);
  }
  CHECK(opened && failures > 0 && rig.core->is_open());
  rig.core->close();
  CHECK(rig.board.arena.live_heap_allocations() == rig.after_device);
  CHECK(rig.device.instmem()->allocation_count() == instmem_before && rig.device.fifo()->channels_in_use() == channels_before);
  rig.gpu.core = nullptr;
  rig.core.reset();
  rig.device.stop();
  CHECK(rig.board.arena.live_heap_allocations() == rig.heap_before);
}

int main() {
  bring_up();
  refusals();
  open_failures();
  decode_stream("h264_bframes.h264", false);
  decode_stream("h264_fields_cavlc.h264", true);
  decode_stream("h264_paff_mbaff_cabac.h264", true);
  decode_stream("h264_ltr.h264", false);
  close_and_reopen();
  hang();
  return nvktest::report("NvKeplerVideoDecodeTest");
}
