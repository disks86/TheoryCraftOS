#!/usr/bin/env python3
# Writes IntelXeHpgWorkaroundTables.hpp from docs/Hardware/Intel/XeHPG.Workarounds.md, resolving register and field names through
# docs/Hardware/Intel/XeHPG.Registers.md (read with generate_registers.py's parser). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_workarounds.py
#
# What is read:
#  - Section 1 (the xe driver's tables 1.1 to 1.7): every row, in the companion's condition and action syntax (GRAPHICS_VERSION_RANGE,
#    MEDIA_VERSION, PLATFORM, SUBPLATFORM, ENGINE_CLASS, "first render or compute", "even instance", "[per engine]", "not the render class";
#    SET, CLR, FIELD_SET, FIELD_SET_NO_READ_MASK, WHITELIST, `.read_mask = 0`, XE_RTP_NOCHECK). Nothing in section 1 is typed here.
#  - Section 2 (what i915 applies): its rows are prose, so each one is matched below (I915_ROWS) by its workaround, platform and first
#    register cell, and either marked as covered by section 1 (or by code elsewhere: CCS mode, the indirect context batch) or written out in
#    section 1's syntax. Every row of section 2 must be in I915_ROWS and every entry of I915_ROWS must match a row: the generator stops
#    otherwise, so a change of the document cannot be missed.
#  - Section 3 (the 3D headers of the default context) and section 4 (Mesa's workarounds) as data.
#
# Names the register companion lacks are defined in EXTRA_REGISTERS / EXTRA_NAMES with the place in the documents that gives them; the
# four bit positions the documents leave open were looked up once and are listed as open gaps in docs/Hardware/Status/Intel/XeHPG.md.
import importlib.util
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Intel/XeHPG.Workarounds.md')
target = os.path.join(here, 'IntelXeHpgWorkaroundTables.hpp')

spec = importlib.util.spec_from_file_location('xehpg_registers', os.path.join(here, 'generate_registers.py'))
registers_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(registers_module)
registers_module.parse(registers_module.text)
constants = registers_module.constants

STEPPING = {'A0': 0, 'A1': 1, 'B0': 4, 'B1': 5, 'C0': 8}
ENGINE_CLASS = {'RENDER': 0, 'VIDEO_DECODE': 1, 'VIDEO_ENHANCE': 2, 'COPY': 3, 'OTHER': 4, 'COMPUTE': 5}
DIE = {'G10': 1, 'G11': 2, 'G12': 3}


def ctz(v):
    return (v & -v).bit_length() - 1


def reg_field_prep(mask, value):
    return (value << ctz(mask)) & mask


# --- The register companion as a dictionary: name -> offset expression, flags, fields (name -> mask) and values.
registers = {}
all_fields = {}   # field name -> list of masks (for names the companion lists under a neighbouring register)
for kind, payload in registers_module.order:
    if kind != 'register':
        continue
    name = re.sub(r'\(.*\)$', '', payload['name'])
    fields = {}
    for fname, hi, lo in payload['fields']:
        if hi > 31:
            continue
        mask = ((1 << (hi - lo + 1)) - 1) << lo
        fields[fname] = mask
        all_fields.setdefault(fname, set()).add(mask)
    for vname, value in payload['values']:
        v = registers_module.evaluate(value)
        if v is not None:
            fields[vname] = v
            all_fields.setdefault(vname, set()).add(v)
    registers.setdefault(name, {'offset': payload['offset'], 'notes': payload['notes'], 'fields': fields})

