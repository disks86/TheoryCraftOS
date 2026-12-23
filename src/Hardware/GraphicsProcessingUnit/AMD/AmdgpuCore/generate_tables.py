#!/usr/bin/env python3
# Writes AmdCoreTables.hpp from the companion tables of docs/Hardware/AMD/AmdgpuCore.md: the PCI ID table and the refused IDs
# (AmdgpuCore.PciIds.md), the hardware IDs, the driver IP slots, the fixed IP versions and base addresses of the chips without a
# usable discovery table, and the IP-version-to-implementation tables (AmdgpuCore.IpBlocks.md). Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/generate_tables.py
# The output is checked in; change the documents and generate again, never edit the header by hand.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'AMD')
pci_md = open(os.path.join(docs, 'AmdgpuCore.PciIds.md')).read()
ip_md = open(os.path.join(docs, 'AmdgpuCore.IpBlocks.md')).read()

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
    return ''.join(part.capitalize() for part in re.split(r'[_ ]+', name.lower()) if part)


def section(text, heading):
    start = text.index(heading)
    rest = text[start + len(heading):]
    nxt = re.search(r'\n#{2,4} ', rest)
    return rest[:nxt.start()] if nxt else rest


# --- PCI IDs ------------------------------------------------------------------------------------------------------------------------
FLAG_BITS = {'IS_MOBILITY': 1, 'IS_APU': 2, 'NEED_SWITCHEROO': 4, 'EXP_HW_SUPPORT': 8}
chips = []
pci_entries = []
for line in pci_md.splitlines():
    m = re.match(r'\| ([A-Z0-9_]+) \| ([^|]*?(?:\\\|[^|]*?)*) \| ([0-9A-F ]+) \|$', line)
    if not m or m.group(1) == 'Chip':
        continue
    chip = m.group(1)
    flags = 0
    for flag in m.group(2).replace('\\|', '|').split('|'):
        flag = flag.strip()
        if flag:
            flags |= FLAG_BITS[flag]
    if chip not in chips:
        chips.append(chip)
    for device in m.group(3).split():
        pci_entries.append((int(device, 16), chip, flags))
assert len(chips) == 35, len(chips)
devices = [e[0] for e in pci_entries]
assert len(devices) == len(set(devices)), 'duplicate PCI ID'
pci_entries.sort()

refused_text = pci_md[pci_md.index('## Device IDs the driver refuses'):]
refused_text = refused_text[refused_text.index('):') + 2:]
refused_listed = [int(t, 16) for t in re.findall(r'\b[0-9A-F]{4}\b', refused_text)]
assert len(refused_listed) == 702, len(refused_listed)   # the document's count (one ID, 793F, is listed twice)
refused = sorted(set(refused_listed))
assert not (set(refused) & set(devices)), 'an ID is both driven and refused'

# --- Hardware IDs and driver IP slots -------------------------------------------------------------------------------------------------
hw_ids = []
for line in section(ip_md, '## Hardware IDs (`hw_id` of an IP entry)').splitlines():
    m = re.match(r'\| ([A-Z0-9_]+) \| (\d+) \|$', line)
    if m:
        hw_ids.append((m.group(1), int(m.group(2))))
hw_by_name = dict(hw_ids)
assert len(hw_ids) == 80, len(hw_ids)

slots = []
for line in section(ip_md, '### Driver IP slot to hardware ID').splitlines():
    m = re.match(r'\| ([A-Z0-9_]+) \| ([A-Z0-9_]+) \|$', line)
    if m and m.group(1) != 'Driver':
        slots.append((m.group(1), m.group(2)))
assert len(slots) == 30, len(slots)
# Slots that the fixed base tables name beyond the discovery slots: VCN (its hardware ID is UVD's, 12), RSMU and SDMA4 to SDMA7.
EXTRA_SLOTS = ['VCN', 'RSMU', 'SDMA4', 'SDMA5', 'SDMA6', 'SDMA7']
slot_names = [s for s, _ in slots] + EXTRA_SLOTS


def slot_of(name):
    name = {'DCE': 'DCE'}.get(name, name)
    assert name in slot_names, name
    return 'Ip::k' + pascal(name)


# --- Fixed IP versions and base addresses ---------------------------------------------------------------------------------------------
fixed_rows = []
for line in section(ip_md, '## IP versions of chips without a usable discovery table').splitlines():
    m = re.match(r'\| ([A-Z0-9_]+(?: \([A-Za-z0-9]+\))?) \| (.*?) \|?$', line)
    if not m or m.group(1) == 'Chip':
        continue
    entries = []
    for item in m.group(2).strip(' |').split(';'):
        mm = re.match(r'\s*([A-Z0-9]+)\[(\d+)\] (\d+)\.(\d+)\.(\d+)\s*$', item)
        assert mm, item
        entries.append((mm.group(1), int(mm.group(2)), int(mm.group(3)), int(mm.group(4)), int(mm.group(5))))
    fixed_rows.append((m.group(1), entries))
assert len(fixed_rows) == 8, [r[0] for r in fixed_rows]

