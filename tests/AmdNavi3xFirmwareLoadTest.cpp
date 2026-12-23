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

// Host test of the GC 11 firmware load paths (Navi3x.md 7.3 steps 1 to 3, 8.3 to 8.8, 10.7 step 1) against register models of the GC
// block: the exact register writes of every sequence, every poll running out (with the time it waited), the IMU RLC RAM table with its
// run-time values, the backdoor auto-load buffer built from a hand-made TOC (every copy, the zero fill, the load mask in the TOC), every
// truncated prefix and bit flip of that TOC, and the direct loads. The cache-control registers are modelled as the document describes
// them: writing an invalidate or prime bit makes the matching "complete" / "primed" bit read 1.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
using Id = hardware::amd_fw::RlcAutoloadIdGc11;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
uint64_t at(reg::Reg r) { return reg::gc_byte(r); }
template <class R> uint64_t at() { return reg::gc_byte(R::kRegister); }
IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }
ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }
ByteView view(std::vector<uint8_t>& b) { return ByteView(b.data(), b.size()); }
uint32_t m(hardware::driver::RegisterField f) { return static_cast<uint32_t>(f.mask()); }

std::vector<uint8_t> pattern(size_t bytes, uint8_t seed) {
  std::vector<uint8_t> b(bytes);
  for (size_t i = 0; i < bytes; ++i) b[i] = static_cast<uint8_t>(seed + i * 3);
  return b;
}
uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }

// Values written to `offset`, from writes in order.
std::vector<uint64_t> values(const RegisterModel& model, uint64_t offset) { return model.writes_to(offset); }

// The IC_OP_CNTL / DC_OP_CNTL model: a written request bit makes its completion bit read 1.
void cache_op(RegisterModel& mmio, uint64_t offset, uint32_t request, uint32_t done) {
  mmio.define(offset).on_write([&mmio, offset, request, done](uint64_t value) {
    if (value & request) mmio.poke_bits(offset, done);
  });
}

class FakeImuPower final : public IGfxImuPower {
 public:
  explicit FakeImuPower(bool answer) : answer_(answer) {}
  bool enable_gfx_imu() override {
    ++calls;
    return answer_;
  }
  int calls = 0;

 private:
  bool answer_;
};

// --- 8.3 ----------------------------------------------------------------------------------------------------------------------------

ImuV1 imu_of(const std::vector<uint8_t>& iram, const std::vector<uint8_t>& dram, uint32_t version) {
  ImuV1 imu;
  imu.header.ucode_version = version;
  imu.iram = view(iram);
  imu.dram = view(dram);
  return imu;
}

void test_imu() {
  const std::vector<uint8_t> iram = pattern(12, 1), dram = pattern(8, 0x40);
  const ImuV1 imu = imu_of(iram, dram, 0x0B0C);
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    imu_load(g, imu);
    const uint64_t ia = at<gc::GfxImuIRamAddr>(), id = at<gc::GfxImuIRamData>(), da = at<gc::GfxImuDRamAddr>(), dd = at<gc::GfxImuDRamData>();
    CHECK(mmio.wrote_exactly({{ia, 0}, {id, le32(&iram[0])}, {id, le32(&iram[4])}, {id, le32(&iram[8])}, {ia, 0x0B0C},
                              {da, 0}, {dd, le32(&dram[0])}, {dd, le32(&dram[4])}, {da, 0x0B0C}}));
  }
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::GfxImuScratch10>(), 0x100);
    imu_setup(g, true);
    CHECK(mmio.peek(at<gc::GfxImuC2pmsgAccessCtrl0>()) == 0x00FFFFFF && mmio.peek(at<gc::GfxImuC2pmsgAccessCtrl1>()) == 0x0000FFFF);
    CHECK(mmio.peek(at<gc::GfxImuC2pmsg16>()) == 1 && mmio.peek(at<gc::GfxImuScratch10>()) == 0x10107);
    RegisterModel quiet("gc", kBarBytes);
    AmdNavi3xGc q(quiet, reg::GcHeader::Gc1100);
    imu_setup(q, false);   // mission mode: only the access control
    CHECK(quiet.write_count() == 2);
  }
  {
    // Start: CRESET cleared (the other bits kept), then the reset control reads 0x1F after a few polls.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::GfxImuCoreCtrl>(), 0x11);
    mmio.define(at<gc::GfxImuGfxResetCtrl>()).script({0x00, 0x07, 0x0F}).reset_value(0xFF);
    CHECK(imu_start(g, time, nullptr) == LoadError::None);
    CHECK(mmio.peek(at<gc::GfxImuCoreCtrl>()) == 0x10 && time.total_delay_us() == 3);
  }
  {
    // The timeout: the usec timeout in 1 us steps, then IMU left as it is.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::GfxImuGfxResetCtrl>(), 0x1E);
    CHECK(imu_start(g, time, nullptr) == LoadError::Timeout);
    CHECK(time.total_delay_us() >= kUsecTimeoutUs && time.total_delay_us() <= kUsecTimeoutUs + 1);
  }
  {
    // APU: the SMU message comes after CRESET; a refusal stops before the poll.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1150);
    FakeImuPower yes(true), no(false);
    mmio.poke(at<gc::GfxImuGfxResetCtrl>(), 0x1F);
    CHECK(imu_start(g, time, &yes) == LoadError::None && yes.calls == 1);
    CHECK(imu_start(g, time, &no) == LoadError::NoPowerUp && no.calls == 1 && time.total_delay_us() == 0);
  }
  {
    // A dead device: every read is all-ones, so the IMU "comes up" at once, but a BAR too small to reach it is Unreachable.
    RegisterModel small("small", 0x1000);
    FakeDriverTime time;
    AmdNavi3xGc g(small, reg::GcHeader::Gc1100);
    CHECK(imu_start(g, time, nullptr) == LoadError::Unreachable && small.write_count() == 0);
  }
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::CpcPspDebug>(), 0x1);
    set_gpa_override(g);
    CHECK(mmio.peek(at<gc::CpcPspDebug>()) == 0x9 && mmio.peek(at<gc::CpgPspDebug>()) == 0x8);
  }
}

// --- 8.5 ----------------------------------------------------------------------------------------------------------------------------