# Registers and names the companion does not list, with where the documents give them.
EXTRA_REGISTERS = {
    # Workarounds.md 2.1: DRAW_WATERMARK (0x26c0), bits 9:0.
    'DRAW_WATERMARK': {'offset': '0x26c0', 'notes': '', 'fields': {'VERT_WATERMARK': 0x3FF}},
    # XeHPG.md 5.2: ECOSKPD (base + 0x1d0, masked), bits 12:11 blitter scheduling mode.
    'ECOSKPD': {'offset': 'base + 0x1d0', 'notes': 'masked', 'fields': {'XEHP_BLITTER_SCHEDULING_MODE_MASK': 0x1800}},
    # Workarounds.md 2.2: XELPMP_GSC_MOD_CTRL at 0x38cf30, i.e. 0xcf30 of the media GT (a plain register there), bit 3.
    'XELPMP_GSC_MOD_CTRL': {'offset': '0xcf30', 'notes': '', 'fields': {}},
}
EXTRA_NAMES = {
    # Workarounds.md 2.1: XEHP_FF_MODE2 bits 23:16 (TDS timer) = 4.
    'FF_MODE2_TDS_TIMER_128': reg_field_prep(0x00FF0000, 4),
    # XeHPG.md 5.2: RING_FORCE_TO_NONPRIV bits 29:28, 0 read-write, 1 read only.
    'RING_FORCE_TO_NONPRIV_ACCESS_RD': 1 << 28,
    'RING_FORCE_TO_NONPRIV_ACCESS_RW': 0,
    # Workarounds.md 2.1: VFLSKPD bit 5 (VF prefetch TLB disable).
    'VF_PREFETCH_TLB_DIS': 1 << 5,
    # Workarounds.md 2.3: RT_CTRL bits 6:5 = 2 (512 stack IDs).
    'STACKID_CTRL': 0x60,
    # Workarounds.md 2.3: CACHE_MODE_SS bit 10 (Wa_22014600077).
    'ENABLE_EU_COUNT_FOR_TDL_FLUSH': 1 << 10,
    # Not in the documents (open gaps of the status file): ROW_CHICKEN4 thread arbitration bits 3:2 (round robin after dependency = 2),
    # SAMPLER_MODE "sampler out-of-order disable" bit 3, CACHE_MODE_SS "disable prefetch into instruction cache" bit 3.
    'THREAD_EX_ARB_MODE': 0xC,
    'MTL_DISABLE_SAMPLER_SC_OOO': 1 << 3,
    'DISABLE_PREFETCH_INTO_IC': 1 << 3,
}
for n, r in EXTRA_REGISTERS.items():
    assert n not in registers, n
    registers[n] = r


def lookup_register(reference):
    """`NAME`, `NAME(0)` (engine-relative) or `NAME(CONSTANT)` -> (offset, reg_flags, register)."""
    m = re.match(r'^([A-Z0-9_]+)(?:\(([^)]*)\))?$', reference.strip())
    assert m, reference
    name, argument = m.group(1), m.group(2)
    assert name in registers, 'unknown register %s' % name
    r = registers[name]
    expression = r['offset']
    flags = []
    if 'MCR' in r['notes']:
        flags.append('kWaRegMcr')
    if 'masked' in r['notes']:
        flags.append('kWaRegMasked')
    has_base = re.search(r'\bbase\b', expression) is not None
    if has_base:
        assert argument is not None, reference
        if argument.strip() == '0':
            base = 0
            flags.insert(0, 'kWaRegEngineBase')
        else:
            base = constants[argument.strip()]
        offset = registers_module.evaluate(expression, {'base': base})
    else:
        offset = registers_module.evaluate(expression)
    assert offset is not None, reference
    return offset, flags, r


def value_of(expression, register):
    env = {}
    for fname, masks in all_fields.items():
        if len(masks) == 1:
            env[fname] = next(iter(masks))
    env.update(EXTRA_NAMES)
    env.update(register['fields'])
    env['REG_FIELD_PREP'] = reg_field_prep
    env['__builtins__'] = {}
    try:
        v = eval(expression, env)  # field names, numbers, | and REG_FIELD_PREP from the companion's cells only
    except NameError as error:
        raise SystemExit('generate_workarounds: unknown name in %r (%s)' % (expression, error))
    assert isinstance(v, int), expression
    return v


