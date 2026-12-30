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

// The command submission (docs/Hardware/Nvidia/MaxwellPascal.md 10.1-10.4, 11.2, 11.6, 14.3, 14.4, 15, 17) through the device, on the board
// model with its PGRAPH and the host model of FakeNvMaxwellHost (runlists, channel RAM, RAMFC, the page-table walk, the method stream):
// a GM107 graphics channel binds the four classes and selects the Maxwell texture headers, runs a submission and signals its fence;
// a copy channel goes on the copy engine's runlist; the validator refuses what would break the kernel's channel (SET_OBJECT, software
// subchannels, END_PB_SEGMENT, engine methods on unbound subchannels, truncated headers) and survives bit flips; an MMU fault and a
// PBDMA error recover the channel and fail its fences; a hang is found by wait() and recovered; a stop and a new start (the suspend /
// resume of 15) bring the channels back and resubmit the runlists; ZBC entries go through; a GP104 copy channel runs on the version-2
// page tables in a TSG; memory running out at every allocation of open() gives everything back; two threads submit and wait at once.
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using hardware::driver::FenceStatus;
using hardware::driver::MemoryFirmwareSource;
using nvmtest::FakeNvMaxwellBoard;
using nvmtest::FakeNvMaxwellHost;
using Image = MemoryFirmwareSource::Image;

namespace {

constexpr uint16_t kGm107Device = 0x1380;
constexpr uint16_t kGp104Device = 0x1b80;
constexpr uint32_t kContextSize = 0x6000;

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(seed + i * 5);
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// nouveau's four GM107 files (8.1), the data images beginning with the csdata table (7.10).
struct NouveauFiles {
  NouveauFiles() : fc(pattern(0x400, 0x11)), fd(pattern(0x100, 0x22)), gc(pattern(0x300, 0x33)), gd(pattern(0x80, 0x44)) {
    for (uint32_t i = 0; i < 8; ++i) fd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x02 : 0);
    for (uint32_t i = 0; i < 16; ++i) gd[i] = static_cast<uint8_t>(i % 4 == 1 ? 0x03 : 0);
    images[0] = {StringView("nouveau/nv117_fuc409c"), view(fc)};
    images[1] = {StringView("nouveau/nv117_fuc409d"), view(fd)};
    images[2] = {StringView("nouveau/nv117_fuc41ac"), view(gc)};
    images[3] = {StringView("nouveau/nv117_fuc41ad"), view(gd)};
  }
  std::vector<uint8_t> fc, fd, gc, gd;
  Image images[4];
};

// The CPU's view of BAR1: a host buffer per window. The USERD window is VRAM the host model reads (registered at the block's address).
struct Aperture final : INvMaxwellAperture {
  ByteView map(uint64_t offset, uint64_t bytes) override {
    buffers.push_back(std::make_unique<std::vector<uint32_t>>((bytes + 3) / 4, 0));
    const ByteView v(reinterpret_cast<uint8_t*>(buffers.back()->data()), bytes);
    if (device && host && offset == device->userd_bar1()) host->vram(device->userd().address, v);
    return v;
  }
  std::vector<std::unique_ptr<std::vector<uint32_t>>> buffers;
  NvMaxwellDevice* device = nullptr;
  FakeNvMaxwellHost* host = nullptr;
};

