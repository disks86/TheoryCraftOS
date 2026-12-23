#!/usr/bin/env python3
# Writes AmdCoreMesTables.hpp from docs/Hardware/AMD/AmdgpuCore.Mes.md: for MES API v11 (GC 11) and v12 (GC 12) every enumeration, the
# frame constants, every field of every command frame (MESAPI_* unions: byte offset, member size, bit position and width, array count),
# and one MesLayout per API: the frame fields and enumeration values the kernel's MES commands (AmdgpuCore.md 10.9, 10.11) use, absent
# where an API does not have them, so that one encoder serves both.
# Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/generate_mes.py
# The output is checked in; change the document and generate again, never edit the header by hand.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs', 'Hardware', 'AMD', 'AmdgpuCore.Mes.md')).read()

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

FRAME_BYTES = 256


def fail(message):
    sys.stderr.write('generate_mes.py: ' + message + '\n')
    sys.exit(1)


def pascal(name):
    return ''.join(part[:1].upper() + part[1:].lower() for part in re.split(r'[_ .]+', name) if part)


def snake(name):
    s = re.sub(r'[^A-Za-z0-9]+', '_', name).strip('_').lower()
    if s[:1].isdigit():
        s = 'p_' + s
    return s


# --- split into the two APIs, then into ### items -------------------------------------------------------------------------------------
apis = {}
current = None
for line in md.splitlines():
    m = re.match(r'## MES API (v\d+)\s*$', line)
    if m:
        current = m.group(1)
        apis[current] = []
        continue
    if current is not None:
        apis[current].append(line)
if sorted(apis) != ['v11', 'v12']:
    fail('expected the sections "MES API v11" and "MES API v12", found %s' % sorted(apis))


