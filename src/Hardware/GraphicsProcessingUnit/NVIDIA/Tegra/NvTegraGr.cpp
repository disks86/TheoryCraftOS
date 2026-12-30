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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;
using nv_falcon::NvFalconStatus;

namespace {

// Unit addresses (MaxwellPascal.md 5.9, NVE0Kepler.md 5.5).
constexpr uint32_t gpc(uint32_t g, uint32_t r) { return 0x500000u + 0x8000u * g + r; }
constexpr uint32_t ppc(uint32_t g, uint32_t p, uint32_t r) { return 0x503000u + 0x8000u * g + 0x200u * p + r; }
constexpr uint32_t tpc(uint32_t g, uint32_t t, uint32_t r) { return 0x504000u + 0x8000u * g + 0x800u * t + r; }
constexpr uint32_t rop(uint32_t u, uint32_t r) { return 0x410000u + 0x400u * u + r; }
constexpr uint32_t gpc_bcast(uint32_t r) { return 0x418000u + r; }

constexpr uint32_t kPmcEnable = 0x000200, kPmcEnableGr = 0x1000;
constexpr uint32_t kFifoEngineStatusGr = 0x002640;   // ENGINE_STATUS of engine 0 (GR), bit 15 = context switch in progress
constexpr uint32_t kGrStatus = 0x400700, kGrBusy = 0x40060c;
constexpr uint32_t kGrFeFifo = 0x400500;
constexpr uint32_t kSccRamInit = 0x40802c;
constexpr uint32_t kFeFeature = 0x404170;            // 0x12 forces the front end on, 0x10 automatic; bit 4 busy
constexpr uint32_t kFePwrMode = 0x404154;
constexpr uint32_t kBundleData = 0x400204, kBundleAddress = 0x400200, kBundleControl = 0x400208;
constexpr uint32_t kMethodData = 0x40448c, kMethodAddress = 0x404488;
constexpr uint32_t kFecsCurrentContext = 0x409b00;

constexpr uint32_t kAll = 0xffffffffu;
constexpr uint32_t kHwwEnable = 0xc0000000u;

constexpr uint32_t kTrapEnables[] = {0x400108, 0x400138, 0x400118, 0x400130, 0x40011c, 0x400134};   // every exception source
constexpr uint32_t kFrontEndHww[] = {0x404000, 0x404600, 0x408030, 0x406018, 0x404490};
constexpr uint32_t kGpcHww[] = {0x0420, 0x0900, 0x1028, 0x0824};
constexpr uint32_t kHeaderWords[] = {0x1c, 0x20, 0x28, 0x2c};

}  // namespace

int nv_tegra_falcon_errno(NvFalconStatus status) {
  switch (status) {
    case NvFalconStatus::Ok: return 0;
    case NvFalconStatus::Timeout: return E::kEtimedout;
    case NvFalconStatus::BadArgument:
    case NvFalconStatus::BadImage: return E::kEinval;
    case NvFalconStatus::OutOfRange: return E::kErange;
    case NvFalconStatus::NoFirmware: return E::kEnoent;
    case NvFalconStatus::OutOfMemory: return E::kEnomem;
    case NvFalconStatus::Unsupported: return E::kEnodev;
    case NvFalconStatus::QueueFull: return E::kEagain;
    case NvFalconStatus::Protocol: return E::kEproto;
    default: return E::kEio;   // NotProbed, NoSignature, FirmwareError, PrivBlocked, DeviceLost
  }
}

// Where the buffer registers go: straight to BAR0 (the golden context) or into a channel's patch list.
class NvTegraGr::Sink {
 public:
  explicit Sink(driver::IRegisterSpace& bar0) : bar0_(&bar0) {}
  explicit Sink(ByteView list) : list_(list) {}
  void write(uint32_t reg, uint32_t value) {
    if (bar0_) {
      bar0_->write32(reg, value);
      return;
    }
    const uint64_t at = uint64_t{pairs_} * 8;
    ByteView entry;
    if (!list_.try_subview(at, 8, &entry)) [[unlikely]] {
      overflow_ = true;
      return;
    }
    for (uint32_t i = 0; i < 4; ++i) {
      entry[i] = static_cast<uint8_t>(reg >> (8 * i));
      entry[4 + i] = static_cast<uint8_t>(value >> (8 * i));
    }
    ++pairs_;
  }
  uint32_t pairs() const { return pairs_; }
  bool overflow() const { return overflow_; }

 private:
  driver::IRegisterSpace* bar0_ = nullptr;
  ByteView list_;
  uint32_t pairs_ = 0;
  bool overflow_ = false;
};