// A board, its host, the instance-owned submission, and a device that can be started and stopped (a suspend / resume) over it.
struct Rig {
  Rig(uint16_t chipset, uint16_t device_id) : b(chipset, device_id), host(b), submission(b.arena), device_id(device_id) {
    if (chipset == 0x117) {
      b.model_gr(kContextSize);
      b.install_vbios();
      b.firmware = MemoryFirmwareSource{ArrayView<const Image>(files.images, 4)};
    } else {
      b.model_gr();
    }
    aperture.host = &host;
    kept.emplace(b.arena);
  }
  ~Rig() {
    stop();
    submission.release();
  }
  NvMaxwellDeviceConfig config() {
    NvMaxwellDeviceConfig c;
    c.allocator = &b.arena;
    c.bar0 = &b.bar0;
    c.time = &b.time;
    c.firmware = &b.firmware;
    c.pci_device = device_id;
    c.subsystem_vendor = 0x1043;
    c.subsystem_device = 0x8517;
    c.bar1_bytes = nvmtest::kBoardBar1Bytes;
    c.bar2_bytes = nvmtest::kBoardBar2Bytes;
    c.kept = &kept.value();
    c.bar1_cpu = &aperture;
    c.submission = &submission;
    // (Not `resumed`: the forced devinit of a resume needs a VBIOS init table, which the board's image does not have. What the start
    // does with the submission is the same either way; the instance-level resume is NvMaxwellRegistrationTest's.)
    return c;
  }
  NvMaxwellStatus start() {
    d.emplace(config());
    aperture.device = &d.value();
    ++starts_;
    return d.value().start();
  }
  void stop() {
    if (!d.has_value()) return;
    d.value().stop();
    aperture.device = nullptr;
    d.reset();
  }
  // A pass of the interrupt thread: what the host raised is in PMC_INTR.
  NvMaxwellStatus service() { return d.value().service(); }

  FakeNvMaxwellBoard b;
  FakeNvMaxwellHost host;
  NouveauFiles files;
  Optional<NvMaxwellPgraphKept> kept;
  NvMaxwellSubmission submission;
  Aperture aperture;
  Optional<NvMaxwellDevice> d;
  uint16_t device_id;
  uint32_t starts_ = 0;
};

bool host_clean(const FakeNvMaxwellHost& h) {
  bool ok = true;
  for (const std::string& v : h.violations()) {
    printf("  host violation: %s\n", v.c_str());
    ok = false;
  }
  return ok;
}

// GF100 headers (NVE0Kepler.md 10.8): increasing (1), immediate (4), END_PB_SEGMENT (7).
uint32_t incr(uint32_t subc, uint32_t method, uint32_t count) { return (1u << 29) | (count << 16) | (subc << 13) | (method >> 2); }
uint32_t immd(uint32_t subc, uint32_t method, uint32_t data) { return (4u << 29) | (data << 16) | (subc << 13) | (method >> 2); }

std::vector<FakeNvMaxwellHost::Method> methods_of(const FakeNvMaxwellHost& h, uint32_t channel) {
  std::vector<FakeNvMaxwellHost::Method> out;
  for (const auto& m : h.methods())
    if (m.channel == channel) out.push_back(m);
  return out;
}

uint64_t submit(NvMaxwellSubmission& s, uint32_t channel, const std::vector<uint32_t>& words, NvMaxwellStatus* status = nullptr) {
  uint64_t fence = 0;
  const NvMaxwellStatus r = s.submit(channel, ArrayView<const uint32_t>(words.data(), words.size()), &fence);
  if (status) *status = r;
  else if (r != NvMaxwellStatus::Ok) printf("  submit: %s\n", nvmaxwell_status_name(r));
  return fence;
}

