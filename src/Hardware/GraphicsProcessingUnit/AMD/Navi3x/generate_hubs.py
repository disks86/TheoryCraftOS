#!/usr/bin/env python3
# Writes AmdNavi3xHubTables.hpp beside this script from docs/Hardware/AMD/Navi3x.KernelRegisters.md: for every VM hub of Navi3x.md
# section 9 (GFXHUB 3.0 / 3.0.3 / 11.5.0 through the GC headers 11.0.0 / 11.0.3 / 11.5.0, MMHUB 3.0.0 / 3.0.1 / 3.0.2 / 3.3.0) the
# segment and index of each register the hub sequences use, with a presence flag. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi3x/generate_hubs.py
#
# Rules (the reasons are in the status file, docs/Hardware/Status/AMD/Navi3x.md):
# - GC 11.0.0: the main GC section.
# - GC 11.0.3: the 11.0.3 section where it lists the register (its source list names gfxhub_v3_0_3.c, so a hub register it does not list
#   keeps its 11.0.0 index), else the 11.0.0 entry.
# - GC 11.5.0: the 11.5.0 section only. Its source list does not name gfxhub_v11_5_0.c, so a hub register missing from it has no known
#   index and is absent (the hub code refuses a sequence that needs it). CP_DEBUG keeps the same index in every header.
# - MMHUB: the section of the version; a register the section does not list is absent.
# The fields the hub code takes from reg::gc (the GCVM structs) are checked here to sit at the same bits in every hub that has the
# register, so one set of field constants serves all seven.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.normpath(os.path.join(root, '../../../../..'))
md = open(os.path.join(repo, 'docs/Hardware/AMD/Navi3x.KernelRegisters.md')).read()
LICENCE = open(os.path.join(root, 'AmdNavi3xGc.hpp')).read().split('*/', 1)[0] + '*/'

sections = {}
for chunk in re.split(r'^## ', md, flags=re.M)[1:]:
    title = chunk.split('\n', 1)[0]
    regs = {}
    for line in chunk.split('\n'):
        m = re.match(r'^\| ([A-Z0-9_]+) \| (\d) \| (0x[0-9A-F]+) \|[^|]*\| (.*) \|$', line)
        if m:
            fields = {}
            for f in re.finditer(r'`(\w+)` \[(\d+)(?::(\d+))?\]', m.group(4)):
                hi = int(f.group(2))
                lo = int(f.group(3)) if f.group(3) is not None else hi
                fields[f.group(1)] = (lo, hi - lo + 1)
            regs[m.group(1)] = (int(m.group(2)), int(m.group(3), 16), fields)
    sections[title] = regs


def section(prefix):
    found = [v for k, v in sections.items() if k.startswith(prefix)]
    assert len(found) == 1, prefix
    return found[0]


GC = section('Graphics core (GC 11.0.0 header')
GC3 = section('Graphics core, Navi 32 only')
GC5 = section('Graphics core, GFX11.5 only')