bool NvTegraGr::initialize(const Config& config) {
  kernel::ScopedMutex guard(mutex_);
  if (initialized_) [[unlikely]] return false;
  if (!config.bar0 || !config.time || !config.units || !config.fecs || !config.gpccs) [[unlikely]] return false;
  if (config.bar0->length() < 0x1000000u) [[unlikely]] return false;
  NvTegraGrChip chip;
  if (!nv_tegra_gr_chip(config.chip, &chip)) [[unlikely]] return false;
  const uint32_t chipset = config.chip == NvTegraGpuChip::Gk20a ? 0xea : config.chip == NvTegraGpuChip::Gm20b ? 0x12b : 0x13b;
  nv_falcon::NvFalconChip falcon_chip;
  if (!nv_falcon::nv_falcon_chip(chipset, &falcon_chip)) [[unlikely]] return false;
  if (config.fecs->config().engine != nv_falcon::NvFalconEngine::Fecs || config.gpccs->config().engine != nv_falcon::NvFalconEngine::Gpccs) [[unlikely]] {
    return false;
  }
  if (config.chip == NvTegraGpuChip::Gp10b && !config.secure_boot) [[unlikely]] return false;
  config_ = config;
  if (config.chip == NvTegraGpuChip::Gk20a) config_.secure_boot = false;   // GK20A has no ACR (8.5)
  chip_ = chip;
  falcon_chip_ = falcon_chip;
  initialized_ = true;
  return true;
}

int NvTegraGr::discover() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  NvTegraGrCounts counts;
  const uint32_t fs = read(0x409604);
  counts.gpc_count = fs & 0x1f;
  counts.rop_count = kepler() ? (fs >> 16) & 0x1f : read(0x12006c);
  if (pascal()) counts.rop_count &= 0xf;
  if (counts.gpc_count == 0 || counts.gpc_count > kGrMaxGpcs) [[unlikely]] return E::kEio;
  for (uint32_t g = 0; g < counts.gpc_count; ++g) {
    counts.tpc_count[g] = read(gpc(g, 0x2608)) & 0x1f;
    for (uint32_t p = 0; p < chip_.ppcs_per_gpc; ++p) counts.ppc_mask[g][p] = read(gpc(g, 0x0c30 + 4 * p));
  }
  NvTegraGrTopology topology;
  if (const int error = nv_tegra_gr_topology(chip_, counts, &topology); error != 0) [[unlikely]] return error;
  topology_ = topology;
  discovered_ = true;
  return 0;
}

int NvTegraGr::wait_idle() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  return wait_idle_locked();
}

int NvTegraGr::wait_idle_locked() {
  const bool idle = driver::IRegisterSpace::poll(*config_.time, kGrIdleTimeoutUs, kGrPollUs, [this] {
    (void)read(kGrStatus);   // refreshes the FIFO engine status
    if ((read(kPmcEnable) & kPmcEnableGr) == 0) return true;
    return (read(kGrBusy) & 1u) == 0 && (read(kFifoEngineStatusGr) & 0x8000u) == 0;
  });
  return idle ? 0 : E::kEtimedout;
}

void NvTegraGr::apply_registers(const NvTegraGrList& list) {
  for (uint32_t i = 0; i < list.count(); ++i) {
    const NvTegraGrAv entry = list.av(i);
    write(entry.address, entry.data);
  }
}

void NvTegraGr::apply_context(const NvTegraGrList& list) {
  for (uint32_t i = 0; i < list.count(); ++i) {
    const NvTegraGrAiv entry = list.aiv(i);
    write(entry.address, entry.data);
  }
}

// The bundle port (MaxwellPascal.md 11.1).
int NvTegraGr::send_bundles(const NvTegraGrList& list) {
  write(kBundleControl, 0x80000000u);
  int result = 0;
  uint32_t last = 0;
  for (uint32_t i = 0; i < list.count(); ++i) {
    const NvTegraGrAv entry = list.av(i);
    if (i == 0 || entry.data != last) write(kBundleData, entry.data);
    last = entry.data;
    write(kBundleAddress, entry.address);
    if ((entry.address & 0xffffu) == 0xe100u) {   // GO_IDLE
      if (const int error = wait_idle_locked(); error != 0) [[unlikely]] {
        result = error;
        break;
      }
    }
    if (!config_.bar0->poll32(kGrStatus, 0x4u, 0, *config_.time, kGrBundleTimeoutUs, kGrPollUs)) [[unlikely]] {
      result = E::kEtimedout;
      break;
    }
  }
  write(kBundleControl, 0);
  return result;
}

// The method-default port (MaxwellPascal.md 11.1).
void NvTegraGr::send_methods(const NvTegraGrList& list) {
  uint32_t last = 0;
  for (uint32_t i = 0; i < list.count(); ++i) {
    const NvTegraGrMethod m = list.method(i);
    if (i == 0 || m.data != last) write(kMethodData, m.data);
    last = m.data;
    write(kMethodAddress, 0x80000000u | m.class_id | (m.method << 14));
  }
}

