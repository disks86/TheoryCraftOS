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

// Host test of the compiled-network formats of the Cloud AI 100 (docs/Hardware/Qualcomm/CloudAi100.md 9.5, 11.6; CloudAi100.Metadata.md 1, 5):
// a QPC container, ELF32 and ELF64 network images and a raw metadata record built here byte by byte from the tables of the companion (not with
// the unit's code), parsed back field by field; the DBC slices of a host buffer with the card addresses of 9.5, then attached and executed on
// the DMA Bridge model; every truncation, single-bit flips of every byte (no crash, no read outside the input), the refusals, and allocation
// failure at every index. Single-threaded (tests/KernelStubs.cpp).
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeQcomAicDbc.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMetadataFb.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicNetwork.hpp"

using namespace hardware::qcom_aic;
using Bytes = std::vector<uint8_t>;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void put(Bytes& b, size_t at, uint64_t v, int n) {
  if (b.size() < at + n) b.resize(at + n, 0);
  for (int i = 0; i < n; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
size_t align(Bytes& b, size_t a) {
  while (b.size() % a) b.push_back(0);
  return b.size();
}
size_t append(Bytes& b, const Bytes& x) {
  const size_t at = b.size();
  b.insert(b.end(), x.begin(), x.end());
  return at;
}
size_t append_string(Bytes& b, const std::string& s) {
  const size_t at = b.size();
  b.insert(b.end(), s.begin(), s.end());
  b.push_back(0);
  return at;
}
uint64_t le_read(const Bytes& b, size_t at, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; ++i) v |= uint64_t{b[at + i]} << (8 * i);
  return v;
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
std::string str(StringView s) { return std::string(s.data(), s.size()); }

// --- Metadata 5, written from the table: header, records, names, data.
struct Segment {
  std::string name;
  Bytes data;
  uint64_t offset = 0;
};
Bytes make_qpc(const std::vector<Segment>& segments) {
  Bytes f(40, 0);
  put(f, 0, 0x00A1CD7C, 4);
  f[4] = 0;
  f[5] = 1;
  put(f, 6, 1, 2);   // SLOWPATH
  put(f, 24, segments.size(), 8);
  const size_t records = align(f, 8);
  put(f, 32, records, 8);
  f.resize(records + 32 * segments.size(), 0);
  std::vector<size_t> names;
  for (const Segment& s : segments) names.push_back(append_string(f, s.name));
  for (size_t i = 0; i < segments.size(); ++i) {
    const size_t data = align(f, 8);
    append(f, segments[i].data);
    put(f, records + 32 * i + 0, segments[i].data.size(), 8);
    put(f, records + 32 * i + 8, segments[i].offset, 8);
    put(f, records + 32 * i + 16, names[i], 8);
    put(f, records + 32 * i + 24, data, 8);
  }
  put(f, 8, f.size(), 8);
  return f;
}

// --- an ELF image with the named sections (System V ABI layout), 32 or 64 bit.
Bytes make_elf(bool wide, const std::vector<std::pair<std::string, Bytes>>& sections, bool nobits_last = false) {
  Bytes f(wide ? 64 : 52, 0);
  f[0] = 0x7f;
  f[1] = 'E';
  f[2] = 'L';
  f[3] = 'F';
  f[4] = wide ? 2 : 1;
  f[5] = 1;
  f[6] = 1;
  put(f, 16, 2, 2);         // ET_EXEC
  put(f, 18, 164, 2);       // EM_HEXAGON
  Bytes strtab(1, 0);
  std::vector<size_t> name_at;
  for (const auto& s : sections) name_at.push_back(append_string(strtab, s.first));
  const size_t shstr_name = append_string(strtab, ".shstrtab");
  std::vector<size_t> data_at;
  for (const auto& s : sections) {
    data_at.push_back(align(f, 8));
    append(f, s.second);
  }
  const size_t strtab_at = append(f, strtab);
  const size_t shoff = align(f, 8);
  const size_t entry = wide ? 64 : 40, count = sections.size() + 2;
  f.resize(shoff + entry * count, 0);
  auto header = [&](size_t i, uint32_t name, uint32_t type, uint64_t offset, uint64_t size) {
    const size_t h = shoff + entry * i;
    put(f, h + 0, name, 4);
    put(f, h + 4, type, 4);
    if (wide) {
      put(f, h + 24, offset, 8);
      put(f, h + 32, size, 8);
    } else {
      put(f, h + 16, offset, 4);
      put(f, h + 20, size, 4);
    }
  };
  for (size_t i = 0; i < sections.size(); ++i)
    header(i + 1, static_cast<uint32_t>(name_at[i]), nobits_last && i + 1 == sections.size() ? 8 : 1, data_at[i], sections[i].second.size());
  header(count - 1, static_cast<uint32_t>(shstr_name), 3, strtab_at, strtab.size());
  if (wide) {
    put(f, 0x28, shoff, 8);
    put(f, 0x3a, entry, 2);
    put(f, 0x3c, count, 2);
    put(f, 0x3e, count - 1, 2);
  } else {
    put(f, 0x20, shoff, 4);
    put(f, 0x2e, entry, 2);
    put(f, 0x30, count, 2);
    put(f, 0x32, count - 1, 2);
  }
  return f;
}

// --- Metadata 1: an AICMetadata record and what it points to.
struct MdSem {
  uint16_t num, value;
  uint8_t op, pre, in, out;
};
struct MdReq {
  uint64_t host, dev;
  uint32_t size;
  uint16_t num, mc;
  uint8_t space, inout;
  uint16_t port;
  std::vector<MdSem> sems;
  bool doorbell = false;
  uint64_t db_offset = 0;
  uint32_t db_data = 0;
  uint16_t db_mc = 0;
  uint8_t db_size = 2;
};
Bytes make_metadata(const std::vector<MdReq>& requests, uint16_t nsps = 2) {
  Bytes m(160, 0);
  put(m, 0, 1, 2);
  put(m, 2, 0, 2);
  put(m, 72, 0x100000, 8);   // static shared DDR
  put(m, 80, 0x2000, 8);
  put(m, 88, 0x4000, 8);
  put(m, 96, 0x800, 8);
  put(m, 104, 0x1f00, 8);    // exit doorbell
  put(m, 112, 4096, 4);
  put(m, 116, 16, 4);        // L2TCM init size
  put(m, 120, 4, 2);
  put(m, 122, nsps, 2);
  put(m, 124, 12, 2);
  put(m, 126, requests.size(), 2);
  put(m, 128, 2, 2);         // threads
  put(m, 130, 1, 2);         // constant mappings
  m[132] = 2;
  m[133] = 0;
  m[134] = 1;
  m[139] = 1;
  m[140] = 1;
  put(m, 144, 0x800000, 4);
  put(m, 148, 0x100000, 4);
  put(m, 152, 0x10000, 8);
  put(m, 8, append_string(m, "resnet50"), 8);
  align(m, 8);
  put(m, 24, append(m, Bytes(16, 0xab)), 8);
  // DMA requests, then each one's semaphores and doorbell.
  const size_t dma = align(m, 8);
  put(m, 32, dma, 8);
  m.resize(dma + 48 * requests.size(), 0);
  for (size_t i = 0; i < requests.size(); ++i) {
    const MdReq& r = requests[i];
    const size_t at = dma + 48 * i;
    const size_t sems = align(m, 8);
    for (const MdSem& s : r.sems) {
      Bytes e(8, 0);
      put(e, 0, s.num, 2);
      put(e, 2, s.value, 2);
      e[4] = s.op;
      e[5] = s.pre;
      e[6] = s.in;
      e[7] = s.out;
      append(m, e);
    }
    const size_t bell = align(m, 8);
    if (r.doorbell) {
      Bytes e(16, 0);
      put(e, 0, r.db_offset, 8);
      put(e, 8, r.db_data, 4);
      put(e, 12, r.db_mc, 2);
      e[14] = r.db_size;
      append(m, e);
    }
    put(m, at + 0, sems, 8);
    put(m, at + 8, bell, 8);
    put(m, at + 16, r.host, 8);
    put(m, at + 24, r.dev, 8);
    put(m, at + 32, r.size, 4);
    put(m, at + 36, r.num, 2);
    put(m, at + 38, r.mc, 2);
    m[at + 40] = static_cast<uint8_t>(r.sems.size());
    m[at + 41] = r.doorbell ? 1 : 0;
    m[at + 42] = r.space;
    m[at + 43] = r.inout;
    put(m, at + 44, r.port, 2);
  }
  // One NSP multicast table per NSP (NSP n has n + 1 entries), the host table with two entries.
  const size_t tables = align(m, 8);
  put(m, 40, tables, 8);
  m.resize(tables + 16 * nsps, 0);
  for (uint16_t n = 0; n < nsps; ++n) {
    const size_t entries = align(m, 8);
    for (uint16_t i = 0; i <= n; ++i) {
      Bytes e(24, 0);
      put(e, 0, 0x1000u * (n + 1) + i * 0x1000u, 8);
      put(e, 8, 1u << n, 4);
      put(e, 12, 0x1000, 4);
      e[16] = static_cast<uint8_t>(i & 1);
      e[17] = static_cast<uint8_t>(n);
      append(m, e);
    }
    put(m, tables + 16 * n, entries, 8);
    put(m, tables + 16 * n + 8, n + 1, 2);
  }
  const size_t host = align(m, 8);
  put(m, 48, host, 8);
  m.resize(host + 16, 0);
  const size_t host_entries = align(m, 8);
  Bytes he(16, 0);
  put(he, 0, 3, 4);
  put(he, 4, 0x2000, 4);
  put(he, 8, 1, 4);
  put(he, 12, 0x400, 4);
  append(m, he);
  put(m, host, host_entries, 8);
  put(m, host + 8, 2, 2);
  const size_t threads = align(m, 8);
  put(m, 56, threads, 8);
  Bytes t(32, 0);
  put(t, 0, 0x40001000, 8);
  t[8] = 1;
  put(t, 16, 0x40002000, 8);
  t[24] = 2;
  append(m, t);
  const size_t constants = align(m, 8);
  put(m, 64, constants, 8);
  Bytes c(16, 0);
  put(c, 0, 0x300, 8);
  put(c, 8, 3, 4);
  put(c, 12, 0x4000, 4);
  append(m, c);
  return m;
}

std::vector<MdReq> sample_requests() {
  std::vector<MdReq> r;
  // Buffer 0 in: into MCID 3 of the multicast space, with a doorbell on MCID 0 (16-bit) and two semaphores.
  MdReq a{0x0, 0x2000, 0x1000, 0, 3, 0, 0, 100, {{5, 1, 2, 1, 1, 0}, {7, 0xfff, 4, 0, 0, 1}}, true, 0x40, 0x11, 0, 1};
  // Buffer 0 in: into DDR.
  MdReq b{0x1000, 0x80, 0x800, 0, 0, 1, 0, 100, {}, false};
  // Buffer 1 out: from DDR, a semaphore and an 8-bit doorbell on MCID 2.
  MdReq c{0x0, 0x10000, 0x2000, 1, 0, 1, 1, 101, {{31, 2, 6, 1, 0, 0}}, true, 0x8, 0xa5, 2, 0};
  // Buffer 0 again, no data: semaphores only.
  MdReq d{0x0, 0x0, 0x0, 0, 1, 0, 0, 100, {{1, 1, 3, 0, 0, 0}}, false};
  r.push_back(a);
  r.push_back(b);
  r.push_back(c);
  r.push_back(d);
  return r;
}

// ------------------------------------------------------------------------------------------------------------------------------------- QPC

void test_qpc() {
  DmaArena arena;
  const Bytes elf = Bytes(100, 0x7f);
  const std::vector<Segment> segments = {{"network.elf", elf, 0},
                                         {"networkdesc.bin", Bytes(33, 2), 0},
                                         {"constants.bin", Bytes(4096 + 12, 3), 4096},
                                         {"metadata.crc", {0x78, 0x56, 0x34, 0x12}, 0}};
  const Bytes f = make_qpc(segments);
  QpcContainer q(arena);
  CHECK(parse_qpc(view(f), q) == NetworkStatus::Ok && q.major == 0 && q.minor == 1 && q.compression == QpcCompression::SlowPath);
  CHECK(q.segments.count() == 4);
  const QpcSegment* e = q.find("network.elf");
  CHECK(e && e->data.size() == 100 && e->data[0] == 0x7f && e->data.data() >= f.data() && e->data.data() + 100 <= f.data() + f.size());
  const QpcSegment* k = q.find("constants.bin");
  CHECK(k && k->offset == 4096 && k->data.size() == 4108);
  CHECK(q.find("constantsdesc.bin") == nullptr);
  uint32_t crc = 0;
  CHECK(qpc_crc(q, "metadata.crc", &crc) == NetworkStatus::Ok && crc == 0x12345678);
  CHECK(qpc_crc(q, "network.elf.crc", &crc) == NetworkStatus::NotFound && qpc_crc(q, "network.elf", &crc) == NetworkStatus::BadLayout);
  // Refusals.
  Bytes bad = f;
  bad[0] ^= 1;
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::BadMagic && q.segments.count() == 0);
  bad = f;
  bad[4] = 1;
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::BadVersion);
  bad = f;
  put(bad, 6, 2, 2);
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::BadLayout);
  bad = f;
  put(bad, 16, 0x10000, 8);   // a load address: pointers, not offsets
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::BadLayout);
  bad = f;
  put(bad, 8, f.size() + 1, 8);
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::Truncated);
  bad = f;
  put(bad, 24, 0x0800000000000000ull, 8);   // count * 32 wraps
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::Truncated);
  {
    Bytes n = f;
    const uint64_t records = 40;
    put(n, records + 16, n.size() - 1, 8);   // a name at the very last byte, which is not NUL
    n.back() = 'x';
    CHECK(parse_qpc(view(n), q) == NetworkStatus::Truncated);
  }
  bad = f;
  put(bad, 40 + 64 + 8, 5000, 8);   // constants.bin static part larger than the segment
  CHECK(parse_qpc(view(bad), q) == NetworkStatus::BadLayout);
  // Every truncation; flips of every bit of the header and records.
  for (size_t n = 0; n < f.size(); ++n) {
    Bytes t(f.begin(), f.begin() + n);
    CHECK(parse_qpc(view(t), q) != NetworkStatus::Ok);
  }
  for (size_t i = 0; i < 40 + 4 * 32; ++i)
    for (int bit = 0; bit < 8; ++bit) {
      Bytes x = f;
      x[i] ^= static_cast<uint8_t>(1u << bit);
      if (parse_qpc(view(x), q) == NetworkStatus::Ok)
        for (const QpcSegment& s : q.segments) CHECK(s.data.data() >= x.data() && s.data.data() + s.data.size() <= x.data() + x.size());
    }
  // Out of memory at every index.
  for (uint32_t n = 0; n < 4; ++n) {
    DmaArena a;
    QpcContainer c(a);
    a.fail_after(n);
    const NetworkStatus s = parse_qpc(view(f), c);
    CHECK(s == NetworkStatus::NoMemory || s == NetworkStatus::Ok);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------- ELF

void test_elf() {
  for (bool wide : {false, true}) {
    const Bytes md = Bytes(200, 0x4d), fb = Bytes(30, 0x46);
    const Bytes elf = make_elf(wide, {{".text", Bytes(64, 0x90)}, {"metadata", md}, {"metadata_fb", fb}, {".bss", Bytes(8, 0)}}, true);
    ConstByteView s;
    CHECK(elf_section(view(elf), "metadata", &s) == NetworkStatus::Ok && s.size() == 200 && s[0] == 0x4d && s[199] == 0x4d);
    CHECK(elf_section(view(elf), "metadata_fb", &s) == NetworkStatus::Ok && s.size() == 30 && s[0] == 0x46);
    CHECK(elf_section(view(elf), "image_crc32", &s) == NetworkStatus::NotFound);
    CHECK(elf_section(view(elf), ".bss", &s) == NetworkStatus::NotFound);   // NOBITS
    CHECK(elf_section(view(elf), "metadat", &s) == NetworkStatus::NotFound);
    Bytes bad = elf;
    bad[1] = 'F';
    CHECK(elf_section(view(bad), "metadata", &s) == NetworkStatus::BadMagic);
    bad = elf;
    bad[5] = 2;   // big-endian
    CHECK(elf_section(view(bad), "metadata", &s) == NetworkStatus::BadVersion);
    bad = elf;
    bad[4] = 3;
    CHECK(elf_section(view(bad), "metadata", &s) == NetworkStatus::BadVersion);
    bad = elf;
    put(bad, wide ? 0x3e : 0x32, 9, 2);   // name table index beyond the count
    CHECK(elf_section(view(bad), "metadata", &s) == NetworkStatus::BadLayout);
    bad = elf;
    put(bad, wide ? 0x3a : 0x2e, 8, 2);   // entries smaller than a section header
    CHECK(elf_section(view(bad), "metadata", &s) == NetworkStatus::BadLayout);
    // Extended numbering: e_shnum 0, the count in section 0's size; e_shstrndx SHN_XINDEX, the index in its link.
    Bytes ext = elf;
    const uint64_t shoff = wide ? le_read(ext, 0x28, 8) : le_read(ext, 0x20, 4);
    const uint64_t count = le_read(ext, wide ? 0x3c : 0x30, 2);
    put(ext, wide ? 0x3c : 0x30, 0, 2);
    put(ext, wide ? 0x3e : 0x32, 0xffff, 2);
    put(ext, shoff + (wide ? 32 : 20), count, wide ? 8 : 4);
    put(ext, shoff + (wide ? 40 : 24), count - 1, 4);
    CHECK(elf_section(view(ext), "metadata", &s) == NetworkStatus::Ok && s.size() == 200);
    for (size_t n = 0; n < elf.size(); ++n) {
      Bytes t(elf.begin(), elf.begin() + n);
      CHECK(elf_section(view(t), "metadata", &s) != NetworkStatus::Ok);
    }
    for (size_t i = 0; i < elf.size(); ++i)
      for (int bit = 0; bit < 8; ++bit) {
        Bytes x = elf;
        x[i] ^= static_cast<uint8_t>(1u << bit);
        if (elf_section(view(x), "metadata", &s) == NetworkStatus::Ok) CHECK(s.data() >= x.data() && s.data() + s.size() <= x.data() + x.size());
      }
  }
}

// -------------------------------------------------------------------------------------------------------------------------------- metadata

void test_metadata() {
  DmaArena arena;
  const Bytes m = make_metadata(sample_requests());
  NetworkMetadata md(arena);
  CHECK(parse_metadata(view(m), md) == NetworkStatus::Ok);
  CHECK(md.major == 1 && md.minor == 0 && str(md.network_name) == "resnet50" && md.l2tcm_init.size() == 16 && md.l2tcm_init[0] == 0xab);
  CHECK(md.static_shared_ddr == 0x100000 && md.dynamic_shared_ddr == 0x2000 && md.static_constants == 0x4000 && md.dynamic_constants == 0x800);
  CHECK(md.exit_doorbell_offset == 0x1f00 && md.l2_cached_ddr == 4096 && md.exec_context_major == 4 && md.nsps == 2 && md.semaphores == 12);
  CHECK(md.hw_major == 2 && md.hw_minor == 0 && md.static_shared_ddr_ecc && !md.dynamic_shared_ddr_ecc && md.hvx_fp && md.hmx_fp && !md.single_vtcm_page);
  CHECK(md.vtcm == 0x800000 && md.l2tcm == 0x100000 && md.network_heap == 0x10000);
  CHECK(md.dma_requests.count() == 4);
  const MdDmaRequest& a = md.dma_requests[0];
  CHECK(a.host_offset == 0 && a.dev_offset == 0x2000 && a.size == 0x1000 && a.num == 0 && a.mc_id == 3 && a.space == MdAddressSpace::Multicast);
  CHECK(a.direction == MdDirection::In && a.port_id == kHostInputPort && a.semaphore_count == 2 && a.doorbell_count == 1);
  CHECK(a.semaphores[0].number == 5 && a.semaphores[0].value == 1 && a.semaphores[0].op == MdSemaphoreOp::Inc && a.semaphores[0].sync == MdSync::Pre &&
        a.semaphores[0].in_fence == 1 && a.semaphores[0].out_fence == 0);
  CHECK(a.semaphores[1].number == 7 && a.semaphores[1].value == 0xfff && a.semaphores[1].op == MdSemaphoreOp::WaitEq && a.semaphores[1].out_fence == 1);
  CHECK(a.doorbell.offset == 0x40 && a.doorbell.data == 0x11 && a.doorbell.mc_id == 0 && a.doorbell.size == MdDoorbellSize::Bits16);
  CHECK(md.dma_requests[2].direction == MdDirection::Out && md.dma_requests[2].port_id == kHostOutputPort && md.dma_requests[2].doorbell.size == MdDoorbellSize::Bits8);
  CHECK(md.nsp_multicast_counts.count() == 2 && md.nsp_multicast_counts[0] == 1 && md.nsp_multicast_counts[1] == 2 && md.nsp_multicast.count() == 3);
  CHECK(md.nsp_multicast[1].base_offset == 0x2000 && md.nsp_multicast[1].mask == 2 && md.nsp_multicast[2].space == MdMulticastSpace::Vtcm &&
        md.nsp_multicast[2].dynamic == 1);
  CHECK(md.host_multicast.count() == 2 && md.host_multicast[0].mask == 3 && md.host_multicast[1].size == 0x400);
  CHECK(md.threads.count() == 2 && md.threads[0].entry_point == 0x40001000 && md.threads[0].type_mask == kMdThreadHmx && md.threads[1].type_mask == kMdThreadHvx);
  CHECK(md.constant_mappings.count() == 1 && md.constant_mappings[0].data_base_offset == 0x300 && md.constant_mappings[0].core_mask == 3 &&
        md.constant_mappings[0].size == 0x4000);
  CHECK(md.semaphore_init.empty() && md.l2tcm_init_size == 16);   // semaphoreInitStateOffset 0: none
  {
    Bytes s = m;
    const size_t at = align(s, 4);
    for (uint32_t i = 0; i < 12; ++i) put(s, at + 4 * i, 0x100 + i, 4);
    put(s, 16, at, 8);
    CHECK(parse_metadata(view(s), md) == NetworkStatus::Ok && md.semaphore_init.size() == 48 && le_read(Bytes(md.semaphore_init.begin(), md.semaphore_init.end()), 44, 4) == 0x10b);
    put(s, 16, s.size() - 8, 8);   // twelve words do not fit
    CHECK(parse_metadata(view(s), md) == NetworkStatus::Truncated);
  }
  // Refusals.
  Bytes bad = m;
  put(bad, 0, 2, 2);
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::BadVersion);
  bad = m;
  put(bad, 116, 0x200000, 4);   // init larger than the L2TCM
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::BadLayout);
  bad = m;
  bad[le_read(m, 32, 8) + 42] = 2;   // address space
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::BadLayout);
  bad = m;
  bad[le_read(m, 32, 8) + 43] = 2;   // direction
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::BadLayout);
  bad = m;
  bad[le_read(m, le_read(m, 32, 8), 8) + 4] = 7;   // semaphore opcode
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::BadLayout);
  bad = m;
  put(bad, 126, 0xffff, 2);   // more DMA requests than bytes
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::Truncated);
  bad = m;
  put(bad, 8, m.size(), 8);   // the name outside the section
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::Truncated);
  bad = m;
  bad[le_read(m, 56, 8) + 8] = 4;   // thread type
  CHECK(parse_metadata(view(bad), md) == NetworkStatus::BadLayout);
  for (size_t n = 0; n < m.size(); ++n) {
    Bytes t(m.begin(), m.begin() + n);
    CHECK(parse_metadata(view(t), md) != NetworkStatus::Ok);
  }
  for (size_t i = 0; i < m.size(); ++i)
    for (int bit = 0; bit < 8; ++bit) {
      Bytes x = m;
      x[i] ^= static_cast<uint8_t>(1u << bit);
      if (parse_metadata(view(x), md) == NetworkStatus::Ok) {
        CHECK(md.network_name.data() >= reinterpret_cast<const char*>(x.data()) &&
              md.network_name.data() + md.network_name.size() < reinterpret_cast<const char*>(x.data() + x.size()));
      }
    }
  for (uint32_t n = 0; n < 12; ++n) {
    DmaArena a;
    NetworkMetadata d(a);
    a.fail_after(n);
    const NetworkStatus s = parse_metadata(view(m), d);
    CHECK(s == NetworkStatus::NoMemory || s == NetworkStatus::Ok);
  }
}

