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

// Host test of the RLC backdoor autoload of Navi 1x (Navi1x.md 7.6 steps 1, 2 and 7). PSP secure-OS images are built in the test from the
// companion's tables of contents (tests/data/AmdNavi1x/AutoloadToc.inc, generated from Navi1x.RlcAutoload.md): the parser against every row,
// the 256-byte header skipped (it holds an entry-like word), the CP offset rewrite (CP_CE at byte 0xD0000), the buffer sizes of the three
// chips, the filled buffer byte by byte (truncation, zero fill, the MEC jump table left out, the rewritten TOC copy), every refusal leaving
// the buffer untouched, every truncated prefix and every single-bit flip of the header and the TOC region (ASan watches the fills), and the
// instruction-cache pointers of step 7 with their order and their time-out.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xAutoload.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;
namespace g = reg::gc;
namespace id = autoload_id;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TocChip {
  const char* name;
  uint32_t version, offset, size, entries;
};
#include "data/AmdNavi1x/AutoloadToc.inc"

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, uint64_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }

// A PSP secure-OS image with the header of Navi1x.RlcAutoload.md section 1 and the TOC region at array offset 256 + TOC offset: the
// 256-byte header (its first word looks like an entry for identifier 29), the entries, zeros to the end of the region.
template <size_t N>
Bytes make_sos(const TocChip& chip, const uint32_t (&entries)[N][4], uint32_t header_first_word = (29u << 25) | 0x123) {
  const uint64_t region = 256 + chip.offset;
  Bytes b(region + chip.size, 0);
  put32(b, 0, static_cast<uint32_t>(b.size()));
  put32(b, 4, 68);
  put32(b, 8, 1 | 1u << 16);   // header 1.1
  put32(b, 24, 256);           // ucode_array_offset_bytes
  put32(b, 44, chip.version);
  put32(b, 48, chip.offset);
  put32(b, 52, chip.size);
  for (uint32_t i = 0; i < 256; i += 4) put32(b, region + i, i == 0 ? header_first_word : 0x9E3779B9u * (i + 1));
  for (size_t e = 0; e < N; ++e) {
    for (int w = 0; w < 4; ++w) put32(b, region + 256 + 16 * e + 4 * w, entries[e][w]);
  }
  return b;
}

ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
ByteView view(Bytes& b) { return ByteView(b.data(), b.size()); }

template <size_t N>
void check_chip(const TocChip& chip, const uint32_t (&entries)[N][4], uint32_t want_bytes) {
  const Bytes sos = make_sos(chip, entries);
  RlcToc toc;
  CHECK(parse_rlc_toc(view(sos), &toc) == AutoloadStatus::kOk);
  CHECK(toc.entry_count == chip.entries && toc.version == chip.version && toc.region.size() == chip.size);
  for (size_t e = 0; e < N; ++e) {
    const uint32_t ident = entries[e][0] >> 25, field = entries[e][0] & 0x1FFFFFF;
    const TocEntry& t = toc.entry(static_cast<uint8_t>(ident));
    CHECK(t.present && t.position == 256 + 16 * e && t.offset_field == field && t.size_bytes == (entries[e][1] >> 14) * 4 &&
          t.flags == (entries[e][1] & 0x3FFF));
    const bool cp = ident >= 19 && ident <= 23;
    const uint32_t written = cp ? ((field * 4 + 4095) & ~4095u) : field;
    CHECK(t.written_field == written && t.offset_bytes == written * 4);
  }
  CHECK(toc.entry(id::kCpCe).written_field == 0x34000 && toc.entry(id::kCpCe).offset_bytes == 0xD0000);
  CHECK(toc.entry(id::kCpMec).offset_bytes == 0x400000 && toc.entry(id::kCpMes).offset_bytes == 0x800000);
  uint32_t bytes = 0;
  CHECK(autoload_buffer_bytes(toc, &bytes) == AutoloadStatus::kOk && bytes == want_bytes);
}