// Zcull and screen tiles (MaxwellPascal.md 7.9 step 8; NVE0Kepler.md 11.6).
void NvTegraGr::zcull_setup() {
  uint32_t words[kGrTileSlots / 8] = {};
  const uint32_t count = nv_tegra_gr_zcull_map(topology_, nv_tegra_gr_zcull_tiles(chip_, topology_), words);
  for (uint32_t i = 0; i < count; ++i) write(gpc_bcast(0x0980 + 4 * i), words[i]);
  const uint32_t ratio = nv_tegra_gr_zcull_ratio(topology_);
  for (uint32_t g = 0; g < topology_.gpc_count; ++g) {
    write(gpc(g, 0x0914), (topology_.row_offset << 8) | topology_.tpc_count[g]);
    write(gpc(g, 0x0910), 0x00040000u | topology_.tpc_total);
    write(gpc(g, 0x0918), ratio);
  }
  write(gpc_bcast(0x3fd4), ratio);
}

void NvTegraGr::active_fbps(uint32_t count) {
  (void)config_.bar0->update32(0x408850, 0xf, count & 0xf);
  (void)config_.bar0->update32(0x408958, 0xf, count & 0xf);
}

// Tegra.md 11.4 "GK20A/GM20B graphics init", steps 1 to 8 (ZBC is loaded by the caller).
int NvTegraGr::init_gk20a_scheme(const NvTegraGrNetlist& netlist) {
  write(kSccRamInit, 1);
  apply_registers(netlist.nonctx());
  if (!config_.bar0->poll32(nv_falcon::gr::kFecsDmactl, 0x6, 0, *config_.time, kGrScrubTimeoutUs, kGrPollUs) ||
      !config_.bar0->poll32(nv_falcon::gr::kGpccsDmactl, 0x6, 0, *config_.time, kGrScrubTimeoutUs, kGrPollUs)) [[unlikely]] {
    return E::kEtimedout;
  }
  if (const int error = wait_idle_locked(); error != 0) [[unlikely]] return error;
  if (config_.chip == NvTegraGpuChip::Gm20b) {
    // GPC MMU init: without the ACR the non-secure falcons are given the (absent) WPR first (MaxwellPascal.md 7.3).
    if (!config_.secure_boot) {
      write(0x100ce4, kAll);
      if (read(0x100ce4) != kAll) [[unlikely]] return E::kEio;
    }
    write(0x418880, read(0x100c80) & 0xf000187fu);
    write(0x418890, 0);
    write(0x418894, 0);
    write(0x4188b0, read(0x100cc4));
    write(0x4188b4, read(0x100cc8));
    write(0x4188b8, read(0x100ccc));
    write(0x4188ac, read(0x100800));
  }
  set_bits(0x503018, 1);
  zcull_setup();
  active_fbps(read(0x120074));
  write(kGrFeFifo, 0x00010001);
  write(0x400100, kAll);
  write(0x40013c, kAll);
  write(0x409c24, 0x000f0000);
  write(0x404000, kHwwEnable);
  write(0x404600, kHwwEnable);
  if (kepler()) {
    write(0x419e44, 0x001ffffe);
    write(0x419e4c, 0x7f);
  } else {
    write(0x419e44, 0x00dffffe);
    write(0x419e4c, 0x5);
  }
  write(0x419d0c, 2);
  write(0x41ac94, (((1u << topology_.tpc_total) - 1) & 0xffu) << 16);
  for (const uint32_t reg : kTrapEnables) write(reg, kAll);
  return 0;
}

// MaxwellPascal.md 7.9 for the Pascal path, with GP10B's one GPC and two TPCs.
int NvTegraGr::init_gp10b(const NvTegraGrNetlist& netlist) {
  (void)config_.bar0->update32(kGrFeFifo, 0x00010001, 0);
  write(0x418880, read(0x100c80) & 0xf0001fffu);
  write(0x418890, 0);
  write(0x418894, 0);
  write(0x4188b4, read(0x100cc8));
  write(0x4188b8, read(0x100ccc));
  write(0x4188b0, read(0x100cc4));
  apply_registers(netlist.nonctx());
  if (const int error = wait_idle_locked(); error != 0) [[unlikely]] return error;
  set_bits(0x503018, 1);
  zcull_setup();
  write(gpc_bcast(0x08ac), read(0x100800));
  write(gpc_bcast(0x033c), read(0x100804));
  active_fbps(read(0x12006c) & 0xf);
  write(kGrFeFifo, 0x00010001);
  write(0x400100, kAll);
  write(0x40013c, kAll);
  write(0x400124, 2);
  write(0x409c24, 0x000e0002);
  write(0x405848, kHwwEnable);
  set_bits(0x40584c, 1);
  for (const uint32_t reg : kFrontEndHww) write(reg, kHwwEnable);
  write(0x407020, 0x40000000);
  write(0x405840, kHwwEnable);
  write(0x405844, 0x00ffffff);
  set_bits(0x419cc0, 0x8);
  for (uint32_t g = 0; g < topology_.gpc_count; ++g) {
    for (uint32_t p = 0; p < topology_.ppcs_per_gpc; ++p) {
      if (topology_.ppc_mask[g][p] != 0) write(ppc(g, p, 0x038), kHwwEnable);
    }
  }
  for (uint32_t g = 0; g < topology_.gpc_count; ++g) {
    for (const uint32_t r : kGpcHww) write(gpc(g, r), kHwwEnable);
    for (uint32_t t = 0; t < topology_.tpc_count[g]; ++t) {
      write(tpc(g, t, 0x508), kAll);
      write(tpc(g, t, 0x50c), kAll);
      write(tpc(g, t, 0x224), kHwwEnable);
      write(tpc(g, t, 0x084), kHwwEnable);
      write(tpc(g, t, 0x430), kHwwEnable);
      write(tpc(g, t, 0x644), 0x00dffffe);
      write(tpc(g, t, 0x64c), 0x00000105);
    }
    write(gpc(g, 0x2c90), kAll);
    write(gpc(g, 0x2c94), kAll);
  }
  for (uint32_t u = 0; u < topology_.rop_count; ++u) {
    write(rop(u, 0x144), 0x40000000);
    write(rop(u, 0x070), 0x40000000);
    write(rop(u, 0x204), kAll);
    write(rop(u, 0x208), kAll);
  }
  for (const uint32_t reg : kTrapEnables) write(reg, kAll);
  return 0;
}