// --- Metadata 4: a FlatBuffers writer from the rules of the format, front to back (every object after the offset that points to it, a
// vtable just before its table). Offsets are patched with link() once the object they point to is written.
struct FbScalar {
  uint16_t id;
  uint8_t bytes;
  uint64_t value;
};
struct FbWriter {
  Bytes b = Bytes(4, 0);   // the root offset
  void link(size_t at, size_t target) { put(b, at, target - at, 4); }
  // A table; the positions of the offset fields `refs` are returned in `ref_at` in the same order.
  size_t table(const std::vector<FbScalar>& scalars, const std::vector<uint16_t>& refs, std::vector<size_t>* ref_at) {
    struct Field {
      uint16_t id;
      uint8_t bytes;
      uint64_t value;
      bool ref;
      size_t offset;
    };
    std::vector<Field> fields;
    for (const FbScalar& s : scalars) fields.push_back(Field{s.id, s.bytes, s.value, false, 0});
    for (uint16_t id : refs) fields.push_back(Field{id, 4, 0, true, 0});
    uint16_t slots = 0;
    for (const Field& f : fields) slots = std::max<uint16_t>(slots, static_cast<uint16_t>(f.id + 1));
    // Inline layout: the soffset, then the widest fields first, each aligned to its width (the table is 8-aligned).
    std::vector<size_t> by_size(fields.size());
    for (size_t i = 0; i < by_size.size(); ++i) by_size[i] = i;
    std::stable_sort(by_size.begin(), by_size.end(), [&](size_t x, size_t y) { return fields[x].bytes > fields[y].bytes; });
    size_t inline_bytes = 4;
    for (size_t i : by_size) {
      inline_bytes = (inline_bytes + fields[i].bytes - 1) / fields[i].bytes * fields[i].bytes;
      fields[i].offset = inline_bytes;
      inline_bytes += fields[i].bytes;
    }
    align(b, 2);
    const size_t vt = b.size();
    put(b, vt, 4 + 2 * slots, 2);
    put(b, vt + 2, inline_bytes, 2);
    for (uint16_t s = 0; s < slots; ++s) put(b, vt + 4 + 2 * s, 0, 2);
    for (const Field& f : fields) put(b, vt + 4 + 2 * f.id, f.offset, 2);
    const size_t t = align(b, 8);
    put(b, t, t - vt, 4);
    b.resize(t + inline_bytes, 0);
    for (const Field& f : fields)
      if (!f.ref) put(b, t + f.offset, f.value, f.bytes);
    if (ref_at) {
      ref_at->clear();
      for (uint16_t id : refs)
        for (const Field& f : fields)
          if (f.ref && f.id == id) ref_at->push_back(t + f.offset);
    }
    return t;
  }
  // A vector's length word; the elements follow (append them right after).
  size_t vector(uint32_t count) {
    const size_t at = align(b, 4);
    put(b, at, count, 4);
    return at;
  }
  // A vector of `count` offsets: the position of the first slot.
  size_t offsets(size_t field_at, uint32_t count) {
    const size_t v = vector(count);
    link(field_at, v);
    b.resize(v + 4 + 4 * size_t{count}, 0);
    return v + 4;
  }
  size_t string(size_t field_at, const std::string& s) {
    const size_t v = vector(static_cast<uint32_t>(s.size()));
    link(field_at, v);
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
    return v;
  }
  size_t bytes(size_t field_at, const Bytes& x, size_t unit = 1) {
    const size_t v = vector(static_cast<uint32_t>(x.size() / unit));
    link(field_at, v);
    append(b, x);
    return v;
  }
};

