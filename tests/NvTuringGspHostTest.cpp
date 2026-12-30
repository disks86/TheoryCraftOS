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

// Kernel channels through GSP-RM (NvTuringGspHost, status file item E6), end to end against two models: GspRm's RPC rig
// (tests/FakeNvGspRmRig.hpp: a real NvGspRpc over a real queue, every GSP_RM_ALLOC, CONTROL and FREE decoded and logged) with an RM model
// written here from GspRm.md 9.1 and 10.6 (it keeps the page directory SET_PAGE_DIRECTORY names, and on a channel allocation writes the
// RAMFC signature, GP_BASE/LIMIT2 and the page directory pointer into the host's instance block in VRAM, as RM does, and schedules the
// channel); and the GPU model of tests/FakeNvTuringHost.hpp (VRAM behind PRAMIN, the VER2 walker, the GPFIFO consumer on the doorbell).
//
// Covered: the start-up order (device information table, falcon context sizes, method buffer size, VRAM from the usable FB regions, the
// externally owned VA space and its page directory) with a refusal at each step and nothing left behind; copy channels (the allocation
// parameters word by word, the token, submissions executed by the model with the fence, the GPFIFO ring and the push buffer wrapping);
// video channels (the context buffer promoted, the engine object, SET_OBJECT on subchannel 4); every refusal of channel creation with
// its memory given back; RC_TRIGGERED killing a channel (also from another thread while the owner submits); a free RM refuses; stop.
// Graphics (E7): the GR plan, the golden-context channel in an RM-shared VA space whose window levels (PD3, PD2, PD1) the RM model
// checks and whose window entry (a marker RM "writes") the host never touches, every promoted buffer translated by the GPU model through
// the channel's root, the TU10x 570.144 scrubber channel and its GR fini, graphics kernel channels (promote, 3D and compute objects,
// SET_OBJECT on subchannels 0 and 1, work run, destroy order, the globals shared), a refusal at every graphics step leaving the other
// engines running, and the INvGspGpuMemory adapter's own rules (page sizes, alignment, zeroed VRAM, the window never handed out).
#include <string.h>
#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "FakeNvGspRmRig.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGspHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoEngine.hpp"

using namespace hardware::nv_turing;
using drivertest::Bytes;
using drivertest::rd32;
using drivertest::rd64;
using drivertest::RmRig;
using drivertest::wr32;
using nvturingtest::FakeNvTuringHost;
namespace gsp = hardware::nv_gsp;
namespace mf = hardware::nv_memfifo;
using F = NvTuringFifoStatus;
using Kind = gsp::NvGspEngineKind;
using Step = NvTuringGspHostStep;

namespace {

constexpr uint32_t kDeviceInfo = 0x20801112, kFalcon535 = 0x20800a42, kFalcon570 = 0x208001b0, kMethodBuffer = 0x20802a08,
                   kSetPageDirectory = 0x801813, kUnsetPageDirectory = 0x801814, kBind = 0xa06f0104, kSchedule = 0xa06f0103,
                   kPromote = 0x2080012b, kGrPlan = 0x20800a32, kReservedPdes = 0x90f10106, kScrubberWar = 0x20800a46;
constexpr uint32_t kMethodBufferBytes = 0x3000;
// RM's PDE under its window (GspRm.md 9.1: "RM fills its PDEs under the window"): a marker the host must never write over. Aperture
// bits 2:1 are 0, so the GPU model's walker treats it as not present.
constexpr uint32_t kWindowMarkerLo = 0x5a5a0000u, kWindowMarkerHi = 0x00001234u;
constexpr uint64_t kWindow = 0x100000000ull;
constexpr uint32_t kNvdecContext = 0x5000;
constexpr uint64_t kMiB = 1ull << 20;

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

// The RM_ENGINE_TYPE of an NV2080 engine type in a version (the inverse of GspRm's translation).
uint32_t rm_type(gsp::NvGspVersion version, uint32_t nv2080) {
  for (uint32_t t = 0; t < 0x80; ++t) {
    const Optional<uint32_t> n = gsp::nv_gsp_nv2080_engine_type(version, t);
    if (n.has_value() && n.value() == nv2080) return t;
  }
  CHECK(false);
  return 0;
}

struct Entry {
  uint32_t desc, nv2080, runlist, instance;
};

// The world: the GPU model, the RPC rig, the host's client, and the RM model.
struct World {
  gsp::NvGspVersion version;
  uint16_t chipset;
  FakeNvTuringHost gpu;
  RmRig rig;
  gsp::NvGspRmClient client{rig.rpc};
  gsp::NvGspStaticInfo info;
  drivertest::DmaArena table_arena{1ull << 20};
  gsp::NvGspChannelTable table{table_arena};
  std::vector<Entry> entries;
  std::map<uint32_t, uint64_t> directories;   // VA space -> root
  std::map<uint32_t, uint32_t> channel_chids; // channel handle -> chid
  std::map<uint32_t, uint64_t> window_entries;  // RM-shared VA space -> the VRAM address of RM's PDE for its window
  std::map<uint32_t, std::vector<gsp::NvGspPdeLevel>> reserved;   // RM-shared VA space -> the levels COPY_SERVER_RESERVED_PDES gave
  uint32_t falcon_cmd;
  // The GR context buffer sizes RM reports (property engine IDs of GspRm.md 11.1); small, so that zeroing them through PRAMIN is quick.
  uint32_t bundle_cb = 0x10000;
  // What the RM model saw: promote entries whose VA did not translate (through the channel's root) to their VRAM, and windows a host
  // write damaged by the time RM made an object on a channel of an RM-shared space.
  uint32_t bad_promotes = 0, damaged_windows = 0, promotes_checked = 0;

  World(uint16_t c, gsp::NvGspVersion v) : version(v), chipset(c), gpu(c), rig(v), falcon_cmd(v == gsp::NvGspVersion::R535 ? kFalcon535 : kFalcon570) {
    CHECK(rig.up());
    CHECK(client.create(1, StringView("host")).ok());
    // GR0 and CE0 on runlist 0 (CE0 a GRCOPY), CE2 on runlist 2, NVDEC0 on runlist 4, NVENC0 on runlist 5 (no context size: unusable).
    entries = {{0x1000, gsp::kNv2080Gr0, 0, 0},
               {0x2000, gsp::kNv2080Copy0, 0, 0},
               {0x2002, gsp::kNv2080Copy0 + 2, 2, 2},
               {0x3000, gsp::kNv2080Nvdec0, 4, 0},
               {0x4000, gsp::kNv2080Nvenc0, 5, 0}};
    rig.rm.controls[kDeviceInfo] = [this](Bytes& p) {
      namespace T = gsp::r535::NV2080_CTRL_FIFO_GET_DEVICE_INFO_TABLE_PARAMS;
      namespace E = gsp::r535::NV2080_CTRL_FIFO_DEVICE_ENTRY;
      std::fill(p.begin(), p.end(), 0);
      for (uint32_t i = 0; i < entries.size(); ++i) {
        const size_t at = T::kEntries + i * E::kBytes;
        wr32(p, at + 0 * 4, entries[i].desc);
        wr32(p, at + 2 * 4, rm_type(version, entries[i].nv2080));
        wr32(p, at + 3 * 4, entries[i].runlist);
        wr32(p, at + 10 * 4, entries[i].instance);
        wr32(p, at + 11 * 4, 0x2000 + 0x400 * entries[i].runlist);
        memcpy(p.data() + at + 0x54, "ENG", 3);
      }
      wr32(p, T::kNumEntries, uint32_t(entries.size()));
      p.resize(T::kBytes);
    };
    rig.rm.controls[falcon_cmd] = [](Bytes& p) {
      wr32(p, 0, 1);
      wr32(p, 4 + 0, 0x3000);   // NVDEC0's descriptor
      wr32(p, 4 + 8, kNvdecContext);
    };
    rig.rm.controls[kMethodBuffer] = [](Bytes& p) { wr32(p, 0, kMethodBufferBytes); };
    rig.rm.controls[kGrPlan] = [this](Bytes& p) {
      wr32(p, 0x00 * 8, 0x1000);      // MAIN (grows by 64 pages)
      wr32(p, 0x10 * 8, 0x2000);      // PATCH
      wr32(p, 0x11 * 8, bundle_cb);   // BUNDLE_CB
      wr32(p, 0x0d * 8, 0x10000);     // PAGEPOOL
      wr32(p, 0x13 * 8, 0x10000);     // ATTRIBUTE_CB
      wr32(p, 0x17 * 8, 0x1000);      // FECS_EVENT
      wr32(p, 0x18 * 8, 0x1000);      // PRIV_ACCESS_MAP (RTV_CB_GLOBAL absent)
    };
    // RM's side of GspRm.md 9.1 and 10.6, run after the object model logged the call.
    rig.gsp->hook = [this](const drivertest::FakeNvGspRm::Command& c, Bytes& reply, uint32_t& result) {
      const bool answered = rig.rm.handle(c, reply, result);
      if (!answered) return false;
      if (c.function == drivertest::FakeNvGspRm::kControl && rd32(reply, 0x0c) == 0) {
        const drivertest::RmControl& k = rig.rm.calls.back();
        namespace P = gsp::r535::NV0080_CTRL_DMA_SET_PAGE_DIRECTORY_PARAMS;
        if (k.cmd == kSetPageDirectory) directories[rd32(k.params, P::kHVASpace)] = rd64(k.params, P::kPhysAddress);
        if (k.cmd == kUnsetPageDirectory) directories.erase(rd32(k.params, 0));
        if (k.cmd == kReservedPdes) reserve_window(k);
        if (k.cmd == kPromote) check_promote(k);
      }
      if (c.function == drivertest::FakeNvGspRm::kAlloc && rd32(reply, 0x10) == 0) {
        const drivertest::RmAlloc& a = rig.rm.allocs.back();
        if (a.class_id == gsp::nv_gsp_classes(family()).gpfifo) program_channel(a);
        if (a.class_id == gsp::nv_gsp_classes(family()).threed && channel_spaces.count(a.parent) && window_entries.count(channel_spaces[a.parent])) {
          const uint64_t at = window_entries[channel_spaces[a.parent]];
          damaged_windows += gpu.vram32(at) != kWindowMarkerLo || gpu.vram32(at + 4) != kWindowMarkerHi;
        }
      }
      if (c.function == drivertest::FakeNvGspRm::kFree && rd32(reply, 0x0c) == 0) {
        const uint32_t object = rig.rm.frees.back().object;
        if (channel_chids.count(object)) {
          gpu.rm_channel_gone(channel_chids[object]);
          channel_chids.erase(object);
        }
        if (reserved.count(object)) {   // an RM-shared VA space
          reserved.erase(object);
          window_entries.erase(object);
          directories.erase(object);
        }
      }
      return true;
    };
    // FB regions: 256 MiB usable at 0, a smaller usable one, then a reserved one (9.4).
    info.region_count = 3;
    info.regions[0] = {0, 256 * kMiB - 1, 0, 0, false, false, false};
    info.regions[1] = {512 * kMiB, 512 * kMiB + 16 * kMiB - 1, 0, 0, false, false, false};
    info.regions[2] = {600 * kMiB, 700 * kMiB - 1, 1, 0, false, false, false};
    info.fb_length = 8192 * kMiB;
    rig.rm.clear_logs();
  }