def parse_api(lines):
    enums = {}       # name -> [(member, value)]
    frames = {}      # union name -> [(path, offset, size, type, lo, width)]
    constants = {}   # name -> int
    item = None
    kind = None
    for line in lines:
        m = re.match(r'### (enum|union|struct) `(\w+)`', line)
        if m:
            kind, item = m.group(1), m.group(2)
            if kind == 'enum':
                enums[item] = []
            elif kind == 'union' and item.startswith('MESAPI'):
                frames[item] = []
            continue
        if line.startswith('### '):
            kind, item = None, None
            continue
        m = re.match(r'^`(\w+)` = (\w+)\s*$', line)
        if m:
            constants[m.group(1)] = int(m.group(2), 0)
            continue
        if not line.startswith('|') or line.startswith('|--') or line.startswith('| Name') or line.startswith('| Offset'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if kind is None:
            if len(cells) == 2 and cells[0].startswith('`'):
                constants[cells[0].strip('`')] = int(cells[1].strip('`'), 0)
            continue
        if kind == 'enum':
            if len(cells) != 2:
                fail('enum %s: bad row %r' % (item, line))
            enums[item].append((cells[0].strip('`'), int(cells[1], 0)))
        elif kind == 'union' and item in frames:
            if len(cells) != 5:
                fail('frame %s: bad row %r' % (item, line))
            offset = int(cells[0], 16)
            size = int(cells[1])
            ftype = cells[2]
            path = cells[3].strip('`')
            lo, width = 0, 0
            if cells[4]:
                b = re.match(r'^\[(\d+)(?::(\d+))?\]$', cells[4])
                if not b:
                    fail('frame %s: bad bits %r' % (item, cells[4]))
                hi = int(b.group(1))
                lo = int(b.group(2)) if b.group(2) is not None else hi
                width = hi - lo + 1
                if hi >= 8 * size:
                    fail('frame %s: %s bits beyond its member' % (item, path))
            if offset + size > FRAME_BYTES:
                fail('frame %s: %s beyond the 256-byte frame' % (item, path))
            frames[item].append((path, offset, size, ftype, lo, width))
    return enums, frames, constants


parsed = {api: parse_api(lines) for api, lines in apis.items()}


def frame_key(union):
    return snake(re.sub(r'^MESAPI_+', '', union))


def common_prefix(names):
    prefix = os.path.commonprefix(names)
    cut = prefix.rfind('_')
    return prefix[:cut + 1] if cut >= 0 else ''


def keep_field(path, ftype, width):
    leaf = path.split('.')[-1]
    if path.startswith('header'):
        return False
    if re.match(r'^(struct|union)\b', ftype) and width == 0:
        return False                              # container rows: their members follow
    if leaf.startswith('reserved') or leaf.lower() in ('u32all', 'uint32_t_all', 'uint32_all', 'u64_all', 'all', 'u32all'):
        return False
    return True


def field_tuple(row):
    path, offset, size, ftype, lo, width = row
    count = 1
    a = re.search(r'\[(\d+)\]$', ftype)
    if a:
        count = int(a.group(1))
        if size % count:
            fail('%s: array size %d not a multiple of %d' % (path, size, count))
        size //= count
    if size not in (1, 2, 4, 8):
        fail('%s: member size %d' % (path, size))
    return offset, size, lo, width, count


# --- what the encoders use (AmdCoreMes.cpp) -------------------------------------------------------------------------------------------
STATUS = [('status_addr', 'api_status.api_completion_fence_addr'), ('status_value', 'api_status.api_completion_fence_value')]
USED = {
    'set_hw_resources': STATUS + [(f, f) for f in (
        'vmid_mask_mmhub', 'vmid_mask_gfxhub', 'gds_size', 'paging_vmid', 'compute_hqd_mask', 'gfx_hqd_mask', 'sdma_hqd_mask',
        'aggregated_doorbells', 'g_sch_ctx_gpu_mc_ptr', 'query_status_fence_gpu_mc_ptr', 'gc_base', 'mmhub_base', 'osssys_base',
        'disable_reset', 'use_different_vmid_compute', 'disable_mes_log', 'enable_level_process_quantum_check',
        'enable_reg_active_poll', 'use_rs64mem_for_proc_gang_ctx', 'enable_mes_event_int_logging', 'limit_single_process',
        'unmapped_doorbell_handling', 'oversubscription_timer', 'event_intr_history_gpu_mc_ptr')],
    'set_hw_resources_1': STATUS + [(f, f) for f in (
        'enable_mes_info_ctx', 'mes_info_ctx_mc_addr', 'mes_info_ctx_size', 'cleaner_shader_fence_mc_addr', 'enable_mes_debug_ctx',
        'mes_coop_mode', 'mes_debug_ctx_mc_addr', 'mes_debug_ctx_size', 'mes_kiq_unmap_timeout', 'coop_sch_shared_mc_addr')],
    'add_queue': STATUS + [(f, f) for f in (
        'process_id', 'page_table_base_addr', 'process_va_start', 'process_va_end', 'process_quantum', 'process_context_addr',
        'gang_quantum', 'gang_context_addr', 'inprocess_gang_priority', 'gang_global_priority_level', 'doorbell_offset', 'mqd_addr',
        'wptr_addr', 'queue_type', 'gds_size', 'gws_base', 'gws_size', 'trap_handler_addr', 'tma_addr', 'vm_context_cntl', 'paging',
        'is_tmz_queue', 'is_kfd_process', 'trap_en', 'is_aql_queue', 'skip_process_ctx_clear', 'map_legacy_kq',
        'exclusively_scheduled', 'process_context_array_index', 'gang_context_array_index', 'pipe_id', 'queue_id')],
    'remove_queue': STATUS + [(f, f) for f in (
        'doorbell_offset', 'gang_context_addr', 'unmap_legacy_queue', 'preempt_legacy_gfx_queue', 'remove_queue_after_reset',
        'pipe_id', 'queue_id', 'tf_addr', 'tf_data', 'queue_type', 'gang_context_array_index')],
    'reset': STATUS + [(f, f) for f in (
        'reset_queue_only', 'hang_detect_then_reset', 'hang_detect_only', 'reset_legacy_gfx', 'gang_context_addr', 'doorbell_offset',
        'doorbell_offset_addr', 'queue_type', 'pipe_id_lp', 'queue_id_lp', 'vmid_id_lp', 'mqd_mc_addr_lp', 'doorbell_offset_lp',
        'wptr_addr_lp')],
    'suspend': STATUS + [(f, f) for f in (
        'suspend_all_gangs', 'suspend_all_sdma_gangs', 'gang_context_addr', 'suspend_fence_addr', 'suspend_fence_value',
        'doorbell_offset', 'gang_context_array_index')],
    'resume': STATUS + [(f, f) for f in ('resume_all_gangs', 'gang_context_addr', 'doorbell_offset', 'gang_context_array_index')],
    'query_mes_status': STATUS + [('subopcode', 'subopcode'),
                                  ('proc_ctx_array_size_addr', 'ctx_array_size.proc_ctx_array_size_addr'),
                                  ('gang_ctx_array_size_addr', 'ctx_array_size.gang_ctx_array_size_addr'),
                                  ('healthy_addr', 'healthy_check.healthy_addr')],
    'misc': STATUS + [
        ('opcode', 'opcode'),
        ('write_reg_offset', 'write_reg.reg_offset'), ('write_reg_value', 'write_reg.reg_value'),
        ('read_reg_offset', 'read_reg.reg_offset'), ('read_reg_buffer_addr', 'read_reg.buffer_addr'),
        ('wrm_op', 'wait_reg_mem.op'), ('wrm_reference', 'wait_reg_mem.reference'), ('wrm_mask', 'wait_reg_mem.mask'),
        ('wrm_reg_offset1', 'wait_reg_mem.reg_offset1'), ('wrm_reg_offset2', 'wait_reg_mem.reg_offset2'),
        ('change_config_opcode', 'change_config.opcode'),
        ('change_config_limit_single_process', 'change_config.option.bits.limit_single_process'),
        ('debugger_process_context_addr', 'set_shader_debugger.process_context_addr'),
        ('debugger_single_memop', 'set_shader_debugger.flags.single_memop'),
        ('debugger_single_alu_op', 'set_shader_debugger.flags.single_alu_op'),
        ('debugger_process_ctx_flush', 'set_shader_debugger.flags.process_ctx_flush'),
        ('debugger_spi_gdbg_per_vmid_cntl', 'set_shader_debugger.spi_gdbg_per_vmid_cntl'),
        ('debugger_tcp_watch_cntl', 'set_shader_debugger.tcp_watch_cntl'),
        ('debugger_trap_en', 'set_shader_debugger.trap_en')],
    'update_root_page_table': STATUS + [('page_table_base_addr', 'page_table_base_addr'),
                                        ('process_context_addr', 'process_context_addr')],
    'inv_tlbs': STATUS + [('inv_sel', 'invalidate_tlbs.inv_sel'), ('flush_type', 'invalidate_tlbs.flush_type'),
                          ('inv_sel_id', 'invalidate_tlbs.inv_sel_id'), ('hub_id', 'invalidate_tlbs.hub_id')],
}
# Enumeration values in the layout: (member, enum, entry). Absent entries become kMesAbsentValue.
VALUES = [
    ('op_set_hw_resources', 'MES_SCH_API_OPCODE', 'MES_SCH_API_SET_HW_RSRC'),
    ('op_add_queue', 'MES_SCH_API_OPCODE', 'MES_SCH_API_ADD_QUEUE'),
    ('op_remove_queue', 'MES_SCH_API_OPCODE', 'MES_SCH_API_REMOVE_QUEUE'),
    ('op_suspend', 'MES_SCH_API_OPCODE', 'MES_SCH_API_SUSPEND'),
    ('op_resume', 'MES_SCH_API_OPCODE', 'MES_SCH_API_RESUME'),
    ('op_reset', 'MES_SCH_API_OPCODE', 'MES_SCH_API_RESET'),
    ('op_query_status', 'MES_SCH_API_OPCODE', 'MES_SCH_API_QUERY_SCHEDULER_STATUS'),
    ('op_misc', 'MES_SCH_API_OPCODE', 'MES_SCH_API_MISC'),
    ('op_update_root_page_table', 'MES_SCH_API_OPCODE', 'MES_SCH_API_UPDATE_ROOT_PAGE_TABLE'),
    ('op_set_hw_resources_1', 'MES_SCH_API_OPCODE', 'MES_SCH_API_SET_HW_RSRC_1'),
    ('op_inv_tlbs', 'MES_SCH_API_OPCODE', 'MES_SCH_API_INV_TLBS'),
    ('misc_write_reg', 'MESAPI_MISC_OPCODE', 'MESAPI_MISC__WRITE_REG'),
    ('misc_read_reg', 'MESAPI_MISC_OPCODE', 'MESAPI_MISC__READ_REG'),
    ('misc_wait_reg_mem', 'MESAPI_MISC_OPCODE', 'MESAPI_MISC__WAIT_REG_MEM'),
    ('misc_set_shader_debugger', 'MESAPI_MISC_OPCODE', 'MESAPI_MISC__SET_SHADER_DEBUGGER'),
    ('misc_change_config', 'MESAPI_MISC_OPCODE', 'MESAPI_MISC__CHANGE_CONFIG'),
    ('misc_notify_work_on_unmapped_queue', 'MESAPI_MISC_OPCODE', 'MESAPI_MISC__NOTIFY_WORK_ON_UNMAPPED_QUEUE'),
    ('wrm_wait', 'WRM_OPERATION', 'WRM_OPERATION__WAIT_REG_MEM'),
    ('wrm_write_wait', 'WRM_OPERATION', 'WRM_OPERATION__WR_WAIT_WR_REG'),
    ('query_ctx_array_size', 'MES_API_QUERY_MES_OPCODE', 'MES_API_QUERY_MES__GET_CTX_ARRAY_SIZE'),
    ('query_check_healthy', 'MES_API_QUERY_MES_OPCODE', 'MES_API_QUERY_MES__CHECK_HEALTHY'),
    ('change_config_limit_single_process', 'MESAPI_MISC__CHANGE_CONFIG_OPTION', 'MESAPI_MISC__CHANGE_CONFIG_OPTION_LIMIT_SINGLE_PROCESS'),
    ('queue_gfx', 'MES_QUEUE_TYPE', 'MES_QUEUE_TYPE_GFX'),
    ('queue_compute', 'MES_QUEUE_TYPE', 'MES_QUEUE_TYPE_COMPUTE'),
    ('queue_sdma', 'MES_QUEUE_TYPE', 'MES_QUEUE_TYPE_SDMA'),
    ('queue_scheduler', 'MES_QUEUE_TYPE', 'MES_QUEUE_TYPE_SCHQ'),
    ('hub_gc', 'VM_HUB_TYPE', 'VM_HUB_TYPE_GC'),
    ('hub_mm', 'VM_HUB_TYPE', 'VM_HUB_TYPE_MM'),
    ('priority_low', 'MES_AMD_PRIORITY_LEVEL', 'AMD_PRIORITY_LEVEL_LOW'),
    ('priority_normal', 'MES_AMD_PRIORITY_LEVEL', 'AMD_PRIORITY_LEVEL_NORMAL'),
    ('priority_medium', 'MES_AMD_PRIORITY_LEVEL', 'AMD_PRIORITY_LEVEL_MEDIUM'),
    ('priority_high', 'MES_AMD_PRIORITY_LEVEL', 'AMD_PRIORITY_LEVEL_HIGH'),
    ('priority_realtime', 'MES_AMD_PRIORITY_LEVEL', 'AMD_PRIORITY_LEVEL_REALTIME'),
]
CONSTANTS = [('frame_dwords', 'API_FRAME_SIZE_IN_DWORDS'), ('api_version', 'MES_API_VERSION'),
             ('log_buffer_bytes', 'AMDGPU_MES_LOG_BUFFER_SIZE'), ('api_type_scheduler', 'MES_API_TYPE_SCHEDULER')]

# --- output ---------------------------------------------------------------------------------------------------------------------------
out = [LICENSE, '',
       '// Generated by generate_mes.py from docs/Hardware/AMD/AmdgpuCore.Mes.md. Do not edit: change the document and run the script.',
       '// MES API v11 (GC 11) and v12 (GC 12): enumerations, frame constants, every field of every command frame, and the MesLayout of each.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_core::mes {', '',
       '// One member of a 256-byte frame: byte offset, member size in bytes (1, 2, 4 or 8; 0 = the API does not have it), bit position and',
       '// width inside the member (width 0: the whole member), and the element count of an array member (elements follow each other).',
       'struct MesField {', '  uint16_t offset;', '  uint8_t size;', '  uint8_t lo;', '  uint8_t width;', '  uint8_t count;',
       '  constexpr bool present() const { return size != 0; }', '};',
       'inline constexpr uint32_t kMesAbsentValue = 0xFFFFFFFFu;   // an enumeration entry the API does not have', '']


def emit_field(f):
    return '{0x%03X, %d, %d, %d, %d}' % f


for api in ('v11', 'v12'):
    enums, frames, constants = parsed[api]
    out.append('namespace %s {' % api)
    out.append('')
    for name in sorted(constants):
        out.append('inline constexpr uint32_t k%s = %d;' % (pascal(name), constants[name]))
    out.append('')
    for ename in enums:
        members = enums[ename]
        prefix = common_prefix([m for m, _ in members]) if len(members) > 1 else ''
        out.append('namespace %s {' % snake(ename))
        seen = set()
        for member, value in members:
            short = member[len(prefix):] if prefix else member
            ident = 'k' + pascal(short)
            if ident in seen:
                ident += 'Alias'
            seen.add(ident)
            out.append('inline constexpr uint32_t %s = %d;' % (ident, value))
        out.append('}  // namespace %s' % snake(ename))
    out.append('')
    for union, rows in frames.items():
        out.append('namespace %s {   // %s' % (frame_key(union), union))
        seen = set()
        for row in rows:
            path, offset, size, ftype, lo, width = row
            if not keep_field(path, ftype, width):
                continue
            ident = 'k' + pascal(path)
            if ident in seen:
                fail('%s %s: duplicate field %s' % (api, union, path))
            seen.add(ident)
            out.append('inline constexpr MesField %s{%s};' % (ident, emit_field(field_tuple(row))[1:-1]))
        out.append('}  // namespace %s' % frame_key(union))
    out.append('')
    out.append('}  // namespace %s' % api)
    out.append('')

# MesLayout
out.append('// The fields and values the kernel\'s MES commands use (AmdCoreMes.cpp), per API. A field the API does not have has size 0, an')
out.append('// enumeration entry it does not have is kMesAbsentValue.')
out.append('struct MesLayout {')
out.append('  const char* name;')
for member, _ in CONSTANTS:
    out.append('  uint32_t %s;' % member)
for member, _, _ in VALUES:
    out.append('  uint32_t %s;' % member)
for frame, fields in USED.items():
    out.append('  struct {')
    for member, _ in fields:
        out.append('    MesField %s;' % member)
    out.append('  } %s;' % frame)
out.append('};')
out.append('')

for api in ('v11', 'v12'):
    enums, frames, constants = parsed[api]
    by_key = {frame_key(u): rows for u, rows in frames.items()}
    parts = ['"%s"' % api]
    for member, cname in CONSTANTS:
        if cname in constants:
            parts.append('%d' % constants[cname])
        else:
            found = [v for e in enums.values() for (m, v) in e if m == cname]
            if not found:
                fail('%s: no constant %s' % (api, cname))
            parts.append('%d' % found[0])
    for member, ename, entry in VALUES:
        vals = [v for (m, v) in enums.get(ename, []) if m == entry]
        parts.append(('%d' % vals[0]) if vals else 'kMesAbsentValue')
    for frame, fields in USED.items():
        rows = by_key.get(frame)
        items = []
        for member, path in fields:
            row = None
            if rows is not None:
                for r in rows:
                    if r[0] == path:
                        row = r
                        break
            items.append(emit_field(field_tuple(row)) if row else '{0, 0, 0, 0, 0}')
        parts.append('{' + ', '.join(items) + '}')
    out.append('inline constexpr MesLayout kMesLayout%s{' % api.upper())
    out.append('    ' + ',\n    '.join(parts) + '};')
    out.append('')

out.append('}  // namespace hardware::amd_core::mes')
out.append('')

# Every field the encoders use must be present in at least one API (a typo would otherwise stay absent everywhere).
for frame, fields in USED.items():
    for member, path in fields:
        if not any(any(r[0] == path for r in rows) for api in parsed for u, rows in parsed[api][1].items() if frame_key(u) == frame):
            fail('field %s.%s is in neither API' % (frame, path))

with open(os.path.join(here, 'AmdCoreMesTables.hpp'), 'w') as f:
    f.write('\n'.join(out))
