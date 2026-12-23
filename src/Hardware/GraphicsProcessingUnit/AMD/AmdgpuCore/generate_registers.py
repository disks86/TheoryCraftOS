#!/usr/bin/env python3
# Writes AmdCoreRegisterTables.hpp from docs/Hardware/AMD/AmdgpuCore.Registers.md: every register and field of every section (interrupt
# handler, GFX and MM hubs, NBIO/NBIF, HDP, MES), the interrupt client IDs, and one HubLayout per VM hub version: the registers and fields
# the common hub code of AmdgpuCore.md 9.6, 9.7 and 9.9 uses (and one IhLayout per OSSSYS and one NbioLayout per NBIO version), found by their name with the hub's prefix ("GC", "MM") removed, so that one
# piece of code programs every hub. Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/generate_registers.py
# The output is checked in; change the document and generate again, never edit the header by hand.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs', 'Hardware', 'AMD', 'AmdgpuCore.Registers.md')).read()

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
    return ''.join(part[:1].upper() + part[1:].lower() for part in re.split(r'[_ ]+', name) if part)


def fail(message):
    sys.stderr.write('generate_registers.py: ' + message + '\n')
    sys.exit(1)


def slug(heading):
    m = re.match(r'Interrupt handler, OSSSYS (\d+)\.(\w+)', heading)
    if m:
        return 'osssys_' + m.group(1)
    m = re.search(r'\((gfxhub) ([\d.]+)\)', heading)
    if m:
        return 'gfxhub_' + m.group(2).replace('.', '_')
    m = re.match(r'MM hub VM registers, MMHUB ([\d.]+)', heading)
    if m:
        return 'mmhub_' + m.group(1).replace('.', '_')
    m = re.match(r'(NBIO|NBIF|HDP) ([\d.]+)$', heading)
    if m:
        return m.group(1).lower() + '_' + m.group(2).replace('.', '_')
    m = re.match(r'MES (\d+) control', heading)
    if m:
        return 'mes_' + m.group(1)
    fail('no namespace for section "%s"' % heading)


# --- parse ---------------------------------------------------------------------------------------------------------------------------
sections = []      # (heading, slug, [(name, seg, offset, [(field, hi, lo)])])
clients = []       # (heading, slug, [(name, value)])
current = None
heading = None
for line in md.splitlines():
    h2 = re.match(r'## (.+)$', line)
    h3 = re.match(r'### (.+)$', line)
    if h2:
        heading = h2.group(1).strip()
        current = None
        if heading != 'Interrupt client IDs':
            current = (heading, slug(heading), [])
            sections.append(current)
        continue
    if h3 and heading == 'Interrupt client IDs':
        m = re.search(r'`(soc[\w]*?)_ih_clientid`', h3.group(1))
        if not m:
            fail('client table without an enum name: ' + line)
        current = (h3.group(1), 'client_' + m.group(1), [])
        clients.append(current)
        continue
    if current is None:
        continue
    if heading == 'Interrupt client IDs':
        m = re.match(r'\| (\w+) \| (0x[0-9A-Fa-f]+|\d+) \|$', line)
        if m:
            current[2].append((m.group(1), int(m.group(2), 0)))
        continue
    m = re.match(r'\| ([A-Za-z0-9_]+) \| (\d+) \| (0x[0-9A-F]+) \| (.*) \|$', line)
    if not m:
        continue
    fields = []
    for fm in re.finditer(r'(\w+)\[(\d+)(?::(\d+))?\]', m.group(4)):
        hi = int(fm.group(2))
        lo = int(fm.group(3)) if fm.group(3) is not None else hi
        if hi < lo or hi > 31:
            fail('bad field %s of %s' % (fm.group(0), m.group(1)))
        fields.append((fm.group(1), hi, lo))
    current[2].append((m.group(1), int(m.group(2)), int(m.group(3), 16), fields))

for _, ns, regs in sections:
    names = [r[0] for r in regs]
    if len(names) != len(set(names)):
        fail('duplicate register in ' + ns)
    if len(regs) == 0:
        fail('empty section ' + ns)