void test_rlc_ram() {
  const VramRange vram{0x0000008000000000ull, 0x00000083FFFFFFFFull};
  CHECK(rlc_ram_table(v(11, 0, 0)).size() == 67 && rlc_ram_table(v(11, 0, 2)).size() == 65 && rlc_ram_table(v(11, 0, 3)).size() == 74);
  CHECK(rlc_ram_table(v(11, 0, 1)).empty() && rlc_ram_table(v(11, 5, 1)).empty());
  for (IpVersion version : {v(11, 0, 0), v(11, 0, 2), v(11, 0, 3)}) {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    CHECK(program_rlc_ram(g, version, vram) == LoadError::None);
    const ArrayView<const tables::RlcRamEntry> table = rlc_ram_table(version);
    const uint64_t index = at<gc::GfxImuRlcRamIndex>(), high = at<gc::GfxImuRlcRamAddrHigh>(), low = at<gc::GfxImuRlcRamAddrLow>(),
                   data = at<gc::GfxImuRlcRamData>();
    std::vector<RegisterModel::Write> wanted{{index, 2}};
    uint32_t runtime = 0;
    for (const tables::RlcRamEntry& e : table) {
      uint32_t value = e.value;
      if (e.runtime == tables::RlcRamValue::AgpBase) value = 0x00FFFFFF, ++runtime;
      if (e.runtime == tables::RlcRamValue::AgpTop) value = 0, ++runtime;
      if (e.runtime == tables::RlcRamValue::FbLocationBase) value = 0x8000, ++runtime;
      if (e.runtime == tables::RlcRamValue::FbLocationTop) value = 0x83FF, ++runtime;
      wanted.push_back({high, 0});
      wanted.push_back({low, (reg::kGcSegmentBase[e.location.segment] + e.location.index) | e.flags});
      wanted.push_back({data, value});
    }
    wanted.push_back({high, 0});
    wanted.push_back({low, 0});
    wanted.push_back({data, 0});
    wanted.push_back({index, 0x80000002});
    CHECK(runtime == 4 && mmio.wrote_exactly(wanted));
  }
  // Two hand-checked entries of 11.0.0: entry 0 (GUS_IO_RD_COMBINE_FLUSH, seg 1 0x2C00) and the last (flags 0).
  const ArrayView<const tables::RlcRamEntry> t = rlc_ram_table(v(11, 0, 0));
  CHECK(reg::gc_dword(t[0].location) == 0xA000 + 0x2C00 && t[0].flags == 0xE0000000 && t[0].value == 0x00055555);
  CHECK(t[t.size() - 1].flags == 0);
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1150);
  CHECK(program_rlc_ram(g, v(11, 5, 0), vram) == LoadError::NotApplicable && mmio.write_count() == 0);
}

// --- 7.3 step 3 ---------------------------------------------------------------------------------------------------------------------

void test_bootload_wait() {
  for (bool apu : {false, true}) {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, apu ? reg::GcHeader::Gc1150 : reg::GcHeader::Gc1100);
    const uint64_t status = at(apu ? reg::Reg{1, 0x4E7E} : reg::Reg{1, 0x4E82});
    const uint64_t other = at(apu ? reg::Reg{1, 0x4E82} : reg::Reg{1, 0x4E7E});
    mmio.poke(other, 0x80000000);   // the other chip kind's register must not satisfy the wait
    mmio.define(at<gc::CpStat>()).script({0x80000000, 0x80000000});
    mmio.poke(status, 0x80000001);
    CHECK(wait_bootload(g, time, apu) == LoadError::None && time.total_delay_us() == 2);
    mmio.poke(status, 0x7FFFFFFF);
    const uint64_t before = time.total_delay_us();
    CHECK(wait_bootload(g, time, apu) == LoadError::Timeout && time.total_delay_us() - before >= kUsecTimeoutUs);
    // CP busy the whole time also times out.
    mmio.poke(status, 0x80000000);
    mmio.poke(at<gc::CpStat>(), 0x00008000);
    CHECK(wait_bootload(g, time, apu) == LoadError::Timeout);
  }
}

// --- 8.4 ----------------------------------------------------------------------------------------------------------------------------