  gsp::NvGspFamily family() const { return gsp::nv_gsp_chip_by_id(chipset)->family; }

  std::map<uint32_t, uint32_t> channel_spaces;   // channel handle -> its VA space

  // GspRm.md 9.1, RM's side: the levels over the window; RM uses the host's root as the space's page directory and writes its own PDE
  // under the window into the last level.
  void reserve_window(const drivertest::RmControl& k) {
    namespace C = gsp::r535::NV90F1_CTRL_VASPACE_COPY_SERVER_RESERVED_PDES_PARAMS;
    std::vector<gsp::NvGspPdeLevel> levels;
    const uint32_t n = rd32(k.params, C::kNumLevelsToCopy);
    for (uint32_t i = 0; i < n && i < 6; ++i) {
      gsp::NvGspPdeLevel l;
      l.address = rd64(k.params, C::kLevels + 24 * i);
      l.size = rd64(k.params, C::kLevels + 24 * i + 8);
      l.page_shift = rd32(k.params, C::kLevels + 24 * i + 20);
      CHECK(rd32(k.params, C::kLevels + 24 * i + 16) == 1);   // video memory
      levels.push_back(l);
    }
    reserved[k.object] = levels;
    if (levels.empty()) return;
    directories[k.object] = levels[0].address;
    const uint64_t entry = levels.back().address + 8 * ((kWindow >> levels.back().page_shift) & 511);
    gpu.set_vram32(entry, kWindowMarkerLo);
    gpu.set_vram32(entry + 4, kWindowMarkerHi);
    window_entries[k.object] = entry;
  }

  // Every mapped entry of a promote translates, through the root of the channel's VA space, to VRAM (and an initialised one to the
  // address it names); no VA is in RM's window.
  void check_promote(const drivertest::RmControl& k) {
    namespace P = gsp::r535::NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS;
    const uint32_t channel = rd32(k.params, P::kHObject);
    const uint32_t entries_ = rd32(k.params, P::kEntryCount);
    if (entries_ == 0 || !channel_spaces.count(channel) || !directories.count(channel_spaces[channel])) return;
    const uint64_t root = directories[channel_spaces[channel]];
    for (uint32_t i = 0; i < entries_; ++i) {
      const size_t at = 0x30 + i * 0x20;
      const uint64_t phys = rd64(k.params, at), va = rd64(k.params, at + 8);
      if (k.params[at + 0x1f] != 0) continue;   // not mapped
      FakeNvTuringHost::Physical p;
      const bool ok = va != 0 && (va < kWindow || va >= kWindow + 0x20000000ull) &&
                      gpu.translate(uint32_t(root) | (1u << 10), uint32_t(root >> 32), va, &p) && !p.system && (phys == 0 || p.address == phys);
      bad_promotes += !ok;
      ++promotes_checked;
    }
  }

  void program_channel(const drivertest::RmAlloc& a) {
    namespace P = gsp::r535::NV_CHANNEL_ALLOC_PARAMS;
    namespace D = gsp::r535::NV_MEMORY_DESC_PARAMS;
    const uint64_t gpfifo = rd64(a.params, P::kGpFifoOffset);
    const uint32_t entries_ = rd32(a.params, P::kGpFifoEntries);
    const uint64_t inst = rd64(a.params, P::kInstanceMem + D::kBase);
    const uint64_t userd = rd64(a.params, P::kUserdMem + D::kBase);
    const uint32_t vaspace = rd32(a.params, P::kHVASpace);
    if (!directories.count(vaspace)) {
      CHECK(false);   // a channel on a VA space RM was not given a page directory for
      return;
    }
    const uint64_t root = directories[vaspace];
    // The chid from the USERD index (bits 10:8) and page (20:12) of NVOS04 flags: the golden and scrubber handles do not carry it.
    const uint32_t flags = rd32(a.params, P::kFlags);
    const uint32_t chid = ((flags >> 8) & 7) | (((flags >> 12) & 0x1ff) << 3);
    channel_spaces[a.object] = vaspace;
    gpu.set_vram32(inst + 0x010, 0x0000face);
    gpu.set_vram32(inst + 0x048, uint32_t(gpfifo));
    gpu.set_vram32(inst + 0x04c, uint32_t(gpfifo >> 32) | (uint32_t(__builtin_ctz(entries_)) << 16));
    gpu.set_vram32(inst + 0x200, uint32_t(root) | (1u << 10));   // VRAM, VER2
    gpu.set_vram32(inst + 0x204, uint32_t(root >> 32));
    gpu.rm_channel(chid, inst, userd);
    channel_chids[a.object] = chid;
  }

  NvTuringGspHostSetup setup() {
    NvTuringGspHostSetup s;
    s.chip = &chip(chipset);
    s.bar0 = &gpu.bar0;
    s.time = &gpu.time;
    s.allocator = &gpu.arena;
    s.client = &client;
    s.internal = {0xc1e00001, 0x5d000003};
    s.info = &info;
    s.channels = &table;
    return s;
  }