# --- the hub layouts -----------------------------------------------------------------------------------------------------------------
# role -> (register name after the prefix, alternative names, fields the common code uses)
FAULT_DEFAULTS = ['RANGE', 'PDE0', 'PDE1', 'PDE2', 'TRANSLATE_FURTHER', 'NACK', 'DUMMY_PAGE', 'VALID', 'READ', 'WRITE', 'EXECUTE']
CONTEXT_DEFAULTS = ['RANGE', 'DUMMY_PAGE', 'PDE0', 'VALID', 'READ', 'WRITE', 'EXECUTE']
ROLES = [
    ('fb_location_base', ['MC_VM_FB_LOCATION_BASE'], []),
    ('fb_location_top', ['MC_VM_FB_LOCATION_TOP'], []),
    ('fb_offset', ['MC_VM_FB_OFFSET'], []),
    ('agp_base', ['MC_VM_AGP_BASE'], []),
    ('agp_bot', ['MC_VM_AGP_BOT'], []),
    ('agp_top', ['MC_VM_AGP_TOP'], []),
    ('system_aperture_low', ['MC_VM_SYSTEM_APERTURE_LOW_ADDR'], []),
    ('system_aperture_high', ['MC_VM_SYSTEM_APERTURE_HIGH_ADDR'], []),
    ('default_addr_lsb', ['MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB'], []),
    ('default_addr_msb', ['MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB'], []),
    ('l1_tlb_cntl', ['MC_VM_MX_L1_TLB_CNTL'],
     ['ENABLE_L1_TLB', 'SYSTEM_ACCESS_MODE', 'SYSTEM_APERTURE_UNMAPPED_ACCESS', 'ENABLE_ADVANCED_DRIVER_MODEL', 'ECO_BITS', 'MTYPE']),
    ('l2_cntl', ['VM_L2_CNTL'],
     ['ENABLE_L2_CACHE', 'ENABLE_L2_FRAGMENT_PROCESSING', 'ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY', 'L2_PDE0_CACHE_TAG_GENERATION_MODE',
      'PDE_FAULT_CLASSIFICATION', 'CONTEXT1_IDENTITY_ACCESS_MODE', 'IDENTITY_MODE_FRAGMENT_SIZE']),
    ('l2_cntl2', ['VM_L2_CNTL2'], ['INVALIDATE_ALL_L1_TLBS', 'INVALIDATE_L2_CACHE']),
    ('l2_cntl3', ['VM_L2_CNTL3'], ['BANK_SELECT', 'L2_CACHE_BIGK_FRAGMENT_SIZE']),
    ('l2_cntl4', ['VM_L2_CNTL4'], ['VMC_TAP_PDE_REQUEST_PHYSICAL', 'VMC_TAP_PTE_REQUEST_PHYSICAL']),
    ('l2_cntl5', ['VM_L2_CNTL5'], ['L2_CACHE_SMALLK_FRAGMENT_SIZE']),
    ('fault_cntl', ['VM_L2_PROTECTION_FAULT_CNTL'],
     ['CLEAR_PROTECTION_FAULT_STATUS_ADDR'] + [d + '_PROTECTION_FAULT_ENABLE_DEFAULT' for d in FAULT_DEFAULTS] +
     ['CRASH_ON_NO_RETRY_FAULT', 'CRASH_ON_RETRY_FAULT']),
    ('fault_cntl2', ['VM_L2_PROTECTION_FAULT_CNTL2'], ['ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY', 'ENABLE_RETRY_FAULT_INTERRUPT']),
    ('fault_status', ['VM_L2_PROTECTION_FAULT_STATUS', 'VM_L2_PROTECTION_FAULT_STATUS_LO32'],
     ['MORE_FAULTS', 'WALKER_ERROR', 'PERMISSION_FAULTS', 'MAPPING_ERROR', 'CID', 'RW', 'ATOMIC', 'VMID', 'VF', 'VFID', 'PRT']),
    ('fault_default_lo', ['VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32'], []),
    ('fault_default_hi', ['VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32'], []),
    ('identity_low_lo', ['VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32'], []),
    ('identity_low_hi', ['VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32'], []),
    ('identity_high_lo', ['VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32'], []),
    ('identity_high_hi', ['VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32'], []),
    ('identity_offset_lo', ['VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32'], []),
    ('identity_offset_hi', ['VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32'], []),
    ('bank_select_reserved_cid2', ['VM_L2_BANK_SELECT_RESERVED_CID2'], []),
    ('context0_cntl', ['VM_CONTEXT0_CNTL'], []),
    ('context1_cntl', ['VM_CONTEXT1_CNTL'],
     ['ENABLE_CONTEXT', 'PAGE_TABLE_DEPTH', 'PAGE_TABLE_BLOCK_SIZE', 'RETRY_PERMISSION_OR_INVALID_PAGE_FAULT'] +
     [d + '_PROTECTION_FAULT_ENABLE_DEFAULT' for d in CONTEXT_DEFAULTS]),
    ('context0_base_lo', ['VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32'], []),
    ('context0_base_hi', ['VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32'], []),
    ('context1_base_lo', ['VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32'], []),
    ('context0_start_lo', ['VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32'], []),
    ('context0_start_hi', ['VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32'], []),
    ('context1_start_lo', ['VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32'], []),
    ('context0_end_lo', ['VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32'], []),
    ('context0_end_hi', ['VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32'], []),
    ('context1_end_lo', ['VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32'], []),
    ('inv_sem', ['VM_INVALIDATE_ENG0_SEM'], []),
    ('inv_req', ['VM_INVALIDATE_ENG0_REQ'],
     ['PER_VMID_INVALIDATE_REQ', 'FLUSH_TYPE', 'INVALIDATE_L2_PTES', 'INVALIDATE_L2_PDE0', 'INVALIDATE_L2_PDE1', 'INVALIDATE_L2_PDE2',
      'INVALIDATE_L1_PTES']),
    ('inv_req1', ['VM_INVALIDATE_ENG1_REQ'], []),
    ('inv_ack', ['VM_INVALIDATE_ENG0_ACK'], []),
    ('inv_range_lo', ['VM_INVALIDATE_ENG0_ADDR_RANGE_LO32'], []),
    ('inv_range_hi', ['VM_INVALIDATE_ENG0_ADDR_RANGE_HI32'], []),
    ('inv_range1_lo', ['VM_INVALIDATE_ENG1_ADDR_RANGE_LO32'], []),
    ('cp_debug', ['CP_DEBUG'], ['CPG_UTCL1_ERROR_HALT_DISABLE']),
]
# Registers every hub must have for 9.6 and 9.7 to be possible at all (the rest are optional on some versions).
REQUIRED = ['l1_tlb_cntl', 'l2_cntl', 'l2_cntl2', 'l2_cntl3', 'l2_cntl4', 'fault_cntl', 'fault_cntl2', 'fault_status', 'fault_default_lo',
            'fault_default_hi', 'context0_cntl', 'context1_cntl', 'context0_base_lo', 'context0_base_hi', 'context1_base_lo',
            'context0_start_lo', 'context0_start_hi', 'context1_start_lo', 'context0_end_lo', 'context0_end_hi', 'context1_end_lo',
            'inv_sem', 'inv_req', 'inv_req1', 'inv_ack', 'inv_range_lo', 'inv_range_hi', 'inv_range1_lo', 'system_aperture_low',
            'system_aperture_high', 'default_addr_lsb', 'default_addr_msb', 'agp_base', 'agp_bot', 'agp_top']