void test_parse_companion_tables() {
  check_chip(kNavi10Toc, kNavi10TocEntries, 0x54F000);   // the end of RLC_SPP_CAM_EXT (0x54E300), rounded
  check_chip(kNavi12Toc, kNavi12TocEntries, 0x54F000);
  check_chip(kNavi14Toc, kNavi14TocEntries, 0x442000);   // the rule gives 0x1A7000; CP_MEC ends at 0x400000 + 0x42000
  // The header word that looks like identifier 29 is not taken as an entry: identifier 29 (RLX6_DRAM_SR) is the table's row at position 256 + 16 * 28.
  const Bytes sos = make_sos(kNavi14Toc, kNavi14TocEntries);
  RlcToc toc;
  CHECK(parse_rlc_toc(view(sos), &toc) == AutoloadStatus::kOk && toc.entry(29).position == 256 + 16 * 28 && toc.entry(29).offset_field == 0x151100);
}

void test_refusals() {
  RlcToc toc;
  Bytes sos = make_sos(kNavi10Toc, kNavi10TocEntries);
  Bytes bad = sos;
  put32(bad, 0, static_cast<uint32_t>(bad.size()) + 1);
  CHECK(parse_rlc_toc(view(bad), &toc) == AutoloadStatus::kBadHeader);
  bad = sos;
  put32(bad, 8, 2 | 0u << 16);
  CHECK(parse_rlc_toc(view(bad), &toc) == AutoloadStatus::kBadHeader);
  bad = sos;
  put32(bad, 8, 1);   // 1.0 has no TOC descriptor
  CHECK(parse_rlc_toc(view(bad), &toc) == AutoloadStatus::kBadHeader);
  bad = sos;
  put32(bad, 52, kNavi10Toc.size + 1);   // the region leaves the file
  CHECK(parse_rlc_toc(view(bad), &toc) == AutoloadStatus::kBadToc);
  bad = sos;
  put32(bad, 24, 0xFFFFFFFFu);           // a wrap-around offset
  CHECK(parse_rlc_toc(view(bad), &toc) == AutoloadStatus::kBadToc);
  bad = sos;
  put32(bad, 52, 256);                   // the header alone
  CHECK(parse_rlc_toc(view(bad), &toc) == AutoloadStatus::kBadToc);
  CHECK(parse_rlc_toc(ConstByteView(sos.data(), 40), &toc) == AutoloadStatus::kTruncated);
  // A region ending inside an entry.
  CHECK(parse_rlc_toc_region(ConstByteView(sos.data() + 256 + kNavi10Toc.offset, 256 + 16 * 3 + 8), 4, &toc) == AutoloadStatus::kTruncated);
  // The same region cut at an entry boundary has three entries.
  CHECK(parse_rlc_toc_region(ConstByteView(sos.data() + 256 + kNavi10Toc.offset, 256 + 16 * 3), 4, &toc) == AutoloadStatus::kOk &&
        toc.entry_count == 3);
  // A duplicate identifier, and a CP offset whose rewrite does not fit the 25-bit field.
  uint32_t dup[2][4] = {{kNavi10TocEntries[0][0], kNavi10TocEntries[0][1], 0, 0}, {kNavi10TocEntries[0][0], kNavi10TocEntries[0][1], 0, 0}};
  CHECK(parse_rlc_toc(view(make_sos(kNavi10Toc, dup)), &toc) == AutoloadStatus::kDuplicate);
  uint32_t wide[1][4] = {{(19u << 25) | 0x800000u, 1u << 14, 0, 0}};
  CHECK(parse_rlc_toc(view(make_sos(kNavi10Toc, wide)), &toc) == AutoloadStatus::kBadOffset);
  uint32_t edge[1][4] = {{(19u << 25) | 0x7FF000u, 1u << 14, 0, 0}};   // rewritten to 0x1FFC000: still fits
  CHECK(parse_rlc_toc(view(make_sos(kNavi10Toc, edge)), &toc) == AutoloadStatus::kOk && toc.entry(19).written_field == 0x1FFC000);
  // Identifier 38 ends the list like 0 does.
  uint32_t ends[2][4] = {{38u << 25, 0, 0, 0}, {kNavi10TocEntries[0][0], kNavi10TocEntries[0][1], 0, 0}};
  CHECK(parse_rlc_toc(view(make_sos(kNavi10Toc, ends)), &toc) == AutoloadStatus::kOk && toc.entry_count == 0);
  uint32_t size = 0;
  CHECK(autoload_buffer_bytes(toc, &size) == AutoloadStatus::kOverflow);   // nothing to load
}