def split_arguments(text):
    parts, depth, cur = [], 0, ''
    for ch in text:
        if ch == ',' and depth == 0:
            parts.append(cur.strip())
            cur = ''
            continue
        depth += ch == '('
        depth -= ch == ')'
        cur += ch
    if cur.strip():
        parts.append(cur.strip())
    return parts


def parse_action(text, engine_list):
    """One action of the companion's syntax -> dict(offset, reg_flags, clear, set, read_mask, whitelist)."""
    m = re.match(r'^([A-Z_]+)\((.*)\)$', text.strip())
    assert m, text
    verb, args = m.group(1), split_arguments(m.group(2))
    offset, flags, register = lookup_register(args[0])
    check = True
    extra = args[2:] if verb in ('SET', 'CLR', 'WHITELIST') else args[3:]
    for e in extra:
        if e in ('.read_mask = 0', 'XE_RTP_NOCHECK'):
            check = False
        elif e == 'XE_RTP_ACTION_FLAG(ENGINE_BASE)':
            assert 'kWaRegEngineBase' in flags, text
        else:
            raise SystemExit('generate_workarounds: unknown action option %r' % e)
    if verb == 'SET':
        bits = value_of(args[1], register)
        clear, value = bits, bits
    elif verb == 'CLR':
        bits = value_of(args[1], register)
        clear, value = bits, 0
    elif verb in ('FIELD_SET', 'FIELD_SET_NO_READ_MASK'):
        clear, value = value_of(args[1], register), value_of(args[2], register)
        assert value & ~clear == 0, text
        if verb == 'FIELD_SET_NO_READ_MASK':
            check = False
    elif verb == 'WHITELIST':
        access = value_of(args[1], register)
        return {'offset': offset, 'flags': flags, 'clear': 0, 'set': access, 'read_mask': 0, 'whitelist': True}
    else:
        raise SystemExit('generate_workarounds: unknown action %s' % verb)
    if 'kWaRegMasked' in flags:
        assert clear <= 0xFFFF, text
    return {'offset': offset, 'flags': flags, 'clear': clear, 'set': value, 'read_mask': clear if check else 0, 'whitelist': False}


def parse_condition(text):
    c = {'graphics': (0, 0), 'media': (0, 0), 'platform': 'kWaPlatformAny', 'die': 0, 'classes': 0, 'flags': [],
         'stepping_from': 0, 'stepping_before': 0xFF}
    for term in split_arguments(text):
        term = term.strip()
        m = re.match(r'^(GRAPHICS|MEDIA)_VERSION_RANGE\((\d+), (\d+)\)$', term)
        if m:
            c[m.group(1).lower()] = (int(m.group(2)), int(m.group(3)))
            continue
        m = re.match(r'^(GRAPHICS|MEDIA)_VERSION\((\d+)\)$', term)
        if m:
            c[m.group(1).lower()] = (int(m.group(2)), int(m.group(2)))
            continue
        if term == 'PLATFORM(DG2)':
            c['platform'] = 'kWaPlatformDg2'
            continue
        if term == 'PLATFORM(ATSM)':
            c['platform'] = 'kWaPlatformAtsM'
            continue
        m = re.match(r'^SUBPLATFORM\(DG2, (G1[012])\)$', term)
        if m:
            c['platform'] = 'kWaPlatformDg2'
            c['die'] = DIE[m.group(1)]
            continue
        m = re.match(r'^ENGINE_CLASS\(([A-Z_]+)\)( \[per engine\])?$', term)
        if m:
            c['classes'] |= 1 << ENGINE_CLASS[m.group(1)]
            if m.group(2):
                c['flags'].append('kWaPerEngine')
            continue
        m = re.match(r'^even instance( \[per engine\])?$', term)
        if m:
            c['flags'].append('kWaEvenInstance')
            if m.group(1):
                c['flags'].append('kWaPerEngine')
            continue
        if term == 'first render or compute':
            c['flags'].append('kWaFirstRenderCompute')
            continue
        if term == 'not the render class':
            c['flags'].append('kWaNotRenderClass')
            continue
        m = re.match(r'^STEPPING_(FROM|BEFORE)\(([A-C][01])\)$', term)
        if m:
            c['stepping_from' if m.group(1) == 'FROM' else 'stepping_before'] = STEPPING[m.group(2)]
            continue
        raise SystemExit('generate_workarounds: unknown condition term %r' % term)
    return c