void test_graphics_channel() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  NvMaxwellDevice& d = r.d.value();
  if (!d.channels_attached()) printf("  channels: %s / %s\n", d.channels_missing(), d.gr_missing());
  CHECK(d.pgraph().running() && d.channels_attached() && d.channels_missing()[0] == '\0');
  r.host.start_clock();
  uint32_t ch = 0;
  const NvMaxwellStatus opened = r.submission.open(NvMaxwellQueue::Graphics, 0, &ch);
  if (opened != NvMaxwellStatus::Ok) printf("  open: %s\n", nvmaxwell_status_name(opened));
  CHECK(opened == NvMaxwellStatus::Ok);
  CHECK(ch == 1);
  const Optional<NvMaxwellSubmission::ChannelInfo> info = r.submission.info(ch);
  CHECK(info.has_value() && info->queue == NvMaxwellQueue::Graphics && info->runlist == 0);
  // 10.1 / 10.2: bound, enabled, in a TSG of its own on GR's runlist (the host model checks the TSG header and the instance).
  CHECK((r.b.bar0.peek(0x800000 + 8 * ch) & 0x80000000u) != 0 && r.host.enabled(ch));
  CHECK(r.host.runlist(0) == std::vector<uint32_t>{ch});
  CHECK_EQ(static_cast<uint64_t>(r.b.bar0.peek(0x800000 + 8 * ch) & 0x0fffffffu) << 12, info->instance_bus);
  // 11.2: the context pointer at +0x210 is the image after the patch list, in the shared space; the image is the golden one.
  CHECK(info->context_va != 0 && (info->context_va & 0xfff) == 0);

  // A submission: two 3D methods. The kernel's binding ran first (the classes of 1.3, SET_SELECT_MAXWELL_TEXTURE_HEADERS, 11.6).
  const uint64_t fence = submit(r.submission, ch, {incr(0, 0x1000, 2), 0x11, 0x22});
  CHECK(fence == 2);   // 1 was the binding
  CHECK(r.submission.wait(ch, fence, 100000) == FenceStatus::Done);
  CHECK(r.submission.finished(ch, fence));
  CHECK(r.host.object(ch, 0) == 0xb097 && r.host.object(ch, 1) == 0xb0c0 && r.host.object(ch, 2) == 0xa140 && r.host.object(ch, 3) == 0x902d);
  const auto m = methods_of(r.host, ch);
  CHECK(m.size() == 4);
  if (m.size() == 4) {
    CHECK(m[0].subchannel == 0 && m[0].method == 0x0f10 && m[0].data == 1 && m[0].klass == 0xb097);
    CHECK(m[1].subchannel == 1 && m[1].method == 0x0218 && m[1].data == 1 && m[1].klass == 0xb0c0);
    CHECK(m[2].method == 0x1000 && m[2].data == 0x11 && m[3].method == 0x1004 && m[3].data == 0x22);
  }
  // The fence: a 16-byte semaphore release and a non-stall interrupt per submission.
  CHECK(r.host.releases == 2 && r.host.non_stall == 2);
  // Many submissions round the GPFIFO ring (128 entries) and the push ring.
  uint64_t last = 0;
  for (uint32_t i = 0; i < 300; ++i) {
    last = submit(r.submission, ch, {immd(0, 0x1400, i & 0x1fff)});
    if (i % 8 == 7) CHECK(r.submission.wait(ch, last, 100000) == FenceStatus::Done);
  }
  CHECK(r.submission.wait(ch, last, 100000) == FenceStatus::Done);
  CHECK(r.submission.counters().submissions == 302);
  // A fence never created fails at once.
  CHECK(r.submission.wait(ch, last + 5, 10) == FenceStatus::Failed);
  CHECK(r.submission.wait(99, 1, 10) == FenceStatus::Failed);
  // The service of the non-stall interrupt (PFIFO bit 31) retires and acknowledges.
  CHECK(r.service() == NvMaxwellStatus::Ok);
  CHECK(r.submission.close(ch) == NvMaxwellStatus::Ok);
  CHECK(r.b.bar0.peek(0x800000 + 8 * ch) == 0 && !r.host.enabled(ch));
  CHECK(r.host.runlist(0).empty());
  CHECK(r.submission.channel_count() == 0);
  CHECK(host_clean(r.host));
}