Bytes pattern(uint64_t bytes, uint8_t seed) {
  Bytes b(bytes);
  for (uint64_t i = 0; i < bytes; ++i) b[i] = static_cast<uint8_t>(seed + i * 7);
  return b;
}

void test_fill() {
  const Bytes sos = make_sos(kNavi10Toc, kNavi10TocEntries);
  RlcToc toc;
  CHECK(parse_rlc_toc(view(sos), &toc) == AutoloadStatus::kOk);
  uint32_t bytes = 0;
  CHECK(autoload_buffer_bytes(toc, &bytes) == AutoloadStatus::kOk);
  Bytes buffer(bytes, 0);
  const Bytes rlc = pattern(0x6000 + 64, 1);   // longer than its entry: truncated
  const Bytes pfp = pattern(0x1000, 2);        // shorter: zero-filled to 0x41000
  const Bytes ce = pattern(0x41000, 3), me = pattern(0x20, 4);
  const Bytes mec = pattern(0x2000 + 0x40, 5);   // 16 jump-table dwords at the end
  const Bytes sdma0 = pattern(0x8100, 6), sdma1 = pattern(0x100, 7);
  AutoloadImages images;
  images.rlc_g = view(rlc);
  images.pfp = view(pfp);
  images.ce = view(ce);
  images.me = view(me);
  images.mec = view(mec);
  images.mec_jt_dwords = 16;
  images.sdma0 = view(sdma0);
  images.sdma1 = view(sdma1);
  // Garbage in an entry that gets an image: the zero fill must clear it.
  buffer[toc.entry(id::kCpPfp).offset_bytes + 0x2000] = 0xEE;
  CHECK(fill_autoload_buffer(toc, images, view(buffer)) == AutoloadStatus::kOk);
  const auto at = [&](uint8_t ident) { return buffer.data() + toc.entry(ident).offset_bytes; };
  CHECK(memcmp(at(id::kRlcGUcode), rlc.data(), 0x6000) == 0 && at(id::kRlcGUcode)[0x6000] == 0x23);   // RLC_TOC follows: its header word 0x3A000123
  CHECK(memcmp(at(id::kCpPfp), pfp.data(), pfp.size()) == 0 && at(id::kCpPfp)[0x1000] == 0 && at(id::kCpPfp)[0x2000] == 0);
  CHECK(memcmp(at(id::kCpCe), ce.data(), ce.size()) == 0);
  CHECK(toc.entry(id::kCpCe).offset_bytes == 0xD0000 && memcmp(buffer.data() + 0xD0000, ce.data(), 16) == 0);
  CHECK(memcmp(at(id::kCpMe), me.data(), me.size()) == 0);
  CHECK(memcmp(at(id::kCpMec), mec.data(), 0x2000) == 0 && at(id::kCpMec)[0x2000] == 0);   // the jump table left out
  CHECK(memcmp(at(id::kSdma0Ucode), sdma0.data(), sdma0.size()) == 0 && memcmp(at(id::kSdma1Ucode), sdma1.data(), sdma1.size()) == 0);
  // The TOC copy: the region (header first) truncated to the 1 KiB entry, with the CP fields rewritten in place.
  const uint8_t* copy = at(id::kRlcToc);
  const uint8_t* region = sos.data() + 256 + kNavi10Toc.offset;
  CHECK(memcmp(copy, region, 256 + 16 * 18) == 0);   // header and entries 0-17 unchanged
  CHECK(get32(copy + 256 + 16 * 18) == ((19u << 25) | 0x34000u));          // CP_CE
  CHECK(get32(copy + 256 + 16 * 21) == ((22u << 25) | 0x100000u));         // CP_MEC
  CHECK(get32(copy + 256 + 16 * 22) == ((23u << 25) | 0x200000u));         // CP_MES
  CHECK(memcmp(copy + 256 + 16 * 18 + 4, region + 256 + 16 * 18 + 4, 12) == 0);
  CHECK(memcmp(copy + 256 + 16 * 23, region + 256 + 16 * 23, 1024 - 256 - 16 * 23) == 0);
  CHECK(toc.entry(id::kRlcToc).size_bytes == 1024 && toc.region.size() == 1536);
  // Refusals write nothing.
  const Bytes before = buffer;
  Bytes small(bytes, 0x5A);
  images.mec_jt_dwords = static_cast<uint32_t>(mec.size() / 4) + 1;
  CHECK(fill_autoload_buffer(toc, images, view(buffer)) == AutoloadStatus::kBadImage && buffer == before);
  images.mec_jt_dwords = 16;
  CHECK(fill_autoload_buffer(toc, images, ByteView(small.data(), 0x400000)) == AutoloadStatus::kBufferTooSmall);
  CHECK(std::vector<uint8_t>(small.begin(), small.begin() + 0x400000) == std::vector<uint8_t>(0x400000, 0x5A));
  // An image for an identifier the TOC lacks; no RLC_G entry.
  const uint32_t (&rows)[37][4] = kNavi10TocEntries;
  uint32_t no_sdma1[30][4];
  uint32_t n = 0;
  for (const auto& r : rows) {
    if ((r[0] >> 25) == id::kSdma1Ucode || n == 30) continue;
    for (int w = 0; w < 4; ++w) no_sdma1[n][w] = r[w];
    ++n;
  }
  RlcToc partial;   // borrows the image: keep it alive
  const Bytes sos_no_sdma1 = make_sos(kNavi10Toc, no_sdma1);
  CHECK(parse_rlc_toc(view(sos_no_sdma1), &partial) == AutoloadStatus::kOk && !partial.entry(id::kSdma1Ucode).present);
  CHECK(fill_autoload_buffer(partial, images, view(buffer)) == AutoloadStatus::kMissingEntry && buffer == before);
  images.sdma1 = ConstByteView();
  CHECK(fill_autoload_buffer(partial, images, view(buffer)) == AutoloadStatus::kOk);
  uint32_t no_rlc[1][4] = {{kNavi10TocEntries[1][0], kNavi10TocEntries[1][1], 0, 0}};
  const Bytes sos_no_rlc = make_sos(kNavi10Toc, no_rlc);
  CHECK(parse_rlc_toc(view(sos_no_rlc), &partial) == AutoloadStatus::kOk);
  CHECK(fill_autoload_buffer(partial, AutoloadImages{}, view(buffer)) == AutoloadStatus::kMissingEntry);
}