SECTION1_LISTS = {'1.1': 'Gt', '1.2': 'Engine', '1.3': 'Context', '1.4': 'Gt', '1.5': 'Engine', '1.6': 'Context', '1.7': 'Whitelist'}

# Section 2: every row, matched by (subsection, workaround cell, platform cell, first register named). The value is a list of
# (list, condition, action) in section 1's syntax for what the row adds beyond section 1, or a string saying where else it is covered.
EARLY_MTL = 'GRAPHICS_VERSION_RANGE(1270, 1271), STEPPING_BEFORE(B0)'   # "early MTL" (Workarounds.md 2, first paragraph)
COVERED = 'section 1'
I915_ROWS = {
    ('2.1', 'tuning', 'DG2, 12.70-12.74', 'CHICKEN_RASTER_2'):
        [('Context', 'GRAPHICS_VERSION_RANGE(1270, 1274), ENGINE_CLASS(RENDER)', 'SET(CHICKEN_RASTER_2, TBIMR_FAST_CLIP)')],
    ('2.1', 'tuning', 'DG2, 12.70-12.74', 'XEHP_L3SQCREG5'): COVERED,
    ('2.1', 'tuning', 'DG2 (also ATS-M)', 'XEHP_FF_MODE2'): COVERED,
    # On DG2 and early MTL the value is loaded from the indirect context batch instead (Wa_16014892111, XeHPG.md 10.5 step 5).
    ('2.1', 'tuning', '12.70-12.74', 'DRAW_WATERMARK'):
        [('Context', 'GRAPHICS_VERSION_RANGE(1270, 1271), STEPPING_FROM(B0), ENGINE_CLASS(RENDER)',
          'FIELD_SET(DRAW_WATERMARK, VERT_WATERMARK, 0x3ff)'),
         ('Context', 'GRAPHICS_VERSION(1274), ENGINE_CLASS(RENDER)', 'FIELD_SET(DRAW_WATERMARK, VERT_WATERMARK, 0x3ff)')],
    ('2.1', '16013271637', 'DG2, early MTL', 'XEHP_SLICE_COMMON_ECO_CHICKEN1'):
        [('Context', EARLY_MTL, 'SET(XEHP_SLICE_COMMON_ECO_CHICKEN1, MSC_MSAA_REODER_BUF_BYPASS_DISABLE)')],
    ('2.1', '14014947963', 'DG2, early MTL', 'VF_PREEMPTION'):
        [('Context', EARLY_MTL, 'FIELD_SET(VF_PREEMPTION, PREEMPTION_VERTEX_COUNT, 0x4000)')],
    ('2.1', '18018764978', 'DG2, early MTL', 'XEHP_PSS_MODE2'):
        [('Context', EARLY_MTL, 'SET(XEHP_PSS_MODE2, SCOREBOARD_STALL_FLUSH_CONTROL)')],
    ('2.1', '18019627453', 'early MTL', 'VFLSKPD'): [('Context', EARLY_MTL, 'SET(VFLSKPD, VF_PREFETCH_TLB_DIS)')],
    ('2.1', '18019271663', 'DG2, 12.70-12.74', 'CACHE_MODE_1'): COVERED,
    ('2.1', '14019877138', 'DG2, 12.70-12.74', 'XEHP_PSS_CHICKEN'): COVERED,
    ('2.2', '14011060649', 'DG2', 'VDBOX_CGCTL3F10(base)'): COVERED,
    ('2.2', '22010523718', 'DG2-G10', 'UNSLICE_UNIT_LEVEL_CLKGATE'): COVERED,
    ('2.2', '14011006942', 'DG2-G10', 'SUBSLICE_UNIT_LEVEL_CLKGATE'): COVERED,
    ('2.2', '14014830051', 'DG2, early MTL', 'SARB_CHICKEN1'): [('Gt', EARLY_MTL, 'CLR(SARB_CHICKEN1, COMP_CKN_IN)')],
    ('2.2', '14015795083', 'DG2, early MTL', 'MISCCPCTL'):
        [('Gt', EARLY_MTL, 'CLR(MISCCPCTL, DOP_CLOCK_GATE_RENDER_ENABLE, .read_mask = 0)')],
    ('2.2', '18018781329', 'DG2', None): COVERED,
    ('2.2', '14018575942, 18018781329', '12.70-12.74', 'RENDER_MOD_CTRL'):
        [('Gt', 'GRAPHICS_VERSION_RANGE(1270, 1274)', 'SET(RENDER_MOD_CTRL, FORCE_MISS_FTLB)')],
    ('2.2', '1509235366', 'DG2', 'XEHP_GAMCNTRL_CTRL'): COVERED,
    ('2.2', '14010648519', 'DG2', 'XEHP_L3NODEARBCFG'): [('Gt', 'PLATFORM(DG2)', 'SET(XEHP_L3NODEARBCFG, XEHP_LNESPARE)')],
    ('2.2', '22016670082', '12.70-12.74, media 13.00', 'SQCNT1'): COVERED,
    ('2.2', '16021867713', 'media 13.00', 'VDBOX_CGCTL3F1C(base)'): COVERED,
    ('2.2', '14018778641', 'media 13.00', 'XELPMP_GSC_MOD_CTRL'):
        [('Gt', 'MEDIA_VERSION(1300)', 'SET(XELPMP_GSC_MOD_CTRL, FORCE_MISS_FTLB)')],
    ('2.2', '14018575942', 'media 13.00', 'XELPMP_VDBX_MOD_CTRL'):
        [('Gt', 'MEDIA_VERSION(1300)', 'SET(XELPMP_VDBX_MOD_CTRL, FORCE_MISS_FTLB)')],
    ('2.2', 'tuning', 'DG2, 12.70-12.74', 'XEHP_L3SCQREG7'):
        [('Gt', 'GRAPHICS_VERSION_RANGE(1270, 1274)', 'SET(XEHP_L3SCQREG7, BLEND_FILL_CACHING_OPT_DIS)'),
         ('Gt', 'GRAPHICS_VERSION_RANGE(1270, 1274)', 'SET(XEHP_SQCM, EN_32B_ACCESS)')],
    ('2.3', 'tuning', 'all', 'RT_CTRL'):
        [('Engine', 'GRAPHICS_VERSION_RANGE(1255, 1274), first render or compute',
          'FIELD_SET(RT_CTRL, STACKID_CTRL, REG_FIELD_PREP(STACKID_CTRL, 2))')],
    ('2.3', 'tuning', 'all, render', 'SAMPLER_MODE'): COVERED,
    ('2.3', 'tuning', 'ATS-M', 'ROW_CHICKEN4'):
        [('Engine', 'PLATFORM(ATSM), first render or compute',
          'FIELD_SET(ROW_CHICKEN4, THREAD_EX_ARB_MODE, REG_FIELD_PREP(THREAD_EX_ARB_MODE, 2))')],
    ('2.3', '14017856879', '12.70 from B0, 12.71 from B0, 12.74', 'ROW_CHICKEN3'): COVERED,
    ('2.3', '14020495402', 'same', 'ROW_CHICKEN2'): COVERED,
    ('2.3', '14017066071, 14017654203', 'early MTL', 'SAMPLER_MODE'):
        [('Engine', EARLY_MTL + ', ENGINE_CLASS(RENDER)', 'SET(SAMPLER_MODE, MTL_DISABLE_SAMPLER_SC_OOO)')],
    ('2.3', '22015279794', '12.71 A0 to before B0', 'CACHE_MODE_SS'):
        [('Engine', 'GRAPHICS_VERSION(1271), STEPPING_BEFORE(B0), first render or compute', 'SET(CACHE_MODE_SS, DISABLE_PREFETCH_INTO_IC)')],
    ('2.3', '22013037850', 'DG2, early MTL', 'LSC_CHICKEN_BIT_0_UDW'):
        [('Engine', EARLY_MTL + ', first render or compute', 'SET(LSC_CHICKEN_BIT_0_UDW, DISABLE_128B_EVICTION_COMMAND_UDW)')],
    ('2.3', '18017747507', 'DG2, early MTL', 'VFG_PREEMPTION_CHICKEN'):
        [('Engine', EARLY_MTL + ', first render or compute', 'SET(VFG_PREEMPTION_CHICKEN, POLYGON_TRIFAN_LINELOOP_DISABLE)')],
    ('2.3', '22014226127', 'DG2, early MTL', 'LSC_CHICKEN_BIT_0'):
        [('Engine', EARLY_MTL + ', first render or compute', 'SET(LSC_CHICKEN_BIT_0, DISABLE_D8_D16_COASLESCE)')],
    ('2.3', '14015227452', 'DG2', None): COVERED,
    ('2.3', '16011620976, 22015475538', 'DG2', None): COVERED,
    ('2.3', '18028616096', 'DG2', None): COVERED,
    ('2.3', '22012826095, 22013059131', 'DG2-G11', None): COVERED,
    ('2.3', '22012654132', 'DG2-G11', None): COVERED,
    ('2.3', '22014600077', 'early MTL, render', None):
        [('Engine', EARLY_MTL + ', ENGINE_CLASS(RENDER)', 'SET(CACHE_MODE_SS, ENABLE_EU_COUNT_FOR_TDL_FLUSH)')],
    ('2.3', '1509727124', 'DG2, early MTL, render', None):
        [('Engine', EARLY_MTL + ', ENGINE_CLASS(RENDER)', 'SET(SAMPLER_MODE, SC_DISABLE_POWER_OPTIMIZATION_EBB)')],
    ('2.3', '22012856258', 'DG2, 12.70 A0 to before B0, render', None):
        [('Engine', 'GRAPHICS_VERSION(1270), STEPPING_BEFORE(B0), ENGINE_CLASS(RENDER)', 'SET(ROW_CHICKEN2, DISABLE_READ_SUPPRESSION)')],
    ('2.3', '22010960976, 14013347512', 'DG2, render', 'XEHP_HDC_CHICKEN0'): COVERED,
    ('2.3', '14015150844', 'DG2, 12.70-12.71, render', 'XEHP_HDC_CHICKEN0'): COVERED,
    ('2.3', '18019627453', 'DG2, render', 'CS_DEBUG_MODE1'): COVERED,
    ('2.3', '16018031267, 16018063123', '12.55 to 12.71, copy engine', 'ECOSKPD(base)'):
        [('Engine', 'GRAPHICS_VERSION_RANGE(1255, 1271), ENGINE_CLASS(COPY)',
          'FIELD_SET(ECOSKPD(0), XEHP_BLITTER_SCHEDULING_MODE_MASK, REG_FIELD_PREP(XEHP_BLITTER_SCHEDULING_MODE_MASK, 1))')],
    # RCU_MODE and CCS_MODE are written by the CCS mode code (XeHPG.md 10.6), IntelXeHpgEngines.cpp.
    ('2.3', '14019159160, 16019325821', 'DG2', 'RCU_MODE'): 'IntelXeHpgEngines (CCS mode)',
}
# The whitelist paragraph under 2.3 (read-write on the render engine, every platform of the family).
I915_WHITELIST = [
    ('Whitelist', 'GRAPHICS_VERSION_RANGE(1255, 1274), ENGINE_CLASS(RENDER)',
     'WHITELIST(XEHP_COMMON_SLICE_CHICKEN3, RING_FORCE_TO_NONPRIV_ACCESS_RW)'),
    ('Whitelist', 'GRAPHICS_VERSION_RANGE(1255, 1274), ENGINE_CLASS(RENDER)', 'WHITELIST(COMMON_SLICE_CHICKEN1, RING_FORCE_TO_NONPRIV_ACCESS_RW)'),
]