BASE_TABLES = [('Vega10', '#### Vega 10 / Vega 12 / Raven'), ('Vega20', '#### Vega 20'), ('Arcturus', '#### Arcturus'),
               ('Aldebaran', '#### Aldebaran'), ('CyanSkillfish', '#### Cyan Skillfish')]
base_tables = {}
for key, heading in BASE_TABLES:
    rows = []
    for line in section(ip_md, heading).splitlines():
        m = re.match(r'\| ([A-Z0-9]+)\[(\d+)\] \| [^|]+ \| ((?:0x[0-9A-F]+ ?)+) \|$', line)
        if m:
            bases = [int(b, 16) for b in m.group(3).split()]
            assert len(bases) <= 6
            rows.append((m.group(1), int(m.group(2)), bases))
    assert rows, key
    base_tables[key] = rows

FIXED_CHIPS = {'VEGA10': ('Vega10', 'Vega10'), 'VEGA12': ('Vega12', 'Vega10'), 'RAVEN (RAVEN2)': ('Raven2', 'Vega10'),
               'RAVEN (other)': ('Raven', 'Vega10'), 'VEGA20': ('Vega20', 'Vega20'), 'ARCTURUS': ('Arcturus', 'Arcturus'),
               'ALDEBARAN': ('Aldebaran', 'Aldebaran'), 'CYAN_SKILLFISH (other)': ('CyanSkillfish', 'CyanSkillfish')}

# --- IP version to implementation -----------------------------------------------------------------------------------------------------
impl_rows = []
impl_text = ip_md[ip_md.index('## IP version to implementation'):]
group = None
for line in impl_text.splitlines():
    m = re.match(r'### `set_(\w+)_ip_blocks`', line)
    if m:
        group = pascal(m.group(1))
        continue
    m = re.match(r'\| ([A-Z0-9]+)\[(\d+)\] \| ([0-9. ]+) \| ([a-z0-9_, ]+) \|$', line)
    if not m or group is None:
        continue
    ip = m.group(1)
    impl = m.group(4).strip()
    # The multimedia table names the VCN rows "VCE[0]" (the generator printed the VCN slot under the VCE name): every implementation
    # that starts with vcn_ is a VCN block, selected by the VCN (hardware ID 12) version.
    if group == 'Mm' and impl.startswith('vcn'):
        ip = 'VCN'
    for version in m.group(3).split():
        major, minor, rev = (int(x) for x in version.split('.'))
        impl_rows.append((group, ip, major, minor, rev, impl))
groups = []
for g, *_ in impl_rows:
    if g not in groups:
        groups.append(g)

# --- Output -----------------------------------------------------------------------------------------------------------------------
out = [LICENSE, '',
       '// Tables of the amdgpu-generation core (docs/Hardware/AMD/AmdgpuCore.md, companions AmdgpuCore.PciIds.md and AmdgpuCore.IpBlocks.md).',
       '// Generated by generate_tables.py beside this file, so that the tables and the documents cannot drift: change the documents and',
       '// generate again; do not edit this file.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_core {', '']
out.append('// The chips of the PCI ID table, plus Unknown and IpDiscovery (a device matched by its class and identified through the discovery table).')
out.append('enum class Chip : uint8_t {')
out.append('  kUnknown,')
for c in chips:
    out.append('  k%s,' % pascal(c))
out.append('  kIpDiscovery,')
out.append('};')
out.append('inline constexpr uint32_t kChipCount = %d;' % (len(chips) + 2))
out.append('inline constexpr const char* kChipNames[kChipCount] = {')
out.append('    "unknown", ' + ', '.join('"%s"' % c.lower() for c in chips) + ', "ip_discovery",')
out.append('};')
out.append('')
out.append('// Flags of a PCI table entry (AmdgpuCore.md 1.2).')
for name, bit in FLAG_BITS.items():
    out.append('inline constexpr uint8_t kPci%s = %d;' % (pascal(name), bit))
out.append('')
out.append('struct PciEntry {')
out.append('  uint16_t device;')
out.append('  Chip chip;')
out.append('  uint8_t flags;')
out.append('};')
out.append('// Every device ID of vendor 0x1002 the driver takes from its table, sorted by device ID (binary search).')
out.append('inline constexpr PciEntry kPciEntries[] = {')
for device, chip, flags in pci_entries:
    out.append('    {0x%04X, Chip::k%s, %d},' % (device, pascal(chip), flags))
out.append('};')
out.append('inline constexpr uint32_t kPciEntryCount = %d;' % len(pci_entries))
out.append('')
out.append('// Device IDs of the older Radeon generation (Mach64 to Northern Islands) that must be refused, sorted (the document lists 702 IDs,')
out.append('// one of them twice).')
out.append('inline constexpr uint16_t kRefusedDevices[] = {')
for i in range(0, len(refused), 16):
    out.append('    ' + ' '.join('0x%04X,' % d for d in refused[i:i + 16]))
