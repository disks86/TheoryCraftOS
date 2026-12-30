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

// NvKeplerInstance::video_codec() on its positive path (status file L3b): the unit made through the registry on a whole board
// (FakeNvKeplerBoard with its three video falcons and NVIDIA's stand-in video firmware, 256 MiB of VRAM), and a GPU model that knows
// nothing of the driver's objects: it finds the bound channels from the registers (CHAN_INST 0x800000 + ch * 8 bit 31, the runlist in
// CHAN_CTRL bits 19:16, the USERD area from 0x002254, NVE0Kepler.md 5.4 and 10.1), runs every channel whose GP_PUT moved on
// FakeNvKeplerHost with FakeNvKeplerVp answering the video classes, and keeps the BAR1 pages that map VRAM in step with VRAM around
// each run. Checked: the codec offered once the device runs, one channel on each of the MSVLD, MSPDEC and MSPPP runlists with its class
// on subchannel 2 and the release-only probe answered, the core's memory in the top part of the default range (below the tag RAM and
// the instance heap), an H.264 stream decoded through the instance's codec in the CPU decoder's order with every reference held;
// suspend withdraws the codec, resume probes the engines again and decodes again; stop withdraws it and leaves nothing behind. And the
// two cases where the instance runs without decode: engines that never answer the probe, and a board whose VRAM is too small to give
// the core its share (the core is then never opened).
#include <stdio.h>
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "FakeNvKeplerBoard.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerVp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstance.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"

namespace hardware::nv_kepler {
void register_nv_kepler(driver::DriverRegistry& registry);
}

using namespace hardware;
using namespace hardware::nv_kepler;
using nvktest::FakeNvKeplerBoard;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVp;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kMsvldClass = 0x95b1, kMspdecClass = 0x95b2, kMspppClass = 0x90b3;   // 13.2

bool same(const char* a, const char* b) { return std::string(a) == b; }

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) return bytes;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

