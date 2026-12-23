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

// The PCOUNTER code of NVC0Fermi.md section 13.5 (NvFermiPcounter) against a register model: the domain addresses of the GPC,
// partition and hub blocks with the die limits of table 1.5, the exact programming writes and their order, every refusal writing
// nothing, the halt, the counter read with the all-ones case, the signal status bits and the user trigger.
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPcounter.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

void domain_bases() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  const NvFermiChip gf108 = nvfermitest::chip(0xc1);
  uint32_t base = 1;
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Gpc, 0, 0, &base) == NvFermiStatus::Ok && base == 0x180000);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Gpc, 3, 7, &base) == NvFermiStatus::Ok && base == 0x183e00);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Gpc, 4, 0, &base) == NvFermiStatus::BadArgument && base == 0);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Gpc, 0, 8, &base) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Partition, 5, 2, &base) == NvFermiStatus::Ok && base == 0x1a5400);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Partition, 6, 0, &base) == NvFermiStatus::BadArgument);
  // GF108: one GPC, two memory controllers.
  CHECK(nvf_pcounter_domain_base(gf108, NvFermiPcounterBlock::Gpc, 1, 0, &base) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_domain_base(gf108, NvFermiPcounterBlock::Partition, 1, 0, &base) == NvFermiStatus::Ok && base == 0x1a1000);
  CHECK(nvf_pcounter_domain_base(gf108, NvFermiPcounterBlock::Partition, 2, 0, &base) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Hub, 0, 6, &base) == NvFermiStatus::Ok && base == 0x1b0c00);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Hub, 0, 31, &base) == NvFermiStatus::Ok && base == 0x1b3e00);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Hub, 0, 32, &base) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_domain_base(gf100, NvFermiPcounterBlock::Hub, 1, 0, &base) == NvFermiStatus::BadArgument);
}

NvFermiPcounterConfig sample_config() {
  NvFermiPcounterConfig c;
  c.pre = {{1, 2, 3, 4}, 0x8888};
  c.start = {{5, 6, 7, 8}, 0xaaaa};
  c.event = {{0x10, 0x20, 0x30, 0x40}, 0xfffe};
  c.stop = {{0xff, 0xfe, 0xfd, 0xfc}, 0x0001};
  c.set_flag = 0x11;
  c.clear_flag = 0x22;
  c.threshold = 1000;
  c.filter = true;
  c.filter_sources = 0x12345;
  c.mode = NvFermiPcounterMode::Quad;
  c.counter_mode = 5;
  c.sampling_period = 3;
  return c;
}

void configure() {
  RegisterModel bar0("bar0", kBar0);
  const uint32_t base = 0x1b0c00;
  bar0.poke(base + 0x9c, 0xffffffff);
  CHECK(nvf_pcounter_configure(bar0, base, sample_config()) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{base + 0x9c, 0xfffffff8},
                            {base + 0x40, 0x04030201},
                            {base + 0x44, 0x8888},
                            {base + 0x48, 0x08070605},
                            {base + 0x4c, 0xaaaa},
                            {base + 0x50, 0x40302010},
                            {base + 0x54, 0xfffe},
                            {base + 0x58, 0xfcfdfeff},
                            {base + 0x5c, 0x0001},
                            {base + 0x60, 0x11},
                            {base + 0x64, 0x22},
                            {base + 0x98, 1000},
                            {base + 0x100, 0x80012345},
                            {base + 0x9c, 2u | 5u << 3 | 3u << 21}}));
  CHECK(bar0.violations().empty());

  // Refusals write nothing.
  bar0.clear_log();
  NvFermiPcounterConfig c = sample_config();
  c.mode = NvFermiPcounterMode::Record3;
  CHECK(nvf_pcounter_configure(bar0, base, c) == NvFermiStatus::Unsupported);
  c.mode = NvFermiPcounterMode::Record5;
  CHECK(nvf_pcounter_configure(bar0, base, c) == NvFermiStatus::Unsupported);
  c.mode = NvFermiPcounterMode::Halted;
  CHECK(nvf_pcounter_configure(bar0, base, c) == NvFermiStatus::BadArgument);
  c = sample_config();
  c.counter_mode = 8;
  CHECK(nvf_pcounter_configure(bar0, base, c) == NvFermiStatus::BadArgument);
  c = sample_config();
  c.sampling_period = 8;
  CHECK(nvf_pcounter_configure(bar0, base, c) == NvFermiStatus::BadArgument);
  c = sample_config();
  c.filter_sources = 0x80000000u;
  CHECK(nvf_pcounter_configure(bar0, base, c) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_configure(bar0, base + 4, sample_config()) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_configure(bar0, 0x1b4000, sample_config()) == NvFermiStatus::BadArgument);   // the record block
  CHECK(nvf_pcounter_configure(bar0, 0x17fe00, sample_config()) == NvFermiStatus::BadArgument);
  CHECK(bar0.write_count() == 0);
}

