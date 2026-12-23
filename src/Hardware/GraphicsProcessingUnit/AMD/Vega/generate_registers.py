#!/usr/bin/env python3
# Writes AmdGfx9Registers.hpp from docs/Hardware/AMD/Vega.KernelRegisters.md, AmdGfx9Golden.hpp from
# docs/Hardware/AMD/Vega.GoldenRegisters.md and AmdGfx9Hubs.hpp from both register companions and the MMHUB 1.0 section of
# docs/Hardware/AMD/AmdgpuCore.Registers.md. Run from anywhere:
#   python3 src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_registers.py
# The companions are the specification: change them and run this again; never edit the generated headers by hand.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))

LICENSE = '''/*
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
 */'''


def pascal(name):
    parts = [p for p in re.split(r'[_\s]+', name) if p]
    out = []
    for p in parts:
        if p.isupper() or p.isdigit() or re.match(r'^[A-Z0-9]+$', p):
            out.append(p[0] + p[1:].lower())
        else:
            out.append(p[0].upper() + p[1:])
    return ''.join(out)


def fail(message):
    sys.stderr.write('generate_registers.py: ' + message + '\n')
    sys.exit(1)


# ---------------------------------------------------------------------------------------------------------------------------------
# Kernel registers
# ---------------------------------------------------------------------------------------------------------------------------------

# Section heading prefix -> (namespace, segment bases used to check the MMIO column, description)
SECTIONS = [
    ('Graphics core', 'gc', [0x2000, 0xA000], 'GC 9.0 (GRBM, CP, RLC, SPI/VGT/PA/SQ system registers, GFXHUB VM, GDS, TCP/TCC/TA)'),
    ('SDMA 4.x', 'sdma', [0x1260], 'SDMA 4.x, one engine (indices are added to the engine\'s own base)'),
    ('MMHUB 9.4.1', 'mmhub941', [0x12440, 0x1A000, 0x408800], 'MMHUB 9.4.1 (Arcturus; hub 1 at +0x3000 dwords)'),
    ('ATHUB 1.0', 'athub', [0x0C20], 'ATHUB 1.0'),
    ('OSSSYS 4.2', 'osssys42', [0x10A0], 'OSSSYS 4.2 (Vega 20 IH variant)'),
    ('SMUIO 9.0', 'smuio', [0x16800, 0x16A00], 'SMUIO 9.0'),
    ('PWR 10.0', 'pwr', [0x16A00], 'PWR 10.0 (Raven graphics power control)'),
    ('MP0/MP1 9.0', 'mp', [0x16000], 'MP0/MP1 9.0 (PSP and SMU mailboxes)'),
    ('DF 3.6', 'df', [0x7000], 'DF 3.6 (data fabric)'),
]

kernel_md = open(os.path.join(repo, 'docs/Hardware/AMD/Vega.KernelRegisters.md')).read()
ROW = re.compile(r'^\| (\d):0x([0-9A-Fa-f]+) \| 0x([0-9A-Fa-f]+) \| (\w+) \| (.*) \|$')
FIELD = re.compile(r'`(\w+)` \[(\d+)(?::(\d+))?\]')

blocks = {}       # namespace -> ordered list of (name, segment, index, fields)
section = None
for line in kernel_md.splitlines():
    if line.startswith('## '):
        section = None
        for prefix, ns, bases, desc in SECTIONS:
            if line[3:].startswith(prefix):
                section = (ns, bases)
                blocks.setdefault(ns, [])
        continue
    m = ROW.match(line)
    if not m:
        continue
    if section is None:
        fail('register row outside a known section: ' + line)
    ns, bases = section
    seg, idx, mmio, name, fields_text = int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), m.group(4), m.group(5)
    if seg >= len(bases):
        fail('%s: segment %d has no base in section %s' % (name, seg, ns))
    if 4 * (bases[seg] + idx) != mmio:
        fail('%s: MMIO 0x%X does not equal 4 * (0x%X + 0x%X)' % (name, mmio, bases[seg], idx))
    fields = []
    if fields_text.strip() != '(no fields defined)':
        for fm in FIELD.finditer(fields_text):
            hi = int(fm.group(2))
            lo = int(fm.group(3)) if fm.group(3) else hi
            if fm.group(3) and lo > hi:
                fail('%s.%s: bad range' % (name, fm.group(1)))
            fields.append((fm.group(1), lo, hi - lo + 1))
        if not fields:
            fail('%s: no fields parsed from %r' % (name, fields_text))
    blocks[ns].append((name, seg, idx, fields))