  // The methods the model ran on `chid` (not counting the host's fence).
  std::vector<FakeNvTuringHost::Method> methods_of(uint32_t chid) {
    std::vector<FakeNvTuringHost::Method> out;
    for (const auto& m : gpu.methods()) {
      if (m.channel == chid && m.method >= 0x100) out.push_back(m);
    }
    return out;
  }
};

// Copy engine methods on subchannel 4 (any engine method above 0x100 is run into the log).
std::vector<uint32_t> copy_words(uint32_t count, uint32_t base) {
  std::vector<uint32_t> w(count + 1);
  // An increasing header (10.5: bits 31:29 = 1, count 28:16, subchannel 15:13, method address 11:0) on method 0x400.
  w[0] = (1u << 29) | (count << 16) | (4u << 13) | (0x400 >> 2);
  for (uint32_t i = 0; i < count; ++i) w[1 + i] = base + i;
  return w;
}

void start_up(uint16_t chipset, gsp::NvGspVersion version) {
  World w(chipset, version);
  NvTuringGspHost host(w.gpu.arena);
  const NvTuringGspHostResult r = host.start(w.setup());
  CHECK(r.ok());
  CHECK(host.running());
  // Order: device info, falcon sizes, method buffer, the VA space, its page directory, then the GR plan and the golden-context channel
  // (GspRm.md 11.1; no scrubber channel on these chips and versions).
  const std::vector<std::string> expected = {"control 0x20801112",
                                             drivertest::RmObjectModel::hex("control", w.falcon_cmd),
                                             "control 0x20802a08",
                                             "alloc 0x90f10001",
                                             "control 0x801813",
                                             "control 0x20800a32",
                                             "alloc 0x90f10000",
                                             "control 0x90f10106",
                                             "alloc 0xf1f00000",
                                             "control 0xa06f0104",
                                             "control 0xa06f0103",
                                             "control 0x2080012b",
                                             "alloc 0x97000000",
                                             "free 0x97000000",
                                             "free 0xf1f00000",
                                             "free 0x90f10000"};
  CHECK(w.rig.rm.order == expected);
  const drivertest::RmAlloc* vas = w.rig.rm.find_alloc(kNvTuringGspVaSpaceHandle);
  CHECK(vas && vas->class_id == 0x90f1 && vas->parent == w.client.device());
  CHECK(vas && rd32(vas->params, 0) == 0 && (rd32(vas->params, 4) & (1u << 3)) != 0);   // GPU_NEW, IS_EXTERNALLY_OWNED
  const drivertest::RmControl* dir = w.rig.rm.last_control(kSetPageDirectory);
  namespace P = gsp::r535::NV0080_CTRL_DMA_SET_PAGE_DIRECTORY_PARAMS;
  CHECK(dir && dir->object == w.client.device());
  CHECK(dir && rd64(dir->params, P::kPhysAddress) == host.kernel_space()->pdb().value().address);
  CHECK(dir && rd32(dir->params, P::kNumEntries) == 4 && (rd32(dir->params, P::kFlags) & 3) == 0 &&
        rd32(dir->params, P::kHVASpace) == kNvTuringGspVaSpaceHandle);
  // The root lies in a usable region, and the device table was taken in.
  CHECK(host.kernel_space()->pdb().value().address < 256 * kMiB || host.kernel_space()->pdb().value().address >= 512 * kMiB);
  CHECK(host.counts().engines == 5 && host.counts().method_buffer_bytes == kMethodBufferBytes);
  CHECK(!host.engine(Kind::Copy, 0).has_value());    // the GRCOPY
  CHECK(host.engine(Kind::Copy, 2).has_value() && host.engine(Kind::Copy, 2).value().runlist == 2);
  CHECK(host.engine(Kind::Nvdec, 0).has_value() && host.engine(Kind::Nvdec, 0).value().context_size == kNvdecContext);
  CHECK(!host.engine(Kind::Nvenc, 0).has_value());   // no context size
  CHECK(!host.engine(Kind::Copy, 5).has_value());

  w.rig.rm.clear_logs();
  host.stop();
  CHECK(!host.running());
  CHECK(w.rig.rm.order == (std::vector<std::string>{"control 0x801814", "free 0x90f10001"}));
  CHECK(host.instmem().counts().objects == 0 && host.instmem().counts().tables == 0);
}

void start_failures() {
  struct Case {
    Step step;
    std::function<void(World&)> arm;
  };
  const std::vector<Case> cases = {
      {Step::Engines, [](World& w) { w.rig.rm.control_status[kDeviceInfo] = 0x1f; }},
      {Step::Engines, [](World& w) { w.entries.clear(); }},
      {Step::FalconSizes, [](World& w) { w.rig.rm.control_status[w.falcon_cmd] = 0x1f; }},
      {Step::MethodBuffer, [](World& w) { w.rig.rm.control_status[kMethodBuffer] = 0x1f; }},
      {Step::MethodBuffer, [](World& w) { w.rig.rm.controls[kMethodBuffer] = [](Bytes& p) { wr32(p, 0, 0); }; }},
      {Step::Vram, [](World& w) {
         w.info.regions[0].reserved = 1;
         w.info.regions[1].protected_region = true;
       }},
      // Regions RM reports that are not VRAM the host can use: past the framebuffer, and at the top of the address range where the
      // page rounding would wrap. Both are skipped, so nothing usable is left.
      {Step::Vram, [](World& w) {
         w.info.regions[0] = {w.info.fb_length, w.info.fb_length + 256 * kMiB - 1, 0, 0, false, false, false};
         w.info.regions[1] = {~uint64_t{0} - 0x800, ~uint64_t{0} - 1, 0, 0, false, false, false};
       }},
      {Step::Vram, [](World& w) {
         w.info.fb_length = 0;
         w.info.regions[0] = {~uint64_t{0} - 0x800, ~uint64_t{0} - 1, 0, 0, false, false, false};
         w.info.regions[1] = {~uint64_t{0} - 0x3000, ~uint64_t{0}, 0, 0, false, false, false};
       }},
      {Step::VaSpace, [](World& w) { w.rig.rm.alloc_status[0x90f1] = 0x1f; }},
      {Step::PageDirectory, [](World& w) { w.rig.rm.control_status[kSetPageDirectory] = 0x1f; }},
  };
  for (const Case& c : cases) {
    World w(0x164, gsp::NvGspVersion::R535);
    c.arm(w);
    NvTuringGspHost host(w.gpu.arena);
    const NvTuringGspHostResult r = host.start(w.setup());
    CHECK(!r.ok() && r.step == c.step);
    CHECK(!host.running());
    CHECK(host.instmem().counts().objects == 0 && host.instmem().counts().tables == 0);
    // The VA space object is freed when it was made; the page directory is not unset when it was never set.
    const bool made = c.step == Step::PageDirectory;
    CHECK(w.rig.rm.count("free 0x90f10001") == (made ? 1u : 0u));
    CHECK(w.rig.rm.count("control 0x801814") == 0);
    CHECK(w.gpu.arena.live_device_allocations() == 0);
  }
  // Missing services, a chip without GSP-RM's table, and Hopper (no host TLB invalidation, 9.5).
  World w(0x164, gsp::NvGspVersion::R535);
  NvTuringGspHost host(w.gpu.arena);
  NvTuringGspHostSetup s = w.setup();
  s.client = nullptr;
  CHECK(host.start(s).step == Step::None);
  s = w.setup();
  s.chip = &chip(0x180);
  CHECK(host.start(s).step == Step::None);
  CHECK(w.rig.rm.order.empty());
}

void copy_channel(uint16_t chipset, gsp::NvGspVersion version) {
  World w(chipset, version);
  NvTuringGspHost host(w.gpu.arena);
  CHECK(host.start(w.setup()).ok());
  w.rig.rm.clear_logs();
  NvTuringGspChannel* c = nullptr;
  CHECK(host.create_channel(Kind::Copy, 2, &c) == F::Ok && c != nullptr);
  const uint32_t first = gsp::nv_gsp_first_chid(version);
  CHECK(c->chid == first && c->handle == (gsp::kChannelHandleBase | first));
  // GspRm.md 10.6 steps 3 to 6: the channel object, bind, schedule, the copy engine object; no SET_OBJECT on a copy runlist.
  const std::vector<std::string> expected = {drivertest::RmObjectModel::hex("alloc", c->handle), "control 0xa06f0104", "control 0xa06f0103",
                                             drivertest::RmObjectModel::hex("alloc", kNvTuringGspObjectHandleBase | first)};
  CHECK(w.rig.rm.order == expected);
  const drivertest::RmAlloc* a = w.rig.rm.find_alloc(c->handle);
  namespace P = gsp::r535::NV_CHANNEL_ALLOC_PARAMS;
  namespace D = gsp::r535::NV_MEMORY_DESC_PARAMS;
  CHECK(a && a->parent == w.client.device() && a->class_id == gsp::nv_gsp_classes(w.family()).gpfifo);
  CHECK(a && rd64(a->params, P::kGpFifoOffset) == c->gpfifo_va && rd32(a->params, P::kGpFifoEntries) == kNvTuringGspGpfifoEntries);
  CHECK(a && rd32(a->params, P::kHVASpace) == kNvTuringGspVaSpaceHandle && rd32(a->params, P::kEngineType) == gsp::kNv2080Copy0 + 2);
  CHECK(a && (rd32(a->params, P::kFlags) & (1u << 5)) != 0);   // PRIVILEGED_CHANNEL
  CHECK(a && rd64(a->params, P::kInstanceMem + D::kBase) == c->instance.address && rd64(a->params, P::kInstanceMem + D::kSize) == 0x1000 &&
        rd32(a->params, P::kInstanceMem + D::kAddressSpace) == 2);
  CHECK(a && rd64(a->params, P::kUserdMem + D::kBase) == c->userd.address && rd64(a->params, P::kUserdMem + D::kSize) == 0x200);
  CHECK(a && rd64(a->params, P::kRamfcMem + D::kBase) == c->instance.address && rd64(a->params, P::kRamfcMem + D::kSize) == 0x200);
  CHECK(a && rd64(a->params, P::kMthdbufMem + D::kBase) == c->method_buffer.bus() &&
        rd64(a->params, P::kMthdbufMem + D::kSize) == kMethodBufferBytes && rd32(a->params, P::kMthdbufMem + D::kAddressSpace) == 1);
  const drivertest::RmAlloc* object = w.rig.rm.find_alloc(kNvTuringGspObjectHandleBase | first);
  CHECK(object && object->parent == c->handle && object->class_id == gsp::nv_gsp_engine_class(w.family(), Kind::Copy));
  // The token: runlist 2 << 16 | chid; the channel is in the device's table for RC_TRIGGERED.
  CHECK(c->token == ((2u << 16) | first));
  CHECK(w.table.count() == 1);

  // A submission runs in the model: the copy methods, then the kernel's fence.
  const std::vector<uint32_t> words = copy_words(6, 0x100);
  uint32_t seq = 0;
  CHECK(host.submit(*c, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Ok && seq == 1);
  CHECK(w.gpu.last_token() == c->token);
  CHECK(host.wait(*c, seq, 1000) == F::Ok);
  std::vector<FakeNvTuringHost::Method> ran = w.methods_of(c->chid);
  CHECK(ran.size() == 6 && ran[0].subchannel == 4 && ran[0].method == 0x400 && ran[0].value == 0x100 && ran[5].method == 0x414);
  // Many submissions: the 64-entry ring and the 64 KiB push buffer both wrap (each submission waits for room or for the last fence).
  const std::vector<uint32_t> big = copy_words(3000, 0);
  for (uint32_t i = 0; i < 80; ++i) {
    CHECK(host.submit(*c, ArrayView<const uint32_t>(big.data(), big.size()), &seq) == F::Ok);
  }
  CHECK(seq == 81 && host.wait(*c, seq, 1000) == F::Ok);
  CHECK(w.methods_of(c->chid).size() == 6 + 80 * 3000);
  CHECK(host.counts().submissions == 81);
  // Refusals: an empty or oversized submission.
  CHECK(host.submit(*c, ArrayView<const uint32_t>(), &seq) == F::BadArgument);
  std::vector<uint32_t> huge(kNvTuringGspPushBytes / 4, 0);
  CHECK(host.submit(*c, ArrayView<const uint32_t>(huge.data(), huge.size()), &seq) == F::NoRoom);
  // A stuck engine: the fence never arrives.
  w.gpu.hold = true;
  CHECK(host.submit(*c, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Ok);
  CHECK(host.wait(*c, seq, 500) == F::Timeout);
  w.gpu.hold = false;

  // Destroy: the engine object, then the channel; the memory goes back.
  w.rig.rm.clear_logs();
  CHECK(host.destroy_channel(c) == F::Ok);
  CHECK(w.rig.rm.order == (std::vector<std::string>{drivertest::RmObjectModel::hex("free", kNvTuringGspObjectHandleBase | first),
                                                     drivertest::RmObjectModel::hex("free", gsp::kChannelHandleBase | first)}));
  CHECK(host.counts().channels == 0 && w.table.count() == 0);
  CHECK(host.destroy_channel(c) == F::BadArgument);
  host.stop();
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

void video_channel() {
  World w(0x164, gsp::NvGspVersion::R535);
  NvTuringGspHost host(w.gpu.arena);
  CHECK(host.start(w.setup()).ok());
  w.rig.rm.clear_logs();
  NvTuringGspChannel* c = nullptr;
  CHECK(host.create_channel(Kind::Nvdec, 0, &c) == F::Ok);
  // 10.7: PROMOTE_CTX with the context buffer before the engine object.
  CHECK(w.rig.rm.order == (std::vector<std::string>{drivertest::RmObjectModel::hex("alloc", c->handle), "control 0xa06f0104",
                                                     "control 0xa06f0103", "control 0x2080012b",
                                                     drivertest::RmObjectModel::hex("alloc", kNvTuringGspObjectHandleBase | c->chid)}));
  const drivertest::RmControl* promote = w.rig.rm.last_control(kPromote);
  namespace P = gsp::r535::NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS;
  CHECK(promote && promote->object == w.client.subdevice());
  CHECK(promote && rd32(promote->params, P::kEngineType) == gsp::kNv2080Nvdec0 && rd32(promote->params, P::kChID) == c->chid &&
        rd32(promote->params, P::kHObject) == c->handle && rd64(promote->params, P::kVirtAddress) == c->context_va &&
        rd64(promote->params, P::kSize) == kNvdecContext && rd32(promote->params, P::kEntryCount) == 0);
  CHECK(c->context.bytes == kNvdecContext && c->context_va != 0);
  CHECK(host.kernel_space()->translate(c->context_va).has_value() &&
        host.kernel_space()->translate(c->context_va).value().physical == c->context.address);
  const drivertest::RmAlloc* object = w.rig.rm.find_alloc(kNvTuringGspObjectHandleBase | c->chid);
  CHECK(object && object->class_id == gsp::nv_gsp_engine_class(w.family(), Kind::Nvdec));
  CHECK(c->token == ((4u << 16) | c->chid));
  // 13.2: the class bound on subchannel 4 by the first submission (SET_OBJECT is host method 0, so read the whole log).
  bool bound = false;
  for (const auto& m : w.gpu.methods()) {
    bound = bound || (m.channel == c->chid && m.subchannel == 4 && m.method == 0 &&
                      (m.value & 0xffff) == gsp::nv_gsp_engine_class(w.family(), Kind::Nvdec));
  }
  CHECK(bound && c->sequence == 1);
  CHECK(host.wait(*c, 1, 1000) == F::Ok);
  const uint64_t context_va = c->context_va;
  CHECK(host.destroy_channel(c) == F::Ok);
  CHECK(!host.kernel_space()->translate(context_va).has_value());
  host.stop();
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

// NvTuringGspVideoEngine on the host: NVDEC0's channel and class, system memory in the kernel space (256-byte aligned, below 2^40,
// translating to the buffer), a run whose methods reach subchannel 4, and the generation: after a restart of the host an old block is
// no longer mapped and its release leaves the new space alone.
void video_engine() {
  World w(0x164, gsp::NvGspVersion::R535);
  NvTuringGspHost host(w.gpu.arena);
  NvTuringGspVideoEngine engine(w.gpu.arena);
  NvTuringVideoMemory early;
  CHECK(!engine.allocate(4096, &early) && early.va == 0);      // not started
  CHECK(engine.start(host) == F::Unsupported);                  // the host is not running
  CHECK(host.start(w.setup()).ok());
  CHECK(engine.start(host) == F::Ok && engine.running());
  CHECK(engine.video_class() == gsp::nv_gsp_engine_class(w.family(), Kind::Nvdec) && engine.video_class() != 0);
  NvTuringVideoMemory a, b;
  CHECK(engine.allocate(10000, &a) && engine.allocate(4096, &b));
  CHECK(a.va != 0 && (a.va & 255) == 0 && a.va + a.size() <= (uint64_t{1} << 40) && a.size() >= 10000);
  CHECK(a.va + a.size() <= b.va || b.va + b.size() <= a.va);
  CHECK(host.kernel_space()->translate(a.va).has_value() && host.kernel_space()->translate(a.va).value().physical == a.buffer.bus());
  CHECK(host.kernel_space()->translate(a.va + 8192).has_value() &&
        host.kernel_space()->translate(a.va + 8192).value().physical == a.buffer.bus() + 8192);
  CHECK(engine.mapped(a) && engine.mapped(b));
  // SET_APPLICATION_ID (0x200) and SET_CONTROL_PARAMS (0x400) on subchannel 4, as a session writes them.
  const uint32_t words[] = {0x20010080u | (4u << 13), 3, 0x20010100u | (4u << 13), 0};
  CHECK(engine.run(ArrayView<const uint32_t>(words, 4), 100000) == F::Ok);
  bool app = false;
  for (const auto& m : w.gpu.methods()) app = app || (m.subchannel == 4 && m.method == 0x200 && m.value == 3);
  CHECK(app);
  const uint64_t old_va = b.va;
  engine.release(b);
  CHECK(b.va == 0 && !host.kernel_space()->translate(old_va).has_value());
  // The host stops and starts again (a suspend): the engine is stopped first, the old block's mapping went with the old space.
  engine.stop();
  CHECK(!engine.running() && engine.video_class() == 0 && !engine.mapped(a));
  CHECK(engine.run(ArrayView<const uint32_t>(words, 4), 100000) == F::Unsupported);
  host.stop();
  CHECK(host.start(w.setup()).ok());
  CHECK(engine.start(host) == F::Ok);
  CHECK(!engine.mapped(a));   // an address of the earlier start
  NvTuringVideoMemory c;
  CHECK(engine.allocate(4096, &c) && engine.mapped(c));
  engine.release(a);          // frees the memory; the new space is left as it is
  CHECK(a.va == 0 && host.kernel_space()->translate(c.va).has_value());
  engine.release(c);
  engine.stop();
  host.stop();
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

void channel_failures() {
  World w(0x164, gsp::NvGspVersion::R535);
  NvTuringGspHost host(w.gpu.arena);
  NvTuringGspChannel* c = nullptr;
  CHECK(host.create_channel(Kind::Copy, 2, &c) == F::BadArgument);   // not started
  CHECK(host.start(w.setup()).ok());
  const NvTuringInstmemCounts base = host.instmem().counts();
  CHECK(host.create_channel(Kind::Ofa, 0, &c) == F::Unsupported);        // 13.5
  CHECK(host.create_channel(Kind::Copy, 0, &c) == F::Unsupported);       // the GRCOPY
  CHECK(host.create_channel(Kind::Nvenc, 0, &c) == F::Unsupported);      // no context size
  CHECK(host.create_channel(Kind::Copy, 7, &c) == F::Unsupported);
  // RM refuses each step: nothing stays allocated, and a channel object RM made is freed again.
  const uint32_t channel_class = gsp::nv_gsp_classes(w.family()).gpfifo;
  const uint32_t copy_class = gsp::nv_gsp_engine_class(w.family(), Kind::Copy);
  struct Case {
    std::function<void()> arm;
    uint32_t frees;
  };
  const std::vector<Case> cases = {
      {[&] { w.rig.rm.alloc_status[channel_class] = 0x1f; }, 0},
      {[&] { w.rig.rm.control_status[kBind] = 0x1f; }, 1},
      {[&] { w.rig.rm.control_status[kSchedule] = 0x1f; }, 1},
      {[&] { w.rig.rm.alloc_status[copy_class] = 0x1f; }, 1},
  };
  for (const Case& k : cases) {
    w.rig.rm.alloc_status.clear();
    w.rig.rm.control_status.clear();
    w.rig.rm.clear_logs();
    k.arm();
    CHECK(host.create_channel(Kind::Copy, 2, &c) == F::Failed && c == nullptr);
    CHECK(!host.rm_error().ok());
    CHECK(w.rig.rm.count("free") == k.frees);
    CHECK(host.counts().channels == 0 && w.table.count() == 0);
    // (The kernel space keeps the page tables its first mappings made: only the objects must be back.)
    CHECK(host.instmem().counts().objects == base.objects);
  }
  w.rig.rm.alloc_status.clear();
  w.rig.rm.control_status.clear();
  // A refused promote on a video channel.
  w.rig.rm.control_status[kPromote] = 0x1f;
  CHECK(host.create_channel(Kind::Nvdec, 0, &c) == F::Failed);
  CHECK(host.instmem().counts().objects == base.objects && w.table.count() == 0);
  w.rig.rm.control_status.clear();

  // Every slot taken.
  std::vector<NvTuringGspChannel*> all;
  for (uint32_t i = 0; i < kNvTuringGspChannels; ++i) {
    CHECK(host.create_channel(Kind::Copy, 2, &c) == F::Ok);
    all.push_back(c);
  }
  CHECK(host.create_channel(Kind::Copy, 2, &c) == F::NoRoom);
  // RC_TRIGGERED: the channel is killed; submit and wait answer Killed; an unknown handle is counted.
  CHECK(host.channel_error(all[3]->handle));
  CHECK(!host.channel_error(0x1234) && !host.channel_error(0));
  CHECK(host.counts().channel_errors == 1 && host.counts().unmatched_errors == 2);
  const std::vector<uint32_t> words = copy_words(2, 0);
  uint32_t seq = 0;
  CHECK(host.submit(*all[3], ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Killed);
  CHECK(host.wait(*all[3], 1, 1000) == F::Killed);
  CHECK(host.submit(*all[4], ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Ok);
  // RM refuses a free: the channel keeps its memory and its slot; a later destroy frees it.
  const uint32_t handle = all[5]->handle;
  w.rig.rm.free_status[handle] = 0x1f;
  CHECK(host.destroy_channel(all[5]) == F::Failed && all[5]->used && host.counts().channels == kNvTuringGspChannels);
  w.rig.rm.free_status.clear();
  CHECK(host.destroy_channel(all[5]) == F::Ok && !all[5]->used);
  CHECK(host.destroy_channel(nullptr) == F::BadArgument);
  // stop() frees what is left, channels first.
  w.rig.rm.clear_logs();
  host.stop();
  CHECK(w.rig.rm.count("free 0xf1f") == kNvTuringGspChannels - 1);
  CHECK(w.rig.rm.order.size() >= 2 && w.rig.rm.order[w.rig.rm.order.size() - 2] == "control 0x801814" &&
        w.rig.rm.order.back() == "free 0x90f10001");
  CHECK(w.gpu.arena.live_device_allocations() == 0 && w.table.count() == 0);
}

// RC_TRIGGERED arrives on GSP-RM's dispatching thread while the owner keeps submitting on other channels.
void threads() {
  World w(0x164, gsp::NvGspVersion::R535);
  NvTuringGspHost host(w.gpu.arena);
  CHECK(host.start(w.setup()).ok());
  NvTuringGspChannel* victim = nullptr;
  NvTuringGspChannel* worker = nullptr;
  CHECK(host.create_channel(Kind::Copy, 2, &victim) == F::Ok && host.create_channel(Kind::Copy, 2, &worker) == F::Ok);
  std::atomic<bool> go{false};
  std::atomic<uint32_t> errors{0};
  std::thread dispatcher([&] {
    while (!go.load()) std::this_thread::yield();
    for (uint32_t i = 0; i < 200; ++i) {
      if (host.channel_error(victim->handle)) ++errors;
      (void)host.channel_error(0xdead0000u + i);
      std::this_thread::yield();
    }
  });
  const std::vector<uint32_t> words = copy_words(4, 0);
  go = true;
  uint32_t seq = 0;
  for (uint32_t i = 0; i < 200; ++i) {
    CHECK(host.submit(*worker, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Ok);
    const F v = host.submit(*victim, ArrayView<const uint32_t>(words.data(), words.size()), &seq);
    CHECK(v == F::Ok || v == F::Killed);
  }
  dispatcher.join();
  CHECK(errors.load() == 200 && host.counts().unmatched_errors == 200);
  CHECK(host.wait(*worker, 200, 1000) == F::Ok);
  CHECK(host.submit(*victim, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Killed);
  host.stop();
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

// The quirks of 16 on the GSP-RM path (status file L1). GSP-RM owns PFIFO, the runlists, the BAR bindings, the VPR scrub and the
// channel's RAMFC and subcontext words (GspRm.md 1, 10.6), so the host must not write any of them: its only BAR0 registers are the PRAMIN
// window (4.3), the host TLB invalidation of its own tables (9.5: 0xb830a0, 0xb830a4, 0xb830b0) and the doorbell (0xbb0090), and it does
// them in the 16 order: GPPut in USERD before the doorbell (a doorbell that ran before GPPut was written would find no work).
void gsp_path_quirks(uint16_t chipset, gsp::NvGspVersion version) {
  World w(chipset, version);
  NvTuringGspHost host(w.gpu.arena);
  CHECK(host.start(w.setup()).ok());
  NvTuringGspChannel* c = nullptr;
  CHECK(host.create_channel(Kind::Copy, 2, &c) == F::Ok && c != nullptr);
  const std::vector<uint32_t> words = copy_words(4, 0x10);
  uint32_t seq = 0;
  for (uint32_t i = 0; i < 3; ++i) CHECK(host.submit(*c, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Ok);
  CHECK(host.wait(*c, seq, 1000) == F::Ok);
  // Every submission ran: GPPut was in USERD when the doorbell rang.
  CHECK(w.methods_of(c->chid).size() == 3 * 4);
  CHECK(host.destroy_channel(c) == F::Ok);
  host.stop();
  const uint64_t window = nv_turing_platform(chip(chipset)).pramin_window_register;
  uint32_t doorbells = 0;
  for (const auto& write : w.gpu.regs.writes()) {
    const bool allowed = write.offset == window || write.offset == 0xb830a0 || write.offset == 0xb830a4 || write.offset == 0xb830b0 ||
                         write.offset == 0xbb0090;
    if (!allowed) printf("GSP path: host wrote BAR0 0x%06llx = 0x%llx\n", (unsigned long long)write.offset, (unsigned long long)write.value);
    CHECK(allowed);
    doorbells += write.offset == 0xbb0090;
  }
  CHECK(doorbells == 3);
  // Not one of the non-GSP quirk registers: the Turing doorbell enable, the BAR binds, the VPR status, PFIFO and the runlists.
  CHECK(w.gpu.regs.writes_to(0xb65000).empty() && w.gpu.regs.writes_to(0x1fa80c).empty());
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}


// The global GR buffers the plan of the World makes: BUNDLE_CB, PAGEPOOL, ATTRIBUTE_CB, FECS_EVENT, PRIV_ACCESS_MAP and
// UNRESTRICTED_PRIV_ACCESS_MAP (RTV_CB_GLOBAL is absent).
constexpr uint32_t kGlobals = 6;

// E7: the golden context at start, the scrubber channel on TU10x with 570.144, a graphics kernel channel, and the GR fini at stop.
void graphics(uint16_t chipset, gsp::NvGspVersion version, uint32_t bundle_cb) {
  World w(chipset, version);
  w.bundle_cb = bundle_cb;
  NvTuringGspHost host(w.gpu.arena);
  CHECK(host.start(w.setup()).ok());
  const bool scrubber = chipset == 0x164 && version == gsp::NvGspVersion::R570;
  const NvTuringGspGraphics g = host.graphics_status();
  CHECK(g.ready() && g.scrubber == scrubber && g.rm.ok());
  CHECK(std::string(nv_turing_gsp_graphics_step_name(g.step)) == "ready");
  // The plan on RM's internal client (the falcon query's), then the golden channel of 11.1.
  const drivertest::RmControl* plan = w.rig.rm.last_control(kGrPlan);
  CHECK(plan && plan->client == 0xc1e00001 && plan->object == 0x5d000003);
  std::vector<std::string> golden = {"control 0x20800a32", "alloc 0x90f10000", "control 0x90f10106", "alloc 0xf1f00000",
                                     "control 0xa06f0104", "control 0xa06f0103", "control 0x2080012b", "alloc 0x97000000",
                                     "free 0x97000000",   "free 0xf1f00000",     "free 0x90f10000"};
  if (scrubber) {
    for (const char* step : {"alloc 0xdada0042", "control 0x90f10106", "alloc 0xdada0045", "control 0xa06f0104", "control 0xa06f0103",
                             "control 0x2080012b", "alloc 0xdada0046", "control 0x20800a46"}) {
      golden.push_back(step);
    }
  }
  CHECK(w.rig.rm.order.size() == 5 + golden.size() &&
        std::vector<std::string>(w.rig.rm.order.begin() + 5, w.rig.rm.order.end()) == golden);
  // The golden VA space is RM-shared (not externally owned); its window levels: PD3, PD2, PD1 of the host's tables (9.1).
  const drivertest::RmAlloc* shared = w.rig.rm.find_alloc(gsp::kVaSpaceHandle);
  CHECK(shared && (rd32(shared->params, 4) & (1u << 3)) == 0);
  namespace C = gsp::r535::NV90F1_CTRL_VASPACE_COPY_SERVER_RESERVED_PDES_PARAMS;
  const drivertest::RmControl* pdes = nullptr;
  for (const drivertest::RmControl& k : w.rig.rm.calls) {
    if (k.cmd == kReservedPdes && k.object == gsp::kVaSpaceHandle) pdes = &k;
  }
  CHECK(pdes != nullptr);
  if (pdes != nullptr) {
    CHECK(rd64(pdes->params, C::kPageSize) == 0x20000000ull && rd64(pdes->params, C::kVirtAddrLo) == kWindow &&
          rd64(pdes->params, C::kVirtAddrHi) == kWindow + 0x20000000ull - 1 && rd32(pdes->params, C::kNumLevelsToCopy) == 3);
    const uint32_t shifts[3] = {47, 38, 29};
    const uint64_t sizes[3] = {4 * 8, 512 * 8, 512 * 8};
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK(rd32(pdes->params, C::kLevels + 24 * i + 20) == shifts[i] && rd64(pdes->params, C::kLevels + 24 * i + 8) == sizes[i]);
      CHECK(rd64(pdes->params, C::kLevels + 24 * i) != 0);
    }
  }
  // Every promote's buffers were reachable through the channel's root; RM's window entries were untouched when RM made the 3D objects.
  // (The golden promote maps 6 of its 8 entries, the two access maps go unmapped; the scrubber's later-channel promote maps all 7.)
  CHECK(w.promotes_checked == (scrubber ? 13u : 6u) && w.bad_promotes == 0 && w.damaged_windows == 0);
  // What stays: the global buffers (and the scrubber channel's MAIN, PATCH, instance memory and VA space).
  CHECK(host.gpu_memory().vram_blocks() == kGlobals + (scrubber ? 3u : 0u));
  CHECK(host.gpu_memory().shared_spaces() == (scrubber ? 1u : 0u));
  CHECK((host.gpu_memory().shared_space(0xdada0042) != nullptr) == scrubber && host.gpu_memory().shared_space(gsp::kVaSpaceHandle) == nullptr);
  if (scrubber) CHECK(host.scrubber_chid() == gsp::nv_gsp_first_chid(version) + kNvTuringGspChannels);
  const uint32_t mappings_before = host.gpu_memory().mappings();

  // A graphics kernel channel: 10.6 steps 3 to 5, the promote of the later-channel case, the 3D and compute objects.
  w.rig.rm.clear_logs();
  NvTuringGspChannel* c = nullptr;
  CHECK(host.create_channel(Kind::Graphics, 0, &c) == F::Ok && c != nullptr);
  if (c == nullptr) return;
  const NvTuringChip& ch = chip(chipset);
  CHECK(w.rig.rm.order == (std::vector<std::string>{drivertest::RmObjectModel::hex("alloc", c->handle), "control 0xa06f0104", "control 0xa06f0103",
                                                     "control 0x2080012b", drivertest::RmObjectModel::hex("alloc", kNvTuringGspObjectHandleBase | c->chid),
                                                     drivertest::RmObjectModel::hex("alloc", kNvTuringGspComputeHandleBase | c->chid)}));
  const drivertest::RmAlloc* a = w.rig.rm.find_alloc(c->handle);
  namespace P = gsp::r535::NV_CHANNEL_ALLOC_PARAMS;
  CHECK(a && rd32(a->params, P::kEngineType) == gsp::kNv2080Gr0 && rd32(a->params, P::kHVASpace) == kNvTuringGspVaSpaceHandle);
  CHECK(c->token == ((0u << 16) | c->chid));   // GR0's runlist 0
  namespace R = gsp::r535::NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS;
  const drivertest::RmControl* promote = w.rig.rm.last_control(kPromote);
  CHECK(promote && rd32(promote->params, R::kEngineType) == gsp::kNv2080Gr0 && rd32(promote->params, R::kChID) == c->chid &&
        rd32(promote->params, R::kHObject) == c->handle && rd32(promote->params, R::kEntryCount) == 7);   // no UNRESTRICTED map
  const drivertest::RmAlloc* threed = w.rig.rm.find_alloc(kNvTuringGspObjectHandleBase | c->chid);
  const drivertest::RmAlloc* compute = w.rig.rm.find_alloc(kNvTuringGspComputeHandleBase | c->chid);
  CHECK(threed && threed->parent == c->handle && threed->class_id == ch.classes.threed);
  CHECK(compute && compute->parent == c->handle && compute->class_id == ch.classes.compute);
  CHECK(c->object == (kNvTuringGspObjectHandleBase | c->chid) && c->compute_object == (kNvTuringGspComputeHandleBase | c->chid));
  // MAIN and PATCH of its own, mapped in the kernel space with the globals (PRIV_ACCESS_MAP mapped this time).
  CHECK(host.gpu_memory().vram_blocks() == kGlobals + (scrubber ? 3u : 0u) + 2);
  CHECK(host.gpu_memory().mappings() == mappings_before + 7);
  CHECK(c->gr_buffers.vaspace == kNvTuringGspVaSpaceHandle && c->gr_buffers.entries[0].owned && c->gr_buffers.entries[0].mapped);
  CHECK(host.kernel_space()->translate(c->gr_buffers.entries[0].va).has_value() &&
        host.kernel_space()->translate(c->gr_buffers.entries[0].va).value().physical == c->gr_buffers.entries[0].address);
  // 10.8 step 6 ran as the first submission: SET_OBJECT 3D on subchannel 0 and compute on 1 (host method 0).
  bool bound_3d = false, bound_compute = false;
  for (const auto& m : w.gpu.methods()) {
    if (m.channel != c->chid || m.method != 0) continue;
    bound_3d = bound_3d || (m.subchannel == 0 && m.value == ch.classes.threed);
    bound_compute = bound_compute || (m.subchannel == 1 && m.value == ch.classes.compute);
  }
  CHECK(bound_3d && bound_compute && c->sequence == 1 && host.wait(*c, 1, 1000) == F::Ok);
  // Work on the channel: a 3D method run on subchannel 0, then the fence.
  std::vector<uint32_t> words = copy_words(3, 0x77);
  words[0] &= ~(7u << 13);   // subchannel 0
  uint32_t seq = 0;
  CHECK(host.submit(*c, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Ok && host.wait(*c, seq, 1000) == F::Ok);
  const std::vector<FakeNvTuringHost::Method> ran = w.methods_of(c->chid);
  CHECK(ran.size() == 3 && ran[0].subchannel == 0 && ran[0].method == 0x400 && ran[2].value == 0x79);
  // Destroy: compute, 3D, channel (newest first); MAIN and PATCH go back, the globals stay.
  w.rig.rm.clear_logs();
  const uint64_t main_va = c->gr_buffers.entries[0].va;
  const uint32_t chid = c->chid, handle = c->handle;
  CHECK(host.destroy_channel(c) == F::Ok);
  CHECK(w.rig.rm.order == (std::vector<std::string>{drivertest::RmObjectModel::hex("free", kNvTuringGspComputeHandleBase | chid),
                                                     drivertest::RmObjectModel::hex("free", kNvTuringGspObjectHandleBase | chid),
                                                     drivertest::RmObjectModel::hex("free", handle)}));
  CHECK(!host.kernel_space()->translate(main_va).has_value());
  CHECK(host.gpu_memory().vram_blocks() == kGlobals + (scrubber ? 3u : 0u) && host.gpu_memory().mappings() == mappings_before);
  // A second channel reuses the globals.
  CHECK(host.create_channel(Kind::Graphics, 0, &c) == F::Ok);
  CHECK(host.gpu_memory().vram_blocks() == kGlobals + (scrubber ? 3u : 0u) + 2);
  // Stop: the channels, the GR fini of the scrubber channel, then the kernel space; nothing is left.
  w.rig.rm.clear_logs();
  host.stop();
  std::vector<std::string> down = {drivertest::RmObjectModel::hex("free", kNvTuringGspComputeHandleBase | c->chid),
                                   drivertest::RmObjectModel::hex("free", kNvTuringGspObjectHandleBase | c->chid),
                                   drivertest::RmObjectModel::hex("free", gsp::kChannelHandleBase | c->chid)};
  if (scrubber) {
    for (const char* step : {"control 0x20800a46", "free 0xdada0046", "free 0xdada0045", "free 0xdada0042"}) down.push_back(step);
  }
  down.push_back("control 0x801814");
  down.push_back("free 0x90f10001");
  CHECK(w.rig.rm.order == down);
  if (scrubber) {
    const drivertest::RmControl* war = w.rig.rm.last_control(kScrubberWar);
    CHECK(war && war->params.size() == 1 && war->params[0] == 1);   // bTeardown
  }
  CHECK(host.gpu_memory().vram_blocks() == 0 && host.gpu_memory().mappings() == 0 && host.gpu_memory().shared_spaces() == 0);
  CHECK(host.instmem().counts().objects == 0 && host.instmem().counts().tables == 0);
  CHECK(!host.graphics_status().ready());
  // A start after the stop does it all again (resume), with the same scrubber channel ID.
  w.rig.rm.clear_logs();
  CHECK(host.start(w.setup()).ok() && host.graphics_status().ready());
  if (scrubber) {
    const drivertest::RmAlloc* again = w.rig.rm.find_alloc(0xdada0045);
    const uint32_t flags = again ? rd32(again->params, P::kFlags) : 0;
    CHECK(again && (((flags >> 8) & 7) | (((flags >> 12) & 0x1ff) << 3)) == host.scrubber_chid());
  }
  host.abandon();   // RM gone: everything back without a call
  CHECK(host.gpu_memory().vram_blocks() == 0 && host.instmem().counts().objects == 0);
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

void graphics_failures() {
  // Graphics refused at each step: the host runs without it (copy channels work), graphics channels are refused, nothing of GR stays.
  struct Case {
    NvTuringGspGraphicsStep step;
    uint16_t chipset;
    gsp::NvGspVersion version;
    std::function<void(World&)> arm;
    uint32_t blocks_left;   // a refused scrubber channel leaves the golden context's globals
  };
  const std::vector<Case> cases = {
      {NvTuringGspGraphicsStep::NoGr, 0x172, gsp::NvGspVersion::R570, [](World& w) { w.entries.erase(w.entries.begin()); }, 0},
      {NvTuringGspGraphicsStep::Plan, 0x172, gsp::NvGspVersion::R570, [](World& w) { w.rig.rm.control_status[kGrPlan] = 0x1f; }, 0},
      {NvTuringGspGraphicsStep::Golden, 0x172, gsp::NvGspVersion::R570, [](World& w) { w.rig.rm.control_status[kReservedPdes] = 0x1f; }, 0},
      {NvTuringGspGraphicsStep::Golden, 0x172, gsp::NvGspVersion::R570, [](World& w) { w.rig.rm.control_status[kPromote] = 0x1f; }, 0},
      {NvTuringGspGraphicsStep::Golden, 0x172, gsp::NvGspVersion::R570,
       [](World& w) { w.rig.rm.alloc_status[gsp::nv_gsp_classes(w.family()).threed] = 0x1f; }, 0},
      {NvTuringGspGraphicsStep::Golden, 0x172, gsp::NvGspVersion::R570, [](World& w) { w.info.regions[0] = {0, 3 * kMiB - 1, 0, 0, false, false, false};
         w.info.region_count = 1; w.bundle_cb = 0x400000; }, 0},   // VRAM runs out
      {NvTuringGspGraphicsStep::Scrubber, 0x164, gsp::NvGspVersion::R570, [](World& w) { w.rig.rm.control_status[kScrubberWar] = 0x1f; }, kGlobals},
  };
  for (const Case& k : cases) {
    World w(k.chipset, k.version);
    k.arm(w);
    NvTuringGspHost host(w.gpu.arena);
    CHECK(host.start(w.setup()).ok());
    const NvTuringGspGraphics g = host.graphics_status();
    CHECK(g.step == k.step && !g.ready() && !g.scrubber);
    CHECK(g.rm.ok() == (k.step == NvTuringGspGraphicsStep::NoGr));
    CHECK(host.gpu_memory().vram_blocks() == k.blocks_left && host.gpu_memory().mappings() == 0 && host.gpu_memory().shared_spaces() == 0);
    CHECK(w.damaged_windows == 0);
    NvTuringGspChannel* c = nullptr;
    CHECK(host.create_channel(Kind::Graphics, 0, &c) == F::Unsupported && c == nullptr);
    w.rig.rm.alloc_status.clear();
    w.rig.rm.control_status.clear();
    CHECK(host.create_channel(Kind::Copy, 2, &c) == F::Ok);
    host.stop();
    CHECK(host.instmem().counts().objects == 0 && host.gpu_memory().vram_blocks() == 0);
    CHECK(w.gpu.arena.live_device_allocations() == 0);
  }

  // A graphics channel RM refuses at each step: the channel object freed again, MAIN and PATCH back, the globals kept.
  World w(0x172, gsp::NvGspVersion::R570);
  NvTuringGspHost host(w.gpu.arena);
  CHECK(host.start(w.setup()).ok() && host.graphics_status().ready());
  const NvTuringChip& ch = chip(0x172);
  const std::vector<std::function<void()>> arms = {
      [&] { w.rig.rm.control_status[kPromote] = 0x1f; },
      [&] { w.rig.rm.alloc_status[ch.classes.threed] = 0x1f; },
      [&] { w.rig.rm.alloc_status[ch.classes.compute] = 0x1f; },
  };
  for (const auto& arm : arms) {
    w.rig.rm.alloc_status.clear();
    w.rig.rm.control_status.clear();
    arm();
    NvTuringGspChannel* c = nullptr;
    CHECK(host.create_channel(Kind::Graphics, 0, &c) == F::Failed && c == nullptr && !host.rm_error().ok());
    CHECK(host.counts().channels == 0 && w.table.count() == 0);
    CHECK(host.gpu_memory().vram_blocks() == kGlobals && host.gpu_memory().mappings() == 0);
    CHECK(w.client.tracked_objects() == 3);   // device, subdevice, the kernel VA space: nothing of the channel
  }
  w.rig.rm.alloc_status.clear();
  w.rig.rm.control_status.clear();
  NvTuringGspChannel* c = nullptr;
  CHECK(host.create_channel(Kind::Graphics, 0, &c) == F::Ok);
  // RC_TRIGGERED kills a graphics channel like any other.
  CHECK(host.channel_error(c->handle));
  uint32_t seq = 0;
  const std::vector<uint32_t> words = copy_words(1, 0);
  CHECK(host.submit(*c, ArrayView<const uint32_t>(words.data(), words.size()), &seq) == F::Killed);
  CHECK(host.destroy_channel(c) == F::Ok);
  host.stop();
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

// The INvGspGpuMemory adapter's own refusals.
void gpu_memory() {
  World w(0x172, gsp::NvGspVersion::R570);
  NvTuringGspHost host(w.gpu.arena);
  NvTuringGspHost::GpuMemory& m = host.gpu_memory();
  uint64_t address = 0, va = 0;
  gsp::NvGspPdeLevel levels[gsp::kMaxPdeLevels];
  uint32_t count = 0;
  CHECK(!m.allocate_vram(0x1000, 0x1000, &address));   // not started: no VRAM
  CHECK(!m.reserve_rm_window(0x1234, levels, &count));
  CHECK(host.start(w.setup()).ok());
  const uint32_t blocks = m.vram_blocks(), maps = m.mappings();
  // VRAM: page sizes other than 4 KiB, 64 KiB, 2 MiB; zero bytes; more than VRAM holds; a block is page aligned, rounded and zeroed.
  CHECK(!m.allocate_vram(0x1000, 0x2000, &address) && !m.allocate_vram(0, 0x1000, &address) && !m.allocate_vram(0x1000, 0x1000, nullptr));
  CHECK(!m.allocate_vram(1ull << 40, 0x200000, &address) && !m.allocate_vram(~uint64_t{0} - 10, 0x1000, &address));
  w.gpu.set_vram32(0x8000000, 0xdeadbeef);   // a word a block may land on: must read 0 after the allocation
  CHECK(m.allocate_vram(0x11000, 0x10000, &address) && (address & 0xffff) == 0 && m.vram_blocks() == blocks + 1);
  bool zero = true;
  for (uint64_t at = 0; at < 0x20000; at += 4) zero = zero && w.gpu.vram32(address + at) == 0;
  CHECK(zero);
  // Mappings: unknown VA space, unaligned address, a bad alignment or page size; in the kernel space at the asked alignment.
  CHECK(!m.map(0x4242, address, 0x10000, 0x10000, 0, false, &va));
  CHECK(!m.map(kNvTuringGspVaSpaceHandle, address + 0x1000, 0x10000, 0x10000, 0, false, &va));
  CHECK(!m.map(kNvTuringGspVaSpaceHandle, address, 0x10000, 0x10000, 0x3000, false, &va));
  CHECK(!m.map(kNvTuringGspVaSpaceHandle, address, 0x10000, 0x8000, 0, false, &va) && !m.map(kNvTuringGspVaSpaceHandle, address, 0, 0x1000, 0, false, &va));
  CHECK(m.map(kNvTuringGspVaSpaceHandle, address, 0x11000, 0x10000, 0x40000, true, &va) && (va & 0x3ffff) == 0 && m.mappings() == maps + 1);
  const Optional<mf::NvMemFifoTranslation> t = host.kernel_space()->translate(va + 0x10000);
  CHECK(t.has_value() && t.value().physical == address + 0x10000 && t.value().page_shift == 16 && t.value().pte.read_only &&
        t.value().pte.privileged);
  m.unmap(kNvTuringGspVaSpaceHandle, va + 0x1000, 0x1000);   // not a mapping: nothing happens
  CHECK(m.mappings() == maps + 1);
  m.unmap(kNvTuringGspVaSpaceHandle, va, 0x11000);
  CHECK(m.mappings() == maps && !host.kernel_space()->translate(va).has_value());
  m.free_vram(address + 0x1000, 0x1000);   // not a block
  CHECK(m.vram_blocks() == blocks + 1);
  m.free_vram(address, 0x11000);
  CHECK(m.vram_blocks() == blocks);
  // RM-shared spaces: not for handle 0, the kernel space or a handle twice; at most two; the window is never handed out.
  CHECK(!m.reserve_rm_window(0, levels, &count) && !m.reserve_rm_window(kNvTuringGspVaSpaceHandle, levels, &count));
  CHECK(!m.reserve_rm_window(0x1111, nullptr, &count));
  CHECK(m.reserve_rm_window(0x1111, levels, &count) && count == 3);
  CHECK(!m.reserve_rm_window(0x1111, levels, &count));
  CHECK(m.reserve_rm_window(0x2222, levels, &count) && !m.reserve_rm_window(0x3333, levels, &count) && m.shared_spaces() == 2);
  CHECK(levels[0].address == m.shared_space(0x2222)->pdb().value().address);
  CHECK(m.allocate_vram(0x200000, 0x200000, &address));
  // Fill the space below the window with 2 MiB mappings of the one block at 64 MiB steps (63 fit between 1 MiB and 4 GiB): none may be
  // in the window, and the later ones go above it.
  std::vector<uint64_t> vas;
  bool outside = true;
  for (uint32_t i = 0; i < 70; ++i) {
    if (!m.map(0x2222, address, 0x200000, 0x200000, 0x4000000, false, &va)) break;
    outside = outside && (va + 0x200000 <= kWindow || va >= kWindow + 0x20000000ull);
    vas.push_back(va);
  }
  CHECK(vas.size() == 70 && outside);
  CHECK(vas.back() >= kWindow + 0x20000000ull);
  for (uint64_t v : vas) m.unmap(0x2222, v, 0x200000);
  m.free_vram(address, 0x200000);
  // A space released with mappings left takes them with it.
  CHECK(m.allocate_vram(0x1000, 0x1000, &address) && m.map(0x1111, address, 0x1000, 0x1000, 0, false, &va));
  m.release_vaspace(0x1111);
  m.release_vaspace(0x1111);   // twice: nothing
  CHECK(m.shared_spaces() == 1 && m.shared_space(0x1111) == nullptr && m.mappings() == maps);
  m.free_vram(address, 0x1000);
  host.stop();   // the second space and the globals go with the host
  CHECK(m.shared_spaces() == 0 && m.vram_blocks() == 0);
  CHECK(w.gpu.arena.live_device_allocations() == 0);
}

void pramin_space() {
  FakeNvTuringHost gpu(0x164);
  NvTuringInstmem mem(gpu.arena);
  mf::NvMemFifoVram v;
  v.size = 64 * kMiB;
  v.heaps[0] = {0x100000, 16 * kMiB, true, true};
  v.heap_count = 1;
  // A GSP-only chip takes instance memory only on the GSP-RM path.
  CHECK(mem.init(chip(0x194), gpu.bar0, v) == NvTuringMemStatus::Unsupported);
  CHECK(mem.init(chip(0x194), gpu.bar0, v, true) == NvTuringMemStatus::Ok);
  NvTuringPraminSpace space(mem, 0x123000, 0x200);
  space.write32(0x8c, 0x11223344u);
  CHECK(gpu.vram32(0x12308c) == 0x11223344u && space.read32(0x8c) == 0x11223344u);
  // Refused: past the end, misaligned, other widths, an unset space.
  space.write32(0x200, 1);
  space.write32(0x8e, 1);
  space.write(0x80, 8, 0x55);
  CHECK(gpu.vram32(0x123200) == 0 && gpu.vram32(0x123080) == 0);
  CHECK(space.read32(0x200) == 0xffffffffu && space.read(0x80, 2) == 0xffff && space.read(0x80, 8) == ~uint64_t{0});
  NvTuringPraminSpace unset;
  CHECK(unset.read32(0) == 0xffffffffu && unset.length() == 0);
  // A device that fell off the bus reads all-ones.
  gpu.set_dead(true);
  CHECK(space.read32(0x8c) == 0xffffffffu);
  gpu.set_dead(false);
  mem.shutdown();
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  pramin_space();
  start_up(0x164, gsp::NvGspVersion::R535);
  start_up(0x194, gsp::NvGspVersion::R570);
  start_failures();
  copy_channel(0x164, gsp::NvGspVersion::R535);
  copy_channel(0x172, gsp::NvGspVersion::R570);
  copy_channel(0x194, gsp::NvGspVersion::R570);
  video_channel();
  video_engine();
  channel_failures();
  gsp_path_quirks(0x164, gsp::NvGspVersion::R535);
  gsp_path_quirks(0x172, gsp::NvGspVersion::R570);
  gsp_path_quirks(0x194, gsp::NvGspVersion::R570);
  threads();
  graphics(0x164, gsp::NvGspVersion::R535, 0x10000);
  graphics(0x164, gsp::NvGspVersion::R570, 0x10000);
  graphics(0x172, gsp::NvGspVersion::R570, 0x200000);   // a 2 MiB page buffer
  graphics(0x194, gsp::NvGspVersion::R570, 0x10000);
  graphics_failures();
  gpu_memory();
  return nvturingtest::report("NvTuringGspHostTest");
}