void test_copy_channel(uint16_t chipset, uint16_t device_id) {
  Rig r(chipset, device_id);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  CHECK(r.d.value().channels_attached());
  r.host.start_clock();
  uint32_t ch = 0;
  if (chipset != 0x117) {
    // No PGRAPH on this board (no ACR files): graphics channels are not offered, copy channels are.
    CHECK(!r.d.value().pgraph().running());
    CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &ch) == NvMaxwellStatus::Unsupported);
  }
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &ch) == NvMaxwellStatus::Ok);
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 7, &ch) == NvMaxwellStatus::BadArgument);
  const Optional<NvMaxwellSubmission::ChannelInfo> info = r.submission.info(ch);
  const NvMaxwellEngine* ce = r.d.value().fifo().find(NvMaxwellEngineKind::Ce, 0);
  CHECK(info.has_value() && ce && info->runlist == ce->runlist && info->runlist != 0);
  if (info.has_value()) CHECK(r.host.runlist(info->runlist) == std::vector<uint32_t>{ch});
  // The copy class on subchannel 4; a copy method there; a 3D method on subchannel 0 is refused (no object bound there).
  const uint64_t fence = submit(r.submission, ch, {incr(4, 0x0400, 4), 0x1000, 0x2000, 0x3000, 0x4000, immd(4, 0x0300, 0x182)});
  CHECK(r.submission.wait(ch, fence, 100000) == FenceStatus::Done);
  CHECK(r.host.object(ch, 4) == r.d.value().chip().class_copy[0] && r.host.object(ch, 4) != 0);
  const auto m = methods_of(r.host, ch);
  CHECK(m.size() == 5 && m.back().method == 0x0300 && m.back().data == 0x182 && m.back().klass == r.host.object(ch, 4));
  NvMaxwellStatus s = NvMaxwellStatus::Ok;
  (void)submit(r.submission, ch, {incr(0, 0x1000, 1), 1}, &s);
  CHECK(s == NvMaxwellStatus::BadArgument);
  CHECK(host_clean(r.host));
}

// The validator, with truncation and bit flips (CLAUDE.md: decoders and parsers).
void test_validator() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  uint32_t ch = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &ch) == NvMaxwellStatus::Ok);
  const std::vector<std::vector<uint32_t>> refused = {
      {incr(0, 0x0000, 1), 0xb097},          // SET_OBJECT: the objects are the kernel's
      {immd(5, 0x0400, 1)},                  // a software subchannel
      {incr(0, 0x1000, 1), 1, 0xe0000000u},  // END_PB_SEGMENT would skip the fence
      {incr(4, 0x0400, 1), 1},               // the copy subchannel is not bound on a graphics channel
      {incr(0, 0x00fc, 2), 1, 2},            // a run from the host methods into the engine's
      {incr(0, 0x1000, 3), 1},               // truncated
      {incr(0, 0x1000, 1)},                  // truncated: the header alone
      {0x40010010u},                         // opcode 2: a Tesla form, not a GPFIFO one
  };
  for (size_t i = 0; i < refused.size(); ++i) {
    NvMaxwellStatus s = NvMaxwellStatus::Ok;
    (void)submit(r.submission, ch, refused[i], &s);
    if (s != NvMaxwellStatus::BadArgument) printf("  refused case %zu: %s\n", i, nvmaxwell_status_name(s));
    CHECK(s == NvMaxwellStatus::BadArgument);
  }
  CHECK(r.submission.counters().refused == refused.size());
  // Truncation in the middle of an otherwise good stream, and the empty or too long submission.
  NvMaxwellStatus s = NvMaxwellStatus::Ok;
  (void)submit(r.submission, ch, {immd(0, 0x1400, 1), incr(1, 0x0300, 2), 7}, &s);
  CHECK(s == NvMaxwellStatus::BadArgument && r.submission.refused_at() == 1);
  uint64_t fence = 0;
  CHECK(r.submission.submit(ch, ArrayView<const uint32_t>(), &fence) == NvMaxwellStatus::BadArgument);
  std::vector<uint32_t> huge(kSubmitMaxWords + 1, 0);
  (void)submit(r.submission, ch, huge, &s);
  CHECK(s == NvMaxwellStatus::BadArgument);
  CHECK(r.submission.submit(ch + 1, ArrayView<const uint32_t>(huge.data(), 1), &fence) == NvMaxwellStatus::BadArgument);
  // Host methods that are allowed: NOP, a semaphore release of the client's own, a non-stall interrupt.
  (void)submit(r.submission, ch, {incr(0, 0x0008, 1), 0, immd(0, 0x0020, 0)}, &s);
  CHECK(s == NvMaxwellStatus::Ok);
  // Bit flips of a good stream: each is either refused or accepted as a stream the validator's rules allow; nothing else happens.
  const std::vector<uint32_t> good = {incr(0, 0x1000, 3), 1, 2, 3, immd(1, 0x0300, 4), incr(3, 0x0200, 1), 5};
  uint32_t accepted = 0, rejected = 0;
  for (uint32_t bit = 0; bit < good.size() * 32 && accepted < 20; bit += 7) {
    std::vector<uint32_t> w = good;
    w[bit / 32] ^= 1u << (bit % 32);
    (void)submit(r.submission, ch, w, &s);
    CHECK(s == NvMaxwellStatus::Ok || s == NvMaxwellStatus::BadArgument);
    accepted += s == NvMaxwellStatus::Ok;
    rejected += s == NvMaxwellStatus::BadArgument;
  }
  CHECK(accepted > 0 && rejected > 0);
}