text = open(source, encoding='utf-8').read()
rules = []
headers = []
user = []
subsection = None
seen_i915 = set()
whitelist_paragraph = False


def cells_of(line):
    """The cells of a table row; a `|` inside backticks belongs to the cell."""
    cells, cur, quoted = [], '', False
    for ch in line.strip()[1:-1]:
        if ch == '`':
            quoted = not quoted
        if ch == '|' and not quoted:
            cells.append(cur.strip())
            cur = ''
            continue
        cur += ch
    cells.append(cur.strip())
    return cells


def add_rule(name, list_name, source_name, condition_text, action_text):
    c = parse_condition(condition_text)
    a = parse_action(action_text, list_name == 'Engine')
    assert a['whitelist'] == (list_name == 'Whitelist'), action_text
    if list_name != 'Whitelist' and a['flags'] and 'kWaRegEngineBase' in a['flags']:
        assert c['classes'] != 0, (name, 'an engine-relative register needs an engine class')
    rules.append((name, list_name, source_name, c, a))


for line in text.splitlines():
    m = re.match(r'^### (\d\.\d) ', line)
    if m:
        subsection = m.group(1)
        continue
    if line.startswith('Whitelisted for user batches on the render engine (i915)'):
        whitelist_paragraph = True
    if not line.startswith('| ') or line.startswith('| Workaround') or line.startswith('| Command') or line.startswith('|---'):
        continue
    cells = cells_of(line)
    if subsection in SECTION1_LISTS:
        name, condition, action = cells[0], cells[1], cells[2]
        for one in action.split('<br>'):
            add_rule(name, SECTION1_LISTS[subsection], 'Xe', condition, one.strip('` '))
    elif subsection in ('2.1', '2.2', '2.3'):
        name, platforms, write = cells[0], cells[1], cells[2]
        m = re.match(r'^(?:per even VCS: |per VCS: |set bit 3 \(force miss FTLB\) in |set bit 3 in )?`([A-Z0-9_()a-z]+)`', write)
        first = m.group(1) if m else None
        key = (subsection, name, platforms, first)
        if key not in I915_ROWS:
            key = (subsection, name, platforms, None)
        if key not in I915_ROWS:
            raise SystemExit('generate_workarounds: section %s row %r / %r / %r is not in I915_ROWS' % (subsection, name, platforms, first))
        assert key not in seen_i915, key
        seen_i915.add(key)
        entry = I915_ROWS[key]
        if isinstance(entry, list):
            for list_name, condition, action in entry:
                add_rule(name, list_name, 'I915', condition, action)
    if line.startswith('| `3DSTATE'):
        headers.append((cells[0].strip('`'), int(cells[1])))