expected_counts = {}
total = sum(len(v) for v in blocks.values())
if total != 686:
    fail('expected 686 register rows, found %d' % total)

out = [LICENSE, '',
       '// The privileged (kernel-side) registers of GFX9: every register and field of docs/Hardware/AMD/Vega.KernelRegisters.md. Generated',
       '// from that table by generate_registers.py beside this file, so that the two cannot drift: change the document and generate again;',
       '// do not edit this file.',
       '//',
       '// A register is named by its segment and dword index inside its IP block (Vega.md 4.2): the byte offset in the register BAR is',
       '// 4 * (segment base of the block instance + index). The segment bases come from the chip (AmdGfx9Chip), not from here.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/Driver/RegisterSpace.hpp"',
       '#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp"',
       '',
       'namespace hardware::amd_gfx9::reg {',
       '',
       'using Field = driver::RegisterField;',
       '// A register of an IP block: its segment and its dword offset within that segment (the common code\'s type, so that its tables and',
       '// these mix).',
       'using Reg = amd_core::reg::Reg;',
       '']
count_lines = []
for prefix, ns, bases, desc in SECTIONS:
    rows = blocks.get(ns, [])
    seen = {}
    out.append('// ' + '-' * 125)
    out.append('// ' + desc + '; segment bases in the companion: ' + ', '.join('0x%X' % b for b in bases))
    out.append('namespace %s {' % ns)
    emitted = 0
    for name, seg, idx, fields in rows:
        pn = pascal(name)
        if pn in seen:
            if seen[pn] != (seg, idx, tuple(fields)):
                fail('%s.%s listed twice with different contents' % (ns, name))
            continue
        seen[pn] = (seg, idx, tuple(fields))
        out.append('inline constexpr Reg k%s{%d, 0x%04X};' % (pn, seg, idx))
        fseen = set()
        for fname, shift, bits in fields:
            fp = pascal(fname)
            if fp in fseen:
                continue
            fseen.add(fp)
            out.append('inline constexpr Field k%s_%s{%d, %d};' % (pn, fp, shift, bits))
        emitted += 1
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % emitted)
    out.append('}  // namespace %s' % ns)
    out.append('')
    count_lines.append((ns, emitted))
out.append('}  // namespace hardware::amd_gfx9::reg')
out.append('')
open(os.path.join(root, 'AmdGfx9Registers.hpp'), 'w').write('\n'.join(out))

# Index lookups for the golden tables (names as the kernel table spells them).
gc_by_name = {n: (s, i) for n, s, i, f in blocks['gc']}
sdma_by_name = {n: (s, i) for n, s, i, f in blocks['sdma']}

# ---------------------------------------------------------------------------------------------------------------------------------
# Golden tables
# ---------------------------------------------------------------------------------------------------------------------------------

golden_md = open(os.path.join(repo, 'docs/Hardware/AMD/Vega.GoldenRegisters.md')).read()
TABLE = re.compile(r'^### `golden_settings_(\w+)`')
GROW = re.compile(r'^\| (\w+) \| 0x([0-9A-Fa-f]+) \| (\w+) \| 0x([0-9A-Fa-f]+) \| 0x([0-9A-Fa-f]+) \|$')
RLC_PATH = {'PA_SC_BINNER_EVENT_CNTL_3', 'PA_SC_ENHANCE', 'PA_SC_ENHANCE_1', 'SH_MEM_CONFIG'}
BASE = {'GC': [0x2000, 0xA000], 'MMHUB': [0x1A000], 'ATHUB': [0x0C20]}
# SDMA1 rows use the engine-1 base of the chip the table is for: 0x1460 (Vega 10/12) or 0x1860 (Vega 20, Arcturus, Aldebaran).
SDMA1_BASES = (0x1460, 0x1860)