struct FbOptions {
  std::vector<std::string> required;
  uint16_t major = 1;
  bool heap = true;              // the last two fields of the root (without them its vtable is shorter)
  size_t l2tcm_vector = 16;      // L2TCMInitState bytes (L2TCMInitSize is 16)
  bool host_table = true;
  uint8_t nsp_space = 0xff;      // 0xff: the sample's values
  uint8_t thread_type = 0xff;
  size_t* name_at = nullptr;     // where the name's string starts
};

// The same content as make_metadata(requests, nsps), in the encoding of section 4.
Bytes make_metadata_fb(const std::vector<MdReq>& requests, uint16_t nsps = 2, const FbOptions& o = FbOptions()) {
  using M = mdfb::Metadata;
  FbWriter w;
  std::vector<FbScalar> s = {
      {M::kVersionMajor, 2, o.major}, {M::kVersionMinor, 2, 0}, {M::kStaticSharedDDRSize, 8, 0x100000}, {M::kDynamicSharedDDRSize, 8, 0x2000},
      {M::kStaticConstantsSize, 8, 0x4000}, {M::kDynamicConstantsSize, 8, 0x800}, {M::kExitDoorbellOffset, 8, 0x1f00},
      {M::kL2CachedDDRSize, 4, 4096}, {M::kL2TCMInitSize, 4, 16}, {M::kExecContextMajorVersion, 2, 4}, {M::kNumNSPs, 2, nsps},
      {M::kNumSemaphores, 2, 12}, {M::kHwVersionMajor, 1, 2}, {M::kHwVersionMinor, 1, 0}, {M::kStaticSharedDDRECCEnabled, 1, 1},
      {M::kDynamicSharedDDRECCEnabled, 1, 0}, {M::kHasHvxFP, 1, 1}, {M::kHasHmxFP, 1, 1}, {M::kVTCMSize, 4, 0x800000},
      {M::kL2TCMSize, 4, 0x100000}};
  if (o.heap) {
    s.push_back({M::kNetworkHeapSize, 8, 0x10000});
    s.push_back({M::kRawStructVersionLength, 8, 160});
  }
  std::vector<size_t> r;
  const std::vector<uint16_t> refs = {M::kNetworkName, M::kRequiredFields, M::kSemaphoreInitState, M::kL2TCMInitState, M::kDmaRequests,
                                      M::kNspMulticastTables, M::kHostMulticastTable, M::kThreadDescriptors, M::kConstantMappings};
  std::vector<uint16_t> used = refs;
  if (!o.host_table) used.erase(std::find(used.begin(), used.end(), M::kHostMulticastTable));
  const size_t root = w.table(s, used, &r);
  w.link(0, root);
  auto at = [&](uint16_t id) {
    for (size_t i = 0; i < used.size(); ++i)
      if (used[i] == id) return r[i];
    return size_t{0};
  };
  const size_t name = w.string(at(M::kNetworkName), "resnet50");
  if (o.name_at) *o.name_at = name;
  const size_t req = w.offsets(at(M::kRequiredFields), static_cast<uint32_t>(o.required.size()));
  for (size_t i = 0; i < o.required.size(); ++i) w.string(req + 4 * i, o.required[i]);
  Bytes sem_init;
  for (uint32_t i = 0; i < 12; ++i) put(sem_init, sem_init.size(), i * 3, 4);
  w.bytes(at(M::kSemaphoreInitState), sem_init, 4);
  w.bytes(at(M::kL2TCMInitState), Bytes(o.l2tcm_vector, 0xab));
  using D = mdfb::AICMDDMARequest;
  const size_t dma = w.offsets(at(M::kDmaRequests), static_cast<uint32_t>(requests.size()));
  for (size_t i = 0; i < requests.size(); ++i) {
    const MdReq& q = requests[i];
    std::vector<size_t> rr;
    const size_t t = w.table({{D::kHostOffset, 8, q.host}, {D::kDevOffset, 8, q.dev}, {D::kSize, 4, q.size}, {D::kNum, 2, q.num}, {D::kMcId, 2, q.mc},
                              {D::kDevAddrSpace, 1, q.space}, {D::kInOut, 1, q.inout}, {D::kPortId, 2, q.port}},
                             {D::kSemaphoreOps, D::kDoorbellOps}, &rr);
    w.link(dma + 4 * i, t);
    using S = mdfb::AICMDSemaphoreOp;
    const size_t sv = w.offsets(rr[0], static_cast<uint32_t>(q.sems.size()));
    for (size_t k = 0; k < q.sems.size(); ++k) {
      const MdSem& m = q.sems[k];
      w.link(sv + 4 * k, w.table({{S::kSemNum, 2, m.num}, {S::kSemValue, 2, m.value}, {S::kSemOp, 1, m.op}, {S::kPreOrPost, 1, m.pre},
                                  {S::kInSyncFence, 1, m.in}, {S::kOutSyncFence, 1, m.out}},
                                 {}, nullptr));
    }
    using B = mdfb::AICMDDoorbellOp;
    const size_t dv = w.offsets(rr[1], q.doorbell ? 1 : 0);
    if (q.doorbell)
      w.link(dv, w.table({{B::kOffset, 8, q.db_offset}, {B::kData, 4, q.db_data}, {B::kMcId, 2, q.db_mc}, {B::kSize, 1, q.db_size}}, {}, nullptr));
  }
  // NSP n has n + 1 entries, as in make_metadata.
  using E = mdfb::AICMDNSPMulticastEntry;
  const size_t nv = w.offsets(at(M::kNspMulticastTables), nsps);
  for (uint16_t n = 0; n < nsps; ++n) {
    std::vector<size_t> rr;
    w.link(nv + 4 * n, w.table({}, {mdfb::AICMDNSPMulticastEntryTable::kMulticastEntries}, &rr));
    const size_t ev = w.offsets(rr[0], n + 1u);
    for (uint16_t i = 0; i <= n; ++i) {
      const uint8_t space = o.nsp_space != 0xff ? o.nsp_space : static_cast<uint8_t>(i & 1);
      w.link(ev + 4 * i, w.table({{E::kBaseAddrOffset, 8, 0x1000u * (n + 1) + i * 0x1000u}, {E::kMask, 4, 1u << n}, {E::kSize, 4, 0x1000},
                                  {E::kAddrSpace, 1, space}, {E::kDynamic, 1, n}},
                                 {}, nullptr));
    }
  }
  if (o.host_table) {
    using H = mdfb::AICMDHostMulticastEntry;
    std::vector<size_t> rr;
    w.link(at(M::kHostMulticastTable), w.table({}, {mdfb::AICMDHostMulticastEntryTable::kMulticastEntries}, &rr));
    const size_t hv = w.offsets(rr[0], 2);
    w.link(hv, w.table({{H::kMask, 4, 3}, {H::kSize, 4, 0x2000}}, {}, nullptr));
    w.link(hv + 4, w.table({{H::kMask, 4, 1}, {H::kSize, 4, 0x400}}, {}, nullptr));
  }
  using T = mdfb::AICMDThreadDescriptor;
  const size_t tv = w.offsets(at(M::kThreadDescriptors), 2);
  w.link(tv, w.table({{T::kEntryPoint, 8, 0x40001000}, {T::kTypeMask, 1, o.thread_type != 0xff ? o.thread_type : 1u}}, {}, nullptr));
  w.link(tv + 4, w.table({{T::kEntryPoint, 8, 0x40002000}, {T::kTypeMask, 1, 2}}, {}, nullptr));
  using C = mdfb::AICMDConstantMapping;
  const size_t cv = w.offsets(at(M::kConstantMappings), 1);
  w.link(cv, w.table({{C::kConstantDataBaseOffset, 8, 0x300}, {C::kCoreMask, 4, 3}, {C::kSize, 4, 0x4000}}, {}, nullptr));
  return w.b;
}