// 14.3: an MMU fault of a channel's fetch recovers the channel; 14.4: a fatal PBDMA error does the same; the other channels go on.
void test_faults() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  uint32_t a = 0, c = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &a) == NvMaxwellStatus::Ok);
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &c) == NvMaxwellStatus::Ok);
  r.host.run();   // the bindings
  r.host.fault_channel = a;
  const uint64_t fence = submit(r.submission, a, {immd(0, 0x1400, 1)});
  r.host.run();
  CHECK((r.b.bar0.peek(0x002100) & (1u << 28)) != 0 && (r.b.bar0.peek(0x000100) & 0x100) != 0);
  CHECK(r.service() == NvMaxwellStatus::Ok);
  CHECK(r.submission.dead(a) && !r.submission.dead(c));
  const NvMaxwellChannelError e = r.submission.error(a);
  CHECK(e.kind == NvMaxwellChannelErrorKind::MmuFault && e.fault.unit == 0x07 && e.fault.reason == 2 && e.fault.hub);
  CHECK(r.submission.wait(a, fence, 1000) == FenceStatus::Failed);
  CHECK(r.submission.counters().faults == 1 && r.submission.counters().recoveries == 1);
  NvMaxwellStatus s = NvMaxwellStatus::Ok;
  (void)submit(r.submission, a, {immd(0, 0x1400, 1)}, &s);
  CHECK(s == NvMaxwellStatus::InUse);
  CHECK(std::string(nvmaxwell_channel_error_name(e.kind)) == "MMU fault");
  // The copy channel still runs.
  const uint64_t f2 = submit(r.submission, c, {immd(4, 0x0300, 0x100)});
  r.host.run();
  CHECK(r.submission.wait(c, f2, 1000) == FenceStatus::Done);
  // A fault of an instance that is not a channel of the submission (a foreign one) is counted, nothing is recovered.
  r.b.bar0.poke(0x002870, 0x12345);
  r.b.bar0.poke(0x00287c, 2 | (1u << 6) | (6u << 8));
  r.b.bar0.poke(0x00259c, 1u << 7);
  r.b.bar0.poke(0x002100, r.b.bar0.peek(0x002100) | (1u << 28));
  r.b.pend(0x100);
  CHECK(r.service() == NvMaxwellStatus::Ok);
  CHECK(r.submission.counters().foreign_faults == 1 && r.submission.counters().recoveries == 1);
  // A fatal PBDMA error on the copy channel.
  const uint64_t f3 = submit(r.submission, c, {immd(4, 0x0300, 0x100)});
  r.host.pbdma_error(c, 1u << 18);   // PBENTRY
  CHECK(r.service() == NvMaxwellStatus::Ok);
  CHECK(r.submission.dead(c) && r.submission.error(c).kind == NvMaxwellChannelErrorKind::Pbdma && r.submission.error(c).intr0 == (1u << 18));
  CHECK(r.submission.wait(c, f3, 1000) == FenceStatus::Failed);
  CHECK(r.submission.counters().recoveries == 2);
  // Dead channels close.
  CHECK(r.submission.close(a) == NvMaxwellStatus::Ok && r.submission.close(c) == NvMaxwellStatus::Ok);
  CHECK(r.host.runlist(0).empty());
  // A new channel with the id of the dead copy channel (whose fence slot was left at 2): its fences pass only when the host runs them.
  uint32_t c2 = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &c2) == NvMaxwellStatus::Ok);
  CHECK(c2 == c || c2 == a);
  const uint64_t f4 = submit(r.submission, c2, {immd(4, 0x0300, 0x100)});
  CHECK(f4 == 2 && !r.submission.finished(c2, f4) && !r.submission.finished(c2, 1));
  r.host.run();
  CHECK(r.submission.wait(c2, f4, 1000) == FenceStatus::Done);
  CHECK(r.submission.close(c2) == NvMaxwellStatus::Ok);
}