int NvTegraGr::init(const NvTegraGrNetlist& netlist) {
  kernel::ScopedMutex guard(mutex_);
  if (!discovered_) [[unlikely]] return E::kEperm;
  if (!netlist.loaded()) [[unlikely]] return E::kEinval;
  inited_ = false;
  started_ = false;
  const int error = pascal() ? init_gp10b(netlist) : init_gk20a_scheme(netlist);
  if (error != 0) [[unlikely]] return error;
  if (const int zbc = load_zbc_defaults_locked(); zbc != 0) [[unlikely]] return zbc;
  inited_ = true;
  return 0;
}

// --- ZBC (NVE0Kepler.md 11.8, MaxwellPascal.md 11.5)

int NvTegraGr::zbc_color(uint32_t index, uint32_t format, ArrayView<const uint32_t> ds, ArrayView<const uint32_t> l2) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  return zbc_color_locked(index, format, ds, l2);
}

int NvTegraGr::zbc_depth(uint32_t index, uint32_t format, uint32_t value) {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  return zbc_depth_locked(index, format, value);
}

int NvTegraGr::load_zbc_defaults() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEperm;
  return load_zbc_defaults_locked();
}

int NvTegraGr::zbc_color_locked(uint32_t index, uint32_t format, ArrayView<const uint32_t> ds, ArrayView<const uint32_t> l2) {
  if (index == 0 || index >= kGrZbcEntries || ds.size() != 4 || l2.size() != 4 || format > 0x7f) [[unlikely]] return E::kEinval;
  if (pascal()) {
    const uint32_t z = index - 1;
    if (format != 0) {
      write(0x418010 + 4 * z, ds[0]);
      write(0x41804c + 4 * z, ds[1]);
      write(0x418088 + 4 * z, ds[2]);
      write(0x4180c4 + 4 * z, ds[3]);
    }
    (void)config_.bar0->update32(0x418100 + 4 * (z / 4), 0x7fu << ((z % 4) * 7), format << ((z % 4) * 7));
  } else {
    if (format != 0) {
      for (uint32_t i = 0; i < 4; ++i) write(0x405804 + 4 * i, ds[i]);
    }
    write(0x405814, format);
    write(0x405820, index);
    write(0x405824, 4);
  }
  return config_.units->zbc_color(index, l2);
}

int NvTegraGr::zbc_depth_locked(uint32_t index, uint32_t format, uint32_t value) {
  if (index == 0 || index >= kGrZbcEntries || format > 0x7f) [[unlikely]] return E::kEinval;
  if (pascal()) {
    const uint32_t z = index - 1;
    if (format != 0) write(0x418110 + 4 * z, value);
    (void)config_.bar0->update32(0x41814c + 4 * (z / 4), 0x7fu << ((z % 4) * 7), format << ((z % 4) * 7));
  } else {
    if (format != 0) write(0x405818, value);
    write(0x40581c, format);
    write(0x405820, index);
    write(0x405824, 5);
  }
  return config_.units->zbc_depth(index, value);
}

int NvTegraGr::load_zbc_defaults_locked() {
  static constexpr uint32_t kZero[4] = {0, 0, 0, 0};
  static constexpr uint32_t kOneFloat[4] = {0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000};
  static constexpr uint32_t kOnes[4] = {kAll, kAll, kAll, kAll};
  struct Color {
    uint32_t format;
    const uint32_t* ds;
    const uint32_t* l2;
  };
  const Color colors[4] = {{zbc_format::kZero, kZero, kZero},
                           {zbc_format::kUnormOne, kOneFloat, kOnes},
                           {zbc_format::kFloat32, kZero, kZero},
                           {zbc_format::kFloat32, kOneFloat, kOneFloat}};
  for (uint32_t i = 1; i < kGrZbcEntries; ++i) {
    const Color c = i <= 4 ? colors[i - 1] : Color{zbc_format::kInvalid, kZero, kZero};
    if (const int error = zbc_color_locked(i, c.format, ArrayView<const uint32_t>(c.ds, 4), ArrayView<const uint32_t>(c.l2, 4)); error != 0) [[unlikely]] {
      return error;
    }
  }
  for (uint32_t i = 1; i < kGrZbcEntries; ++i) {
    const uint32_t format = i <= 2 ? zbc_format::kDepthFp32 : zbc_format::kInvalid;
    const uint32_t value = i == 2 ? 0x3f800000u : 0;
    if (const int error = zbc_depth_locked(i, format, value); error != 0) [[unlikely]] return error;
  }
  return 0;
}