def strip_prefix(name):
    for prefix in ('GC', 'MM'):
        if name.startswith(prefix) and (name[len(prefix):].startswith('VM_') or name[len(prefix):].startswith('MC_VM_')):
            return name[len(prefix):]
    return name


hubs = []
for heading_text, ns, regs in sections:
    if not (ns.startswith('gfxhub_') or ns.startswith('mmhub_')):
        continue
    by_name = {strip_prefix(r[0]): r for r in regs}
    layout = []
    for role, names, fields in ROLES:
        reg = None
        for n in names:
            if n in by_name:
                reg = by_name[n]
                break
        if reg is None and role in REQUIRED:
            fail('%s has no %s' % (ns, names[0]))
        values = []
        for f in fields:
            found = None
            if reg:
                for fname, hi, lo in reg[3]:
                    if fname == f:
                        found = (lo, hi - lo + 1)
            values.append((f, found))
        layout.append((role, reg, values))
    # The documented strides (9.6): CNTL 1 apart, address registers 2 apart, REQ/ACK 1 apart, invalidation ranges 2 apart.
    get = {role: reg for role, reg, _ in layout}
    checks = [('context1_cntl', 'context0_cntl', 1), ('context1_base_lo', 'context0_base_lo', 2), ('context1_start_lo', 'context0_start_lo', 2),
              ('context1_end_lo', 'context0_end_lo', 2), ('inv_req1', 'inv_req', 1), ('inv_range1_lo', 'inv_range_lo', 2)]
    for a, b, stride in checks:
        if get[a][2] - get[b][2] != stride:
            fail('%s: %s is not %d after %s' % (ns, a, stride, b))
    # CONTEXT0_CNTL must have the same fields as CONTEXT1_CNTL: the code uses one set for both.
    if get['context0_cntl'][3] != get['context1_cntl'][3]:
        fail('%s: CONTEXT0_CNTL and CONTEXT1_CNTL differ' % ns)
    hubs.append((heading_text, ns, layout))