// Every field the two encodings share.
bool same_metadata(const NetworkMetadata& a, const NetworkMetadata& b) {
  bool same = a.major == b.major && a.minor == b.minor && str(a.network_name) == str(b.network_name) && a.l2tcm_init.size() == b.l2tcm_init.size() &&
              a.l2tcm_init_size == b.l2tcm_init_size && a.static_shared_ddr == b.static_shared_ddr && a.dynamic_shared_ddr == b.dynamic_shared_ddr &&
              a.static_constants == b.static_constants && a.dynamic_constants == b.dynamic_constants && a.exit_doorbell_offset == b.exit_doorbell_offset &&
              a.network_heap == b.network_heap && a.l2_cached_ddr == b.l2_cached_ddr && a.vtcm == b.vtcm && a.l2tcm == b.l2tcm &&
              a.exec_context_major == b.exec_context_major && a.nsps == b.nsps && a.semaphores == b.semaphores && a.hw_major == b.hw_major &&
              a.hw_minor == b.hw_minor && a.static_shared_ddr_ecc == b.static_shared_ddr_ecc && a.dynamic_shared_ddr_ecc == b.dynamic_shared_ddr_ecc &&
              a.static_constants_ecc == b.static_constants_ecc && a.dynamic_constants_ecc == b.dynamic_constants_ecc &&
              a.single_vtcm_page == b.single_vtcm_page && a.hvx_fp == b.hvx_fp && a.hmx_fp == b.hmx_fp;
  same = same && a.l2tcm_init.size() == b.l2tcm_init.size() && memcmp(a.l2tcm_init.data(), b.l2tcm_init.data(), a.l2tcm_init.size()) == 0;
  same = same && a.dma_requests.count() == b.dma_requests.count() && a.nsp_multicast.count() == b.nsp_multicast.count() &&
         a.nsp_multicast_counts.count() == b.nsp_multicast_counts.count() && a.host_multicast.count() == b.host_multicast.count() &&
         a.threads.count() == b.threads.count() && a.constant_mappings.count() == b.constant_mappings.count();
  if (!same) return false;
  for (uint64_t i = 0; i < a.dma_requests.count(); ++i) {
    const MdDmaRequest &x = a.dma_requests[i], &y = b.dma_requests[i];
    same = same && x.host_offset == y.host_offset && x.dev_offset == y.dev_offset && x.size == y.size && x.num == y.num && x.mc_id == y.mc_id &&
           x.space == y.space && x.direction == y.direction && x.port_id == y.port_id && x.semaphore_count == y.semaphore_count &&
           x.doorbell_count == y.doorbell_count;
    for (uint32_t k = 0; k < 4; ++k)
      same = same && x.semaphores[k].number == y.semaphores[k].number && x.semaphores[k].value == y.semaphores[k].value &&
             x.semaphores[k].op == y.semaphores[k].op && x.semaphores[k].sync == y.semaphores[k].sync &&
             x.semaphores[k].in_fence == y.semaphores[k].in_fence && x.semaphores[k].out_fence == y.semaphores[k].out_fence;
    same = same && x.doorbell.offset == y.doorbell.offset && x.doorbell.data == y.doorbell.data && x.doorbell.mc_id == y.doorbell.mc_id &&
           x.doorbell.size == y.doorbell.size;
  }
  for (uint64_t i = 0; i < a.nsp_multicast.count(); ++i)
    same = same && a.nsp_multicast[i].base_offset == b.nsp_multicast[i].base_offset && a.nsp_multicast[i].mask == b.nsp_multicast[i].mask &&
           a.nsp_multicast[i].size == b.nsp_multicast[i].size && a.nsp_multicast[i].space == b.nsp_multicast[i].space &&
           a.nsp_multicast[i].dynamic == b.nsp_multicast[i].dynamic;
  for (uint64_t i = 0; i < a.nsp_multicast_counts.count(); ++i) same = same && a.nsp_multicast_counts[i] == b.nsp_multicast_counts[i];
  for (uint64_t i = 0; i < a.host_multicast.count(); ++i)
    same = same && a.host_multicast[i].mask == b.host_multicast[i].mask && a.host_multicast[i].size == b.host_multicast[i].size;
  for (uint64_t i = 0; i < a.threads.count(); ++i)
    same = same && a.threads[i].entry_point == b.threads[i].entry_point && a.threads[i].type_mask == b.threads[i].type_mask;
  for (uint64_t i = 0; i < a.constant_mappings.count(); ++i)
    same = same && a.constant_mappings[i].data_base_offset == b.constant_mappings[i].data_base_offset &&
           a.constant_mappings[i].core_mask == b.constant_mappings[i].core_mask && a.constant_mappings[i].size == b.constant_mappings[i].size;
  return same;
}

