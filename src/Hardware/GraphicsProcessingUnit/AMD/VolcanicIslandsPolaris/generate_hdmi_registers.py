#!/usr/bin/env python3
# Writes AmdPolarisHdmiRegisters.hpp from docs/Hardware/AMD/DisplayCore.RegistersDce.md: the HDMI audio and AVI registers of the DIG
# front end that DisplayCore's register map does not carry (as dword distances from DIG{n}_DIG_FE_CNTL of the same instance), the Azalia
# endpoint index/data pairs, the endpoint (indirect) pin registers and every field the unit writes in them.
#
# The tables are read for DCE 11.2 and then for DCE 10.0 and DCE 11.0 through their "compared with DCE 11.2" sections; generation stops
# when a register is missing on a version, when an instance's distance from DIG_FE_CNTL differs from the others or between versions, or
# when a field the unit writes has another place on a version. So one set of constants is right for DCE 10, 11.0, 11.2 and 11.22.
# Run from anywhere:  python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_hdmi_registers.py
# The output is not to be edited by hand: change the document and generate again.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOC = os.path.join(REPO, 'docs', 'Hardware', 'AMD', 'DisplayCore.RegistersDce.md')
OUT = os.path.join(HERE, 'AmdPolarisHdmiRegisters.hpp')

with open(os.path.join(HERE, 'generate_packets.py')) as f:
    LICENSE = re.search(r"LICENSE = '''(.*?)'''", f.read(), re.S).group(1)

# DIG-relative registers: (constant name, document name, fields).
DIG_REGISTERS = [
    ('AfmtAviInfo0', 'DIG{n}_AFMT_AVI_INFO0', []),
    ('AfmtAviInfo1', 'DIG{n}_AFMT_AVI_INFO1', []),
    ('AfmtAviInfo2', 'DIG{n}_AFMT_AVI_INFO2', []),
    ('AfmtAviInfo3', 'DIG{n}_AFMT_AVI_INFO3', ['AFMT_AVI_INFO_VERSION']),
    ('Afmt60958_0', 'DIG{n}_AFMT_60958_0', ['AFMT_60958_CS_CHANNEL_NUMBER_L']),
    ('Afmt60958_1', 'DIG{n}_AFMT_60958_1', ['AFMT_60958_CS_CHANNEL_NUMBER_R']),
    ('Afmt60958_2', 'DIG{n}_AFMT_60958_2', ['AFMT_60958_CS_CHANNEL_NUMBER_%d' % i for i in range(2, 8)]),
    ('AfmtAudioPacketControl', 'DIG{n}_AFMT_AUDIO_PACKET_CONTROL',
     ['AFMT_AUDIO_SAMPLE_SEND', 'AFMT_RESET_FIFO_WHEN_AUDIO_DIS', 'AFMT_60958_CS_UPDATE']),
    ('AfmtAudioPacketControl2', 'DIG{n}_AFMT_AUDIO_PACKET_CONTROL2', ['AFMT_AUDIO_CHANNEL_ENABLE']),
    ('HdmiAudioPacketControl', 'DIG{n}_HDMI_AUDIO_PACKET_CONTROL', ['HDMI_AUDIO_DELAY_EN', 'HDMI_AUDIO_PACKETS_PER_LINE']),
    ('AfmtInfoframeControl0', 'DIG{n}_AFMT_INFOFRAME_CONTROL0', ['AFMT_AUDIO_INFO_UPDATE']),
]
DIG_BASE = 'DIG{n}_DIG_FE_CNTL'
ENDPOINTS = 8
ENDPOINT_FIELDS = ['AZALIA_ENDPOINT_REG_INDEX']
# Endpoint (indirect) registers: (constant name, document name, instance, fields).
PIN_REGISTERS = [
    ('PinChannelSpeaker', 'ixAZALIA_F{n}_CODEC_PIN_CONTROL_CHANNEL_SPEAKER',
     ['SPEAKER_ALLOCATION', 'HDMI_CONNECTION', 'DP_CONNECTION']),
    ('PinAudioDescriptor0', 'ixAZALIA_F{n}_CODEC_PIN_CONTROL_AUDIO_DESCRIPTOR0',
     ['MAX_CHANNELS', 'SUPPORTED_FREQUENCIES', 'DESCRIPTOR_BYTE_2', 'SUPPORTED_FREQUENCIES_STEREO']),
    ('PinResponseLipsync', 'ixAZALIA_F{n}_CODEC_PIN_CONTROL_RESPONSE_LIPSYNC', ['VIDEO_LIPSYNC', 'AUDIO_LIPSYNC']),
    ('PinHotPlugControl', 'ixAZALIA_F{n}_CODEC_PIN_CONTROL_HOT_PLUG_CONTROL', ['AUDIO_ENABLED']),
    ('PinConfigurationDefault', 'ixAZALIA_F{n}_CODEC_PIN_CONTROL_RESPONSE_CONFIGURATION_DEFAULT', ['PORT_CONNECTIVITY']),
]


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def parse_offsets(text):
    """'0:0x4A00 1:0x4B00' or '0x4A00 + n*0x100' or '0x0025' -> {instance: dword}."""
    text = text.strip()
    pairs = re.findall(r'(\d+):(0x[0-9A-Fa-f]+)', text)
    if pairs:
        return {int(i): int(v, 16) for i, v in pairs}
    m = re.match(r'(0x[0-9A-Fa-f]+)(?:\s*\+\s*n\*(0x[0-9A-Fa-f]+))?$', text)
    if not m:
        raise SystemExit('offset not understood: %r' % text)
    return {0: int(m.group(1), 16)} if m.group(2) is None else {'stride': (int(m.group(1), 16), int(m.group(2), 16))}