# --- IH layouts (AmdgpuCore.md 14.3 to 14.6): the registers and fields the IH code uses, one layout per OSSSYS version. Ring 1 and 2
# control registers must carry the fields of ring 0's (one field set serves all three).
IH_ROLES = [
    ('rb_cntl', 'IH_RB_CNTL', ['RB_ENABLE', 'RB_SIZE', 'WPTR_WRITEBACK_ENABLE', 'RB_FULL_DRAIN_ENABLE', 'RB_USED_INT_THRESHOLD',
                               'WPTR_OVERFLOW_ENABLE', 'ENABLE_INTR', 'MC_SNOOP', 'RPTR_REARM', 'MC_RO', 'MC_VMID', 'MC_SPACE',
                               'WPTR_OVERFLOW_CLEAR']),
    ('rb_base', 'IH_RB_BASE', []),
    ('rb_base_hi', 'IH_RB_BASE_HI', []),
    ('rb_rptr', 'IH_RB_RPTR', []),
    ('rb_wptr', 'IH_RB_WPTR', ['RB_OVERFLOW', 'OFFSET']),
    ('rb_wptr_addr_lo', 'IH_RB_WPTR_ADDR_LO', []),
    ('rb_wptr_addr_hi', 'IH_RB_WPTR_ADDR_HI', []),
    ('doorbell_rptr', 'IH_DOORBELL_RPTR', ['OFFSET', 'ENABLE']),
    ('rb_cntl_ring1', 'IH_RB_CNTL_RING1', []),
    ('rb_base_ring1', 'IH_RB_BASE_RING1', []),
    ('rb_base_hi_ring1', 'IH_RB_BASE_HI_RING1', []),
    ('rb_rptr_ring1', 'IH_RB_RPTR_RING1', []),
    ('rb_wptr_ring1', 'IH_RB_WPTR_RING1', []),
    ('doorbell_rptr_ring1', 'IH_DOORBELL_RPTR_RING1', []),
    ('rb_cntl_ring2', 'IH_RB_CNTL_RING2', []),
    ('rb_base_ring2', 'IH_RB_BASE_RING2', []),
    ('rb_base_hi_ring2', 'IH_RB_BASE_HI_RING2', []),
    ('rb_rptr_ring2', 'IH_RB_RPTR_RING2', []),
    ('rb_wptr_ring2', 'IH_RB_WPTR_RING2', []),
    ('doorbell_rptr_ring2', 'IH_DOORBELL_RPTR_RING2', []),
    ('doorbell_retry_cam', 'IH_DOORBELL_RETRY_CAM', ['OFFSET', 'ENABLE']),
    ('retry_int_cam_cntl', 'IH_RETRY_INT_CAM_CNTL', ['CAM_SIZE', 'ENABLE']),
    ('storm_client_list_cntl', 'IH_STORM_CLIENT_LIST_CNTL', ['CLIENT18_IS_STORM_CLIENT']),
    ('int_flood_cntl', 'IH_INT_FLOOD_CNTL', ['FLOOD_CNTL_ENABLE']),
    ('msi_storm_ctrl', 'IH_MSI_STORM_CTRL', ['DELAY']),
    ('ring1_client_cfg_index', 'IH_RING1_CLIENT_CFG_INDEX', ['INDEX']),
    ('ring1_client_cfg_data', 'IH_RING1_CLIENT_CFG_DATA', ['CLIENT_ID', 'SOURCE_ID', 'SOURCE_ID_MATCH_ENABLE']),
    ('cntl2', 'IH_CNTL2', ['SELF_IV_FORCE_WPTR_UPDATE_TIMEOUT', 'SELF_IV_FORCE_WPTR_UPDATE_ENABLE']),
    ('chicken', 'IH_CHICKEN', ['MC_SPACE_GPA_ENABLE']),
]
IH_REQUIRED = ['rb_cntl', 'rb_base', 'rb_base_hi', 'rb_rptr', 'rb_wptr', 'rb_wptr_addr_lo', 'rb_wptr_addr_hi', 'doorbell_rptr']