tables = []      # (name, rows)
current = None
notes = []
for line in golden_md.splitlines():
    if line.startswith('## Clear-state'):
        current = None
        continue
    m = TABLE.match(line)
    if m:
        current = (m.group(1), [])
        tables.append(current)
        continue
    m = GROW.match(line)
    if not m or current is None:
        continue
    ip, mmio, name, mask, value = m.group(1), int(m.group(2), 16), m.group(3), int(m.group(4), 16), int(m.group(5), 16)
    if ip == 'GC':
        dword = mmio // 4
        seg = 1 if dword >= 0xA000 else 0
        idx = dword - BASE['GC'][seg]
        if name in gc_by_name and gc_by_name[name] != (seg, idx):
            fail('golden %s: GC %s at %d:0x%X, kernel table says %r' % (current[0], name, seg, idx, gc_by_name[name]))
        current[1].append(('Gc', 0, seg, idx, mask, value, name, name in RLC_PATH))
    elif ip in ('MMHUB', 'ATHUB'):
        idx = mmio // 4 - BASE[ip][0]
        current[1].append((pascal(ip), 0, 0, idx, mask, value, name, False))
    elif ip.startswith('SDMA'):
        # The register name decides the engine and the register: the MMIO column of the engines 2 to 7 repeats one value, and one
        # Aldebaran row names SDMA2_UTCL1_TIMEOUT under the IP SDMA3 (see the status file, open gaps).
        nm = re.match(r'SDMA(\d)_(\w+)$', name)
        if not nm:
            fail('golden %s: SDMA row %s has no engine prefix' % (current[0], name))
        engine = int(nm.group(1))
        base_name = 'SDMA0_' + nm.group(2)
        if base_name not in sdma_by_name:
            fail('golden %s: %s not in the SDMA kernel table' % (current[0], base_name))
        seg, idx = sdma_by_name[base_name]
        if engine == 0 and mmio != 4 * (0x1260 + idx):
            fail('golden %s: %s MMIO 0x%X disagrees with index 0x%X' % (current[0], name, mmio, idx))
        if engine == 1 and mmio not in [4 * (b + idx) for b in SDMA1_BASES]:
            fail('golden %s: %s MMIO 0x%X disagrees with index 0x%X' % (current[0], name, mmio, idx))
        if int(ip[4:]) != engine:
            notes.append('%s: IP column %s, register %s (the register name is used)' % (current[0], ip, name))
        current[1].append(('Sdma', engine, seg, idx, mask, value, name, False))
    else:
        fail('golden %s: unknown IP %s' % (current[0], ip))

if len(tables) != 28:
    fail('expected 28 golden tables, found %d' % len(tables))
if notes != ['sdma_aldebaran: IP column SDMA3, register SDMA2_UTCL1_TIMEOUT (the register name is used)']:
    fail('unexpected golden-table notes: %r' % notes)

out = [LICENSE, '',
       '// The golden register tables of GFX9 (docs/Hardware/AMD/Vega.GoldenRegisters.md, applied as Vega.md 6.5 says). Generated by',
       '// generate_registers.py beside this file from that companion; do not edit this file.',
       '//',
       '// Each entry names its block, the engine instance (SDMA only), the register by segment and index, the AND mask and the OR value,',
       '// and whether a virtual function must write it through the RLC path (Vega.md 6.2/6.5). The SDMA rows are resolved by register',
       '// name against the SDMA kernel table, because the companion\'s MMIO column is not usable for engines 2 to 7.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Utility/ArrayView.hpp"',
       '',
       'namespace hardware::amd_gfx9::golden {',
       '',
       'enum class Block : uint8_t { Gc, Sdma, Mmhub, Athub };',
       '',
       'struct Entry {',
       '  Block block;',
       '  uint8_t instance;   // SDMA engine; 0 otherwise',
       '  uint8_t segment;',
       '  uint32_t index;',
       '  uint32_t and_mask;',
       '  uint32_t or_value;',
       '  bool rlc_path;      // one of the four GC registers a VF writes through the RLC (6.5)',
       '  const char* name;',
       '};',
       '']
names = []
for tname, rows in tables:
    cname = 'k' + pascal(tname)
    names.append((tname, cname, len(rows)))
    out.append('inline constexpr Entry %s[] = {' % cname)
    for block, inst, seg, idx, mask, value, name, rlc in rows:
        out.append('    {Block::%s, %d, %d, 0x%04X, 0x%08X, 0x%08X, %s, "%s"},' % (block, inst, seg, idx, mask, value,
                                                                              'true' if rlc else 'false', name))
    out.append('};')