def parse_instances(text):
    text = text.strip()
    if not text:
        return [0]
    out = []
    for part in text.split(','):
        if '-' in part:
            a, b = part.split('-')
            out.extend(range(int(a), int(b) + 1))
        else:
            out.append(int(part))
    return out


def parse_fields(text):
    fields = {}
    for m in re.finditer(r'(\w+)\[(\d+)(?::(\d+))?\]', text):
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) is not None else hi
        fields[m.group(1)] = (lo, hi - lo + 1)
    return fields


def row(cells):
    name, offsets, inst, fields = cells[0], cells[1], cells[2], cells[3]
    parsed = parse_offsets(offsets)
    instances = parse_instances(inst)
    if 'stride' in parsed:
        base, stride = parsed['stride']
        parsed = {i: base + i * stride for i in instances}
    elif len(parsed) == 1 and 0 in parsed and len(instances) == 1:
        parsed = {instances[0]: parsed[0]}
    return name, parsed, fields


def read_sections():
    """{version: {name: (offsets or None for 'same', fields or None for 'same')}} plus the removed names."""
    base, diffs, removed = {}, {'10.0': {}, '11.0': {}}, {'10.0': set(), '11.0': set()}
    section, part = None, None
    with open(DOC) as f:
        lines = f.read().split('\n')
    for i, line in enumerate(lines):
        if line.startswith('## '):
            section = '11.2' if line.startswith('## DCE 11.2') else '10.0' if line.startswith('## DCE 10.0') else \
                '11.0' if line.startswith('## DCE 11.0') else None
            part = None
            continue
        if section is None:
            continue
        if line.startswith('### '):
            part = line[4:]
            continue
        if section != '11.2' and part == 'Removed registers' and line and not line.startswith('|'):
            removed[section].update(n.strip() for n in line.split(',') if n.strip())
            continue
        if not line.startswith('| ') or line.startswith('| Register') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) < 4:
            continue
        name, offsets, fields_text = cells[0], cells[1], cells[3]
        if section == '11.2':
            base[name] = (cells, parse_fields(fields_text))
        else:
            entry = diffs[section].setdefault(name, [None, None])
            if part and part.startswith('Offset'):
                entry[0] = cells
            if fields_text != '(same)':
                entry[1] = parse_fields(fields_text)
    return base, diffs, removed


def lookup(base, diffs, removed, version, name):
    if name not in base:
        raise SystemExit('%s is not in the DCE 11.2 table' % name)
    cells, fields = base[name]
    offsets = row(cells)[1]
    if version != '11.2':
        if name in removed[version]:
            raise SystemExit('%s is removed on DCE %s' % (name, version))
        d = diffs[version].get(name)
        if d is not None:
            if d[0] is not None:
                offsets = row(d[0])[1]
            if d[1] is not None:
                fields = d[1]
    return offsets, fields