// A GC 11 TOC (16-byte entries: id << 25 | offset in dwords, size in dwords << 14, two words the driver skips).
struct TocEntry {
  Id id;
  uint32_t offset, bytes;
};
std::vector<uint8_t> make_toc(const std::vector<TocEntry>& entries) {
  std::vector<uint8_t> b;
  for (const TocEntry& e : entries) {
    const uint32_t d0 = (static_cast<uint32_t>(e.id) << 25) | (e.offset / 4), d1 = (e.bytes / 4) << 14;
    for (uint32_t w : {d0, d1, 0x1234u, 0x5678u})
      for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  return b;
}

constexpr uint32_t kEntry = 0x100;
const Id kRs64Ids[] = {Id::RlcGUcode,       Id::RlcToc,          Id::Rlx6Ucode,       Id::Rlx6DramBoot,    Id::SdmaUcodeTh0,
                       Id::SdmaUcodeTh1,    Id::Rs64MesP0,       Id::Rs64MesP1,       Id::Rs64Pfp,         Id::Rs64Me,
                       Id::Rs64Mec,         Id::Rs64MesP0Stack,  Id::Rs64MesP1Stack,  Id::Rs64PfpP0Stack,  Id::Rs64PfpP1Stack,
                       Id::Rs64MeP0Stack,   Id::Rs64MeP1Stack,   Id::Rs64MecP0Stack,  Id::Rs64MecP1Stack,  Id::Rs64MecP2Stack,
                       Id::Rs64MecP3Stack,  Id::CpPfp,           Id::CpMe,            Id::CpMec};
// Entry i at i x 0x100, the TOC entry 0x200 long (it holds the 24 x 16-byte TOC), at the end.
std::vector<TocEntry> rs64_entries() {
  std::vector<TocEntry> out;
  uint32_t offset = 0;
  for (Id id : kRs64Ids) {
    if (id == Id::RlcToc) continue;
    out.push_back({id, offset, kEntry});
    offset += kEntry;
  }
  out.push_back({Id::RlcToc, offset, 0x200});
  return out;
}

struct Images {
  std::vector<uint8_t> pfp = pattern(0x80, 1), pfp_data = pattern(0x40, 2), me = pattern(0x84, 3), me_data = pattern(0x20, 4),
                       mec = pattern(0xF0, 5), mec_data = pattern(0x10, 6), mes = pattern(0x100, 7), mes_data = pattern(0x30, 8),
                       kiq = pattern(0x60, 9), kiq_data = pattern(0x18, 10), rlc = pattern(0xC0, 11), iram = pattern(0x40, 12),
                       dram = pattern(0x20, 13), th0 = pattern(0x50, 14), th1 = pattern(0x44, 15);
  AutoloadImages get(CpArchitecture cp) const {
    AutoloadImages a;
    a.cp = cp;
    a.pfp = CpImage{view(pfp), view(pfp_data), 0x3000, 1};
    a.me = CpImage{view(me), view(me_data), 0x4000, 2};
    a.mec = CpImage{view(mec), view(mec_data), 0x1'0000'5000ull, 3};
    a.mes_scheduler = CpImage{view(mes), view(mes_data), 0, 4};
    a.mes_kiq = CpImage{view(kiq), view(kiq_data), 0, 5};
    a.rlc_g = view(rlc);
    a.rlx6_iram = view(iram);
    a.rlx6_dram = view(dram);
    a.sdma_th0 = view(th0);
    a.sdma_th1 = view(th1);
    return a;
  }
};

bool entry_holds(const std::vector<uint8_t>& buffer, const AutoloadLayout& layout, Id id, const std::vector<uint8_t>& image) {
  const uint64_t o = layout.offset(id);
  const uint32_t size = layout.size(id);
  if (o + size > buffer.size() || image.size() > size) return false;
  for (size_t i = 0; i < image.size(); ++i)
    if (buffer[o + i] != image[i]) return false;
  for (size_t i = image.size(); i < size; ++i)
    if (buffer[o + i] != 0) return false;
  return true;
}

void test_autoload_plan_and_fill() {
  const std::vector<uint8_t> toc = make_toc(rs64_entries());
  AutoloadLayout layout;
  CHECK(plan_autoload(view(toc), &layout) == LoadError::None);
  const uint64_t last_end = 23 * kEntry + 0x200;
  CHECK(layout.alignment == 0x10000 && layout.bytes >= last_end && layout.bytes % 0x10000 == 0);
  CHECK(layout.has(Id::RlcToc) && layout.offset(Id::RlcToc) == 23 * kEntry && layout.size(Id::RlcToc) == 0x200);

  const Images im;
  // RS64: every image at its entry, the data image once per pipe stack, the rest of each entry zeroed (the buffer starts dirty).
  std::vector<uint8_t> buffer(layout.bytes, 0xEE);
  uint64_t mask = 0;
  CHECK(fill_autoload(layout, im.get(CpArchitecture::kRs64), view(buffer), &mask) == LoadError::None);
  CHECK(entry_holds(buffer, layout, Id::Rs64Pfp, im.pfp) && entry_holds(buffer, layout, Id::Rs64PfpP0Stack, im.pfp_data) &&
        entry_holds(buffer, layout, Id::Rs64PfpP1Stack, im.pfp_data));
  CHECK(entry_holds(buffer, layout, Id::Rs64Me, im.me) && entry_holds(buffer, layout, Id::Rs64MeP1Stack, im.me_data));
  CHECK(entry_holds(buffer, layout, Id::Rs64Mec, im.mec) && entry_holds(buffer, layout, Id::Rs64MecP3Stack, im.mec_data));
  CHECK(entry_holds(buffer, layout, Id::Rs64MesP0, im.mes) && entry_holds(buffer, layout, Id::Rs64MesP0Stack, im.mes_data));
  CHECK(entry_holds(buffer, layout, Id::Rs64MesP1, im.kiq) && entry_holds(buffer, layout, Id::Rs64MesP1Stack, im.kiq_data));
  CHECK(entry_holds(buffer, layout, Id::RlcGUcode, im.rlc) && entry_holds(buffer, layout, Id::Rlx6Ucode, im.iram) &&
        entry_holds(buffer, layout, Id::Rlx6DramBoot, im.dram));
  CHECK(entry_holds(buffer, layout, Id::SdmaUcodeTh0, im.th0) && entry_holds(buffer, layout, Id::SdmaUcodeTh1, im.th1));
  // The F32 entries are left alone with RS64 files.
  CHECK(buffer[layout.offset(Id::CpPfp)] == 0xEE);
  uint64_t want = 1;
  for (Id id : kRs64Ids)
    if (id != Id::CpPfp && id != Id::CpMe && id != Id::CpMec) want |= uint64_t{1} << static_cast<uint32_t>(id);
  CHECK(mask == want);
  // The TOC copy: the file, then zeros, then the mask in the last 8 bytes of the entry.
  const uint64_t t = layout.offset(Id::RlcToc);
  bool toc_ok = true;
  for (size_t i = 0; i < toc.size(); ++i) toc_ok &= buffer[t + i] == toc[i];
  for (size_t i = toc.size(); i < 0x200 - 8; ++i) toc_ok &= buffer[t + i] == 0;
  uint64_t stored = 0;
  for (int i = 7; i >= 0; --i) stored = stored << 8 | buffer[t + 0x200 - 8 + static_cast<size_t>(i)];
  CHECK(toc_ok && stored == mask);

  // F32: the whole image to CP_PFP / CP_ME / CP_MEC; no stacks.
  std::vector<uint8_t> f32(layout.bytes, 0xEE);
  CHECK(fill_autoload(layout, im.get(CpArchitecture::kF32), view(f32), &mask) == LoadError::None);
  CHECK(entry_holds(f32, layout, Id::CpPfp, im.pfp) && entry_holds(f32, layout, Id::CpMec, im.mec) && f32[layout.offset(Id::Rs64Pfp)] == 0xEE);
  CHECK((mask >> static_cast<uint32_t>(Id::CpMe) & 1) && !(mask >> static_cast<uint32_t>(Id::Rs64Me) & 1));

  // No KIQ image: its entries are not copied and not in the mask.
  AutoloadImages no_kiq = im.get(CpArchitecture::kRs64);
  no_kiq.mes_kiq = CpImage{};
  CHECK(fill_autoload(layout, no_kiq, view(buffer), &mask) == LoadError::None && !(mask >> static_cast<uint32_t>(Id::Rs64MesP1) & 1));

  // Failures: an image larger than its entry, a buffer shorter than the layout, a required image missing.
  const std::vector<uint8_t> big = pattern(kEntry + 4, 0);
  AutoloadImages too_big = im.get(CpArchitecture::kRs64);
  too_big.mec.ucode = view(big);
  CHECK(fill_autoload(layout, too_big, view(buffer), &mask) == LoadError::BadImage);
  std::vector<uint8_t> short_buffer(layout.bytes - 1);
  CHECK(fill_autoload(layout, im.get(CpArchitecture::kRs64), view(short_buffer), &mask) == LoadError::BufferTooSmall);
  AutoloadImages no_rlc = im.get(CpArchitecture::kRs64);
  no_rlc.rlc_g = ConstByteView();
  CHECK(fill_autoload(layout, no_rlc, view(buffer), &mask) == LoadError::BadImage);

  // A TOC without an entry an image needs (no RLX6 IRAM entry while the RLC has one), and TOCs without RLC_TOC or RLC_G.
  std::vector<TocEntry> entries = rs64_entries();
  entries.erase(entries.begin() + 1);   // Rlx6Ucode
  AutoloadLayout lacking;
  std::vector<uint8_t> toc2 = make_toc(entries);
  CHECK(plan_autoload(view(toc2), &lacking) == LoadError::None);
  std::vector<uint8_t> buffer2(lacking.bytes);
  CHECK(fill_autoload(lacking, im.get(CpArchitecture::kRs64), view(buffer2), &mask) == LoadError::BadToc);
  std::vector<uint8_t> no_toc_entry = make_toc({{Id::RlcGUcode, 0, kEntry}});
  CHECK(plan_autoload(view(no_toc_entry), &lacking) == LoadError::BadToc);
  std::vector<uint8_t> no_rlc_entry = make_toc({{Id::RlcToc, 0, kEntry}});
  CHECK(plan_autoload(view(no_rlc_entry), &lacking) == LoadError::BadToc);

  // 8.4 step 1: the sum of the entries when it exceeds the end of the last one (overlapping entries).
  std::vector<uint8_t> overlap = make_toc({{Id::RlcGUcode, 0, 0x8000}, {Id::RlcToc, 0, 0x8000}, {Id::SdmaUcodeTh0, 0, 0x8000}});
  CHECK(plan_autoload(view(overlap), &lacking) == LoadError::None && lacking.bytes >= 0x18000);

  // Every truncated prefix and every single-bit flip of the TOC: planned or refused, never out of bounds; a planned layout fills a
  // buffer of its size or refuses.
  for (size_t n = 0; n <= toc.size(); ++n) {
    std::vector<uint8_t> cut(toc.begin(), toc.begin() + static_cast<long>(n));
    AutoloadLayout l;
    if (plan_autoload(view(cut), &l) != LoadError::None) continue;
    std::vector<uint8_t> b(l.bytes);
    (void)fill_autoload(l, im.get(CpArchitecture::kRs64), view(b), &mask);
  }
  for (size_t bit = 0; bit < toc.size() * 8; bit += 3) {
    std::vector<uint8_t> flipped = toc;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AutoloadLayout l;
    if (plan_autoload(view(flipped), &l) != LoadError::None) continue;
    CHECK(l.bytes <= (uint64_t{1} << 33));
    if (l.bytes > (64u << 20)) continue;   // a flipped size bit can ask for a huge buffer: planned, but not worth allocating here
    std::vector<uint8_t> b(l.bytes);
    (void)fill_autoload(l, im.get(CpArchitecture::kRs64), view(b), &mask);
  }
}

// The whole backdoor start on Navi 31 (discrete: RLC RAM table, debug-mode IMU) and on an APU.
void test_backdoor_start() {
  const std::vector<uint8_t> toc = make_toc(rs64_entries());
  AutoloadLayout layout;
  CHECK(plan_autoload(view(toc), &layout) == LoadError::None);
  const std::vector<uint8_t> iram = pattern(8, 1), dram = pattern(4, 2);
  const ImuV1 imu = imu_of(iram, dram, 0x55);
  const uint64_t gpu = 0x0000'0080'1234'0000ull;
  {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::GfxImuCoreCtrl>(), 1);
    mmio.define(at<gc::GfxImuCoreCtrl>()).on_write([&mmio](uint64_t value) {
      if ((value & 1) == 0) mmio.poke(at<gc::GfxImuGfxResetCtrl>(), 0x1F);   // the IMU releases the resets once it runs
    });
    mmio.poke(at<gc::RlcRlcsBootloadStatus>(), 0x80000000);
    BackdoorStart start;
    start.gc = v(11, 0, 0);
    start.vram = VramRange{0x8000000000ull, 0x83FFFFFFFFull};
    start.imu = &imu;
    CHECK(start_backdoor_autoload(g, time, layout, gpu, start) == LoadError::None);
    const uint64_t rlc_g = gpu + layout.offset(Id::RlcGUcode);
    CHECK(mmio.wrote_in_order({{at<gc::GfxImuRlcRamIndex>(), 2},
                               {at<gc::GfxImuRlcRamIndex>(), 0x80000002},
                               {at<gc::GfxImuRlcBootloaderAddrHi>(), rlc_g >> 32},
                               {at<gc::GfxImuRlcBootloaderAddrLo>(), rlc_g & 0xFFFFFFFF},
                               {at<gc::GfxImuRlcBootloaderSize>(), kEntry},
                               {at<gc::GfxImuIRamAddr>(), 0},
                               {at<gc::GfxImuDRamAddr>(), 0x55},
                               {at<gc::GfxImuC2pmsgAccessCtrl0>(), 0x00FFFFFF},
                               {at<gc::GfxImuC2pmsg16>(), 1},
                               {at<gc::GfxImuCoreCtrl>(), 0},
                               {at<gc::CpcPspDebug>(), 8},
                               {at<gc::CpgPspDebug>(), 8}}));
    CHECK(mmio.violations().empty());
  }
  {
    // APU (Strix Halo): no RLC RAM table, mission mode, the power-up message, the APU boot-load register.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1150);
    mmio.poke(at<gc::GfxImuGfxResetCtrl>(), 0x1F);
    mmio.poke(at(kApuBootloadStatus), 0x80000000);
    FakeImuPower power(true);
    BackdoorStart start;
    start.gc = v(11, 5, 1);
    start.apu = true;
    start.imu = &imu;
    start.apu_power = &power;
    CHECK(start_backdoor_autoload(g, time, layout, gpu, start) == LoadError::None && power.calls == 1);
    CHECK(values(mmio, at<gc::GfxImuRlcRamIndex>()).empty() && values(mmio, at<gc::GfxImuC2pmsg16>()).empty());
    // Without the power hook on an APU, or without an IMU, nothing is written.
    RegisterModel quiet("gc", kBarBytes);
    AmdNavi3xGc q(quiet, reg::GcHeader::Gc1150);
    start.apu_power = nullptr;
    CHECK(start_backdoor_autoload(q, time, layout, gpu, start) == LoadError::NotApplicable && quiet.write_count() == 0);
    start.apu_power = &power;
    start.imu = nullptr;
    CHECK(start_backdoor_autoload(q, time, layout, gpu, start) == LoadError::NotApplicable && quiet.write_count() == 0);
  }
  {
    // The IMU never releases the resets: Timeout, and the GPA override is not set.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1103);
    BackdoorStart start;
    start.gc = v(11, 0, 3);
    start.imu = &imu;
    CHECK(start_backdoor_autoload(g, time, layout, gpu, start) == LoadError::Timeout);
    CHECK(values(mmio, at<gc::CpcPspDebug>()).empty() && !values(mmio, at<gc::GfxImuRlcRamIndex>()).empty());
  }
  {
    // The boot load never completes.
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::GfxImuGfxResetCtrl>(), 0x1F);
    BackdoorStart start;
    start.gc = v(11, 0, 2);
    start.imu = &imu;
    CHECK(start_backdoor_autoload(g, time, layout, gpu, start) == LoadError::Timeout && values(mmio, at<gc::CpcPspDebug>()).size() == 1);
  }
}