missing = set(I915_ROWS) - seen_i915
if missing:
    raise SystemExit('generate_workarounds: I915_ROWS entries without a row in the document: %r' % sorted(missing))
assert whitelist_paragraph, 'the i915 whitelist paragraph of section 2.3 is gone'
for list_name, condition, action in I915_WHITELIST:
    add_rule('whitelist (i915)', list_name, 'I915', condition, action)

# Section 4: Mesa's table.
MESA = {'DG2_G10': 'kMesaDg2G10', 'DG2_G11': 'kMesaDg2G11', 'DG2_G12': 'kMesaDg2G12', 'ATSM_G10': 'kMesaAtsmG10',
        'ATSM_G11': 'kMesaAtsmG11', 'MTL_U': 'kMesaMtlU', 'MTL_H': 'kMesaMtlH', 'ARL_U': 'kMesaArlU', 'ARL_H': 'kMesaArlH'}
in_section4 = False
for line in text.splitlines():
    if line.startswith('## 4. '):
        in_section4 = True
        continue
    if line.startswith('## ') and in_section4:
        break
    if not in_section4 or not line.startswith('| ') or line.startswith('| Workaround') or line.startswith('|---'):
        continue
    cells = cells_of(line)
    wa, platforms, action, used = cells[0], cells[1], cells[2], cells[3]
    bits = []
    early = False
    tokens = platforms.split()
    plain_arl_u = 'ARL_U' in tokens
    for t in tokens:
        if t == 'ARL_U[a0..b0]':
            early = not plain_arl_u
            continue
        bits.append(MESA[t])
    user.append((int(wa), bits, early, action, used.replace('`', '')))