void test_untrusted_input() {
  const Bytes sos = make_sos(kNavi12Toc, kNavi12TocEntries);
  RlcToc toc;
  // Every truncated prefix: never ok (size_bytes no longer matches), never out of bounds.
  for (uint64_t n = 0; n < sos.size(); n += (n < 512 ? 1 : 997)) CHECK(parse_rlc_toc(ConstByteView(sos.data(), n), &toc) != AutoloadStatus::kOk);
  // Every truncated prefix of the region: either a shorter table or kTruncated/kBadToc.
  const ConstByteView region(sos.data() + 256 + kNavi12Toc.offset, kNavi12Toc.size);
  for (uint64_t n = 0; n <= region.size(); ++n) {
    const AutoloadStatus s = parse_rlc_toc_region(region.first(n), 4, &toc);
    if (n <= 256) CHECK(s == AutoloadStatus::kBadToc);
    else if ((n - 256) % 16 != 0 && (n - 256) < 16 * 37) CHECK(s == AutoloadStatus::kTruncated);
  }
  // Every single-bit flip of the header and of the TOC region: parse, size, fill into a buffer of that size; ASan checks the writes.
  const Bytes image = pattern(0x6000, 9);
  AutoloadImages images;
  images.rlc_g = view(image);
  images.ce = view(image);
  images.mec = view(image);
  images.mec_jt_dwords = 4;
  uint32_t accepted = 0;
  std::vector<uint64_t> positions;
  for (uint64_t i = 0; i < 64; ++i) positions.push_back(i);
  for (uint64_t i = 0; i < kNavi12Toc.size; ++i) positions.push_back(256 + kNavi12Toc.offset + i);
  for (const uint64_t p : positions) {
    for (int bit = 0; bit < 8; ++bit) {
      Bytes flipped = sos;
      flipped[p] ^= static_cast<uint8_t>(1u << bit);
      if (parse_rlc_toc(view(flipped), &toc) != AutoloadStatus::kOk) continue;
      ++accepted;
      for (const TocEntry& e : toc.entries) {
        if (e.present) CHECK(e.written_field <= 0x1FFFFFF && e.size_bytes <= 0xFFFFC);
      }
      uint32_t bytes = 0;
      if (autoload_buffer_bytes(toc, &bytes) != AutoloadStatus::kOk || bytes > (64u << 20)) continue;
      Bytes buffer(bytes, 0);
      const AutoloadStatus s = fill_autoload_buffer(toc, images, view(buffer));
      CHECK(s == AutoloadStatus::kOk || s == AutoloadStatus::kMissingEntry || s == AutoloadStatus::kBufferTooSmall);
    }
  }
  CHECK(accepted > 0);
}