ih_layouts = []
for heading_text, ns, regs in sections:
    if not ns.startswith('osssys_'):
        continue
    by_name = {r[0]: r for r in regs}
    layout = []
    for role, name, fields in IH_ROLES:
        reg = by_name.get(name)
        if reg is None and role in IH_REQUIRED:
            fail('%s has no %s' % (ns, name))
        values = []
        for f in fields:
            found = None
            if reg:
                for fname, hi, lo in reg[3]:
                    if fname == f:
                        found = (lo, hi - lo + 1)
            if reg and found is None and role in IH_REQUIRED:
                fail('%s: %s has no %s' % (ns, name, f))
            values.append((f, found))
        layout.append((role, reg, values))
    ring0 = {f for f in by_name['IH_RB_CNTL'][3]}
    for other in ('IH_RB_CNTL_RING1', 'IH_RB_CNTL_RING2'):
        if other in by_name and not ring0 >= {f for f in by_name[other][3]}:
            fail('%s: %s fields differ from IH_RB_CNTL' % (ns, other))
        if other in by_name:
            mine = {f[0]: f for f in by_name[other][3]}
            for fname, hi, lo in by_name['IH_RB_CNTL'][3]:
                if fname in mine and mine[fname] != (fname, hi, lo):
                    fail('%s: %s.%s is not where IH_RB_CNTL has it' % (ns, other, fname))
    ih_layouts.append((heading_text, ns, layout))