// 14.2 / 14.3: a PGRAPH trap names the channel whose context is loaded (0x409b00); the channel is recovered, and GR, which still holds
// the channel's group (0x002640), is reset through PMC_ENABLE and brought up again from the kept golden image. A new channel then runs.
void test_gr_error() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  r.host.start_clock();
  uint32_t g = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &g) == NvMaxwellStatus::Ok);
  const uint64_t f1 = submit(r.submission, g, {immd(0, 0x1400, 1)});
  CHECK(r.submission.wait(g, f1, 100000) == FenceStatus::Done);
  r.host.stall = true;
  const uint64_t f2 = submit(r.submission, g, {immd(0, 0x1400, 2)});
  const uint64_t instance = r.submission.info(g)->instance_bus;
  const uint32_t golden_runs = r.kept.value().golden_runs;
  r.b.bar0.poke(0x409b00, 0x80000000u | static_cast<uint32_t>(instance >> 12));
  r.b.bar0.poke(0x400100, kGrIntrTrap);
  r.b.bar0.poke(0x002640, (1u << 31) | (1u << 12) | g);   // GR busy with TSG g loaded
  r.b.pend(0x1000);
  (void)r.service();
  r.b.bar0.poke(0x002640, 0);
  r.b.bar0.poke(0x000100, 0);
  CHECK(r.submission.dead(g) && r.submission.error(g).kind == NvMaxwellChannelErrorKind::Graphics);
  CHECK((r.submission.error(g).gr_status & kGrIntrTrap) != 0);
  CHECK((r.submission.error(g).report.engines_reset & 1u) != 0);
  CHECK(r.submission.wait(g, f2, 10) == FenceStatus::Failed);
  CHECK(r.d.value().counters().engine_resets == 1 && r.d.value().counters().engine_reset_failures == 0);
  CHECK(r.d.value().pgraph().running() && r.kept.value().golden_runs == golden_runs);
  r.host.stall = false;
  CHECK(r.submission.close(g) == NvMaxwellStatus::Ok);
  uint32_t n = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &n) == NvMaxwellStatus::Ok);
  const uint64_t f3 = submit(r.submission, n, {immd(0, 0x1400, 3)});
  CHECK(r.submission.wait(n, f3, 100000) == FenceStatus::Done);
}

// A submission that never finishes: wait() notes the hang after the job timeout, the next service recovers it.
void test_hang() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  uint32_t ch = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &ch) == NvMaxwellStatus::Ok);
  r.host.stall = true;
  const uint64_t fence = submit(r.submission, ch, {immd(4, 0x0300, 0x100)});
  CHECK(r.submission.wait(ch, fence, 500000) == FenceStatus::TimedOut);
  CHECK(!r.submission.dead(ch));
  CHECK(r.submission.wait(ch, fence, kSubmitJobTimeoutUs + 10000) == FenceStatus::TimedOut);
  CHECK(r.service() == NvMaxwellStatus::Ok);
  CHECK(r.submission.dead(ch) && r.submission.error(ch).kind == NvMaxwellChannelErrorKind::Hang);
  CHECK(r.submission.counters().hangs == 1);
  CHECK(r.submission.wait(ch, fence, 10) == FenceStatus::Failed);
}