out.append('')
out.append('// Every table by its companion name (golden_settings_<name>), for tests and dumps.')
out.append('struct Table {')
out.append('  const char* name;')
out.append('  const Entry* first;')
out.append('  uint32_t count;')
out.append('  ArrayView<const Entry> entries() const { return ArrayView<const Entry>(first, count); }')
out.append('};')
out.append('inline constexpr Table kTables[] = {')
for tname, cname, n in names:
    out.append('    {"%s", %s, %d},' % (tname, cname, n))
out.append('};')
out.append('inline constexpr uint32_t kTableCount = %d;' % len(names))
out.append('inline constexpr uint32_t kEntryCount = %d;' % sum(n for _, _, n in names))
out.append('')
out.append('}  // namespace hardware::amd_gfx9::golden')
out.append('')
open(os.path.join(root, 'AmdGfx9Golden.hpp'), 'w').write('\n'.join(out))

# ---------------------------------------------------------------------------------------------------------------------------------
# VM hub layouts (Vega.md 9.5-9.7, 9.10): the GFXHUB copy from the GC table above, MMHUB 1.0 from AmdgpuCore.Registers.md, MMHUB 9.4.1
# from the MMHUB section above. One layout struct, so that one piece of code programs every hub.
# ---------------------------------------------------------------------------------------------------------------------------------

core_md = open(os.path.join(repo, 'docs/Hardware/AMD/AmdgpuCore.Registers.md')).read()
CORE_ROW = re.compile(r'^\| (\w+) \| (\d+) \| 0x([0-9A-Fa-f]+) \| (.*) \|$')
CORE_FIELD = re.compile(r'(\w+)\[(\d+)(?::(\d+))?\]')
mmhub10 = []
in_section = False
for line in core_md.splitlines():
    if line.startswith('## '):
        in_section = line.startswith('## MM hub VM registers, MMHUB 1.0')
        continue
    if not in_section:
        continue
    m = CORE_ROW.match(line)
    if not m:
        continue
    fields = []
    for fm in CORE_FIELD.finditer(m.group(4)):
        hi = int(fm.group(2))
        lo = int(fm.group(3)) if fm.group(3) else hi
        fields.append((fm.group(1), lo, hi - lo + 1))
    mmhub10.append((m.group(1), int(m.group(2)), int(m.group(3), 16), fields))
if len(mmhub10) == 0:
    fail('no MMHUB 1.0 rows in AmdgpuCore.Registers.md')