# --- NBIO layouts (AmdgpuCore.md 6.9 and 7.6): the registers and fields the common NBIO programming uses, one layout per NBIO/NBIF
# version, found by the end of their names (the prefixes BIF_BX0_, BIF_BX_PF1_, GDC0_, RCC_DEV0_EPF0_0_ ... differ between versions). A
# suffix that matches two registers of one section is an error. S2A field names lose their S2A_DOORBELL_PORTn_ prefix.
NBIO_ROLES = [
    ('config_memsize', 'RCC_CONFIG_MEMSIZE', []),
    ('doorbell_aper_en', 'RCC_DOORBELL_APER_EN', ['BIF_DOORBELL_APER_EN']),
    ('interrupt_cntl', 'INTERRUPT_CNTL', ['IH_DUMMY_RD_OVERRIDE', 'IH_REQ_NONSNOOP_EN']),
    ('interrupt_cntl2', 'INTERRUPT_CNTL2', ['IH_DUMMY_RD_ADDR']),
    ('selfring_base_high', 'DOORBELL_SELFRING_GPA_APER_BASE_HIGH', []),
    ('selfring_base_low', 'DOORBELL_SELFRING_GPA_APER_BASE_LOW', []),
    ('selfring_cntl', 'DOORBELL_SELFRING_GPA_APER_CNTL', ['DOORBELL_SELFRING_GPA_APER_EN', 'DOORBELL_SELFRING_GPA_APER_MODE',
                                                          'DOORBELL_SELFRING_GPA_APER_SIZE']),
    ('remap_hdp_mem_flush', 'REMAP_HDP_MEM_FLUSH_CNTL', ['ADDRESS']),
    ('remap_hdp_reg_flush', 'REMAP_HDP_REG_FLUSH_CNTL', ['ADDRESS']),
    ('sdma0_range', 'BIF_SDMA0_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('sdma1_range', 'BIF_SDMA1_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('ih_range', 'BIF_IH_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('mmsch0_range', 'BIF_MMSCH0_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('vcn0_range', 'BIF_VCN0_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('vcn1_range', 'BIF_VCN1_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('csdma_range', 'BIF_CSDMA_DOORBELL_RANGE', ['OFFSET', 'SIZE']),
    ('s2a_entry1', 'S2A_DOORBELL_ENTRY_1_CTRL', ['ENABLE', 'AWID', 'RANGE_OFFSET', 'RANGE_SIZE', 'AWADDR_31_28_VALUE']),
    ('s2a_entry2', 'S2A_DOORBELL_ENTRY_2_CTRL', ['ENABLE', 'AWID', 'RANGE_OFFSET', 'RANGE_SIZE', 'AWADDR_31_28_VALUE']),
]
NBIO_REQUIRED = ['config_memsize', 'interrupt_cntl', 'interrupt_cntl2']


def nbio_field_name(name):
    return re.sub(r'^S2A_DOORBELL_PORT\d_', '', name)


nbio_layouts = []
for heading_text, ns, regs in sections:
    if not (ns.startswith('nbio_') or ns.startswith('nbif_')):
        continue
    layout = []
    for role, suffix, fields in NBIO_ROLES:
        matches = [r for r in regs if r[0] == suffix or r[0].endswith('_' + suffix)]
        if len(matches) > 1:
            fail('%s: %s matches %s' % (ns, suffix, ', '.join(m[0] for m in matches)))
        reg = matches[0] if matches else None
        if reg is None and role in NBIO_REQUIRED:
            fail('%s has no %s' % (ns, suffix))
        values = []
        for f in fields:
            found = None
            if reg:
                for fname, hi, lo in reg[3]:
                    if nbio_field_name(fname) == f:
                        found = (lo, hi - lo + 1)
                if found is None:
                    fail('%s: %s has no %s' % (ns, reg[0], f))
            values.append((f, found))
        layout.append((role, reg, values))
    nbio_layouts.append((heading_text, ns, layout))

# --- emit ----------------------------------------------------------------------------------------------------------------------------
out = [LICENSE, '',
       '// The registers of the common blocks of an amdgpu-generation device: every register and field of',
       '// docs/Hardware/AMD/AmdgpuCore.Registers.md, the interrupt client IDs, and one HubLayout per VM hub version. Generated from that file by',
       '// generate_registers.py beside this one, so that the two cannot drift: change the document and generate again; do not edit this file.',
       '//',
       '// A register is a segment index and a 32-bit word offset inside that segment of its IP; the MMIO byte address is',
       '// 4 * (segment_base[IP][instance][segment] + offset) (AmdgpuCore.md 5.1, soc15_register_byte() in AmdCoreRegisters.hpp).',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/Driver/RegisterSpace.hpp"',
       '',
       'namespace hardware::amd_core::reg {',
       '',
       'using Field = driver::RegisterField;',
       'inline constexpr uint32_t kAbsent = 0xFFFFFFFFu;',
       'struct Reg {',
       '  uint8_t segment = 0;',
       '  uint32_t offset = kAbsent;',
       '  constexpr bool present() const { return offset != kAbsent; }',
       '};',
       '']
register_count = 0
field_count = 0
for heading_text, ns, regs in sections:
    out.append('// --- %s' % heading_text)
    out.append('namespace %s {' % ns)
    for name, seg, offset, fields in regs:
        out.append('inline constexpr Reg k%s{%d, 0x%04X};' % (pascal(name), seg, offset))
        register_count += 1
        seen = set()
        for fname, hi, lo in fields:
            ident = 'k%s_%s' % (pascal(name), pascal(fname))
            if ident in seen:
                fail('duplicate field %s' % ident)
            seen.add(ident)
            out.append('inline constexpr Field %s{%d, %d};' % (ident, lo, hi - lo + 1))
            field_count += 1
    out.append('}  // namespace %s' % ns)
    out.append('')

for heading_text, ns, values in clients:
    out.append('// --- Interrupt client IDs, %s' % heading_text.replace('`', ''))
    out.append('namespace %s {' % ns)
    seen = set()
    for name, value in values:
        short = re.sub(r'^SOC(?:15|21|_V\d_\d|_v\d_\d)_IH_CLIENTID_', '', name, flags=re.IGNORECASE)
        ident = 'k' + pascal(short)
        if ident in seen:
            ident = 'k' + pascal(name)
        seen.add(ident)
        out.append('inline constexpr uint8_t %s = 0x%02X;' % (ident, value))
    out.append('}  // namespace %s' % ns)
    out.append('')

out.append('// The registers and fields of one VM hub that the common code of AmdgpuCore.md 9.6 (init), 9.7 (TLB flush) and 9.9 (fault status) uses,')
out.append('// under their names without the hub prefix. An absent register has offset kAbsent, an absent field {0, 0} (writes nothing).')
out.append('// Per-context and per-engine registers are given for context or engine 0 (and 1, which fixes the stride the generator checked).')
out.append('struct HubLayout {')
out.append('  const char* name;')
for role, names, fields in ROLES:
    out.append('  Reg %s;' % role)
    for f in fields:
        out.append('  Field %s_%s;' % (role, f.lower()))
out.append('};')
out.append('')
for heading_text, ns, layout in hubs:
    kind, _, version = ns.partition('_')
    out.append('inline constexpr HubLayout k%s%s = {' % (kind.capitalize(), version))
    out.append('    "%s",' % ns)
    for role, reg, values in layout:
        out.append('    %s,' % ('Reg{%d, 0x%04X}' % (reg[1], reg[2]) if reg else 'Reg{}'))
        for f, found in values:
            out.append('    %s,' % ('Field{%d, %d}' % found if found else 'Field{}'))
    out.append('};')
out.append('')
out.append('// The registers and fields of one interrupt handler (OSSSYS) version that AmdgpuCore.md 14.3 to 14.6 use. Ring 1 and 2 control')
out.append('// registers use the fields of IH_RB_CNTL (the generator checked that they sit at the same bits). Absent: kAbsent / {0, 0}.')
out.append('struct IhLayout {')
out.append('  const char* name;')
for role, name, fields in IH_ROLES:
    out.append('  Reg %s;' % role)
    for f in fields:
        out.append('  Field %s_%s;' % (role, f.lower()))
out.append('};')
out.append('')
for heading_text, ns, layout in ih_layouts:
    out.append('inline constexpr IhLayout kIh%s = {' % pascal(ns))
    out.append('    "%s",' % ns)
    for role, reg, values in layout:
        out.append('    %s,' % ('Reg{%d, 0x%04X}' % (reg[1], reg[2]) if reg else 'Reg{}'))
        for f, found in values:
            out.append('    %s,' % ('Field{%d, %d}' % found if found else 'Field{}'))
    out.append('};')
out.append('')
out.append('// The registers and fields of one NBIO/NBIF version that the common NBIO programming of AmdgpuCore.md 6.9 and 7.6 uses. Absent:')
out.append('// kAbsent / {0, 0}. S2A fields are those of entry 1 and 2 without their S2A_DOORBELL_PORTn_ prefix.')
out.append('struct NbioLayout {')
out.append('  const char* name;')
for role, suffix, fields in NBIO_ROLES:
    out.append('  Reg %s;' % role)
    for f in fields:
        out.append('  Field %s_%s;' % (role, f.lower()))
out.append('};')
out.append('')
for heading_text, ns, layout in nbio_layouts:
    out.append('inline constexpr NbioLayout k%s = {' % pascal(ns))
    out.append('    "%s",' % ns)
    for role, reg, values in layout:
        out.append('    %s,' % ('Reg{%d, 0x%04X}' % (reg[1], reg[2]) if reg else 'Reg{}'))
        for f, found in values:
            out.append('    %s,' % ('Field{%d, %d}' % found if found else 'Field{}'))
    out.append('};')
out.append('')
out.append('inline constexpr uint32_t kRegisterCount = %d;' % register_count)
out.append('inline constexpr uint32_t kFieldCount = %d;' % field_count)
out.append('')
out.append('}  // namespace hardware::amd_core::reg')
out.append('')
open(os.path.join(here, 'AmdCoreRegisterTables.hpp'), 'w').write('\n'.join(out))
print('AmdCoreRegisterTables.hpp: %d sections, %d registers, %d fields, %d client tables, %d hub layouts, %d IH layouts, %d NBIO layouts' %
      (len(sections), register_count, field_count, len(clients), len(hubs), len(ih_layouts), len(nbio_layouts)))
