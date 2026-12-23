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

// The PowerVR Rogue kernel streams (PowerVrRogue/PvrRogueStream, tables generated into PvrRogueStreams.hpp): streams written here by hand from the
// tables of PowerVrRogue.KernelStreams.md (offsets and alignment worked out in the comments), entries present or absent per core feature, the
// extension headers with their valid masks, uAPI quirks and must-have bits (BRN49927, the BRN47217 case the document describes), the header word,
// truncation at every length, and every single-bit flip of valid streams (no crash; a refused stream leaves the destination zeroed).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStream.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using streams::StreamKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Writer {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(8, 0);
  void align(size_t a) { while (bytes.size() % a) bytes.push_back(0); }
  void u32(uint32_t v) {
    align(4);
    for (int i = 0; i < 4; ++i) bytes.push_back(uint8_t(v >> (8 * i)));
  }
  void u64(uint64_t v) {
    align(8);
    for (int i = 0; i < 8; ++i) bytes.push_back(uint8_t(v >> (8 * i)));
  }
  void raw(size_t n, uint8_t seed) {
    align(8);
    for (size_t i = 0; i < n; ++i) bytes.push_back(uint8_t(seed + i));
  }
  // Ends the main stream here (main_stream_len = bytes so far).
  void end_main() {
    const uint32_t n = uint32_t(bytes.size());
    memcpy(bytes.data(), &n, 4);
  }
};

uint32_t get32(const std::vector<uint8_t>& d, size_t at) {
  uint32_t v;
  memcpy(&v, d.data() + at, 4);
  return v;
}
uint64_t get64(const std::vector<uint8_t>& d, size_t at) {
  uint64_t v;
  memcpy(&v, d.data() + at, 8);
  return v;
}
bool all_zero(const std::vector<uint8_t>& d) {
  for (uint8_t b : d) if (b) return false;
  return true;
}

GpuStatus run(StreamKind kind, const PvrRogueDeviceInfo& info, const std::vector<uint8_t>& stream, std::vector<uint8_t>& dest) {
  dest.assign(stream_dest_bytes(kind), 0xCC);
  return process_stream(kind, info, ConstByteView(stream.data(), stream.size()), ByteView(dest.data(), dest.size()));
}