// --- The context-switch falcons

int NvTegraGr::start(const NvTegraGrNetlist& netlist) {
  kernel::ScopedMutex guard(mutex_);
  if (!inited_) [[unlikely]] return E::kEperm;
  if (!netlist.loaded()) [[unlikely]] return E::kEinval;
  started_ = false;
  nv_falcon::NvFalconGrImages images;
  if (!config_.secure_boot) {
    images.fecs_code = netlist.image(NvTegraGrFile::FecsInst);
    images.fecs_data = netlist.image(NvTegraGrFile::FecsData);
  }
  if (!pascal()) {   // GM20B's GPCCS is not managed by its ACR (MaxwellPascal.md 7.10 step 1)
    images.gpccs_code = netlist.image(NvTegraGrFile::GpccsInst);
    images.gpccs_data = netlist.image(NvTegraGrFile::GpccsData);
    if (images.gpccs_code.empty()) [[unlikely]] return E::kEinval;
  }
  if (!config_.secure_boot && images.fecs_code.empty()) [[unlikely]] return E::kEinval;
  nv_falcon::NvFalconGr falcons(*config_.fecs, *config_.gpccs, falcon_chip_);
  nv_falcon::NvFalconGrSizes sizes;
  if (const int error = nv_tegra_falcon_errno(falcons.start_external(images, &sizes)); error != 0) [[unlikely]] return error;
  if (sizes.context == 0 || sizes.context > kGrContextMax || (sizes.context & 3u) != 0) [[unlikely]] return E::kEio;
  sizes_ = sizes;
  started_ = true;
  return 0;
}

// --- Global buffers (NVE0Kepler.md 11.2, 11.3; MaxwellPascal.md 11.2)

void NvTegraGr::emit_page_pool(Sink& sink, uint64_t va) {
  const uint32_t pp = static_cast<uint32_t>(va >> 8);
  sink.write(0x40800c, pp);
  sink.write(0x408010, pascal() ? 0x8007d800u : 0x80000000u);
  sink.write(0x419004, pp);
  sink.write(0x419008, 0);
  if (!pascal()) sink.write(0x4064cc, 0x80000000u);
  if (config_.chip == NvTegraGpuChip::Gm20b) sink.write(0x418e30, 0x80000000u);
}

void NvTegraGr::emit_bundle(Sink& sink, uint64_t va) {
  const uint32_t b = static_cast<uint32_t>(va >> 8);
  const uint32_t size = 0x80000000u | (chip_.bundle_bytes >> 8);
  sink.write(0x408004, b);
  sink.write(0x408008, size);
  sink.write(kepler() ? 0x418808u : 0x418e24u, b);
  sink.write(kepler() ? 0x41880cu : 0x418e28u, size);
  sink.write(0x4064c8, (nv_tegra_gr_bundle_state_limit(chip_) << 16) | chip_.bundle_token_limit);
}

void NvTegraGr::emit_attrib(Sink& sink, uint64_t va) {
  const uint32_t a = static_cast<uint32_t>(va >> 12);
  sink.write(0x418810, 0x80000000u | a);
  sink.write(0x419848, 0x10000000u | a);
  if (kepler()) return;
  sink.write(0x419c2c, 0x10000000u | a);
  if (pascal()) {
    sink.write(0x419b00, a);
    sink.write(0x419b04, 0x80000000u | (nv_tegra_gr_attrib_bytes(chip_, topology_) >> 7));
  }
}