void test_point_engines() {
  const Bytes sos = make_sos(kNavi10Toc, kNavi10TocEntries);
  RlcToc toc;
  CHECK(parse_rlc_toc(view(sos), &toc) == AutoloadStatus::kOk);
  const uint32_t ops[] = {g::kCpMeIcOpCntl, g::kCpCeIcOpCntl, g::kCpPfpIcOpCntl, g::kCpCpcIcOpCntl};
  {
    FakeAmdNavi1xDevice d;
    for (const uint32_t op : ops) {
      d.bar.define(op).on_write([&d, op](uint64_t v) {
        if (v & 1) d.bar.poke(op, (v & ~uint64_t{1}) | 2);   // INVALIDATE_CACHE done: COMPLETE set
      });
    }
    const uint64_t base = 0x0000008000400000ull;
    const uint64_t from = d.bar.writes().size();
    CHECK(autoload_point_engines(d.gc, toc, base) == AutoloadStatus::kOk);
    CHECK(d.bar.wrote_exactly({{g::kCpMeIcOpCntl, 1}, {g::kCpMeIcBaseLo, 0x006F0000u}, {g::kCpMeIcBaseHi, 0x80},
                               {g::kCpCeIcOpCntl, 1}, {g::kCpCeIcBaseLo, 0x004D0000u}, {g::kCpCeIcBaseHi, 0x80},
                               {g::kCpPfpIcOpCntl, 1}, {g::kCpPfpIcBaseLo, 0x005E0000u}, {g::kCpPfpIcBaseHi, 0x80},
                               {g::kCpCpcIcOpCntl, 1}, {g::kCpCpcIcBaseLo, 0x00800000u}, {g::kCpCpcIcBaseHi, 0x80}},
                              from));
    CHECK(autoload_point_engines(d.gc, toc, base + 0x800) == AutoloadStatus::kBadImage);
  }
  {
    FakeAmdNavi1xDevice d;   // the cache never reports completion
    CHECK(autoload_point_engines(d.gc, toc, 0x100000) == AutoloadStatus::kCacheTimeout);
    CHECK(d.bar.writes_to(g::kCpMeIcBaseLo).empty() && d.bar.writes_to(g::kCpCeIcOpCntl).empty());
    CHECK(d.time.total_delay_us() >= kCacheInvalidateTimeoutUs);
  }
  {
    FakeAmdNavi1xDevice d;
    uint32_t only[1][4] = {{kNavi10TocEntries[0][0], kNavi10TocEntries[0][1], 0, 0}};
    RlcToc partial;
    const Bytes sos_only = make_sos(kNavi10Toc, only);
    CHECK(parse_rlc_toc(view(sos_only), &partial) == AutoloadStatus::kOk);
    CHECK(autoload_point_engines(d.gc, partial, 0x100000) == AutoloadStatus::kMissingEntry && d.bar.writes().empty());
  }
}

}  // namespace

int main() {
  test_parse_companion_tables();
  test_refusals();
  test_fill();
  test_untrusted_input();
  test_point_engines();
  if (g_failed == 0) printf("AmdNavi1xAutoloadTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