// 15: the instance keeps the submission over a suspend; the new device's start puts the channels back and resubmits the runlists. What
// was in flight at the stop is failed.
void test_resume() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  r.host.start_clock();
  uint32_t g = 0, c = 0;
  CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &g) == NvMaxwellStatus::Ok);
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &c) == NvMaxwellStatus::Ok);
  const uint64_t f1 = submit(r.submission, g, {immd(0, 0x1400, 1)});
  CHECK(r.submission.wait(g, f1, 100000) == FenceStatus::Done);
  const uint32_t submits = r.host.runlist_submits(0);
  r.host.stall = true;
  const uint64_t f2 = submit(r.submission, g, {immd(0, 0x1400, 2)});
  r.stop();
  CHECK(r.submission.wait(g, f2, 10) == FenceStatus::Failed);
  CHECK(r.submission.channel_count() == 2);
  NvMaxwellStatus s = NvMaxwellStatus::Ok;
  (void)submit(r.submission, g, {immd(0, 0x1400, 3)}, &s);
  CHECK(s == NvMaxwellStatus::InUse);
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &c) == NvMaxwellStatus::BadArgument);
  r.host.stall = false;
  CHECK(r.start() == NvMaxwellStatus::Ok);
  CHECK(r.d.value().channels_attached());
  CHECK(r.host.runlist_submits(0) > submits && r.host.runlist(0) == std::vector<uint32_t>{g});
  CHECK(r.host.enabled(g) && r.host.enabled(c));
  // The objects are bound again (the GPU lost them) and work continues with new fences.
  const uint64_t f3 = submit(r.submission, g, {immd(0, 0x1400, 4)});
  CHECK(f3 > f2);
  CHECK(r.submission.wait(g, f3, 100000) == FenceStatus::Done);
  CHECK(r.host.object(g, 0) == 0xb097);
  const uint64_t f4 = submit(r.submission, c, {immd(4, 0x0300, 0x100)});
  CHECK(r.submission.wait(c, f4, 100000) == FenceStatus::Done);
  CHECK(host_clean(r.host));
}

void test_zbc_and_mapping() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  uint32_t index = 0;
  NvMaxwellZbcColor colour;
  colour.format = 0x28;
  for (uint32_t i = 0; i < 4; ++i) colour.ds[i] = colour.l2[i] = 0x3f000000u + i;
  CHECK(r.submission.add_zbc_color(colour, &index) == NvMaxwellStatus::Ok && index == 5);
  CHECK(r.kept.value().zbc.value().used(NvMaxwellZbcKind::Color) == 5);
  // Client memory into the shared space: page granular, given back.
  driver::DmaBuffer buffer;
  CHECK(buffer.allocate(r.b.arena, 0x3000, 0x1000, driver::DmaZone::Anywhere));
  uint64_t va = 0;
  CHECK(r.submission.map(buffer.bus(), 0x3000, false, &va) == NvMaxwellStatus::Ok && va >= kSubmitFirstVa);
  CHECK(r.submission.map(buffer.bus() + 1, 0x1000, false, &va) == NvMaxwellStatus::BadArgument);
  CHECK(r.submission.unmap(va) == NvMaxwellStatus::Ok);
  CHECK(r.submission.unmap(va) == NvMaxwellStatus::BadArgument);
  buffer.release();
  r.stop();
  CHECK(r.submission.add_zbc_color(colour, &index) == NvMaxwellStatus::BadArgument);
}