void test_metadata_fb() {
  DmaArena arena;
  const std::vector<MdReq> requests = sample_requests();
  const Bytes raw = make_metadata(requests);
  NetworkMetadata expected(arena), md(arena);
  CHECK(parse_metadata(view(raw), expected) == NetworkStatus::Ok);
  FbOptions o;
  o.required = {"AicMetadataFlat_Metadata->dmaRequests->semaphoreOps->semOp", "AicMetadataFlat_Metadata->numNSPs"};
  size_t name_at = 0;
  o.name_at = &name_at;
  const Bytes fb = make_metadata_fb(requests, 2, o);
  CHECK(parse_metadata_fb(view(fb), md) == NetworkStatus::Ok);
  CHECK(same_metadata(md, expected));
  CHECK(md.required_fields == 2 && md.raw_struct_version_length == 160 && md.semaphore_init.size() == 48 && md.semaphore_init[4] == 3);
  // The DBC slices from either encoding are the same (the request data above is the whole input of metadata_slices).
  {
    const NetworkBases bases{0x40000000ull, 0x900000000ull};
    List<dbc::Slice> a(arena), b(arena);
    CHECK(metadata_slices(md, bases, 0, MdDirection::In, a) == NetworkStatus::Ok && metadata_slices(expected, bases, 0, MdDirection::In, b) == NetworkStatus::Ok);
    CHECK(a.count() == 3 && b.count() == 3);
    for (uint64_t i = 0; i < a.count() && i < b.count(); ++i)
      CHECK(a[i].dev_addr == b[i].dev_addr && a[i].db_addr == b[i].db_addr && a[i].db_len == b[i].db_len && a[i].sem[0].command == b[i].sem[0].command);
  }
  // Missing fields: a shorter root vtable (no heap size, no raw length) reads 0; no host table is an empty one.
  {
    FbOptions s;
    s.heap = false;
    s.host_table = false;
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::Ok);
    CHECK(md.network_heap == 0 && md.raw_struct_version_length == 0 && md.host_multicast.count() == 0 && md.dma_requests.count() == 4);
  }
  // A shorter L2TCM vector: the rest of the L2TCMInitSize bytes is zero. A longer one is refused.
  {
    FbOptions s;
    s.l2tcm_vector = 8;
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::Ok && md.l2tcm_init.size() == 8 && md.l2tcm_init_size == 16);
    s.l2tcm_vector = 17;
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::BadLayout);
    CHECK(md.dma_requests.count() == 0 && md.network_name.empty());   // a failed parse leaves nothing behind
  }
  // Version and compatibility.
  {
    FbOptions s;
    s.major = 2;
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::BadVersion);
    s = FbOptions();
    s.required = {"AicMetadataFlat_Metadata->numNSPs", "AicMetadataFlat_Metadata->portTable"};   // a field of a later schema
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::Unsupported);
    for (uint32_t i = 0; i < mdfb::kKnownFieldCount; ++i) {
      s.required = {mdfb::kKnownFields[i]};
      CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::Ok);
    }
  }
  // Values out of their enumerations.
  {
    std::vector<MdReq> r = sample_requests();
    r[0].sems[0].op = 7;
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::BadLayout);
    r = sample_requests();
    r[0].sems[0].pre = 2;
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::BadLayout);
    r = sample_requests();
    r[0].db_size = 3;
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::BadLayout);
    r = sample_requests();
    r[1].space = 2;
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::BadLayout);
    r = sample_requests();
    r[1].inout = 2;
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::BadLayout);
    FbOptions s;
    s.nsp_space = 2;
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::BadLayout);
    s = FbOptions();
    s.thread_type = 4;
    CHECK(parse_metadata_fb(view(make_metadata_fb(requests, 2, s)), md) == NetworkStatus::BadLayout);
    // Five semaphore operations are read (the first four kept); metadata_slices refuses them, as for the raw record.
    r = sample_requests();
    r[0].sems.resize(5, MdSem{1, 1, 2, 0, 0, 0});
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::Ok && md.dma_requests[0].semaphore_count == 5);
    r[0].sems.resize(256, MdSem{1, 1, 2, 0, 0, 0});   // more than the raw record's byte can count
    CHECK(parse_metadata_fb(view(make_metadata_fb(r)), md) == NetworkStatus::Unsupported);
  }
  // Format rules.
  {
    const uint64_t root = le_read(fb, 0, 4), vt = root - le_read(fb, root, 4);
    Bytes bad = fb;
    put(bad, 0, 0, 4);   // an offset to itself
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, 0, root + 2, 4);   // a misaligned table
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, 0, 0x80000000u, 4);
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, 0, (fb.size() + 8) & ~size_t{7}, 4);
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::Truncated);
    bad = fb;
    put(bad, vt, le_read(fb, vt, 2) + 1, 2);   // an odd vtable size
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, vt, 2, 2);
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, vt + 2, 4, 2);   // fields beyond the table's inline size
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, vt + 4 + 2 * mdfb::Metadata::kStaticSharedDDRSize, 6, 2);   // a 64-bit field at a 2-byte boundary
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, root, static_cast<uint32_t>(-0x100000), 4);   // the vtable past the end
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::Truncated);
    bad = fb;
    bad[name_at + 4 + 8] = 'x';   // the name loses its NUL
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::BadLayout);
    bad = fb;
    put(bad, name_at, 0x1000000, 4);   // a string longer than the buffer
    CHECK(parse_metadata_fb(view(bad), md) == NetworkStatus::Truncated);
    CHECK(parse_metadata_fb(ConstByteView(), md) == NetworkStatus::Truncated);
  }
  // Shared tables: one request pointed to 100 times, its 100 semaphore slots pointing to one table. Each element is a table visit; the
  // visits are bounded by the size of the buffer, so this is refused instead of costing 100 x 100 reads.
  {
    using M = mdfb::Metadata;
    FbWriter w;
    std::vector<size_t> r;
    w.link(0, w.table({{M::kVersionMajor, 2, 1}}, {M::kDmaRequests}, &r));
    const size_t dma = w.offsets(r[0], 100);
    std::vector<size_t> rr;
    const size_t request = w.table({{mdfb::AICMDDMARequest::kSize, 4, 16}}, {mdfb::AICMDDMARequest::kSemaphoreOps}, &rr);
    for (size_t i = 0; i < 100; ++i) w.link(dma + 4 * i, request);
    const size_t sv = w.offsets(rr[0], 100);
    const size_t sem = w.table({{mdfb::AICMDSemaphoreOp::kSemNum, 2, 3}}, {}, nullptr);
    for (size_t i = 0; i < 100; ++i) w.link(sv + 4 * i, sem);
    CHECK(parse_metadata_fb(view(w.b), md) == NetworkStatus::BadLayout);
    // One request with the 100 shared semaphores stays within the bound.
    FbWriter v;
    v.link(0, v.table({{M::kVersionMajor, 2, 1}}, {M::kDmaRequests}, &r));
    const size_t one = v.offsets(r[0], 1);
    v.link(one, v.table({{mdfb::AICMDDMARequest::kSize, 4, 16}}, {mdfb::AICMDDMARequest::kSemaphoreOps}, &rr));
    const size_t sv2 = v.offsets(rr[0], 100);
    const size_t sem2 = v.table({{mdfb::AICMDSemaphoreOp::kSemNum, 2, 3}}, {}, nullptr);
    for (size_t i = 0; i < 100; ++i) v.link(sv2 + 4 * i, sem2);
    CHECK(parse_metadata_fb(view(v.b), md) == NetworkStatus::Ok && md.dma_requests.count() == 1 && md.dma_requests[0].semaphore_count == 100 &&
          md.dma_requests[0].semaphores[3].number == 3 && md.network_name.empty() && md.nsp_multicast_counts.count() == 0);
  }
  // Every truncation fails; every bit flip either fails or yields views inside the buffer.
  for (size_t n = 0; n < fb.size(); ++n) {
    Bytes t(fb.begin(), fb.begin() + n);
    CHECK(parse_metadata_fb(view(t), md) != NetworkStatus::Ok);
  }
  for (size_t i = 0; i < fb.size(); ++i)
    for (int bit = 0; bit < 8; ++bit) {
      Bytes x = fb;
      x[i] ^= static_cast<uint8_t>(1u << bit);
      if (parse_metadata_fb(view(x), md) != NetworkStatus::Ok) continue;
      const char* lo = reinterpret_cast<const char*>(x.data());
      const char* hi = lo + x.size();
      CHECK(md.network_name.empty() || (md.network_name.data() >= lo && md.network_name.data() + md.network_name.size() < hi));
      CHECK(md.l2tcm_init.empty() || (md.l2tcm_init.data() >= x.data() && md.l2tcm_init.data() + md.l2tcm_init.size() <= x.data() + x.size()));
      CHECK(md.semaphore_init.empty() ||
            (md.semaphore_init.data() >= x.data() && md.semaphore_init.data() + md.semaphore_init.size() <= x.data() + x.size()));
      CHECK(md.l2tcm_init.size() <= md.l2tcm_init_size && md.l2tcm_init_size <= md.l2tcm);
    }
  for (uint32_t n = 0; n < 16; ++n) {
    DmaArena a;
    NetworkMetadata d(a);
    a.fail_after(n);
    const NetworkStatus s = parse_metadata_fb(view(fb), d);
    CHECK(s == NetworkStatus::NoMemory || s == NetworkStatus::Ok);
    if (s == NetworkStatus::Ok) CHECK(same_metadata(d, expected));
  }
}