void NvTegraGr::emit_attrib_setup(Sink& sink) {
  const NvTegraGrTopology& t = topology_;
  const uint32_t alpha = chip_.alpha_nr, beta = chip_.attrib_nr;
  if (kepler()) {
    sink.write(0x405830, (beta << 16) | alpha);
    sink.write(0x4064c4, ((alpha / 4) << 16) | 0xffffu);
    uint32_t bo = 0, ao = chip_.attrib_nr_max * t.tpc_total;
    for (uint32_t g = 0; g < t.gpc_count; ++g) {
      for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p) {
        if (t.ppc_mask[g][p] == 0) continue;
        const uint32_t n = t.ppc_tpcs[g][p];
        sink.write(ppc(g, p, 0x0c0), (1u << 28) | ((beta * n) << 16) | bo);
        bo += chip_.attrib_nr_max * n;
        sink.write(ppc(g, p, 0x0e4), ((alpha * n) << 16) | ao);
        ao += chip_.alpha_nr_max * n;
      }
    }
    // The LTC values are carried into the context unchanged (NVE0Kepler.md 11.3 step 4).
    sink.write(0x17e91c, read(0x17e91c));
    sink.write(0x17e920, read(0x17e920));
    return;
  }
  if (pascal()) {
    sink.write(0x405830, beta);
    sink.write(0x40585c, alpha);
  } else {
    sink.write(0x405830, (beta << 16) | alpha);
  }
  sink.write(0x4064c4, ((alpha / 4) << 16) | 0xffffu);
  uint32_t bo = pascal() ? chip_.alpha_nr_max * t.tpc_total : 0;
  uint32_t ao = pascal() ? 0 : chip_.attrib_nr_max * t.tpc_total;
  uint32_t index = 0;
  for (uint32_t g = 0; g < t.gpc_count; ++g) {
    for (uint32_t p = 0; p < t.ppcs_per_gpc; ++p, ++index) {
      if (t.ppc_mask[g][p] == 0) continue;
      const uint32_t n = t.ppc_tpcs[g][p];
      const uint32_t as = alpha * n;
      const uint32_t bs = pascal() ? beta * t.ppc_tpc_max : beta * n;
      sink.write(ppc(g, p, 0x0c0), bs);
      sink.write(ppc(g, p, 0x0f4), bo);
      if (pascal()) sink.write(ppc(g, p, 0x0f0), bs);
      bo += pascal() ? chip_.attrib_nr_max * t.ppc_tpc_max : chip_.attrib_nr_max * n;
      sink.write(ppc(g, p, 0x0e4), as);
      sink.write(ppc(g, p, 0x0f8), ao);
      ao += chip_.alpha_nr_max * n;
      sink.write(0x418ea0 + 4 * index, pascal() ? bs : (((bs / 3) << 16) | bs));
    }
  }
  if (pascal()) {
    sink.write(0x418eec, 0);
    sink.write(0x41befc, 0);
  }
}

bool NvTegraGr::buffers_aligned(const NvTegraGrBuffers& buffers) {
  return (buffers.page_pool & 0xffu) == 0 && (buffers.bundle & 0xffu) == 0 && (buffers.attrib & 0xfffu) == 0 && buffers.page_pool != 0 &&
         buffers.bundle != 0 && buffers.attrib != 0 && (buffers.page_pool >> 40) == 0 && (buffers.bundle >> 40) == 0 && (buffers.attrib >> 44) == 0;
}

int NvTegraGr::write_patch_list(const NvTegraGrBuffers& buffers, ByteView list, uint32_t* pairs) {
  kernel::ScopedMutex guard(mutex_);
  if (!discovered_) [[unlikely]] return E::kEperm;
  if (!pairs || !buffers_aligned(buffers)) [[unlikely]] return E::kEinval;
  Sink sink(list);
  emit_page_pool(sink, buffers.page_pool);
  emit_bundle(sink, buffers.bundle);
  emit_attrib(sink, buffers.attrib);
  emit_attrib_setup(sink);
  if (sink.overflow()) [[unlikely]] return E::kEinval;
  *pairs = sink.pairs();
  return 0;
}

// --- Golden context

void NvTegraGr::unit_enables() {
  set_bits(0x418c6c, 1u << 0);
  set_bits(0x41980c, 1u << 4);
  set_bits(0x41be08, 1u << 2);
  set_bits(0x4064c0, 1u << 31);
  set_bits(0x405800, 1u << 27);
  set_bits(0x419c00, 1u << 3);
}