void test_out_of_memory() {
  bool done = false;
  uint32_t failed = 0;
  for (uint32_t n = 0; n < 200 && !done; ++n) {
    Rig r(0x117, kGm107Device);
    CHECK(r.start() == NvMaxwellStatus::Ok);
    r.host.start_clock();
    const uint64_t before = r.b.arena.live_device_allocations();
    r.b.arena.fail_after(n);
    uint32_t ch = 0;
    const NvMaxwellStatus s = r.submission.open(NvMaxwellQueue::Graphics, 0, &ch);
    r.b.arena.clear_failures();
    if (s == NvMaxwellStatus::Ok) {
      done = true;
      CHECK(r.submission.close(ch) == NvMaxwellStatus::Ok);
    } else {
      ++failed;
      if (s != NvMaxwellStatus::OutOfMemory) printf("  allocation %u: %s\n", n, nvmaxwell_status_name(s));
      CHECK(s == NvMaxwellStatus::OutOfMemory);
      CHECK(r.submission.channel_count() == 0);
    }
    CHECK(r.b.arena.live_device_allocations() <= before);
  }
  CHECK(done && failed >= 3);
  // And at the attach of a start (the space and the GR buffers): the device runs without channels and says why.
  done = false;
  for (uint32_t n = 0; n < 2000 && !done; ++n) {
    Rig r(0x117, kGm107Device);
    r.b.arena.fail_after(n);
    const NvMaxwellStatus s = r.start();
    r.b.arena.clear_failures();
    if (s == NvMaxwellStatus::Ok && r.d.value().channels_attached() && r.d.value().pgraph().running()) done = true;
    else if (s == NvMaxwellStatus::Ok && r.d.value().pgraph().running()) CHECK(std::string(r.d.value().channels_missing()).rfind("channels: ", 0) == 0);
  }
  CHECK(done);
}

// Two threads, each with its channel, submit and wait at once while the host runs on the clock.
void test_threads() {
  Rig r(0x117, kGm107Device);
  CHECK(r.start() == NvMaxwellStatus::Ok);
  r.host.start_clock(20);
  uint32_t ch[2] = {};
  CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &ch[0]) == NvMaxwellStatus::Ok);
  CHECK(r.submission.open(NvMaxwellQueue::Copy, 0, &ch[1]) == NvMaxwellStatus::Ok);
  int bad[2] = {};
  auto work = [&](int t) {
    for (uint32_t i = 0; i < 100; ++i) {
      const uint32_t words[1] = {t == 0 ? immd(0, 0x1400, i) : immd(4, 0x0300, 0x100)};
      uint64_t fence = 0;
      if (r.submission.submit(ch[t], ArrayView<const uint32_t>(words, 1), &fence) != NvMaxwellStatus::Ok) ++bad[t];
      else if (r.submission.wait(ch[t], fence, 500000) != FenceStatus::Done) ++bad[t];
    }
  };
  std::thread a(work, 0), b(work, 1);
  a.join();
  b.join();
  CHECK(bad[0] == 0 && bad[1] == 0);
  CHECK(methods_of(r.host, ch[0]).size() == 102 && methods_of(r.host, ch[1]).size() == 100);
  CHECK(host_clean(r.host));
}

}  // namespace

int main() {
  test_graphics_channel();
  test_copy_channel(0x117, kGm107Device);
  test_copy_channel(0x134, kGp104Device);
  test_validator();
  test_faults();
  test_gr_error();
  test_hang();
  test_resume();
  test_zbc_and_mapping();
  test_out_of_memory();
  test_threads();
  {
    Rig r(0x117, kGm107Device);
    CHECK(r.start() == NvMaxwellStatus::Ok);
    uint32_t ch = 0;
    CHECK(r.submission.open(NvMaxwellQueue::Graphics, 0, &ch) == NvMaxwellStatus::Ok);
    r.stop();
    r.submission.release();
    r.kept.reset();
    if (!r.b.untouched())
      printf("  left: pmc %llx intr-en %llx heap %llu device %llu\n", (unsigned long long)r.b.bar0.peek(0x200), (unsigned long long)r.b.bar0.peek(0x140),
             (unsigned long long)r.b.arena.live_heap_allocations(), (unsigned long long)r.b.arena.live_device_allocations());
    CHECK(r.b.untouched());
  }
  return nvmaxtest::report("NvMaxwellSubmissionTest");
}