void halt_read_signal_trigger() {
  RegisterModel bar0("bar0", kBar0);
  const uint32_t base = 0x180200;
  bar0.poke(base + 0x9c, 0x00600019);
  CHECK(nvf_pcounter_halt(bar0, base) == NvFermiStatus::Ok);
  CHECK(bar0.peek(base + 0x9c) == 0x00600018);
  CHECK(nvf_pcounter_halt(bar0, base + 0x100) == NvFermiStatus::BadArgument);

  bar0.poke(base + 0x70, 100);
  bar0.poke(base + 0x80, 7);
  bar0.poke(base + 0x88, 2);
  bar0.poke(base + 0x8c, 3);
  bar0.poke(base + 0x90, 1);
  bar0.poke(base + 0xe4, 0x5);
  NvFermiPcounterSample s;
  CHECK(nvf_pcounter_read(bar0, base, &s) == NvFermiStatus::Ok);
  CHECK(s.cycles == 100 && s.event == 7 && s.start == 2 && s.pre == 3 && s.stop == 1 && s.state == 5);
  for (uint32_t off : {0x70u, 0x80u, 0x88u, 0x8cu, 0x90u, 0xe4u}) bar0.poke(base + off, 0xffffffff);
  CHECK(nvf_pcounter_read(bar0, base, &s) == NvFermiStatus::NoDevice && s.cycles == 0);
  bar0.poke(base + 0x70, 0xfffffffe);   // one counter that is not all-ones: a real value
  CHECK(nvf_pcounter_read(bar0, base, &s) == NvFermiStatus::Ok && s.cycles == 0xfffffffe);
  CHECK(nvf_pcounter_read(bar0, 0x200, &s) == NvFermiStatus::BadArgument);

  bar0.poke(base + 0x00, 0x00000001);
  bar0.poke(base + 0x1c, 0x80000000);
  bool on = false;
  CHECK(nvf_pcounter_signal(bar0, base, 0, &on) == NvFermiStatus::Ok && on);
  CHECK(nvf_pcounter_signal(bar0, base, 1, &on) == NvFermiStatus::Ok && !on);
  CHECK(nvf_pcounter_signal(bar0, base, 255, &on) == NvFermiStatus::Ok && on);
  CHECK(nvf_pcounter_signal(bar0, base, 254, &on) == NvFermiStatus::Ok && !on);
  CHECK(nvf_pcounter_signal(bar0, base + 8, 0, &on) == NvFermiStatus::BadArgument && !on);

  bar0.clear_log();
  CHECK(nvf_pcounter_user_trigger(bar0, base, 0x3, 0xc) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{base + 0xec, 0xc3}}));
  CHECK(nvf_pcounter_user_trigger(bar0, base, 0x10, 0) == NvFermiStatus::BadArgument);
  CHECK(nvf_pcounter_user_trigger(bar0, base, 0, 0x10) == NvFermiStatus::BadArgument);
  CHECK(bar0.write_count() == 1);
  CHECK(bar0.violations().empty());
}

}  // namespace

int main() {
  domain_bases();
  configure();
  halt_read_signal_trigger();
  return nvfermitest::report("NvFermiPcounterTest");
}