# Role -> the register name after the hub prefix ("VM_" for GCMC/MMMC registers, else the GCVM/MMVM suffix).
ROLES = [
    ('fb_location_base', 'MC_VM_FB_LOCATION_BASE'), ('fb_location_top', 'MC_VM_FB_LOCATION_TOP'), ('fb_offset', 'MC_VM_FB_OFFSET'),
    ('agp_top', 'MC_VM_AGP_TOP'), ('agp_bot', 'MC_VM_AGP_BOT'), ('agp_base', 'MC_VM_AGP_BASE'),
    ('system_aperture_low', 'MC_VM_SYSTEM_APERTURE_LOW_ADDR'), ('system_aperture_high', 'MC_VM_SYSTEM_APERTURE_HIGH_ADDR'),
    ('default_addr_lsb', 'MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB'), ('default_addr_msb', 'MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB'),
    ('l1_tlb_cntl', 'MC_VM_MX_L1_TLB_CNTL'),
    ('l2_cntl', 'VM_L2_CNTL'), ('l2_cntl2', 'VM_L2_CNTL2'), ('l2_cntl3', 'VM_L2_CNTL3'), ('l2_cntl4', 'VM_L2_CNTL4'),
    ('l2_cntl5', 'VM_L2_CNTL5'),
    ('fault_cntl', 'VM_L2_PROTECTION_FAULT_CNTL'), ('fault_cntl2', 'VM_L2_PROTECTION_FAULT_CNTL2'),
    ('fault_status', 'VM_L2_PROTECTION_FAULT_STATUS'),
    ('fault_default_lo', 'VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32'), ('fault_default_hi', 'VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32'),
    ('identity_low_lo', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32'),
    ('identity_low_hi', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32'),
    ('identity_high_lo', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32'),
    ('identity_high_hi', 'VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32'),
    ('identity_offset_lo', 'VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32'),
    ('identity_offset_hi', 'VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32'),
    ('bank_select_reserved_cid2', 'VM_L2_BANK_SELECT_RESERVED_CID2'),
    ('context0_cntl', 'VM_CONTEXT0_CNTL'), ('context1_cntl', 'VM_CONTEXT1_CNTL'), ('contexts_disable', 'VM_CONTEXTS_DISABLE'),
    ('eng0_sem', 'VM_INVALIDATE_ENG0_SEM'), ('eng0_req', 'VM_INVALIDATE_ENG0_REQ'), ('eng1_req', 'VM_INVALIDATE_ENG1_REQ'),
    ('eng0_ack', 'VM_INVALIDATE_ENG0_ACK'),
    ('eng0_range_lo', 'VM_INVALIDATE_ENG0_ADDR_RANGE_LO32'), ('eng0_range_hi', 'VM_INVALIDATE_ENG0_ADDR_RANGE_HI32'),
    ('eng1_range_lo', 'VM_INVALIDATE_ENG1_ADDR_RANGE_LO32'),
    ('context0_base_lo', 'VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32'), ('context0_base_hi', 'VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32'),
    ('context1_base_lo', 'VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32'),
    ('context0_start_lo', 'VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32'), ('context0_start_hi', 'VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32'),
    ('context0_end_lo', 'VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32'), ('context0_end_hi', 'VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32'),
    ('cp_debug', None),
]

# The fields the hub code uses (reg::gc struct name -> field names); checked in every hub that has the register.
USED_FIELDS = {
    'VM_L2_CNTL': ['ENABLE_L2_CACHE', 'ENABLE_L2_FRAGMENT_PROCESSING', 'ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY',
                   'L2_PDE0_CACHE_TAG_GENERATION_MODE', 'PDE_FAULT_CLASSIFICATION', 'CONTEXT1_IDENTITY_ACCESS_MODE',
                   'IDENTITY_MODE_FRAGMENT_SIZE'],
    'VM_L2_CNTL2': ['INVALIDATE_ALL_L1_TLBS', 'INVALIDATE_L2_CACHE'],
    'VM_L2_CNTL3': ['BANK_SELECT', 'L2_CACHE_BIGK_FRAGMENT_SIZE'],
    'VM_L2_CNTL4': ['VMC_TAP_PDE_REQUEST_PHYSICAL', 'VMC_TAP_PTE_REQUEST_PHYSICAL'],
    'VM_L2_CNTL5': ['L2_CACHE_SMALLK_FRAGMENT_SIZE'],
    'MC_VM_MX_L1_TLB_CNTL': ['ENABLE_L1_TLB', 'SYSTEM_ACCESS_MODE', 'SYSTEM_APERTURE_UNMAPPED_ACCESS', 'ENABLE_ADVANCED_DRIVER_MODEL',
                             'ECO_BITS', 'MTYPE'],
    'VM_L2_PROTECTION_FAULT_CNTL': ['CLEAR_PROTECTION_FAULT_STATUS_ADDR', 'RANGE_PROTECTION_FAULT_ENABLE_DEFAULT',
                                    'PDE0_PROTECTION_FAULT_ENABLE_DEFAULT', 'PDE1_PROTECTION_FAULT_ENABLE_DEFAULT',
                                    'PDE2_PROTECTION_FAULT_ENABLE_DEFAULT', 'TRANSLATE_FURTHER_PROTECTION_FAULT_ENABLE_DEFAULT',
                                    'NACK_PROTECTION_FAULT_ENABLE_DEFAULT', 'DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT',
                                    'VALID_PROTECTION_FAULT_ENABLE_DEFAULT', 'READ_PROTECTION_FAULT_ENABLE_DEFAULT',
                                    'WRITE_PROTECTION_FAULT_ENABLE_DEFAULT', 'EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT',
                                    'CRASH_ON_NO_RETRY_FAULT', 'CRASH_ON_RETRY_FAULT'],
    'VM_L2_PROTECTION_FAULT_CNTL2': ['ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY', 'ENABLE_RETRY_FAULT_INTERRUPT'],
    'VM_L2_PROTECTION_FAULT_STATUS': ['MORE_FAULTS', 'WALKER_ERROR', 'PERMISSION_FAULTS', 'MAPPING_ERROR', 'CID', 'RW', 'ATOMIC', 'VMID',
                                      'VF', 'VFID', 'PRT'],
    'VM_CONTEXT0_CNTL': ['ENABLE_CONTEXT', 'PAGE_TABLE_DEPTH', 'RETRY_PERMISSION_OR_INVALID_PAGE_FAULT'],
    'VM_CONTEXT1_CNTL': ['ENABLE_CONTEXT', 'PAGE_TABLE_DEPTH', 'PAGE_TABLE_BLOCK_SIZE', 'RETRY_PERMISSION_OR_INVALID_PAGE_FAULT'] +
                        ['%s_PROTECTION_FAULT_ENABLE_%s' % (k, w) for k in ('RANGE', 'DUMMY_PAGE', 'PDE0', 'VALID', 'READ', 'WRITE',
                                                                            'EXECUTE') for w in ('DEFAULT', 'INTERRUPT')],
    'VM_INVALIDATE_ENG0_REQ': ['PER_VMID_INVALIDATE_REQ', 'FLUSH_TYPE', 'INVALIDATE_L2_PTES', 'INVALIDATE_L2_PDE0', 'INVALIDATE_L2_PDE1',
                               'INVALIDATE_L2_PDE2', 'INVALIDATE_L1_PTES', 'CLEAR_PROTECTION_FAULT_STATUS_ADDR'],
}


def gfx_entry(header, suffix):
    name = 'CP_DEBUG' if suffix is None else 'GC' + suffix
    base = GC.get(name)
    if header == '11.0.0':
        return base
    if header == '11.0.3':
        return GC3.get(name, base)
    if name == 'CP_DEBUG':
        return GC5.get(name, base)
    return GC5.get(name)


HUBS = [
    ('kGfxhub3_0', 'GFXHUB 3.0 (GC 11.0.0 header)', lambda s: gfx_entry('11.0.0', s)),
    ('kGfxhub3_0_3', 'GFXHUB 3.0.3 (GC 11.0.3 header)', lambda s: gfx_entry('11.0.3', s)),
    ('kGfxhub11_5_0', 'GFXHUB 11.5.0 (GC 11.5.0 header)', lambda s: gfx_entry('11.5.0', s)),
]
for version in ('3.0.0', '3.0.1', '3.0.2', '3.3.0'):
    table = section('MMHUB %s' % version)
    HUBS.append(('kMmhub' + version.replace('.', '_'), 'MMHUB %s' % version,
                 (lambda t: (lambda s: None if s is None else t.get('MM' + s)))(table)))

# Field check: every used field sits where the GC 11.0.0 register has it, in every hub that lists the register.
for suffix, names in USED_FIELDS.items():
    reference = GC['GC' + suffix][2]
    for ident, title, get in HUBS:
        entry = get(suffix)
        if entry is None:
            continue
        for n in names:
            assert n in reference, (suffix, n)
            assert entry[2].get(n) == reference[n], (title, suffix, n, entry[2].get(n), reference[n])

out = [LICENCE, '',
       '// The VM hub registers of Navi3x.md section 9 per hub: GFXHUB 3.0 / 3.0.3 / 11.5.0 (GC headers 11.0.0 / 11.0.3 / 11.5.0) and',
       '// MMHUB 3.0.0 / 3.0.1 / 3.0.2 / 3.3.0, from docs/Hardware/AMD/Navi3x.KernelRegisters.md. Generated by generate_hubs.py beside this',
       '// file; do not edit. A register the document gives no index for in that hub is absent (`present` false); the rules are in the',
       '// generator. The field positions are those of the reg::gc GCVM / GCMC structs: the generator checked them in every hub.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"',
       '',
       'namespace hardware::amd_navi3x::reg::hub {',
       '',
       'struct HubReg {',
       '  uint8_t segment;',
       '  uint16_t index;',
       '  bool present;',
       '  constexpr Reg reg() const { return Reg{segment, index}; }',
       '};',
       '',
       'struct HubTable {',
       '  const char* name;']
for role, _ in ROLES:
    out.append('  HubReg %s;' % role)
out.append('};')
out.append('')
for ident, title, get in HUBS:
    out.append('// %s' % title)
    out.append('inline constexpr HubTable %s = {' % ident)
    out.append('    "%s",' % title.split(' (')[0])
    present = 0
    for role, suffix in ROLES:
        entry = get(suffix) if (suffix is not None or ident.startswith('kGfx')) else None
        if entry is None:
            out.append('    {0, 0x0000, false},   // %s' % role)
        else:
            present += 1
            out.append('    {%d, 0x%04X, true},   // %s' % (entry[0], entry[1], role))
    out.append('};')
    out.append('')
    print('%s: %d of %d registers' % (title, present, len(ROLES)))
out += ['}  // namespace hardware::amd_navi3x::reg::hub', '']
open(os.path.join(root, 'AmdNavi3xHubTables.hpp'), 'w').write('\n'.join(out))