// --- 8.6 ----------------------------------------------------------------------------------------------------------------------------

struct CacheBoard {
  RegisterModel mmio{"gc", kBarBytes};
  FakeDriverTime time;
  AmdNavi3xGc g{mmio, reg::GcHeader::Gc1100};
  CacheBoard() {
    using Op = gc::CpMeIcOpCntl;
    for (uint64_t op : {at<gc::CpMeIcOpCntl>(), at<gc::CpPfpIcOpCntl>(), at<gc::CpCpcIcOpCntl>()}) {
      mmio.define(op).on_write([this, op](uint64_t value) {
        if (value & m(Op::kInvalidateCache)) mmio.poke_bits(op, m(Op::kInvalidateCacheComplete));
        if (value & m(Op::kPrimeIcache)) mmio.poke_bits(op, m(Op::kIcachePrimed));
      });
    }
    // Writing an IC base starts the invalidation (8.6 step 1): the ME / PFP completion shows after the base is written.
    for (auto [base, op] : {std::pair{at<gc::CpMeIcBaseLo>(), at<gc::CpMeIcOpCntl>()}, std::pair{at<gc::CpPfpIcBaseLo>(), at<gc::CpPfpIcOpCntl>()}})
      mmio.define(base).on_write([this, op = op](uint64_t) { mmio.poke_bits(op, m(Op::kInvalidateCacheComplete)); });
    cache_op(mmio, at<gc::CpGfxRs64DcOpCntl>(), 1, 2);
    cache_op(mmio, at<gc::CpMecDcOpCntl>(), 1, 2);
  }
};