// Floorsweeping: NVE0Kepler.md 11.6 for GK20A, MaxwellPascal.md 7.8 for GM20B (steps 1 to 3 and the GM20B extras of 7.10) and GP10B (1 to 10).
void NvTegraGr::floorsweep() {
  const NvTegraGrTopology& t = topology_;
  for (uint32_t s = 0; s < t.sm_count; ++s) {
    const uint32_t g = t.sm[s].gpc, tp = t.sm[s].tpc;
    write(tpc(g, tp, 0x698), s);
    if (kepler()) write(tpc(g, tp, 0x4e8), s);
    write(gpc(g, 0x0c10 + 4 * tp), s);
    write(tpc(g, tp, 0x088), s);
  }
  if (kepler()) {
    for (uint32_t g = 0; g < t.gpc_count; ++g) {
      write(gpc(g, 0x0c08), t.tpc_count[g]);
      write(gpc(g, 0x0c8c), t.tpc_count[g]);
    }
  }
  uint32_t per_gpc[4] = {};
  for (uint32_t g = 0; g < t.gpc_count; ++g) per_gpc[g / 8] |= t.tpc_count[g] << ((g % 8) * 4);
  for (uint32_t i = 0; i < 4; ++i) write(0x405870 + 4 * i, per_gpc[i]);
  for (uint32_t i = 0; i < 4; ++i) write(0x406028 + 4 * i, per_gpc[i]);
  const NvTegraGrRopMapping m = nv_tegra_gr_rop_mapping(t);
  write(0x418bb8, m.config);
  for (uint32_t i = 0; i < 6; ++i) write(0x418b08 + 4 * i, m.data[i]);
  write(0x41bfd0, m.config | m.d0);
  write(0x41bfe4, m.d1);
  for (uint32_t i = 0; i < 6; ++i) write(0x41bf00 + 4 * i, m.data[i]);
  write(0x4078bc, m.config);
  for (uint32_t i = 0; i < 6; ++i) write(0x40780c + 4 * i, m.data[i]);
  if (kepler()) {
    const NvTegraGrAlphaBeta ab = nv_tegra_gr_alpha_beta(t);
    for (uint32_t i = 0; i < kGrAlphaBetaRows; ++i) {
      write(0x406800 + 0x20 * i, static_cast<uint32_t>(ab.alpha[i]));
      write(0x406c00 + 0x20 * i, static_cast<uint32_t>(ab.beta[i]));
    }
  }
  if (pascal()) {
    uint32_t skip[kGrSkipWords] = {};
    nv_tegra_gr_skip_table(t, skip);
    for (uint32_t i = 0; i < kGrSkipWords; ++i) write(0x4064d0 + 4 * i, skip[i]);
    write(0x406500, 0);
  } else {
    for (uint32_t i = 0; i < kGrSkipWords; ++i) write(0x4064d0 + 4 * i, 0);
  }
  write(0x405b00, (t.tpc_total << 8) | t.gpc_count);
  if (kepler()) {
    // GK20A follows GK104 (Tegra.md 11.4 "as GK104"): 0x419f78 bits 0 and 3 cleared; then the GK20A extra bit.
    (void)config_.bar0->update32(0x419f78, 0x9, 0);
    set_bits(0x5044b0, 0x08000000);
    return;
  }
  if (!pascal()) write(0x408908, read(0x410108) | 0x80000000u);
  write(0x4041c4, nv_tegra_gr_tpc_mask(chip_, t));
  const NvTegraGrSmConfig sm = nv_tegra_gr_sm_config(chip_, t);
  for (uint32_t i = 0; i < sm.dist_count; ++i) write(0x405b60 + 4 * i, sm.dist[i]);
  for (uint32_t i = 0; i < sm.gpc_count; ++i) write(0x405ba0 + 4 * i, sm.gpcs[i]);
}

int NvTegraGr::golden_main(const NvTegraGrNetlist& netlist, const NvTegraGrBuffers& buffers) {
  Sink direct(*config_.bar0);
  apply_context(netlist.ctx());
  if (const int error = wait_idle_locked(); error != 0) [[unlikely]] return error;
  const uint32_t saved = read(kFePwrMode);
  write(kFePwrMode, 0);
  if (pascal()) {
    // GM200+ order (MaxwellPascal.md 7.10 step 4).
    emit_page_pool(direct, buffers.page_pool);
    emit_bundle(direct, buffers.bundle);
    emit_attrib(direct, buffers.attrib);
    emit_attrib_setup(direct);
    unit_enables();
    floorsweep();
    int error = wait_idle_locked();
    if (error == 0) error = send_bundles(netlist.bundles());
    write(kFePwrMode, saved);
    if (error != 0) [[unlikely]] return error;
    send_methods(netlist.methods());
    return wait_idle_locked();
  }
  // GK20A and GM20B order (Tegra.md 11.4 golden context; MaxwellPascal.md 7.10 "GM20B differs in order").
  emit_attrib(direct, buffers.attrib);
  emit_attrib_setup(direct);
  unit_enables();
  floorsweep();
  int error = wait_idle_locked();
  write(kFePwrMode, saved);
  if (error == 0) error = wait_idle_locked();
  if (error != 0) [[unlikely]] return error;
  send_methods(netlist.methods());
  if (const int idle = wait_idle_locked(); idle != 0) [[unlikely]] return idle;
  if (const int bundles = send_bundles(netlist.bundles()); bundles != 0) [[unlikely]] return bundles;
  emit_page_pool(direct, buffers.page_pool);
  emit_bundle(direct, buffers.bundle);
  return 0;
}

int NvTegraGr::write_context_pointer(ByteView instance, uint64_t va) {
  if (instance.size() < 0x218 || (va & 0xfffu) != 0 || (va >> 40) != 0) [[unlikely]] return E::kEinval;
  const uint32_t lo = static_cast<uint32_t>(va) | 0x4u;   // bit 2 WFI_MODE: the pointer is virtual
  const uint32_t hi = static_cast<uint32_t>(va >> 32) & 0xffu;
  for (uint32_t i = 0; i < 4; ++i) {
    instance[0x210 + i] = static_cast<uint8_t>(lo >> (8 * i));
    instance[0x214 + i] = static_cast<uint8_t>(hi >> (8 * i));
  }
  return 0;
}