// The ELF's metadata the way the runtime picks it: metadata_fb when present, the raw section otherwise; a broken metadata_fb is the result.
void test_network_metadata() {
  DmaArena arena;
  NetworkMetadata md(arena);
  const Bytes raw = make_metadata(sample_requests());
  const Bytes fb = make_metadata_fb(sample_requests());
  for (bool wide : {false, true}) {
    Bytes elf = make_elf(wide, {{".text", Bytes(32, 0x90)}, {"metadata", raw}, {"metadata_fb", fb}});
    CHECK(parse_network_metadata(view(elf), md) == NetworkStatus::Ok && md.raw_struct_version_length == 160 && md.dma_requests.count() == 4);
    elf = make_elf(wide, {{".text", Bytes(32, 0x90)}, {"metadata", raw}});
    CHECK(parse_network_metadata(view(elf), md) == NetworkStatus::Ok && md.raw_struct_version_length == 0 && md.dma_requests.count() == 4 &&
          str(md.network_name) == "resnet50");
    Bytes broken = fb;
    put(broken, 0, 0, 4);
    elf = make_elf(wide, {{"metadata", raw}, {"metadata_fb", broken}});
    CHECK(parse_network_metadata(view(elf), md) == NetworkStatus::BadLayout);
    elf = make_elf(wide, {{".text", Bytes(32, 0x90)}});
    CHECK(parse_network_metadata(view(elf), md) == NetworkStatus::NotFound);
    elf[0] = 0;
    CHECK(parse_network_metadata(view(elf), md) == NetworkStatus::BadMagic);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------ 9.5 slices

void test_slices() {
  DmaArena arena;
  const Bytes m = make_metadata(sample_requests());
  NetworkMetadata md(arena);
  CHECK(parse_metadata(view(m), md) == NetworkStatus::Ok);
  const NetworkBases bases{0x40000000ull, 0x900000000ull};
  List<dbc::Slice> in(arena), out(arena);
  CHECK(metadata_slices(md, bases, 0, MdDirection::In, in) == NetworkStatus::Ok && in.count() == 3);
  // Request a: MCID 3 window plus devOffset; doorbell on MCID 0, 16 bits; two semaphores.
  CHECK(in[0].offset == 0 && in[0].size == 0x1000 && in[0].dev_addr == 0x40000000ull + 3 * 0x800000ull + 0x2000);
  CHECK(in[0].db_addr == 0x40000000ull + 0x40 && in[0].db_data == 0x11 && in[0].db_len == 16);
  CHECK(in[0].sem[0].index == 5 && in[0].sem[0].value == 1 && in[0].sem[0].command == 2 && in[0].sem[0].presync == 1 &&
        in[0].sem[0].flags == dbc::kSemFenceInbound);
  CHECK(in[0].sem[1].index == 7 && in[0].sem[1].value == 0xfff && in[0].sem[1].command == 4 && in[0].sem[1].presync == 0 &&
        in[0].sem[1].flags == dbc::kSemFenceOutbound && in[0].sem[2].command == 0);
  // Request b: DDR.
  CHECK(in[1].offset == 0x1000 && in[1].size == 0x800 && in[1].dev_addr == 0x900000000ull + 0x80 && in[1].db_len == 0);
  // Request d: no data, semaphores only.
  CHECK(in[2].size == 0 && in[2].sem[0].index == 1 && in[2].sem[0].command == 3);
  CHECK(metadata_slices(md, bases, 1, MdDirection::Out, out) == NetworkStatus::Ok && out.count() == 1);
  CHECK(out[0].dev_addr == 0x900000000ull + 0x10000 && out[0].db_addr == 0x40000000ull + 2 * 0x800000ull + 0x8 && out[0].db_len == 8 &&
        out[0].db_data == 0xa5 && out[0].sem[0].index == 31 && out[0].sem[0].command == 6);
  CHECK(metadata_slices(md, bases, 1, MdDirection::In, out) == NetworkStatus::Ok && out.count() == 0);
  // Every slice passes the data path's own check.
  for (const dbc::Slice& s : in) CHECK(dbc::validate_slice(s, 0x2000) == dbc::SliceError::None);
  // Refusals: five semaphores, two doorbells, a semaphore number above 31, a value above 0xfff, a wrapping address.
  std::vector<MdReq> r = sample_requests();
  r[0].sems.resize(5, MdSem{1, 1, 2, 0, 0, 0});
  Bytes x = make_metadata(r);
  NetworkMetadata md2(arena);
  CHECK(parse_metadata(view(x), md2) == NetworkStatus::Ok && md2.dma_requests[0].semaphore_count == 5);
  CHECK(metadata_slices(md2, bases, 0, MdDirection::In, in) == NetworkStatus::Unsupported);
  CHECK(metadata_slices(md2, bases, 1, MdDirection::Out, out) == NetworkStatus::Ok);   // the other buffer is unaffected
  r = sample_requests();
  r[0].sems[0].num = 32;
  x = make_metadata(r);
  CHECK(parse_metadata(view(x), md2) == NetworkStatus::Ok && metadata_slices(md2, bases, 0, MdDirection::In, in) == NetworkStatus::BadLayout);
  r = sample_requests();
  r[0].sems[0].value = 0x1000;
  x = make_metadata(r);
  CHECK(parse_metadata(view(x), md2) == NetworkStatus::Ok && metadata_slices(md2, bases, 0, MdDirection::In, in) == NetworkStatus::BadLayout);
  r = sample_requests();
  r[1].dev = ~uint64_t{0} - 0x10;
  x = make_metadata(r);
  CHECK(parse_metadata(view(x), md2) == NetworkStatus::Ok && metadata_slices(md2, bases, 0, MdDirection::In, in) == NetworkStatus::BadLayout);
  {  // two doorbells: the record's count says 2 (the second one is in the bytes after the first)
    Bytes y = make_metadata(sample_requests());
    const uint64_t dma = le_read(y, 32, 8);
    y[dma + 41] = 2;
    // The second doorbell must lie inside the section: the first request's doorbell is followed by more records, so it does.
    CHECK(parse_metadata(view(y), md2) == NetworkStatus::Ok || parse_metadata(view(y), md2) == NetworkStatus::BadLayout);
    if (parse_metadata(view(y), md2) == NetworkStatus::Ok) CHECK(metadata_slices(md2, bases, 0, MdDirection::In, in) == NetworkStatus::Unsupported);
  }
  // Out of memory while building.
  for (uint32_t n = 0; n < 4; ++n) {
    DmaArena a;
    List<dbc::Slice> l(a);
    a.fail_after(n);
    const NetworkStatus s = metadata_slices(md, bases, 0, MdDirection::In, l);
    CHECK(s == NetworkStatus::NoMemory || s == NetworkStatus::Ok);
  }
}

// The slices of buffer 0 attached to a buffer object and run on the DMA Bridge model: the bytes land at the card addresses of 9.5.
void test_slices_on_the_dbc() {
  DmaArena arena;
  drivertest::FakeDriverTime time;
  drivertest::FakeQcomAicDbc dbcm(arena);
  QcomAicDataPath data(dbcm.regs, time, arena);
  data.set_online(true);
  // A card memory window small enough for the model: MCID base 0, DDR base 0x10000.
  std::vector<MdReq> r;
  r.push_back(MdReq{0x0, 0x4000, 0x1000, 0, 0, 0, 0, 100, {}, false});
  r.push_back(MdReq{0x1000, 0x100, 0x1000, 0, 0, 1, 0, 100, {{1, 1, 2, 0, 0, 0}}, false});
  const Bytes m = make_metadata(r);
  NetworkMetadata md(arena);
  CHECK(parse_metadata(view(m), md) == NetworkStatus::Ok);
  const NetworkBases bases{0, 0x10000};
  List<dbc::Slice> in(arena);
  CHECK(metadata_slices(md, bases, 0, MdDirection::In, in) == NetworkStatus::Ok && in.count() == 2);
  const uint32_t handle = 1, dbc_id = 0;
  hardware::driver::DmaBuffer queue;
  dbc::QueueLayout layout;
  CHECK(data.allocate_queue(16, &queue, &layout) == DataStatus::Ok);
  const uint64_t queue_bus = queue.bus();
  CHECK(data.install(dbc_id, handle, static_cast<hardware::driver::DmaBuffer&&>(queue), layout) == DataStatus::Ok);
  dbcm.configure(dbc_id, queue_bus, 16, layout.response_offset);   // what the QSM does on ACTIVATE
  QcomAicBufferObject* bo = nullptr;
  CHECK(data.create_bo(handle, 0x2000, &bo) == DataStatus::Ok);
  Bytes payload(0x2000);
  for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>(i * 7 + 1);
  CHECK(bo->write(0, view(payload)));
  CHECK(data.attach_slices(handle, bo, dbc_id, dbc::Direction::ToDevice, ArrayView<const dbc::Slice>(&in[0], in.count())) == DataStatus::Ok);
  const ExecuteEntry e{bo, 0};
  CHECK(data.execute(handle, dbc_id, ArrayView<const ExecuteEntry>(&e, 1)) == DataStatus::Ok);
  CHECK(data.wait(handle, bo, dbc_id, 0) == DataStatus::Ok);
  CHECK(memcmp(dbcm.card.data() + 0x4000, payload.data(), 0x1000) == 0 && memcmp(dbcm.card.data() + 0x10100, payload.data() + 0x1000, 0x1000) == 0);
  CHECK(dbcm.violations.empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_qpc();
  test_elf();
  test_metadata();
  test_metadata_fb();
  test_network_metadata();
  test_slices();
  test_slices_on_the_dbc();
  if (g_failed) {
    printf("QcomAicNetworkTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomAicNetworkTest: all passed\n");
  return 0;
}