// The access units of an Annex B stream: a new one at a slice with first_mb_in_slice 0, or at a parameter set, SEI or delimiter after
// a slice.
std::vector<std::vector<uint8_t>> access_units(const std::vector<uint8_t>& d) {
  std::vector<size_t> starts;
  for (size_t i = 0; i + 3 < d.size(); ++i)
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) starts.push_back(i);
  std::vector<std::vector<uint8_t>> out;
  size_t begin = starts.empty() ? d.size() : starts[0];
  bool has_slice = false;
  for (const size_t at : starts) {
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

// The CPU decoder's output order (timestamps).
std::vector<int64_t> software_order(drivertest::DmaArena& arena, const std::vector<std::vector<uint8_t>>& aus) {
  std::vector<int64_t> order;
  H264Decoder dec(arena);
  auto take = [&] {
    VideoFrame f;
    while (dec.receive(&f)) order.push_back(f.pts_us);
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

// The GPU of the board, from the registers alone; it runs during the driver's waits (every 10 us of fake time).
class BoardGpu {
 public:
  explicit BoardGpu(FakeNvKeplerBoard& board) : b_(board), alive_(std::make_shared<bool>(true)) { schedule(); }
  ~BoardGpu() { *alive_ = false; }
  BoardGpu(const BoardGpu&) = delete;
  BoardGpu& operator=(const BoardGpu&) = delete;

  FakeNvKeplerVp vp;
  bool silent = false;                          // the video engines never answer (their methods are taken and ignored)
  std::map<uint32_t, uint32_t> video_runlists;   // video class bound on subchannel 2 -> the runlist of its channel
  std::vector<uint64_t> probe_targets;          // the VRAM address of every release-only probe's semaphore

  int video_errors() const {
    int n = 0;
    for (const auto& h : hosts_) {
      const uint32_t c = h.second->bound_class(2);
      if (c == kMsvldClass || c == kMspdecClass || c == kMspppClass) n += h.second->errors;
    }
    return n;
  }

 private:
  struct Channel {
    uint32_t id, runlist;
    uint64_t instance, userd;
  };
  void schedule() {
    std::shared_ptr<bool> alive = alive_;
    b_.time.at(10, [this, alive] {
      if (!*alive) return;
      step();
      schedule();
    });
  }
  std::vector<Channel> bound_channels() const {
    std::vector<Channel> out;
    const uint32_t userd = static_cast<uint32_t>(b_.bar0.peek(0x002254));
    if ((userd & 0x10000000u) == 0) return out;
    const uint64_t base = uint64_t{userd & 0x0fffffffu} << 12;
    for (uint32_t id = 0; id < b_.chip.channels; ++id) {
      const uint32_t inst = static_cast<uint32_t>(b_.bar0.peek(0x800000 + uint64_t{id} * 8));
      if ((inst & 0x80000000u) == 0) continue;
      const uint32_t ctrl = static_cast<uint32_t>(b_.bar0.peek(0x800004 + uint64_t{id} * 8));
      out.push_back({id, (ctrl >> 16) & 0xf, uint64_t{inst & 0x0fffffffu} << 12, base + uint64_t{id} * 0x200});
    }
    return out;
  }
  // The BAR1 pages that map VRAM (BAR1's instance block from 0x001704, 9.5): (BAR1 offset, VRAM address).
  std::vector<std::pair<uint64_t, uint64_t>> bar1_pages() const {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    const uint32_t binding = static_cast<uint32_t>(b_.bar0.peek(0x001704));
    if ((binding & 0x80000000u) == 0) return out;
    const uint64_t pd = b_.vram.directory_of_block((uint64_t{binding} & 0x0fffffff) << 12);
    for (uint64_t offset = 0; offset < b_.vram.bar1().size(); offset += 0x1000) {
      const std::optional<nvktest::KeplerPte> pte = b_.vram.translate(pd, offset);
      if (pte && pte->aperture == 0 && pte->physical + 0x1000 <= b_.vram.size()) out.emplace_back(offset, pte->physical);
    }
    return out;
  }
  bool moved(const Channel& c) const { return b_.vram.bar1_read32(c.userd + 0x88) != b_.vram.bar1_read32(c.userd + 0x8c); }
  FakeNvKeplerHost& host(const Channel& c) {
    std::unique_ptr<FakeNvKeplerHost>& slot = hosts_[{c.id, c.instance}];
    if (!slot) {
      slot = std::make_unique<FakeNvKeplerHost>(b_.vram, c.instance, c.userd);
      slot->other_class = [this](FakeNvKeplerHost& h, uint32_t cls, uint32_t method, uint32_t data) {
        if (cls != kMsvldClass && cls != kMspdecClass && cls != kMspppClass) return false;
        if (silent) return true;
        uint64_t& target = semaphores_[&h];
        if (method == 0x0240) target = (target & 0xffffffffull) | (uint64_t{data & 0xff} << 32);
        if (method == 0x0244) target = (target & ~0xffffffffull) | data;
        if (method == 0x0304) {
          const std::optional<nvktest::KeplerPte> p = h.pte(target);
          probe_targets.push_back(p && p->aperture == 0 ? p->physical + (target & 0xfff) : ~uint64_t{0});
        }
        return vp.method(h, cls, method, data);
      };
    }
    return *slot;
  }
  void step() {
    const std::vector<Channel> channels = bound_channels();
    bool pending = false;
    for (const Channel& c : channels) pending = pending || moved(c);
    if (!pending) return;
    const auto pages = bar1_pages();
    uint8_t* bar1 = b_.vram.bar1().data();
    uint8_t* vram = b_.vram.data();
    std::vector<uint8_t> before(pages.size() * 0x1000);
    for (size_t i = 0; i < pages.size(); ++i) {
      memcpy(vram + pages[i].second, bar1 + pages[i].first, 0x1000);
      memcpy(before.data() + i * 0x1000, vram + pages[i].second, 0x1000);
    }
    // Every channel until none moves (an acquire waits for another channel's release).
    for (int round = 0; round < 4; ++round) {
      bool any = false;
      for (const Channel& c : channels) {
        if (!moved(c)) continue;
        FakeNvKeplerHost& h = host(c);
        any = h.run() > 0 || any;
        const uint32_t cls = h.bound_class(2);
        if (cls == kMsvldClass || cls == kMspdecClass || cls == kMspppClass) video_runlists[cls] = c.runlist;
      }
      if (!any) break;
    }
    for (size_t i = 0; i < pages.size(); ++i) {
      for (uint32_t k = 0; k < 0x1000; ++k) {
        const uint8_t now = vram[pages[i].second + k];
        if (now != before[i * 0x1000 + k]) bar1[pages[i].first + k] = now;
      }
    }
  }
  FakeNvKeplerBoard& b_;
  std::shared_ptr<bool> alive_;
  std::map<std::pair<uint32_t, uint64_t>, std::unique_ptr<FakeNvKeplerHost>> hosts_;
  std::map<const FakeNvKeplerHost*, uint64_t> semaphores_;
};

UniquePointer<driver::IDriverInstance> make(FakeNvKeplerBoard& b) {
  driver::DriverRegistry registry;
  register_nv_kepler(registry);
  driver::DriverBindContext context;
  context.services = b.services();
  context.pci_device = b.pci.info();
  return registry.by_name("nv-kepler")->create(context);
}

// Decodes the whole stream through `codec`; the frames' timestamps in output order.
std::vector<int64_t> decode(IVideoCodecDevice& codec, const std::vector<std::vector<uint8_t>>& aus, uint64_t* errors) {
  std::vector<int64_t> got;
  DecoderConfig dc;
  dc.codec = VideoCodec::H264;
  dc.output = PixelFormat::Nv12;
  UniquePointer<IVideoDecoder> dec = codec.create_decoder(dc);
  CHECK(static_cast<bool>(dec));
  if (!dec) return got;
  auto take = [&] {
    VideoFrame f;
    while (dec->receive(&f)) got.push_back(f.pts_us);
  };
  int64_t pts = 0;
  for (const auto& au : aus) {
    VideoPacket packet;
    packet.data = ConstByteView(au.data(), au.size());
    packet.pts_us = pts;
    for (int tries = 0; tries < 64; ++tries) {
      if (dec->submit(packet) != SubmitResult::Full) break;
      take();
    }
    pts += 1000;
    take();
  }
  dec->flush();
  take();
  *errors = dec->statistics().errors;
  return got;
}

void offered_through_the_instance() {
  const std::vector<uint8_t> file = read_file("tests/data/h264_bframes.h264");
  CHECK(!file.empty());
  if (file.empty()) return;
  const std::vector<std::vector<uint8_t>> aus = access_units(file);
  FakeNvKeplerBoard b(0xe4, 0x1180, true, 256);
  const std::vector<int64_t> reference = software_order(b.arena, aus);
  CHECK(!reference.empty());
  const uint64_t heap_before = b.arena.live_heap_allocations();
  {
    BoardGpu gpu(b);
    UniquePointer<driver::IDriverInstance> instance = make(b);
    CHECK(static_cast<bool>(instance));
    if (!instance) return;
    CHECK(instance->video_codec() == nullptr);   // not started
    CHECK(instance->start() && same(instance->status(), "running"));
    if (!same(instance->status(), "running")) printf("  status: %s\n", instance->status());
    CHECK(b.msvld->starts == 1 && b.mspdec->starts == 1 && b.msppp->starts == 1);
    IVideoCodecDevice* codec = instance->video_codec();
    CHECK(codec != nullptr);
    if (codec == nullptr) {
      instance->stop();
      return;
    }
    // The core's bring-up: one channel on each video runlist of kepler_board (MSVLD 3, MSPDEC 4, MSPPP 5), its class on subchannel 2,
    // the three probes answered.
    CHECK(gpu.vp.probes == 3 && gpu.video_errors() == 0);
    CHECK(gpu.video_runlists.size() == 3 && gpu.video_runlists[kMsvldClass] == 3 && gpu.video_runlists[kMspdecClass] == 4 &&
          gpu.video_runlists[kMspppClass] == 5);
    // The core's memory: the top quarter of the range from the first heap up to the tag RAM, which lies below the 16 MiB instance heap
    // at the top of the 256 MiB (so between 3/4 of about 239 MiB and 240 MiB).
    CHECK(gpu.probe_targets.size() == 3);
    for (const uint64_t at : gpu.probe_targets) CHECK(at >= 176 * kMiB && at < 240 * kMiB);
    CHECK(codec->can_decode(VideoCodec::H264) && codec->can_decode(VideoCodec::Mpeg2) && codec->can_decode(VideoCodec::Vc1));
    CHECK(!codec->can_encode(VideoCodec::H264));
    PciAddress where{};
    CHECK(codec->gpu_location(&where) && where.bus == 2 && where.device == 0 && codec->gpu_memory_bytes() == 256 * kMiB);
    CHECK(same(codec->firmware_status(), "NVIDIA video firmware running"));
    // A stream through the instance's codec: the CPU decoder's output order, every reference the firmware was given held.
    uint64_t errors = 0;
    std::vector<int64_t> got = decode(*codec, aus, &errors);
    CHECK(got == reference && errors == 0);
    CHECK(gpu.vp.missing_references == 0 && gpu.vp.bad_references == 0 && gpu.vp.order_errors == 0 && gpu.vp.wrong_kind == 0);
    CHECK(gpu.vp.bad_streams == 0 && gpu.vp.unknown == 0 && gpu.video_errors() == 0);
    CHECK(gpu.vp.ppp_jobs == static_cast<int>(reference.size()) && gpu.vp.references_checked > 0);
    const int jobs = gpu.vp.ppp_jobs;
    // Suspend closes the core first: the codec is withdrawn. Resume opens it again: three new probes, then decoding again.
    CHECK(instance->suspend() && same(instance->status(), "suspended"));
    CHECK(instance->video_codec() == nullptr);
    CHECK(instance->resume());
    if (!same(instance->status(), "running")) printf("  status after resume: %s\n", instance->status());
    codec = instance->video_codec();
    CHECK(codec != nullptr && gpu.vp.probes == 6);
    if (codec != nullptr) {
      got = decode(*codec, aus, &errors);
      CHECK(got == reference && errors == 0 && gpu.vp.ppp_jobs == jobs + static_cast<int>(reference.size()));
      CHECK(gpu.vp.missing_references == 0 && gpu.vp.bad_references == 0 && gpu.video_errors() == 0);
    }
    // Stop: withdrawn, and the device given back.
    instance->stop();
    CHECK(instance->video_codec() == nullptr && instance->probe() == nullptr);
    CHECK(b.bar0.peek(0x000200) == nvktest::kBoardPmcBefore && b.arena.live_device_allocations() == 0);
    CHECK(b.msvld->violations.empty() && b.mspdec->violations.empty() && b.msppp->violations.empty() && b.fecs.violations.empty());
  }
  CHECK(b.untouched(heap_before));
  CHECK(b.bar0.violations().empty());
}

// Engines that take the class but never release the probe: the core does not open, the instance runs without decode.
void engines_silent() {
  FakeNvKeplerBoard b(0xe4, 0x1180, true, 256);
  const uint64_t heap_before = b.arena.live_heap_allocations();
  {
    BoardGpu gpu(b);
    gpu.silent = true;
    UniquePointer<driver::IDriverInstance> instance = make(b);
    CHECK(static_cast<bool>(instance));
    if (!instance) return;
    CHECK(instance->start() && same(instance->status(), "running"));
    CHECK(instance->probe() != nullptr && instance->video_codec() == nullptr);
    CHECK(gpu.vp.probes == 0 && gpu.video_runlists.size() == 3);   // the classes were bound, nothing answered
    // A second start of the running instance tries the core again: still no answer.
    CHECK(instance->start() && instance->video_codec() == nullptr);
    instance->stop();
    CHECK(instance->video_codec() == nullptr);
  }
  CHECK(b.untouched(heap_before));
}

// 128 MiB: the range below the tag RAM is about 111 MiB, a quarter of it is under the core's 32 MiB minimum: the falcons run, the
// core is never opened (no video channel is ever made), the 3D device keeps the whole range.
void too_little_vram() {
  FakeNvKeplerBoard b(0xe4, 0x1180, true, 128);
  const uint64_t heap_before = b.arena.live_heap_allocations();
  {
    BoardGpu gpu(b);
    UniquePointer<driver::IDriverInstance> instance = make(b);
    CHECK(static_cast<bool>(instance));
    if (!instance) return;
    CHECK(instance->start() && same(instance->status(), "running"));
    CHECK(b.msvld->starts == 1 && b.mspdec->starts == 1 && b.msppp->starts == 1);
    CHECK(instance->video_codec() == nullptr && gpu.video_runlists.empty() && gpu.vp.probes == 0);
    instance->stop();
  }
  CHECK(b.untouched(heap_before));
}

}  // namespace

int main() {
  offered_through_the_instance();
  engines_silent();
  too_little_vram();
  return nvktest::report("NvKeplerInstanceVideoTest");
}