def main():
    base, diffs, removed = read_sections()
    versions = ['11.2', '10.0', '11.0']
    dig = {}
    for const, name, wanted in DIG_REGISTERS:
        delta, fields_seen = None, None
        for v in versions:
            fe, _ = lookup(base, diffs, removed, v, DIG_BASE)
            offsets, fields = lookup(base, diffs, removed, v, name)
            if sorted(offsets) != sorted(fe):
                raise SystemExit('%s: instances differ from DIG_FE_CNTL on DCE %s' % (name, v))
            for inst, dword in offsets.items():
                d = dword - fe[inst]
                if delta is None:
                    delta = d
                elif d != delta:
                    raise SystemExit('%s: instance %d is %d dwords from DIG_FE_CNTL on DCE %s, others %d' % (name, inst, d, v, delta))
            picked = {f: fields[f] for f in wanted if f in fields}
            if len(picked) != len(wanted):
                raise SystemExit('%s: a field is missing on DCE %s' % (name, v))
            if fields_seen is None:
                fields_seen = picked
            elif picked != fields_seen:
                raise SystemExit('%s: fields differ on DCE %s' % (name, v))
        dig[const] = (name, delta, fields_seen)
    endpoints = {}
    for kind in ('INDEX', 'DATA'):
        values = None
        for v in versions:
            got = []
            for k in range(ENDPOINTS):
                offsets, fields = lookup(base, diffs, removed, v, 'AZF{n}ENDPOINT%d_AZALIA_F0_CODEC_ENDPOINT_%s' % (k, kind))
                got.append(offsets[0])
                if kind == 'INDEX':
                    index_field = fields['AZALIA_ENDPOINT_REG_INDEX']
            if values is None:
                values = got
            elif got != values:
                raise SystemExit('endpoint %s registers differ on DCE %s' % (kind, v))
        endpoints[kind] = values
    pins = {}
    for const, name, wanted in PIN_REGISTERS:
        seen = None
        for v in versions:
            offsets, fields = lookup(base, diffs, removed, v, name)
            picked = (offsets[0], {f: fields[f] for f in wanted})
            if seen is None:
                seen = picked
            elif picked != seen:
                raise SystemExit('%s differs on DCE %s' % (name, v))
        pins[const] = (name, seen[0], seen[1])

    out = [LICENSE.rstrip('\n'), '',
           '// Generated by generate_hdmi_registers.py from docs/Hardware/AMD/DisplayCore.RegistersDce.md (DCE 11.2 and the DCE 10.0 and 11.0',
           '// differences): checked to be the same on DCE 10.0, 11.0, 11.2 and so 11.22. Do not edit.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_polaris::hdmi_registers {', '',
           '// Dword distance of each register from DIG{n}_DIG_FE_CNTL of the same DIG instance (the same for every instance).']
    for const, (name, delta, fields) in dig.items():
        out.append('inline constexpr uint32_t k%sFromDigFe = 0x%02X;   // %s' % (const, delta, name))
    out.append('')
    out.append('// Fields (bit position and width).')
    for const, (name, delta, fields) in dig.items():
        for f, (lo, bits) in fields.items():
            out.append('inline constexpr driver::RegisterField k%s%s{%d, %d};' % (const, pascal(f), lo, bits))
    out.append('')
    out.append('// The Azalia endpoint index / data pairs (absolute dword addresses, endpoints 0..%d).' % (ENDPOINTS - 1))
    out.append('inline constexpr uint32_t kAzaliaEndpoints = %d;' % ENDPOINTS)
    out.append('inline constexpr uint32_t kAzaliaEndpointIndex[kAzaliaEndpoints] = {%s};' %
               ', '.join('0x%04X' % x for x in endpoints['INDEX']))
    out.append('inline constexpr uint32_t kAzaliaEndpointData[kAzaliaEndpoints] = {%s};' %
               ', '.join('0x%04X' % x for x in endpoints['DATA']))
    out.append('inline constexpr driver::RegisterField kAzaliaEndpointRegIndex{%d, %d};' % index_field)
    out.append('')
    out.append('// Endpoint (indirect) registers: index values, and their fields.')
    for const, (name, index, fields) in pins.items():
        out.append('inline constexpr uint32_t k%s = 0x%04X;   // %s' % (const, index, name))
        for f, (lo, bits) in fields.items():
            out.append('inline constexpr driver::RegisterField k%s%s{%d, %d};' % (const, pascal(f), lo, bits))
    out.append('')
    out.append('}  // namespace hardware::amd_polaris::hdmi_registers')
    with open(OUT, 'w') as f:
        f.write('\n'.join(out) + '\n')


if __name__ == '__main__':
    main()