void NvTegraGr::clear_context_pointer(ByteView instance) {
  ByteView words;
  if (instance.try_subview(0x210, 8, &words)) words.fill(0);
}

int NvTegraGr::write_channel_context(ByteView image, ConstByteView golden, uint64_t patch_va, uint32_t pairs) {
  if (golden.size() < 0x100 || image.size() < golden.size() || pairs > kGrPatchListBytes / 8) [[unlikely]] return E::kEinval;
  if (!image.first(golden.size()).copy_from(golden)) [[unlikely]] return E::kEinval;
  const auto put = [&image](uint32_t at, uint32_t value) {
    for (uint32_t i = 0; i < 4; ++i) image[at + i] = static_cast<uint8_t>(value >> (8 * i));
  };
  put(0xf4, 0);
  put(0xf8, 0);
  put(0x10, pairs);
  put(0x14, static_cast<uint32_t>(patch_va));
  put(0x18, static_cast<uint32_t>(patch_va >> 32));
  put(0x1c, 1);   // ZCULL mode: no context switch
  put(0x20, 0);
  put(0x28, 0);   // PM: not saved
  put(0x2c, 0);
  return 0;
}

int NvTegraGr::generate_golden(const NvTegraGrNetlist& netlist, const NvTegraGrGoldenTarget& target, ByteBuffer& golden) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return E::kEperm;
  if (!netlist.loaded() || !target.memory || !target.instance || !target.context || !buffers_aligned(target.buffers)) [[unlikely]] return E::kEinval;
  const uint64_t image_va = target.context_va + kGrContextReserved;
  if ((target.context_va & 0xfffu) != 0 || target.context->bytes < uint64_t{kGrContextReserved} + sizes_.context || target.instance->bytes < 0x1000 ||
      (target.instance->gpu_address & 0xfffu) != 0) [[unlikely]] {
    return E::kEinval;
  }
  NvTegraGpuMemory& memory = *target.memory;
  const uint32_t word = instance_word(target.instance->gpu_address);

  // 1. Front end on, context-switch units reset, automatic again, SCC RAM initialised.
  write(kFeFeature, 0x12);
  if (!config_.bar0->poll32(kFeFeature, 0x10, 0, *config_.time, kGrIdleTimeoutUs, kGrPollUs)) [[unlikely]] return E::kEtimedout;
  nv_falcon::NvFalconGr falcons(*config_.fecs, *config_.gpccs, falcon_chip_);
  if (const int error = nv_tegra_falcon_errno(falcons.reset()); error != 0) [[unlikely]] return error;
  write(kFeFeature, 0x10);
  if (!config_.bar0->poll32(kFeFeature, 0x10, 0, *config_.time, kGrIdleTimeoutUs, kGrPollUs)) [[unlikely]] return E::kEtimedout;
  write(kSccRamInit, 1);

  // 2. The context pointer in the temporary channel's instance block.
  ByteView view;
  if (const int error = memory.acquire(target.instance, NvTegraGpuAccess::Write, &view); error != 0) [[unlikely]] return error;
  int error = write_context_pointer(view, image_va);
  if (const int released = memory.release(target.instance, NvTegraGpuAccess::Write); error == 0) error = released;
  if (error != 0) [[unlikely]] return error;

  const auto clear_pointer = [&memory, &target] {
    ByteView block;
    if (memory.acquire(target.instance, NvTegraGpuAccess::Write, &block) == 0) {
      clear_context_pointer(block);
      (void)memory.release(target.instance, NvTegraGpuAccess::Write);
    }
  };

  // 3. Bind, then the header words of NVIDIA's firmware.
  error = nv_tegra_falcon_errno(falcons.bind_pointer(word));
  if (error == 0) error = memory.acquire(target.context, NvTegraGpuAccess::Write, &view);
  if (error != 0) [[unlikely]] {
    clear_pointer();
    return error;
  }
  ByteView header = view.subview(kGrContextReserved, 0x30);
  for (const uint32_t at : kHeaderWords) {
    const uint32_t value = at == 0x1c ? 1u : 0u;
    for (uint32_t i = 0; i < 4; ++i) header[at + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  error = memory.release(target.context, NvTegraGpuAccess::Write);

  // 4. The content, 5. the save.
  if (error == 0) error = golden_main(netlist, target.buffers);
  if (error == 0) error = nv_tegra_falcon_errno(falcons.wfi_golden_save(word));
  if (error == 0) (void)config_.bar0->update32(kFecsCurrentContext, 0x80000000u, 0);

  // 6. The image copied out.
  if (error == 0) error = memory.acquire(target.context, NvTegraGpuAccess::Read, &view);
  if (error == 0) {
    golden.clear();
    if (!golden.append(view.subview(kGrContextReserved, sizes_.context))) [[unlikely]] error = E::kEnomem;
    if (const int released = memory.release(target.context, NvTegraGpuAccess::Read); error == 0) error = released;
    if (error != 0) golden.clear();
  }
  clear_pointer();
  return error;
}

}  // namespace hardware::nv_tegra