assert len(rules) > 60, len(rules)
assert len(headers) == 50, len(headers)
assert len(user) > 60, len(user)

LICENSE = registers_module.LICENSE


def cstr(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'


lines = [LICENSE, '',
         '// The workaround and tuning rules of docs/Hardware/Intel/XeHPG.Workarounds.md (sections 1 and 2), the 3D headers of the default',
         '// context (section 3) and Mesa\'s workarounds (section 4). Generated by generate_workarounds.py beside this file; do not edit: change',
         '// the document and generate again.',
         '#pragma once',
         '#include <stdint.h>',
         '#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkaroundTypes.hpp"',
         '',
         'namespace hardware::intel_xehpg {',
         '',
         'inline constexpr WaRule kWaRules[] = {']
for name, list_name, source_name, c, a in rules:
    flags = '|'.join(c['flags']) if c['flags'] else '0'
    rflags = '|'.join(a['flags']) if a['flags'] else '0'
    cond = '{%d, %d, %d, %d, %s, %d, 0x%x, %s, %d, 0x%x}' % (c['graphics'][0], c['graphics'][1], c['media'][0], c['media'][1], c['platform'],
                                                         c['die'], c['classes'], flags, c['stepping_from'], c['stepping_before'])
    lines.append('    {%s, WaList::%s, WaSource::%s, %s, 0x%x, %s, 0x%x, 0x%x, 0x%x},' % (
        cstr(name), list_name, source_name, cond, a['offset'], rflags, a['clear'], a['set'], a['read_mask']))
lines += ['};', 'inline constexpr uint32_t kWaRuleCount = sizeof(kWaRules) / sizeof(kWaRules[0]);', '',
          '// Section 3: emitted with all body dwords zero into the batch that initializes the default render context.',
          'inline constexpr DefaultContextHeader kDefaultContextHeaders[] = {']
for command, dwords in headers:
    lines.append('    {%s, %d},' % (cstr(command), dwords))
lines += ['};', 'inline constexpr uint32_t kDefaultContextHeaderCount = %d;' % len(headers), '',
          '// Section 4: what user space does, per Mesa platform.', 'inline constexpr UserWorkaround kUserWorkarounds[] = {']
for wa, bits, early, action, used in user:
    lines.append('    {%dull, %s, %s, %s, %s},' % (wa, '|'.join(bits) if bits else '0', 'true' if early else 'false', cstr(action), cstr(used)))
lines += ['};', 'inline constexpr uint32_t kUserWorkaroundCount = %d;' % len(user), '', '}  // namespace hardware::intel_xehpg', '']
open(target, 'w', encoding='utf-8').write('\n'.join(lines))
print('wrote %s: %d rules, %d context headers, %d user-space workarounds' % (os.path.relpath(target, repo), len(rules), len(headers), len(user)))
sys.exit(0)