out.append('};')
out.append('inline constexpr uint32_t kRefusedDeviceCount = %d;' % len(refused))
out.append('')
out.append('// Hardware IDs (`hw_id` of a discovery IP entry, soc15_hw_ip.h).')
out.append('namespace hwid {')
for name, value in hw_ids:
    out.append('inline constexpr uint16_t k%s = %d;' % (pascal(name), value))
out.append('}  // namespace hwid')
out.append('')
out.append('// The driver\'s per-IP base-address slots: the discovery slots of the companion, then those only the fixed tables name.')
out.append('enum class Ip : uint8_t {')
for s in slot_names:
    out.append('  k%s,' % pascal(s))
out.append('};')
out.append('inline constexpr uint32_t kIpCount = %d;' % len(slot_names))
out.append('inline constexpr const char* kIpNames[kIpCount] = {' + ', '.join('"%s"' % s for s in slot_names) + '};')
out.append('// Which hardware ID fills each slot when the discovery table is walked (several slots may take one ID: NBIO and NBIF both')
out.append('// take NBIF, UVD and VCN both take 12). The extra slots RSMU and SDMA4 to SDMA7 exist only in the fixed tables (0).')
out.append('inline constexpr uint16_t kIpHardwareId[kIpCount] = {')
slot_hw = dict(slots)
for s in slot_names:
    if s in slot_hw:
        out.append('    hwid::k%s,   // %s' % (pascal(slot_hw[s]), s))
    elif s == 'VCN':
        out.append('    hwid::kUvd,   // VCN')
    else:
        out.append('    0,   // %s' % s)
out.append('};')
out.append('')
out.append('// Fixed IP versions (AmdgpuCore.IpBlocks.md "IP versions of chips without a usable discovery table").')
out.append('struct FixedIpVersion {')
out.append('  Ip ip;')
out.append('  uint8_t instance, major, minor, revision;')
out.append('};')
out.append('struct FixedBase {')
out.append('  Ip ip;')
out.append('  uint8_t instance;')
out.append('  uint8_t count;')
out.append('  uint32_t bases[6];   // segment bases in 32-bit words')
out.append('};')
for key, rows in base_tables.items():
    out.append('inline constexpr FixedBase kBases%s[] = {' % key)
    for ip, inst, bases in rows:
        padded = bases + [0] * (6 - len(bases))
        out.append('    {%s, %d, %d, {%s}},' % (slot_of(ip), inst, len(bases), ', '.join('0x%X' % b for b in padded)))
    out.append('};')
out.append('enum class FixedLayout : uint8_t {')
for doc_name, (key, _) in FIXED_CHIPS.items():
    out.append('  k%s,' % key)
out.append('};')
for doc_name, entries in fixed_rows:
    key, _ = FIXED_CHIPS[doc_name]
    out.append('inline constexpr FixedIpVersion kVersions%s[] = {' % key)
    for ip, inst, ma, mi, rv in entries:
        out.append('    {%s, %d, %d, %d, %d},' % (slot_of(ip), inst, ma, mi, rv))
    out.append('};')
out.append('struct FixedChip {')
out.append('  FixedLayout layout;')
out.append('  const FixedIpVersion* versions;')
out.append('  uint32_t version_count;')
out.append('  const FixedBase* bases;')
out.append('  uint32_t base_count;')
out.append('  const char* name;')
out.append('};')
out.append('inline constexpr FixedChip kFixedChips[] = {')
for doc_name, (key, base_key) in FIXED_CHIPS.items():
    out.append('    {FixedLayout::k%s, kVersions%s, sizeof(kVersions%s) / sizeof(kVersions%s[0]), kBases%s, sizeof(kBases%s) / sizeof(kBases%s[0]), "%s"},'
               % (key, key, key, key, base_key, base_key, base_key, doc_name))
out.append('};')
out.append('')
out.append('// IP version to implementation (AmdgpuCore.IpBlocks.md): the block of each IP version a discovery-based device is given.')
out.append('enum class BlockGroup : uint8_t {')
for g in groups:
    out.append('  k%s,' % g)
out.append('};')
out.append('struct ImplementationRow {')
out.append('  BlockGroup group;')
out.append('  Ip ip;')
out.append('  uint32_t version;   // major << 24 | minor << 16 | revision << 8')
out.append('  const char* implementation;')
out.append('};')
out.append('inline constexpr ImplementationRow kImplementations[] = {')
for g, ip, ma, mi, rv, impl in impl_rows:
    out.append('    {BlockGroup::k%s, %s, 0x%08X, "%s"},' % (g, slot_of(ip), (ma << 24) | (mi << 16) | (rv << 8), impl))
out.append('};')
out.append('inline constexpr uint32_t kImplementationCount = %d;' % len(impl_rows))
out.append('')
out.append('}  // namespace hardware::amd_core')
out.append('')
open(os.path.join(here, 'AmdCoreTables.hpp'), 'w').write('\n'.join(out))
print('AmdCoreTables.hpp: %d chips, %d PCI IDs, %d refused, %d hardware IDs, %d slots, %d implementation rows'
      % (len(chips), len(pci_entries), len(refused), len(hw_ids), len(slot_names), len(impl_rows)))