PROT = ['RANGE', 'DUMMY_PAGE', 'PDE0', 'VALID', 'READ', 'WRITE', 'EXECUTE']
FAULT_DEFAULTS = ['RANGE', 'PDE0', 'PDE1', 'PDE2', 'TRANSLATE_FURTHER', 'NACK', 'DUMMY_PAGE', 'VALID', 'READ', 'WRITE', 'EXECUTE']
# (member, register, [(field member, field name)], required)
HUB_REGS = [
    ('fb_location_base', 'MC_VM_FB_LOCATION_BASE', [('fb_base', 'FB_BASE')], True),
    ('fb_location_top', 'MC_VM_FB_LOCATION_TOP', [('fb_top', 'FB_TOP')], True),
    ('fb_offset', 'MC_VM_FB_OFFSET', [('fb_offset_field', 'FB_OFFSET')], False),
    ('agp_base', 'MC_VM_AGP_BASE', [], True),
    ('agp_bot', 'MC_VM_AGP_BOT', [], True),
    ('agp_top', 'MC_VM_AGP_TOP', [], True),
    ('system_aperture_low', 'MC_VM_SYSTEM_APERTURE_LOW_ADDR', [], True),
    ('system_aperture_high', 'MC_VM_SYSTEM_APERTURE_HIGH_ADDR', [], True),
    ('default_addr_lsb', 'MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB', [], True),
    ('default_addr_msb', 'MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB', [], True),
    ('l1_tlb_cntl', 'MC_VM_MX_L1_TLB_CNTL', [('l1_enable_l1_tlb', 'ENABLE_L1_TLB'), ('l1_system_access_mode', 'SYSTEM_ACCESS_MODE'),
                                             ('l1_system_aperture_unmapped_access', 'SYSTEM_APERTURE_UNMAPPED_ACCESS'),
                                             ('l1_enable_advanced_driver_model', 'ENABLE_ADVANCED_DRIVER_MODEL'), ('l1_mtype', 'MTYPE'),
                                             ('l1_atc_en', 'ATC_EN')], True),
    ('l2_cntl', 'VM_L2_CNTL', [('l2_enable_l2_cache', 'ENABLE_L2_CACHE'), ('l2_enable_fragment_processing', 'ENABLE_L2_FRAGMENT_PROCESSING'),
                               ('l2_pde0_cache_tag_generation_mode', 'L2_PDE0_CACHE_TAG_GENERATION_MODE'),
                               ('l2_pde_fault_classification', 'PDE_FAULT_CLASSIFICATION'),
                               ('l2_context1_identity_access_mode', 'CONTEXT1_IDENTITY_ACCESS_MODE'),
                               ('l2_identity_mode_fragment_size', 'IDENTITY_MODE_FRAGMENT_SIZE')], True),
    ('l2_cntl2', 'VM_L2_CNTL2', [('l2_invalidate_all_l1_tlbs', 'INVALIDATE_ALL_L1_TLBS'), ('l2_invalidate_l2_cache', 'INVALIDATE_L2_CACHE')], True),
    ('l2_cntl3', 'VM_L2_CNTL3', [('l2_bank_select', 'BANK_SELECT'), ('l2_bigk_fragment_size', 'L2_CACHE_BIGK_FRAGMENT_SIZE')], True),
    ('l2_cntl4', 'VM_L2_CNTL4', [('l2_tap_pde_physical', 'VMC_TAP_PDE_REQUEST_PHYSICAL'), ('l2_tap_pte_physical', 'VMC_TAP_PTE_REQUEST_PHYSICAL')], True),
    ('fault_cntl', 'VM_L2_PROTECTION_FAULT_CNTL',
     [('fault_clear_status', 'CLEAR_PROTECTION_FAULT_STATUS_ADDR')] +
     [('fault_default_' + p.lower(), p + '_PROTECTION_FAULT_ENABLE_DEFAULT') for p in FAULT_DEFAULTS] +
     [('fault_crash_on_no_retry', 'CRASH_ON_NO_RETRY_FAULT'), ('fault_crash_on_retry', 'CRASH_ON_RETRY_FAULT')], True),
    ('fault_cntl2', 'VM_L2_PROTECTION_FAULT_CNTL2', [('fault2_active_page_migration_pte_read_retry', 'ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY'),
                                                     ('fault2_enable_retry_fault_interrupt', 'ENABLE_RETRY_FAULT_INTERRUPT')], True),
    ('fault_status', 'VM_L2_PROTECTION_FAULT_STATUS', [('status_more_faults', 'MORE_FAULTS'), ('status_walker_error', 'WALKER_ERROR'),
                                                       ('status_permission_faults', 'PERMISSION_FAULTS'), ('status_mapping_error', 'MAPPING_ERROR'),
                                                       ('status_cid', 'CID'), ('status_rw', 'RW'), ('status_vmid', 'VMID'), ('status_fed', 'FED?')], True),
    ('fault_default_lo', 'VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32', [], True),
    ('fault_default_hi', 'VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32', [], True),
    ('identity_low_lo', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32', [], True),
    ('identity_low_hi', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32', [], True),
    ('identity_high_lo', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32', [], True),
    ('identity_high_hi', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32', [], True),
    ('identity_offset_lo', 'VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32', [], True),
    ('identity_offset_hi', 'VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32', [], True),
    ('context0_cntl', 'VM_CONTEXT0_CNTL',
     [('ctx_enable_context', 'ENABLE_CONTEXT'), ('ctx_page_table_depth', 'PAGE_TABLE_DEPTH'), ('ctx_page_table_block_size', 'PAGE_TABLE_BLOCK_SIZE'),
      ('ctx_retry_permission_or_invalid_page_fault', 'RETRY_PERMISSION_OR_INVALID_PAGE_FAULT')] +
     [('ctx_interrupt_' + p.lower(), p + '_PROTECTION_FAULT_ENABLE_INTERRUPT') for p in PROT] +
     [('ctx_default_' + p.lower(), p + '_PROTECTION_FAULT_ENABLE_DEFAULT') for p in PROT], True),
    ('context1_cntl', 'VM_CONTEXT1_CNTL', [], True),
    ('context0_base_lo', 'VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32', [], True),
    ('context0_base_hi', 'VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32', [], True),
    ('context1_base_lo', 'VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32', [], True),
    ('context0_start_lo', 'VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32', [], True),
    ('context0_start_hi', 'VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32', [], True),
    ('context1_start_lo', 'VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32', [], True),
    ('context0_end_lo', 'VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32', [], True),
    ('context0_end_hi', 'VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32', [], True),
    ('context1_end_lo', 'VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32', [], True),
    ('inv_sem', 'VM_INVALIDATE_ENG0_SEM', [], True),
    ('inv_req', 'VM_INVALIDATE_ENG0_REQ', [('req_per_vmid', 'PER_VMID_INVALIDATE_REQ'), ('req_flush_type', 'FLUSH_TYPE'),
                                           ('req_l2_ptes', 'INVALIDATE_L2_PTES'), ('req_l2_pde0', 'INVALIDATE_L2_PDE0'),
                                           ('req_l2_pde1', 'INVALIDATE_L2_PDE1'), ('req_l2_pde2', 'INVALIDATE_L2_PDE2'),
                                           ('req_l1_ptes', 'INVALIDATE_L1_PTES'), ('req_clear_fault_status', 'CLEAR_PROTECTION_FAULT_STATUS_ADDR?')], True),
    ('inv_req1', 'VM_INVALIDATE_ENG1_REQ', [], True),
    ('inv_ack', 'VM_INVALIDATE_ENG0_ACK', [], True),
    ('inv_range_lo', 'VM_INVALIDATE_ENG0_ADDR_RANGE_LO32', [], True),
    ('inv_range_hi', 'VM_INVALIDATE_ENG0_ADDR_RANGE_HI32', [], True),
    ('inv_range1_lo', 'VM_INVALIDATE_ENG1_ADDR_RANGE_LO32', [], True),
    ('atc_l2_misc_cg', 'ATC_L2_MISC_CG', [('cg_enable', 'ENABLE'), ('cg_mem_ls_enable', 'MEM_LS_ENABLE')], False),
    ('dagb0_cntl_misc2', 'DAGB0_CNTL_MISC2', [('dagb_disable_wrreq_cg', 'DISABLE_WRREQ_CG'), ('dagb_disable_wrret_cg', 'DISABLE_WRRET_CG'),
                                              ('dagb_disable_rdreq_cg', 'DISABLE_RDREQ_CG'), ('dagb_disable_rdret_cg', 'DISABLE_RDRET_CG'),
                                              ('dagb_disable_tlbwr_cg', 'DISABLE_TLBWR_CG'), ('dagb_disable_tlbrd_cg', 'DISABLE_TLBRD_CG')], False),
    ('dagb1_cntl_misc2', 'DAGB1_CNTL_MISC2', [], False),
]
HUB_PREFIX = re.compile(r'^(VMSHAREDVC0_|VML2PF0_|VML2VC0_|VMSHAREDPF0_|ATCL2_0_)')
gfx_rows = {n: (s, i, f) for n, s, i, f in blocks['gc']}
mm941_rows = {HUB_PREFIX.sub('', n): (s, i, f) for n, s, i, f in blocks['mmhub941']}
mm10_rows = {n: (s, i, f) for n, s, i, f in mmhub10}
# The GFXHUB has no clock-gating registers in GC (9.10 is MMHUB only); MMHUB 9.4.1 is not in the 9.10 list either.
HUBS = [('kGfxhub', 'gfxhub_1_0', 0, gfx_rows, False), ('kMmhub1_0', 'mmhub_1_0', 0, mm10_rows, True),
        ('kMmhub9_4', 'mmhub_9_4_1', 0x3000, mm941_rows, False)]

out = [LICENSE, '',
       '// The VM hub register layouts of GFX9 (docs/Hardware/AMD/Vega.md 9.5-9.7 and 9.10): GFXHUB 1.0/1.1 (the GC table of',
       '// Vega.KernelRegisters.md), MMHUB 1.0 (AmdgpuCore.Registers.md) and MMHUB 9.4.1 (Arcturus, Vega.KernelRegisters.md). Generated by',
       '// generate_registers.py beside this file; do not edit this file. MMHUB 1.7 (Aldebaran) is in no companion (status file, gap',
       '// G-MMHUB17). A register or field the hub does not have is Reg{} / Field{} (an empty mask).',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Registers.hpp"',
       '',
       'namespace hardware::amd_gfx9::hub {',
       '',
       'using reg::Field;',
       'using reg::Reg;',
       '',
       'struct Layout {',
       '  const char* name;',
       '  uint32_t instance_stride;   // dwords between hub instances (MMHUB 9.4.1: 0x3000); 0 for a single hub']
for member, rname, fields, required in HUB_REGS:
    out.append('  Reg %s;' % member)
    for fm, fname in fields:
        out.append('  Field %s;' % fm)
out.append('};')
out.append('')
for cname, lname, stride, rows, has_cg in HUBS:
    out.append('inline constexpr Layout %s = {' % cname)
    out.append('    .name = "%s",' % lname)
    out.append('    .instance_stride = 0x%X,' % stride)
    for member, rname, fields, required in HUB_REGS:
        row = rows.get(rname)
        cg_reg = rname in ('ATC_L2_MISC_CG', 'DAGB0_CNTL_MISC2', 'DAGB1_CNTL_MISC2')
        if cg_reg and not has_cg:
            row = None
        if row is None:
            if required:
                fail('hub %s: register %s missing' % (lname, rname))
            out.append('    .%s = Reg{},' % member)
            for fm, fname in fields:
                out.append('    .%s = Field{},' % fm)
            continue
        seg, idx, rfields = row
        out.append('    .%s = Reg{%d, 0x%04X},' % (member, seg, idx))
        byname = {f[0]: f for f in rfields}
        for fm, fname in fields:
            optional = fname.endswith('?')
            fname = fname.rstrip('?')
            f = byname.get(fname)
            if f is None:
                if not optional:
                    fail('hub %s: field %s.%s missing' % (lname, rname, fname))
                out.append('    .%s = Field{},' % fm)
            else:
                out.append('    .%s = Field{%d, %d},' % (fm, f[1], f[2]))
    out.append('};')
    out.append('')
# The register strides the code relies on (per context, per engine), checked here so that a companion change cannot break them silently.
for cname, lname, stride, rows, has_cg in HUBS:
    def idx(n):
        return rows[n][1]
    checks = [('VM_CONTEXT1_CNTL', 'VM_CONTEXT0_CNTL', 1), ('VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32', 'VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32', 2),
              ('VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32', 'VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32', 2),
              ('VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32', 'VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32', 2),
              ('VM_INVALIDATE_ENG1_REQ', 'VM_INVALIDATE_ENG0_REQ', 1),
              ('VM_INVALIDATE_ENG1_ADDR_RANGE_LO32', 'VM_INVALIDATE_ENG0_ADDR_RANGE_LO32', 2)]
    for a, b, d in checks:
        if idx(a) - idx(b) != d:
            fail('hub %s: %s - %s is %d, expected %d' % (lname, a, b, idx(a) - idx(b), d))
    if rows['VM_CONTEXT0_CNTL'][2] != rows['VM_CONTEXT1_CNTL'][2]:
        fail('hub %s: VM_CONTEXT0_CNTL and VM_CONTEXT1_CNTL have different fields' % lname)
out.append('inline constexpr const Layout* kLayouts[] = {&kGfxhub, &kMmhub1_0, &kMmhub9_4};')
out.append('')
out.append('}  // namespace hardware::amd_gfx9::hub')
out.append('')
open(os.path.join(root, 'AmdGfx9Hubs.hpp'), 'w').write('\n'.join(out))
print('AmdGfx9Hubs.hpp: %d layouts' % len(HUBS))

print('AmdGfx9Registers.hpp: ' + ', '.join('%s %d' % c for c in count_lines))
print('AmdGfx9Golden.hpp: %d tables, %d entries' % (len(names), sum(n for _, _, n in names)))
