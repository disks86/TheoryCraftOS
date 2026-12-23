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

// Host test of the firmware file parsers (AmdFwHeader) against docs/Hardware/AMD/FirmwarePspSmu.md sections 8.2 to 8.5 and 8.8. Files are
// built here byte by byte from the layouts of the document; every parser is also run on every truncated prefix and every single-bit flip of
// its valid file (the views it hands out must lie inside the file, and a flip of a checked field must be rejected).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"

using namespace hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, uint64_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(Bytes& b, uint64_t at, uint16_t v) {
  if (b.size() < at + 2) b.resize(at + 2);
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void fill(Bytes& b, uint64_t at, uint64_t n, uint8_t value) {
  if (b.size() < at + n) b.resize(at + n);
  memset(b.data() + at, value, n);
}

// The common header; size_bytes is set by finish().
void common(Bytes& b, uint16_t major, uint16_t minor, uint32_t ucode_version, uint32_t ucode_size, uint32_t ucode_offset) {
  put32(b, 4, 0x100);
  put16(b, 8, major);
  put16(b, 10, minor);
  put16(b, 12, 11);
  put16(b, 14, 0);
  put32(b, 16, ucode_version);
  put32(b, 20, ucode_size);
  put32(b, 24, ucode_offset);
  put32(b, 28, 0xDEADBEEF);
}
void finish(Bytes& b) { put32(b, 0, static_cast<uint32_t>(b.size())); }

ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

bool inside(const Bytes& file, ConstByteView v) {
  if (v.empty()) return true;
  return v.data() >= file.data() && v.data() + v.size() <= file.data() + file.size();
}
uint8_t first_byte(ConstByteView v) { return v.empty() ? 0 : v[0]; }

// --- the files

// PSP v1.3: payload at 0x100: sys driver 0x40 bytes of 0x11, sOS 0x20 of 0x22, TOC, KDB, SPL, RL, aux sys, aux sOS.
Bytes psp_v1_3() {
  Bytes b;
  const uint32_t payload = 0x100;
  common(b, 1, 3, 0x00AB0001, 0x200, payload);
  put32(b, 32, 7);                                                  // feature version
  put32(b, 36, 0x5050); put32(b, 40, 0x40); put32(b, 44, 0x20);     // sOS
  put32(b, 48, 0x7070); put32(b, 52, 0x60); put32(b, 56, 0x10);     // TOC
  put32(b, 60, 0x3030); put32(b, 64, 0x70); put32(b, 68, 0x10);     // KDB
  put32(b, 72, 0x5555); put32(b, 76, 0x80); put32(b, 80, 0x08);     // SPL
  put32(b, 84, 0x6666); put32(b, 88, 0x90); put32(b, 92, 0x08);     // RL
  put32(b, 96, 0x2222); put32(b, 100, 0xA0); put32(b, 104, 0x10);   // sys aux
  put32(b, 108, 0x1111); put32(b, 112, 0xB0); put32(b, 116, 0x10);  // sOS aux
  fill(b, payload, 0x40, 0x11);
  fill(b, payload + 0x40, 0x20, 0x22);
  fill(b, payload + 0x60, 0x10, 0x44);
  fill(b, payload + 0x70, 0x10, 0x33);
  fill(b, payload + 0x80, 0x08, 0x55);
  fill(b, payload + 0x90, 0x08, 0x66);
  fill(b, payload + 0xA0, 0x10, 0xA2);
  fill(b, payload + 0xB0, 0x10, 0xA1);
  fill(b, payload + 0xC0, 0x140, 0);
  finish(b);
  return b;
}

// PSP v2.0 / v2.1 with `n` descriptors of types 1 .. n, image i at offset 0x10 * i, 0x10 bytes of value i.
Bytes psp_v2(uint16_t minor, uint32_t n, uint32_t aux_index) {
  Bytes b;
  const uint32_t payload = 0x200;
  common(b, 2, minor, 0x00CD0002, 0x10 * n, payload);
  uint64_t at = 32;
  put32(b, at, n);
  at += 4;
  if (minor == 1) {
    put32(b, at, aux_index);
    at += 4;
  }
  for (uint32_t i = 0; i < n; ++i) {
    put32(b, at, i + 1);
    put32(b, at + 4, 0x100 + i);
    put32(b, at + 8, 0x10 * i);
    put32(b, at + 12, 0x10);
    at += 16;
    fill(b, payload + 0x10 * i, 0x10, static_cast<uint8_t>(i + 1));
  }
  finish(b);
  return b;
}

// TA v1.0: payload at 0x80; XGMI 0x20 bytes, RAS at XGMI + 0x20, HDCP at the payload start, DTM at HDCP + 0x40, secure display at HDCP + 0x50.
Bytes ta_v1() {
  Bytes b;
  const uint32_t payload = 0x80;
  common(b, 1, 0, 0x99, 0x60, payload);
  put32(b, 32, 0x1); put32(b, 36, 0x1234); put32(b, 40, 0x20);    // XGMI (its offset is not used)
  put32(b, 44, 0x2); put32(b, 48, 0x20); put32(b, 52, 0x10);      // RAS
  put32(b, 56, 0x3); put32(b, 60, 0x5678); put32(b, 64, 0x10);    // HDCP
  put32(b, 68, 0x4); put32(b, 72, 0x40); put32(b, 76, 0x08);      // DTM
  put32(b, 80, 0x5); put32(b, 84, 0x50); put32(b, 88, 0x08);      // secure display
  fill(b, payload, 0x20, 0xA0);
  fill(b, payload + 0x20, 0x10, 0xB0);
  fill(b, payload + 0x30, 0x10, 0xC0);
  fill(b, payload + 0x40, 0x08, 0xD0);
  fill(b, payload + 0x50, 0x10, 0xE0);
  finish(b);
  return b;
}

Bytes ta_v2() {
  Bytes b;
  const uint32_t payload = 0x100;
  common(b, 2, 0, 0x77, 0x30, payload);
  put32(b, 32, 3);
  const uint32_t types[3] = {1, 3, 8};   // ASD, RAS, XGMI_AUX
  for (uint32_t i = 0; i < 3; ++i) {
    put32(b, 36 + 16 * i, types[i]);
    put32(b, 40 + 16 * i, 0x200 + i);
    put32(b, 44 + 16 * i, 0x10 * i);
    put32(b, 48 + 16 * i, 0x10);
    fill(b, payload + 0x10 * i, 0x10, static_cast<uint8_t>(0x40 + i));
  }
  finish(b);
  return b;
}

Bytes smc_v2_0() {
  Bytes b;
  common(b, 2, 0, 0x00280000, 0x40, 0x40);
  put32(b, 32, 0x20000);
  put32(b, 36, 0x80);   // ppt offset (from the file start)
  put32(b, 40, 0x20);   // ppt size
  fill(b, 0x40, 0x40, 0x5A);
  fill(b, 0x80, 0x20, 0x7E);
  finish(b);
  return b;
}

Bytes smc_v2_1() {
  Bytes b;
  common(b, 2, 1, 0x00280000, 0x40, 0x40);
  put32(b, 32, 0x20000);
  put32(b, 36, 3);      // pptable_count
  put32(b, 40, 0x90);   // entry offset
  fill(b, 0x40, 0x40, 0x5A);
  const uint32_t ids[3] = {4, 7, 9};
  for (uint32_t i = 0; i < 3; ++i) {
    put32(b, 0x90 + 12 * i, ids[i]);
    put32(b, 0x94 + 12 * i, 0xC0 + 0x10 * i);
    put32(b, 0x98 + 12 * i, 0x10);
    fill(b, 0xC0 + 0x10 * i, 0x10, static_cast<uint8_t>(ids[i]));
  }
  finish(b);
  return b;
}

Bytes gfx_v1() {
  Bytes b;
  common(b, 1, 0, 0x1A0, 0x100, 0x40);
  put32(b, 32, 0x32);
  put32(b, 36, 0x30);   // jt offset, dwords
  put32(b, 40, 0x10);   // jt size, dwords
  fill(b, 0x40, 0xC0, 0x01);
  fill(b, 0x40 + 0xC0, 0x40, 0x7A);
  finish(b);
  return b;
}

Bytes gfx_v2() {
  Bytes b;
  common(b, 2, 0, 0x1B0, 0x80, 0x60);
  put32(b, 32, 0x29);
  put32(b, 36, 0x40); put32(b, 40, 0x60);   // ucode size, offset
  put32(b, 44, 0x40); put32(b, 48, 0xA0);   // data size, offset
  put32(b, 52, 0x3000); put32(b, 56, 0x1);  // start lo, hi
  fill(b, 0x60, 0x40, 0xC0);
  fill(b, 0xA0, 0x40, 0xDA);
  finish(b);
  return b;
}

Bytes mes_v1() {
  Bytes b;
  common(b, 1, 0, 0x1C0, 0x80, 0x60);
  put32(b, 32, 0x77);
  put32(b, 36, 0x40); put32(b, 40, 0x60);
  put32(b, 44, 0x88);
  put32(b, 48, 0x40); put32(b, 52, 0xA0);
  put32(b, 56, 0x4000); put32(b, 60, 0);
  fill(b, 0x60, 0x40, 0x3C);
  fill(b, 0xA0, 0x40, 0x3D);
  finish(b);
  return b;
}

Bytes rlc_v1() {
  Bytes b;
  common(b, 1, 0, 0x1D0, 0x20, 0x40);
  put32(b, 32, 1); put32(b, 36, 2); put32(b, 40, 3); put32(b, 44, 4); put32(b, 48, 5);
  fill(b, 0x40, 0x20, 0x99);
  finish(b);
  return b;
}

// --- the tests

void test_common() {
  Bytes f = rlc_v1();
  CommonHeader h;
  ConstByteView payload;
  CHECK(parse_common(view(f), &h, &payload) == HeaderError::None);
  CHECK_EQ(h.size_bytes, f.size());
  CHECK_EQ(h.header_size_bytes, 0x100);
  CHECK(h.header_major == 1 && h.header_minor == 0 && h.ip_major == 11 && h.ucode_version == 0x1D0 && h.crc32 == 0xDEADBEEF);
  CHECK(payload.size() == 0x20 && payload.data() == f.data() + 0x40);
  // The file size must equal size_bytes.
  Bytes longer = f;
  longer.push_back(0);
  CHECK(parse_common(view(longer), &h, &payload) == HeaderError::SizeMismatch);
  // The payload must lie inside the file.
  Bytes bad = f;
  put32(bad, 20, 0x1000);
  CHECK(parse_common(view(bad), &h, &payload) == HeaderError::BadOffset);
  bad = f;
  put32(bad, 24, 0xFFFFFFF0);
  CHECK(parse_common(view(bad), &h, &payload) == HeaderError::BadOffset);
  CHECK(parse_common(ConstByteView(), &h, &payload) == HeaderError::Truncated);
}

void test_psp_v1() {
  Bytes f = psp_v1_3();
  PspContainer c;
  CHECK(parse_psp_container(view(f), {}, &c) == HeaderError::None);
  CHECK_EQ(c.feature_version, 7);
  CHECK(c.image(PspImage::SysDrv).bytes.size() == 0x40 && first_byte(c.image(PspImage::SysDrv).bytes) == 0x11);
  CHECK_EQ(c.image(PspImage::SysDrv).version, 0x00AB0001);
  CHECK(c.image(PspImage::Sos).bytes.size() == 0x20 && first_byte(c.image(PspImage::Sos).bytes) == 0x22 && c.image(PspImage::Sos).version == 0x5050);
  CHECK(first_byte(c.image(PspImage::Toc).bytes) == 0x44 && c.image(PspImage::Toc).version == 0x7070);
  CHECK(first_byte(c.image(PspImage::Kdb).bytes) == 0x33 && c.image(PspImage::Kdb).bytes.size() == 0x10);
  CHECK(first_byte(c.image(PspImage::Spl).bytes) == 0x55 && first_byte(c.image(PspImage::Rl).bytes) == 0x66);
  CHECK(!c.image(PspImage::SocDrv).present());
  PspContainerOptions aux;
  aux.use_aux_v1 = true;
  CHECK(parse_psp_container(view(f), aux, &c) == HeaderError::None);
  CHECK(first_byte(c.image(PspImage::SysDrv).bytes) == 0xA2 && first_byte(c.image(PspImage::Sos).bytes) == 0xA1 && c.image(PspImage::Sos).version == 0x1111);
  // v1.2: reserved descriptor then KDB; v1.0: sOS only.
  Bytes v12 = f;
  put16(v12, 10, 2);
  CHECK(parse_psp_container(view(v12), {}, &c) == HeaderError::None);
  CHECK(!c.image(PspImage::Toc).present() && first_byte(c.image(PspImage::Kdb).bytes) == 0x33 && !c.image(PspImage::Spl).present());
  Bytes v10 = f;
  put16(v10, 10, 0);
  CHECK(parse_psp_container(view(v10), {}, &c) == HeaderError::None);
  CHECK(!c.image(PspImage::Kdb).present() && c.image(PspImage::Sos).present());
  Bytes v14 = f;
  put16(v14, 10, 4);
  CHECK(parse_psp_container(view(v14), {}, &c) == HeaderError::BadVersion);
  Bytes v3 = f;
  put16(v3, 8, 3);
  CHECK(parse_psp_container(view(v3), {}, &c) == HeaderError::BadVersion);
  // An image past the payload.
  Bytes bad = f;
  put32(bad, 64, 0x1F8);
  CHECK(parse_psp_container(view(bad), {}, &c) == HeaderError::BadOffset);
}

void test_psp_v2() {
  Bytes f = psp_v2(0, 12, 0);
  PspContainer c;
  CHECK(parse_psp_container(view(f), {}, &c) == HeaderError::None);
  for (uint32_t i = 0; i < 12; ++i) {
    CHECK(c.images[i].bytes.size() == 0x10 && first_byte(c.images[i].bytes) == i + 1 && c.images[i].version == 0x100 + i);
  }
  CHECK(!c.image(PspImage::SosAux).present());
  CHECK(parse_psp_container(view(psp_v2(0, 25, 0)), {}, &c) == HeaderError::None);
  CHECK(parse_psp_container(view(psp_v2(0, 26, 0)), {}, &c) == HeaderError::TooManyDescriptors);
  // v2.1 with 8 descriptors, auxiliary index 4: normal walk takes 0..3, auxiliary walk 4..7.
  Bytes v21 = psp_v2(1, 8, 4);
  CHECK(parse_psp_container(view(v21), {}, &c) == HeaderError::None);
  CHECK(c.image(PspImage::Sos).present() && c.image(PspImage::Toc).present() && !c.image(PspImage::Spl).present());
  PspContainerOptions aux;
  aux.aux_required_v2 = true;
  CHECK(parse_psp_container(view(v21), aux, &c) == HeaderError::None);
  CHECK(!c.image(PspImage::Sos).present() && c.image(PspImage::Spl).present() && c.image(PspImage::Rl).present());
  CHECK(first_byte(c.image(PspImage::IntfDrv).bytes) == 8 && !c.image(PspImage::DbgDrv).present());
  CHECK(parse_psp_container(view(psp_v2(1, 4, 5)), {}, &c) == HeaderError::TooManyDescriptors);
  Bytes v22 = f;
  put16(v22, 10, 2);
  CHECK(parse_psp_container(view(v22), {}, &c) == HeaderError::BadVersion);
  // Unknown descriptor types are skipped.
  Bytes odd = f;
  put32(odd, 36, 99);
  CHECK(parse_psp_container(view(odd), {}, &c) == HeaderError::None && !c.image(PspImage::Sos).present());
  CHECK(bootloader_image_fits(c.image(PspImage::Kdb).bytes) && !bootloader_image_fits(ConstByteView()));
  static uint8_t big[(1u << 20) + 1];
  CHECK(bootloader_image_fits(ConstByteView(big, 1u << 20)) && !bootloader_image_fits(ConstByteView(big, sizeof(big))));
}

void test_ta() {
  Bytes f = ta_v1();
  TaContainer c;
  CHECK(parse_ta_container(view(f), &c) == HeaderError::None);
  CHECK(first_byte(c.image(TaImage::Xgmi).bytes) == 0xA0 && c.image(TaImage::Xgmi).bytes.size() == 0x20 && c.image(TaImage::Xgmi).version == 1);
  CHECK(first_byte(c.image(TaImage::Ras).bytes) == 0xB0 && c.image(TaImage::Ras).bytes.size() == 0x10);
  CHECK(first_byte(c.image(TaImage::Hdcp).bytes) == 0xA0 && c.image(TaImage::Hdcp).bytes.size() == 0x10);   // HDCP starts at the payload
  CHECK(first_byte(c.image(TaImage::Dtm).bytes) == 0xD0 && first_byte(c.image(TaImage::SecureDisplay).bytes) == 0xE0);
  CHECK(!c.image(TaImage::Asd).present() && !c.image(TaImage::Rap).present());
  Bytes v2 = ta_v2();
  CHECK(parse_ta_container(view(v2), &c) == HeaderError::None);
  CHECK(first_byte(c.image(TaImage::Asd).bytes) == 0x40 && c.image(TaImage::Asd).version == 0x200);
  CHECK(first_byte(c.image(TaImage::Ras).bytes) == 0x41 && first_byte(c.image(TaImage::XgmiAux).bytes) == 0x42);
  CHECK(!c.image(TaImage::Xgmi).present());
  Bytes v3 = v2;
  put16(v3, 8, 3);
  CHECK(parse_ta_container(view(v3), &c) == HeaderError::BadVersion);
  Bytes many = v2;
  put32(many, 32, 0x10000000);
  CHECK(parse_ta_container(view(many), &c) == HeaderError::Truncated);
}

void test_smc() {
  Bytes f = smc_v2_0();
  SmcHeader s;
  CHECK(parse_smc(view(f), &s) == HeaderError::None && s.ucode_start_addr == 0x20000 && s.payload.size() == 0x40);
  ConstByteView table;
  CHECK(smc_pptable(view(f), 123, &table) == HeaderError::None && table.size() == 0x20 && first_byte(table) == 0x7E);
  Bytes f21 = smc_v2_1();
  CHECK(smc_pptable(view(f21), 7, &table) == HeaderError::None && table.size() == 0x10 && first_byte(table) == 7);
  CHECK(smc_pptable(view(f21), 9, &table) == HeaderError::None && first_byte(table) == 9);
  CHECK(smc_pptable(view(f21), 5, &table) == HeaderError::NotFound);
  Bytes v1 = f;
  put16(v1, 8, 1);
  CHECK(parse_smc(view(v1), &s) == HeaderError::None);
  CHECK(smc_pptable(view(v1), 0, &table) == HeaderError::BadVersion);   // only header major 2 carries tables
  Bytes bad = f21;
  put32(bad, 0x94 + 12, 0xFFFFFFF8);
  CHECK(smc_pptable(view(bad), 7, &table) == HeaderError::BadOffset);
  bad = f21;
  put32(bad, 40, 0x10000);
  CHECK(smc_pptable(view(bad), 7, &table) == HeaderError::BadOffset);
  bad = f21;
  put32(bad, 36, 0x7FFFFFFF);
  CHECK(smc_pptable(view(bad), 7, &table) == HeaderError::BadOffset);
}

void test_gfx() {
  Bytes f = gfx_v1();
  GfxV1 g;
  CHECK(parse_gfx_v1(view(f), &g) == HeaderError::None && g.feature_version == 0x32 && g.jt_offset == 0x30 && g.jt_size == 0x10);
  CHECK(g.jump_table.size() == 0x40 && first_byte(g.jump_table) == 0x7A && g.jump_table.data() == f.data() + 0x40 + 0xC0);
  Bytes bad = f;
  put32(bad, 40, 0x11);   // the table would run past the payload
  CHECK(parse_gfx_v1(view(bad), &g) == HeaderError::BadOffset);
  Bytes f2 = gfx_v2();
  GfxV2 g2;
  CHECK(parse_gfx_v2(view(f2), &g2) == HeaderError::None && g2.feature_version == 0x29 && g2.start_address == 0x100003000ull);
  CHECK(first_byte(g2.ucode) == 0xC0 && first_byte(g2.data) == 0xDA && g2.ucode.size() == 0x40);
  CHECK(parse_gfx_v2(view(f), &g2) == HeaderError::BadVersion && parse_gfx_v1(view(f2), &g) == HeaderError::BadVersion);
  Bytes m = mes_v1();
  MesV1 mes;
  CHECK(parse_mes_v1(view(m), &mes) == HeaderError::None && mes.ucode_version == 0x77 && mes.data_version == 0x88);
  CHECK(first_byte(mes.ucode) == 0x3C && first_byte(mes.data) == 0x3D && mes.start_address == 0x4000);
  Bytes r = rlc_v1();
  RlcV1 rlc;
  CHECK(parse_rlc_v1(view(r), &rlc) == HeaderError::None && rlc.feature_version == 1 && rlc.master_pkt_description_offset == 5);
}

// Every prefix and every bit flip: no crash (ASan), every view inside the file, and a flip of size_bytes always rejected.
template <class Parse>
void fuzz(const char* what, const Bytes& valid, Parse parse) {
  for (uint64_t n = 0; n < valid.size(); ++n) {
    Bytes prefix(valid.begin(), valid.begin() + n);
    if (parse(prefix)) {
      printf("FAILED: %s accepted a prefix of %llu bytes\n", what, (unsigned long long)n);
      ++g_failed;
    }
  }
  for (uint64_t bit = 0; bit < valid.size() * 8; ++bit) {
    Bytes flipped = valid;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const bool accepted = parse(flipped);
    if (bit < 32 && accepted) {
      printf("FAILED: %s accepted a flip of size_bytes bit %llu\n", what, (unsigned long long)bit);
      ++g_failed;
    }
  }
}

void test_fuzz() {
  fuzz("psp v1.3", psp_v1_3(), [](const Bytes& f) {
    PspContainer c;
    if (parse_psp_container(view(f), {}, &c) != HeaderError::None) return false;
    for (const FirmwareImage& i : c.images) CHECK(inside(f, i.bytes));
    return true;
  });
  fuzz("psp v2.1", psp_v2(1, 8, 4), [](const Bytes& f) {
    PspContainer c;
    PspContainerOptions o;
    o.aux_required_v2 = true;
    if (parse_psp_container(view(f), o, &c) != HeaderError::None) return false;
    for (const FirmwareImage& i : c.images) CHECK(inside(f, i.bytes));
    return true;
  });
  fuzz("ta v1", ta_v1(), [](const Bytes& f) {
    TaContainer c;
    if (parse_ta_container(view(f), &c) != HeaderError::None) return false;
    for (const FirmwareImage& i : c.images) CHECK(inside(f, i.bytes));
    return true;
  });
  fuzz("ta v2", ta_v2(), [](const Bytes& f) {
    TaContainer c;
    if (parse_ta_container(view(f), &c) != HeaderError::None) return false;
    for (const FirmwareImage& i : c.images) CHECK(inside(f, i.bytes));
    return true;
  });
  fuzz("smc v2.1", smc_v2_1(), [](const Bytes& f) {
    ConstByteView t;
    if (smc_pptable(view(f), 7, &t) != HeaderError::None) return false;
    CHECK(inside(f, t));
    return true;
  });
  fuzz("smc v2.0", smc_v2_0(), [](const Bytes& f) {
    ConstByteView t;
    if (smc_pptable(view(f), 7, &t) != HeaderError::None) return false;
    CHECK(inside(f, t));
    return true;
  });
  fuzz("gfx v1", gfx_v1(), [](const Bytes& f) {
    GfxV1 g;
    if (parse_gfx_v1(view(f), &g) != HeaderError::None) return false;
    CHECK(inside(f, g.jump_table) && inside(f, g.payload));
    return true;
  });
  fuzz("gfx v2", gfx_v2(), [](const Bytes& f) {
    GfxV2 g;
    if (parse_gfx_v2(view(f), &g) != HeaderError::None) return false;
    CHECK(inside(f, g.ucode) && inside(f, g.data));
    return true;
  });
  fuzz("mes v1", mes_v1(), [](const Bytes& f) {
    MesV1 m;
    if (parse_mes_v1(view(f), &m) != HeaderError::None) return false;
    CHECK(inside(f, m.ucode) && inside(f, m.data));
    return true;
  });
  fuzz("rlc v1", rlc_v1(), [](const Bytes& f) {
    RlcV1 r;
    return parse_rlc_v1(view(f), &r) == HeaderError::None;
  });
  // A failed parse leaves `out` as it was.
  PspContainer c;
  c.feature_version = 0x1234;
  Bytes bad = psp_v1_3();
  bad.pop_back();
  CHECK(parse_psp_container(view(bad), {}, &c) != HeaderError::None && c.feature_version == 0x1234);
  CHECK(header_error_name(HeaderError::NotFound)[0] != '?');
}

}  // namespace

int main() {
  test_common();
  test_psp_v1();
  test_psp_v2();
  test_ta();
  test_smc();
  test_gfx();
  test_fuzz();
  if (g_failed) {
    printf("AmdFwHeaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwHeaderTest: all passed\n");
  return 0;
}