// GEOM main stream on a core with no optional feature: entries 0, 1, 4, 5, 6, 8.
Writer geom_plain() {
  Writer w;
  w.u64(0x1111'0000'0000'1000ull);   // vdm_ctrl_stream_base        -> 0x010
  w.u64(0x2222'0000'0000'2000ull);   // tpu_border_colour_table     -> 0x018
  w.u32(0x33);                        // ppp_ctrl                    -> 0x02C
  w.u32(0x44);                        // te_psg                      -> 0x030
  w.u32(0x55);                        // vdm_context_resume_task0    -> 0x038
  w.u32(0x66);                        // view_idx                    -> 0x044
  w.end_main();
  return w;
}

void test_tables() {
  CHECK(stream_dest_bytes(StreamKind::Geom) == 112 && stream_dest_bytes(StreamKind::Frag) == 480 && stream_dest_bytes(StreamKind::Compute) == 96);
  CHECK(stream_dest_bytes(StreamKind::Transfer) == 192 && stream_dest_bytes(StreamKind::StaticRenderContext) == 184 &&
        stream_dest_bytes(StreamKind::StaticComputeContext) == 56);
  // Main-stream entry counts of the document.
  CHECK(streams::kStreams[0].main_count == 10 && streams::kStreams[1].main_count == 28 && streams::kStreams[2].main_count == 12);
  CHECK(streams::kStreams[3].main_count == 22 && streams::kStreams[4].main_count == 23 && streams::kStreams[5].main_count == 7);
  // FRAG header 0: bits BRN47217 (0) and BRN49927 (1), valid mask only bit 1.
  CHECK(streams::kHeaders[1].valid_mask == 0x2 && streams::kBits[1].quirk == 47217 && streams::kBits[2].quirk == 49927);
}

void test_geom() {
  PvrRogueDeviceInfo plain;
  std::vector<uint8_t> dest;
  Writer w = geom_plain();
  CHECK(w.bytes.size() == 40);
  CHECK(run(StreamKind::Geom, plain, w.bytes, dest) == GpuStatus::Ok);
  CHECK(get64(dest, 0x10) == 0x1111'0000'0000'1000ull && get64(dest, 0x18) == 0x2222'0000'0000'2000ull);
  CHECK(get32(dest, 0x2C) == 0x33 && get32(dest, 0x30) == 0x44 && get32(dest, 0x38) == 0x55 && get32(dest, 0x44) == 0x66);
  CHECK(get64(dest, 0x20) == 0 && get32(dest, 0x28) == 0 && get32(dest, 0x34) == 0 && get32(dest, 0x3C) == 0 && get32(dest, 0x48) == 0);
  CHECK(get32(dest, 0) == 0 && get64(dest, 0x60) == 0);   // members the stream does not carry stay zero

  // VDM_DRAWINDIRECT, VDM_OBJECT_LEVEL_LLS and TESSELLATION add entries 2, 3, 7 and 9.
  PvrRogueDeviceInfo full;
  full.set(Feature::VdmDrawindirect);
  full.set(Feature::VdmObjectLevelLls);
  full.set(Feature::Tessellation);
  Writer f;
  f.u64(1);   // 0x010
  f.u64(2);   // 0x018
  f.u64(3);   // vdm_draw_indirect0 0x020
  f.u32(4);   // vdm_draw_indirect1 0x028
  f.u32(5);   // ppp_ctrl 0x02C
  f.u32(6);   // te_psg 0x030
  f.u32(7);   // resume_task0 0x038
  f.u32(8);   // resume_task3 0x03C
  f.u32(9);   // view_idx 0x044
  f.u32(10);  // pds_coeff_free_prog 0x048
  f.end_main();
  CHECK(f.bytes.size() == 8 + 24 + 28);
  CHECK(run(StreamKind::Geom, full, f.bytes, dest) == GpuStatus::Ok);
  CHECK(get64(dest, 0x20) == 3 && get32(dest, 0x28) == 4 && get32(dest, 0x2C) == 5 && get32(dest, 0x3C) == 8 && get32(dest, 0x44) == 9 &&
        get32(dest, 0x48) == 10);
  // The plain stream is too short for that core.
  CHECK(run(StreamKind::Geom, full, w.bytes, dest) == GpuStatus::Invalid && all_zero(dest));

  // Alignment: a u64 after a u32 skips 4 bytes of padding (VDM_DRAWINDIRECT alone: entry 2 follows entry 1 directly, aligned).
  // Header word rules.
  Writer bad = geom_plain();
  bad.bytes[4] = 1;   // padding
  CHECK(run(StreamKind::Geom, plain, bad.bytes, dest) == GpuStatus::Invalid && all_zero(dest));
  bad = geom_plain();
  const uint32_t seven = 7;
  memcpy(bad.bytes.data(), &seven, 4);   // main_stream_len below 8
  CHECK(run(StreamKind::Geom, plain, bad.bytes, dest) == GpuStatus::Invalid);
  const uint32_t too_long = 41;
  memcpy(bad.bytes.data(), &too_long, 4);   // beyond the stream
  CHECK(run(StreamKind::Geom, plain, bad.bytes, dest) == GpuStatus::Invalid);
  const uint32_t short_main = 36;
  memcpy(bad.bytes.data(), &short_main, 4);   // the last entry does not fit in the main stream
  CHECK(run(StreamKind::Geom, plain, bad.bytes, dest) == GpuStatus::Invalid);
  // A stream shorter than its header, an empty one, a destination of the wrong size.
  CHECK(run(StreamKind::Geom, plain, std::vector<uint8_t>(4, 0), dest) == GpuStatus::Invalid);
  CHECK(run(StreamKind::Geom, plain, std::vector<uint8_t>(), dest) == GpuStatus::Invalid);
  std::vector<uint8_t> small(100);
  CHECK(process_stream(StreamKind::Geom, plain, ConstByteView(w.bytes.data(), w.bytes.size()), ByteView(small.data(), small.size())) ==
        GpuStatus::Invalid);
  CHECK(process_stream(StreamKind::Count, plain, ConstByteView(w.bytes.data(), w.bytes.size()), ByteView(small.data(), small.size())) ==
        GpuStatus::Invalid);
  // Bytes after the main stream with no must-have bit: they are an extension part and must hold a valid header.
  Writer extra = geom_plain();
  extra.u32(0);   // type 0, no bits: valid
  CHECK(run(StreamKind::Geom, plain, extra.bytes, dest) == GpuStatus::Ok && get32(dest, 0x34) == 0);
  Writer type1 = geom_plain();
  type1.u32(1u << 29);   // GEOM has one header type
  CHECK(run(StreamKind::Geom, plain, type1.bytes, dest) == GpuStatus::Invalid);
  Writer unknown_bit = geom_plain();
  unknown_bit.u32(0x2);   // not in the valid mask
  CHECK(run(StreamKind::Geom, plain, unknown_bit.bytes, dest) == GpuStatus::Invalid);
  Writer no_quirk = geom_plain();
  no_quirk.u32(0x1);   // BRN49927's bit on a core without it
  no_quirk.u32(0x77);
  CHECK(run(StreamKind::Geom, plain, no_quirk.bytes, dest) == GpuStatus::Invalid);
  Writer partial = geom_plain();
  partial.bytes.push_back(0);   // two bytes: no whole header
  partial.bytes.push_back(0);
  CHECK(run(StreamKind::Geom, plain, partial.bytes, dest) == GpuStatus::Invalid);
}

void test_must_have() {
  PvrRogueDeviceInfo brn49927;
  brn49927.set(Quirk::Brn49927);
  CHECK(stream_musthave_mask(StreamKind::Geom, 0, brn49927) == 0x1 && stream_musthave_mask(StreamKind::Frag, 0, brn49927) == 0x2 &&
        stream_musthave_mask(StreamKind::Compute, 0, brn49927) == 0x1 && stream_musthave_mask(StreamKind::Transfer, 0, brn49927) == 0);
  CHECK(stream_musthave_mask(StreamKind::Geom, 1, brn49927) == 0);
  CHECK(has_uapi_quirk(brn49927, 49927) && !has_uapi_quirk(brn49927, 47217) && !has_uapi_quirk(brn49927, 63142));
  std::vector<uint8_t> dest;
  // No extension part on a must-have core.
  Writer w = geom_plain();
  CHECK(run(StreamKind::Geom, brn49927, w.bytes, dest) == GpuStatus::Invalid);
  // The header without the bit.
  w.u32(0);
  CHECK(run(StreamKind::Geom, brn49927, w.bytes, dest) == GpuStatus::Invalid);
  // With it: regs.tpu at 0x034.
  Writer ok = geom_plain();
  ok.u32(0x1);
  ok.u32(0xABCD);
  CHECK(run(StreamKind::Geom, brn49927, ok.bytes, dest) == GpuStatus::Ok && get32(dest, 0x34) == 0xABCD && get32(dest, 0x44) == 0x66);
  // The entry of a set bit missing.
  Writer missing = geom_plain();
  missing.u32(0x1);
  CHECK(run(StreamKind::Geom, brn49927, missing.bytes, dest) == GpuStatus::Invalid);
  // A continuation with nothing after it; then a second (empty) header; trailing bytes after the last header are ignored.
  Writer cont = geom_plain();
  cont.u32(kStreamHeaderContinuation | 0x1);
  cont.u32(0x1234);
  CHECK(run(StreamKind::Geom, brn49927, cont.bytes, dest) == GpuStatus::Invalid);
  cont.u32(0);
  cont.u32(0xFFFFFFFFu);
  CHECK(run(StreamKind::Geom, brn49927, cont.bytes, dest) == GpuStatus::Ok && get32(dest, 0x34) == 0x1234);
  // The bit sent in a second header satisfies the must-have too.
  Writer later = geom_plain();
  later.u32(kStreamHeaderContinuation);
  later.u32(0x1);
  later.u32(0x99);
  CHECK(run(StreamKind::Geom, brn49927, later.bytes, dest) == GpuStatus::Ok && get32(dest, 0x34) == 0x99);

  // FRAG on a BRN47217 core: the must-have bit 0 is outside the valid mask, so no stream is accepted (the document's observation).
  PvrRogueDeviceInfo brn47217;
  brn47217.set(Quirk::Brn47217);
  CHECK(stream_musthave_mask(StreamKind::Frag, 0, brn47217) == 0x1);
  Writer frag;
  frag.u64(1); frag.u64(2); frag.u64(3); frag.u64(4); frag.u64(5); frag.u64(6);   // 0x070 .. 0x098
  frag.raw(192, 1);   // pbe_word
  frag.u64(7);        // tpu_border_colour_table
  frag.raw(24, 2);    // pds_bgnd
  frag.raw(24, 3);    // pds_pr_bgnd
  frag.raw(32, 4);    // usc_clear_register
  for (uint32_t i = 0; i < 9; ++i) frag.u32(100 + i);   // entries 12..15, 17, 18, 20, 21 and zls_stride (16, 19, 22..24, 27 absent)
  frag.u32(200);      // sls_stride
  frag.end_main();
  CHECK(run(StreamKind::Frag, PvrRogueDeviceInfo(), frag.bytes, dest) == GpuStatus::Ok);
  CHECK(get64(dest, 0x070) == 1 && get64(dest, 0x098) == 6 && dest[0x0A8] == 1 && dest[0x0A8 + 191] == uint8_t(1 + 191) && get64(dest, 0x168) == 7);
  CHECK(dest[0x170] == 2 && dest[0x1A0] == 3 && dest[0x014] == 4 && dest[0x014 + 31] == 4 + 31);
  CHECK(get32(dest, 0x010) == 100 && get32(dest, 0x034) == 101 && get32(dest, 0x03C) == 103 && get32(dest, 0x044) == 104 &&
        get32(dest, 0x04C) == 105 && get32(dest, 0x054) == 106 && get32(dest, 0x058) == 107 && get32(dest, 0x1D4) == 108 && get32(dest, 0x1D8) == 200);
  CHECK(get64(dest, 0x0A0) == 0 && get32(dest, 0x040) == 0);   // fb_cdc_zls, isp_xtp_pipe_enable absent
  CHECK(run(StreamKind::Frag, brn47217, frag.bytes, dest) == GpuStatus::Invalid);
  Writer frag0 = frag;
  frag0.u32(0x1);
  frag0.u32(5);
  CHECK(run(StreamKind::Frag, brn47217, frag0.bytes, dest) == GpuStatus::Invalid);
  // FRAG on a BRN49927 core: bit 1, regs.tpu at 0x048.
  Writer frag1 = frag;
  frag1.u32(0x2);
  frag1.u32(0x4848);
  CHECK(run(StreamKind::Frag, brn49927, frag1.bytes, dest) == GpuStatus::Ok && get32(dest, 0x048) == 0x4848);
}

void test_compute_and_context_state() {
  std::vector<uint8_t> dest;
  // COMPUTE with a CDM user-mode queue (CDM_CONTROL_STREAM_FORMAT 2): entries 1..3 and 10 instead of 4.
  PvrRogueDeviceInfo queue;
  queue.set(Feature::CdmControlStreamFormat, 2);
  Writer c;
  c.u64(1);   // tpu_border_colour_table 0x008
  c.u64(2);   // cdm_cb_queue 0x010
  c.u64(3);   // cdm_cb_base 0x018
  c.u64(4);   // cdm_cb 0x020
  c.u64(5);   // cdm_context_state_base_addr 0x030
  c.u32(6);   // cdm_resume_pds1 0x03C
  c.u32(7);   // stream_start_offset 0x058
  c.end_main();
  CHECK(run(StreamKind::Compute, queue, c.bytes, dest) == GpuStatus::Ok);
  CHECK(get64(dest, 0x10) == 2 && get64(dest, 0x20) == 4 && get64(dest, 0x28) == 0 && get64(dest, 0x30) == 5 && get32(dest, 0x58) == 7);
  Writer c2;
  c2.u64(1); c2.u64(9); c2.u64(5); c2.u32(6);   // ctrl_stream_base without the queue
  c2.end_main();
  CHECK(run(StreamKind::Compute, PvrRogueDeviceInfo(), c2.bytes, dest) == GpuStatus::Ok && get64(dest, 0x28) == 9 && get64(dest, 0x10) == 0);
  // STATIC_COMPUTE_CONTEXT: seven u64 in order; STATIC_RENDER_CONTEXT: the task registers in the listed order (store 0..2, then 3, 4, resume 0..2).
  Writer s;
  for (uint64_t i = 0; i < 7; ++i) s.u64(0x100 + i);
  s.end_main();
  CHECK(run(StreamKind::StaticComputeContext, PvrRogueDeviceInfo(), s.bytes, dest) == GpuStatus::Ok);
  bool in_order = true;
  for (uint64_t i = 0; i < 7; ++i) in_order &= get64(dest, i * 8) == 0x100 + i;
  CHECK(in_order);
  Writer r;
  for (uint64_t i = 0; i < 23; ++i) r.u64(0x200 + i);
  r.end_main();
  CHECK(run(StreamKind::StaticRenderContext, PvrRogueDeviceInfo(), r.bytes, dest) == GpuStatus::Ok);
  CHECK(get64(dest, 0x018) == 0x203 && get64(dest, 0x048) == 0x206 && get64(dest, 0x030) == 0x208 && get64(dest, 0x058) == 0x20B &&
        get64(dest, 0x0B0) == 0x216);
}

void test_truncation_and_flips() {
  PvrRogueDeviceInfo brn49927;
  brn49927.set(Quirk::Brn49927);
  Writer ok = geom_plain();
  ok.u32(0x1);
  ok.u32(0xABCD);
  std::vector<uint8_t> dest;
  // Every truncation: main_stream_len beyond the stream, or the extension cut.
  bool truncations = true;
  for (size_t n = 0; n < ok.bytes.size(); ++n) {
    std::vector<uint8_t> cut(ok.bytes.begin(), ok.bytes.begin() + n);
    if (run(StreamKind::Geom, brn49927, cut, dest) != GpuStatus::Invalid || !all_zero(dest)) truncations = false;
  }
  CHECK(truncations);
  // Every single-bit flip: Ok or Invalid, and Invalid leaves the destination zeroed.
  uint32_t refused = 0;
  bool flips = true;
  for (size_t bit = 0; bit < ok.bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = ok.bytes;
    flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
    const GpuStatus status = run(StreamKind::Geom, brn49927, flipped, dest);
    if (status == GpuStatus::Invalid) {
      ++refused;
      if (!all_zero(dest)) flips = false;
    } else if (status != GpuStatus::Ok) {
      flips = false;
    }
  }
  CHECK(flips && refused > 0);
}

}  // namespace

int main() {
  test_tables();
  test_geom();
  test_must_have();
  test_compute_and_context_state();
  test_truncation_and_flips();
  if (g_failed) {
    printf("PvrRogueStreamTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueStreamTest: all passed\n");
  return 0;
}