void test_rs64_gfx_cache() {
  CacheBoard b;
  b.mmio.poke(at<gc::CpMeIcBaseCntl>(), 0x0380001F);   // VMID 0xF, ADDRESS_CLAMP, EXE_DISABLE, CACHE_POLICY 3: all but the clamp cleared
  b.mmio.poke(at<gc::CpMeCntl>(), 0x10000000);         // ME_HALT stays
  const CpCacheTarget me{0x0000'0012'3456'0000ull, 0x0000'0012'3457'0000ull, 0x0000'0001'0000'4000ull};
  CHECK(setup_rs64_gfx_cache(b.g, b.time, CpEngine::kMe, me, 2) == LoadError::None);
  const uint64_t cntl = at<gc::GrbmGfxCntl>(), mecntl = at<gc::CpMeCntl>();
  const ProgramCounter pc = program_counter(me.start_address);
  CHECK(pc.low == ((1u << 30) | (0x4000u >> 2)) && pc.high == 0);
  CHECK(b.mmio.peek(at<gc::CpMeIcBaseCntl>()) == 0x10);
  CHECK(b.mmio.wrote_in_order({{at<gc::CpMeIcBaseLo>(), 0x34560000}, {at<gc::CpMeIcBaseHi>(), 0x12}, {at<gc::CpMeIcBaseCntl>(), 0x10},
                               {cntl, 0},
                               {at<gc::CpMePrgrmCntrStart>(), pc.low}, {at<gc::CpMePrgrmCntrStartHi>(), pc.high},
                               {mecntl, 0x10100000}, {mecntl, 0x10000000},
                               {at<gc::CpGfxRs64DcBase1Lo>(), 0x34570000}, {at<gc::CpGfxRs64DcBase1Hi>(), 0x12},
                               {cntl, 1},
                               {at<gc::CpMePrgrmCntrStart>(), pc.low},
                               {mecntl, 0x10200000}, {mecntl, 0x10000000},
                               {cntl, 0},
                               {at<gc::CpGfxRs64DcOpCntl>(), 1}}));
  CHECK((b.mmio.peek(at<gc::CpMeIcOpCntl>()) & 0x32) == 0x32);   // invalidated and primed
  CHECK(b.mmio.peek(cntl) == 0 && b.mmio.violations().empty());

  // The PFP with one pipe: PFP registers, DC_BASE0, PFP_PIPE0_RESET.
  CacheBoard p;
  const CpCacheTarget pfp{0x10000, 0x20000, 0x3000};
  CHECK(setup_rs64_gfx_cache(p.g, p.time, CpEngine::kPfp, pfp, 1) == LoadError::None);
  CHECK(p.mmio.wrote_in_order({{at<gc::CpPfpIcBaseLo>(), 0x10000}, {at<gc::CpPfpPrgrmCntrStart>(), 0xC00},
                               {at<gc::CpMeCntl>(), 1u << 18}, {at<gc::CpMeCntl>(), 0}, {at<gc::CpGfxRs64DcBase0Lo>(), 0x20000}}));
  CHECK(values(p.mmio, at<gc::GrbmGfxCntl>()).size() == 2 && values(p.mmio, at<gc::CpGfxRs64DcBase1Lo>()).empty());
  CHECK(setup_rs64_gfx_cache(p.g, p.time, CpEngine::kPfp, pfp, 3) == LoadError::NotApplicable);
  CHECK(setup_rs64_gfx_cache(p.g, p.time, CpEngine::kMec, pfp, 1) == LoadError::NotApplicable);

  // Each of the three polls running out: 50 ms in 1 us steps; GRBM_GFX_CNTL left at 0.
  for (int stuck = 0; stuck < 3; ++stuck) {
    RegisterModel mmio("gc", kBarBytes);
    FakeDriverTime time;
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    const uint64_t op = at<gc::CpMeIcOpCntl>();
    mmio.define(op).on_write([&mmio, op, stuck](uint64_t value) {
      if (stuck != 1 && (value & m(gc::CpMeIcOpCntl::kPrimeIcache))) mmio.poke_bits(op, m(gc::CpMeIcOpCntl::kIcachePrimed));
    });
    if (stuck != 0) mmio.poke_bits(op, m(gc::CpMeIcOpCntl::kInvalidateCacheComplete));
    if (stuck != 2) cache_op(mmio, at<gc::CpGfxRs64DcOpCntl>(), 1, 2);
    CHECK(setup_rs64_gfx_cache(g, time, CpEngine::kMe, me, 1) == LoadError::Timeout);
    CHECK(time.total_delay_us() >= kCachePollUs && time.total_delay_us() <= kCachePollUs + 1);
    CHECK(mmio.peek(at<gc::GrbmGfxCntl>()) == 0);
  }
}

void test_rs64_mec_and_f32_cache() {
  CacheBoard b;
  b.mmio.poke(at<gc::CpCpcIcBaseCntl>(), 0x0380000F);
  b.mmio.poke(at<gc::CpMecDcBaseCntl>(), 0x0300000F);
  const CpCacheTarget mec{0x0000'0001'0000'0000ull, 0x0000'0002'0000'1000ull, 0x0000'0001'0000'5000ull};
  CHECK(setup_rs64_mec_cache(b.g, b.time, mec) == LoadError::None);
  CHECK(b.mmio.peek(at<gc::CpCpcIcBaseCntl>()) == 0 && b.mmio.peek(at<gc::CpMecDcBaseCntl>()) == 0);
  const ProgramCounter pc = program_counter(mec.start_address);
  std::vector<RegisterModel::Write> wanted;
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    wanted.push_back({at<gc::GrbmGfxCntl>(), pipe | 1u << 2});
    wanted.push_back({at<gc::CpMecMdbaseLo>(), 0x1000});
    wanted.push_back({at<gc::CpMecMdbaseHi>(), 2});
    wanted.push_back({at<gc::CpMecRs64PrgrmCntrStart>(), pc.low});
    wanted.push_back({at<gc::CpMecRs64PrgrmCntrStartHi>(), pc.high});
    wanted.push_back({at<gc::CpCpcIcBaseLo>(), 0});
    wanted.push_back({at<gc::CpCpcIcBaseHi>(), 1});
  }
  wanted.push_back({at<gc::GrbmGfxCntl>(), 0});
  wanted.push_back({at<gc::CpMecDcOpCntl>(), 1});
  wanted.push_back({at<gc::CpCpcIcOpCntl>(), 1});
  CHECK(b.mmio.wrote_in_order(wanted) && pc.low == ((1u << 30) | 0x1400) && pc.high == 0);
  CHECK(values(b.mmio, at<gc::CpMecRs64Cntl>()).empty());   // no pipe reset here (8.7 releases the MEC)

  // F32 for each engine: invalidate, then BASE_CNTL (clamp on), then the 4 KiB-aligned base.
  for (CpEngine engine : {CpEngine::kPfp, CpEngine::kMe, CpEngine::kMec}) {
    CacheBoard f;
    const uint64_t op = engine == CpEngine::kPfp ? at<gc::CpPfpIcOpCntl>() : engine == CpEngine::kMe ? at<gc::CpMeIcOpCntl>() : at<gc::CpCpcIcOpCntl>();
    const uint64_t cntl = engine == CpEngine::kPfp ? at<gc::CpPfpIcBaseCntl>() : engine == CpEngine::kMe ? at<gc::CpMeIcBaseCntl>() : at<gc::CpCpcIcBaseCntl>();
    const uint64_t lo = engine == CpEngine::kPfp ? at<gc::CpPfpIcBaseLo>() : engine == CpEngine::kMe ? at<gc::CpMeIcBaseLo>() : at<gc::CpCpcIcBaseLo>();
    const uint64_t hi = engine == CpEngine::kPfp ? at<gc::CpPfpIcBaseHi>() : engine == CpEngine::kMe ? at<gc::CpMeIcBaseHi>() : at<gc::CpCpcIcBaseHi>();
    f.mmio.poke(cntl, 0x0380000F);
    CHECK(setup_f32_cache(f.g, f.time, engine, 0x0000'0003'4567'8000ull) == LoadError::None);
    CHECK(f.mmio.wrote_exactly({{op, 1}, {cntl, 0x10}, {lo, 0x45678000}, {hi, 3}}));
    CHECK(setup_f32_cache(f.g, f.time, engine, 0x1234) == LoadError::BadImage);
  }
  RegisterModel mmio("gc", kBarBytes);
  FakeDriverTime time;
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  CHECK(setup_f32_cache(g, time, CpEngine::kMec, 0x1000) == LoadError::Timeout && time.total_delay_us() >= kCachePollUs);
  CHECK(values(mmio, at<gc::CpCpcIcBaseLo>()).empty());
  // RS64 MEC with a stuck data cache, and with a stuck instruction cache.
  for (int stuck = 0; stuck < 2; ++stuck) {
    RegisterModel s("gc", kBarBytes);
    FakeDriverTime t;
    AmdNavi3xGc sg(s, reg::GcHeader::Gc1100);
    if (stuck == 0) cache_op(s, at<gc::CpCpcIcOpCntl>(), 1, 2);
    else cache_op(s, at<gc::CpMecDcOpCntl>(), 1, 2);
    CHECK(setup_rs64_mec_cache(sg, t, mec) == LoadError::Timeout && s.peek(at<gc::GrbmGfxCntl>()) == 0);
  }
}

void test_cp_caches_order_and_targets() {
  const std::vector<uint8_t> toc = make_toc(rs64_entries());
  AutoloadLayout layout;
  CHECK(plan_autoload(view(toc), &layout) == LoadError::None);
  const Images im;
  CpCacheTargets targets;
  CHECK(autoload_cp_targets(layout, 0x100000, im.get(CpArchitecture::kRs64), &targets) == LoadError::None);
  CHECK(targets.me.code == 0x100000 + layout.offset(Id::Rs64Me) && targets.me.stack == 0x100000 + layout.offset(Id::Rs64MeP0Stack));
  CHECK(targets.mec.start_address == 0x1'0000'5000ull && targets.pfp.stack == 0x100000 + layout.offset(Id::Rs64PfpP0Stack));
  CHECK(autoload_cp_targets(layout, 0x100000, im.get(CpArchitecture::kF32), &targets) == LoadError::None);
  CHECK(targets.pfp.code == 0x100000 + layout.offset(Id::CpPfp) && targets.pfp.stack == 0);
  std::vector<uint8_t> small = make_toc({{Id::RlcGUcode, 0, kEntry}, {Id::RlcToc, kEntry, kEntry}});
  CHECK(plan_autoload(view(small), &layout) == LoadError::None);
  CHECK(autoload_cp_targets(layout, 0, im.get(CpArchitecture::kRs64), &targets) == LoadError::BadToc);

  // RS64: ME first, then PFP, then MEC; F32 the same order.
  for (CpArchitecture cp : {CpArchitecture::kRs64, CpArchitecture::kF32}) {
    CacheBoard b;
    const CpCacheTargets t{{0x1000, 0x2000, 0}, {0x3000, 0x4000, 0}, {0x5000, 0x6000, 0}};
    CHECK(setup_cp_caches(b.g, b.time, cp, t, 1) == LoadError::None);
    CHECK(b.mmio.wrote_in_order({{at<gc::CpMeIcBaseLo>(), 0x3000}, {at<gc::CpPfpIcBaseLo>(), 0x1000}, {at<gc::CpCpcIcBaseLo>(), 0x5000}}));
  }
}

// --- 8.7 ----------------------------------------------------------------------------------------------------------------------------

void test_rs64_start_and_run() {
  RegisterModel mmio("gc", kBarBytes);
  AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
  select_rs64(g);
  CHECK(mmio.peek(at<gc::CpGfxCntl>()) == 1 && mmio.peek(at<gc::CpMecIsaCntl>()) == 1);
  mmio.clear_log();
  start_rs64(g, 0x3000, 0x0000'0001'0000'4000ull, 0x5000);
  const uint64_t cntl = at<gc::GrbmGfxCntl>(), me = at<gc::CpMeCntl>(), mec = at<gc::CpMecRs64Cntl>();
  std::vector<RegisterModel::Write> wanted = {
      {cntl, 0}, {at<gc::CpPfpPrgrmCntrStart>(), 0xC00}, {at<gc::CpPfpPrgrmCntrStartHi>(), 0},
      {cntl, 1}, {at<gc::CpPfpPrgrmCntrStart>(), 0xC00}, {at<gc::CpPfpPrgrmCntrStartHi>(), 0},
      {cntl, 0}, {me, 0x000C0000}, {me, 0},
      {cntl, 0}, {at<gc::CpMePrgrmCntrStart>(), (1u << 30) | 0x1000}, {at<gc::CpMePrgrmCntrStartHi>(), 0},
      {cntl, 1}, {at<gc::CpMePrgrmCntrStart>(), (1u << 30) | 0x1000}, {at<gc::CpMePrgrmCntrStartHi>(), 0},
      {cntl, 0}, {me, 0x00300000}, {me, 0},
  };
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    wanted.push_back({cntl, pipe | 4u});
    wanted.push_back({at<gc::CpMecRs64PrgrmCntrStart>(), 0x1400});
    wanted.push_back({at<gc::CpMecRs64PrgrmCntrStartHi>(), 0});
  }
  wanted.push_back({cntl, 0});
  wanted.push_back({mec, 0x000F0000});
  wanted.push_back({mec, 0});
  CHECK(mmio.wrote_exactly(wanted));
  // A start address above 4 GiB with the high bits past 2: the high word gets hi >> 2.
  CHECK(program_counter(0x0000'000D'0000'0008ull).low == ((0xDu << 30) | 2) && program_counter(0x0000'000D'0000'0008ull).high == 3);

  FakeDriverTime time;
  mmio.poke(me, 0x3F3FF000);   // halts, disables and resets all set
  run_gfx(g, time, CpArchitecture::kRs64, true);
  CHECK(mmio.peek(me) == 0x2B030000);   // resets, halts and disables cleared; the CE bits and invalidates kept
  CHECK(time.total_delay_us() == 50);
  run_gfx(g, time, CpArchitecture::kRs64, false);
  CHECK(mmio.peek(me) == 0x3F03F000 && time.total_delay_us() == 50);   // halts and disables set, resets still cleared
  mmio.poke(me, 0x14000000);
  run_gfx(g, time, CpArchitecture::kF32, true);
  CHECK(mmio.peek(me) == 0 && time.total_delay_us() == 100);
  run_gfx(g, time, CpArchitecture::kF32, false);
  CHECK(mmio.peek(me) == 0x14000000);
  run_compute(g, CpArchitecture::kRs64, true);
  CHECK(mmio.peek(mec) == 0x3C000000);
  run_compute(g, CpArchitecture::kRs64, false);
  CHECK(mmio.peek(mec) == 0x400F0000);
  run_compute(g, CpArchitecture::kF32, false);
  CHECK(mmio.peek(at<gc::CpMecCntl>()) == 0x50000000);
  run_compute(g, CpArchitecture::kF32, true);
  CHECK(mmio.peek(at<gc::CpMecCntl>()) == 0);
}

// --- 8.8 ----------------------------------------------------------------------------------------------------------------------------

void test_direct_loads() {
  // place_image: copy and zero fill; too large refused.
  std::vector<uint8_t> buffer(16, 0xAA);
  const std::vector<uint8_t> img = pattern(5, 1);
  CHECK(place_image(view(img), view(buffer)) == LoadError::None && buffer[4] == img[4] && buffer[5] == 0 && buffer[15] == 0);
  const std::vector<uint8_t> big = pattern(17, 1);
  CHECK(place_image(view(big), view(buffer)) == LoadError::BadImage);

  // F32 PFP / ME / MEC: the cache sequence, then the jump table through the engine's pair.
  const std::vector<uint8_t> jt = pattern(8, 0x10);
  struct Pair {
    CpEngine engine;
    uint64_t address, data;
  };
  for (const Pair& p : {Pair{CpEngine::kPfp, at<gc::CpHypPfpUcodeAddr>(), at<gc::CpHypPfpUcodeData>()},
                        Pair{CpEngine::kMe, at<gc::CpHypMeUcodeAddr>(), at<gc::CpHypMeUcodeData>()},
                        Pair{CpEngine::kMec, at<gc::CpMecMe1UcodeAddr>(), at<gc::CpMecMe1UcodeData>()}}) {
    CacheBoard b;
    CHECK(direct_load_f32(b.g, b.time, p.engine, 0x7000, view(jt), 0x99) == LoadError::None);
    CHECK(b.mmio.wrote_in_order({{p.address, 0}, {p.data, le32(&jt[0])}, {p.data, le32(&jt[4])}, {p.address, 0x99}}));
    const std::vector<uint8_t> odd = pattern(6, 0);
    CHECK(direct_load_f32(b.g, b.time, p.engine, 0x7000, view(odd), 0x99) == LoadError::BadImage);
  }

  // MES pipe 1.
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    mmio.poke(at<gc::CpMesIcOpCntl>(), 0x10);
    CHECK(direct_load_mes(g, 1, 0x0000'0005'0001'0000ull, 0x0000'0006'0002'0000ull) == LoadError::None);
    const uint64_t op = at<gc::CpMesIcOpCntl>();
    CHECK(mmio.wrote_exactly({{at<gc::GrbmGfxCntl>(), 1u | 3u << 2},
                              {at<gc::CpMesIcBaseLo>(), 0x00010000}, {at<gc::CpMesIcBaseHi>(), 5}, {at<gc::CpMesMiboundLo>(), 0x1FFFFF},
                              {at<gc::CpMesMdbaseLo>(), 0x00020000}, {at<gc::CpMesMdbaseHi>(), 6}, {at<gc::CpMesMdboundLo>(), 0x7FFFF},
                              {op, 0x01}, {op, 0x11}, {at<gc::GrbmGfxCntl>(), 0}}));
    CHECK(direct_load_mes(g, 2, 0, 0) == LoadError::NotApplicable);
  }

  // RLC v2.3: RLC G at 0x2000, LX6 IRAM / DRAM and the core enabled, RLCP and RLCV with their enables.
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    const std::vector<uint8_t> g_img = pattern(8, 1), iram = pattern(4, 2), dram = pattern(4, 3), rlcp = pattern(4, 4), rlcv = pattern(4, 5);
    RlcV2 rlc;
    rlc.minor = 3;
    rlc.header.ucode_version = 0x42;
    rlc.rlc_g = view(g_img);
    rlc.iram = view(iram);
    rlc.dram = view(dram);
    rlc.rlcp.bytes = view(rlcp);
    rlc.rlcv.bytes = view(rlcv);
    mmio.poke(at<gc::RlcLx6Cntl>(), 0x1);   // BRESET
    direct_load_rlc(g, rlc);
    const uint64_t ga = at<gc::RlcGpmUcodeAddr>(), gd = at<gc::RlcGpmUcodeData>();
    CHECK(mmio.wrote_in_order({{ga, 0x2000}, {gd, le32(&g_img[0])}, {gd, le32(&g_img[4])}, {ga, 0x42},
                               {at<gc::RlcLx6IramAddr>(), 0}, {at<gc::RlcLx6IramData>(), le32(&iram[0])}, {at<gc::RlcLx6IramAddr>(), 0x42},
                               {at<gc::RlcLx6DramAddr>(), 0}, {at<gc::RlcLx6DramData>(), le32(&dram[0])}, {at<gc::RlcLx6DramAddr>(), 0x42},
                               {at<gc::RlcLx6Cntl>(), 0x4},
                               {at<gc::RlcPaceUcodeAddr>(), 0}, {at<gc::RlcPaceUcodeData>(), le32(&rlcp[0])}, {at<gc::RlcPaceUcodeAddr>(), 0x42},
                               {at<gc::RlcGpmThreadEnable>(), 0x2},
                               {at<gc::RlcGpuIovUcodeAddr>(), 0}, {at<gc::RlcGpuIovUcodeData>(), le32(&rlcv[0])}, {at<gc::RlcGpuIovUcodeAddr>(), 0x42},
                               {at<gc::RlcGpuIovF32Cntl>(), 0x1}}));
    // v2.1: RLC G only.
    RegisterModel old("gc", kBarBytes);
    AmdNavi3xGc og(old, reg::GcHeader::Gc1100);
    rlc.minor = 1;
    direct_load_rlc(og, rlc);
    CHECK(old.write_count() == 4);
  }

  // SDMA with two instances: both halted (0x589A and 0x58BA), then the broadcast load of both threads.
  {
    RegisterModel mmio("gc", kBarBytes);
    AmdNavi3xGc g(mmio, reg::GcHeader::Gc1100);
    const std::vector<uint8_t> ctx = pattern(8, 1), ctl = pattern(4, 2);
    SdmaV2 sdma;
    sdma.context_direct = view(ctx);
    sdma.control_direct = view(ctl);
    const uint64_t f0 = at(reg::Reg{1, 0x589A}), f1 = at(reg::Reg{1, 0x58BA});
    mmio.poke(f1, 0x4000);
    CHECK(direct_load_sdma(g, sdma, 2) == LoadError::None);
    const uint64_t a = at<gc::Sdma0BroadcastUcodeAddr>(), d = at<gc::Sdma0BroadcastUcodeData>();
    CHECK(mmio.wrote_exactly({{f0, 1}, {f1, 0x4001}, {a, 0}, {d, le32(&ctx[0])}, {d, le32(&ctx[4])}, {a, 0x8000}, {d, le32(&ctl[0])}}));
    CHECK(direct_load_sdma(g, sdma, 3) == LoadError::NotApplicable && direct_load_sdma(g, sdma, 0) == LoadError::NotApplicable);
    CHECK(sdma_register(reg::Reg{0, 0x0080}, 1).index == 0x0680 && sdma_register(reg::Reg{1, 0x5880}, 1).index == 0x58A0);
  }
  CHECK(strcmp(load_error_name(LoadError::Timeout), "timeout") == 0);
}

}  // namespace

int main() {
  test_imu();
  test_rlc_ram();
  test_bootload_wait();
  test_autoload_plan_and_fill();
  test_backdoor_start();
  test_rs64_gfx_cache();
  test_rs64_mec_and_f32_cache();
  test_cp_caches_order_and_targets();
  test_rs64_start_and_run();
  test_direct_loads();
  if (g_failed) {
    printf("AmdNavi3xFirmwareLoadTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xFirmwareLoadTest: all passed\n");
  return 0;
}
