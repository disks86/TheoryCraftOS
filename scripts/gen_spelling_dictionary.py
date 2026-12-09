#!/usr/bin/env python3
"""Builds the US English word list of the proofing library (src/Proofing/English/EnglishUsWords.cpp).

Host-only developer tool, not part of the OS build; needs no packages. It reads a hunspell dictionary (en_US.dic and
en_US.aff, the SCOWL word list: see src/Proofing/English/LICENSE-SCOWL.txt), applies the affix rules to every stem so the
kernel needs no affix engine, and stores the resulting words as a minimal word graph (a DAWG: a trie whose equal
sub-trees are shared), which is what src/Proofing/WordGraph.hpp reads. It also writes the table that folds accented Latin
letters to ASCII (src/Proofing/LatinFoldTable.inc).

The graph is an array of 32-bit words: a header (kHeaderWords words) and then edges. A node is a run of edges sorted by
their byte, the last of which has kEdgeLast set. An edge is

    bits 0-7    the byte this edge consumes
    bit  8      last edge of its node
    bit  9      a word ends here
    bit  10     that word is never offered as a suggestion (hunspell's NOSUGGEST)
    bit  11     that word is one of the most common words (suggestions prefer it)
    bits 12-31  index of the first edge of the node this edge leads to, 0 for none

Nodes are written children first, so an edge always points below its own index: a reader that checks this once knows
every walk ends.

Usage: scripts/gen_spelling_dictionary.py [--dic FILE] [--aff FILE] [--out DIR]
"""
import argparse
import os
import re
import sys
import unicodedata

MAGIC = 0x47574354  # "TCWG"
VERSION = 1
HEADER_WORDS = 8
EDGE_LAST = 1 << 8
EDGE_WORD = 1 << 9
EDGE_NO_SUGGEST = 1 << 10
EDGE_COMMON = 1 << 11
CHILD_SHIFT = 12
MAX_WORD_BYTES = 47  # WordGraph::kMaxWordBytes

# The most common English words (function words and everyday vocabulary). A misspelling that is one edit away from
# several words is far more often one of these, so the suggestions list them first.
COMMON = """
a about above across act action actually add after again against age ago agree air all almost alone along already also
although always am among amount an and animal another answer any anyone anything appear are area arm around art as ask at
away baby back bad ball bank base be beautiful became because become bed been before began begin behind being believe
below best better between big bit black blue board boat body book both bottom box boy break bring brother brought build
building business but buy by call came can can't car care carry case catch cause center century certain chance change
check child children city class clear close cold color come common company complete could country course cover cut dark
day dead deal decide deep did didn't different do does doesn't dog done don't door down draw dream drive during each
early earth easy eat effect eight either else end enough even evening ever every everyone everything example eye face
fact fall family far farm fast father fear feel feet few field fight figure fill final find fine fire first fish five
floor fly follow food foot for force form found four free friend from front full game gave get girl give go gold gone
good got government great green ground group grow had hair half hand happen happy hard has have he head hear heard heart
heavy held help her here high him himself his history hit hold home hope horse hot hour house how however human hundred
i idea if important in include inside instead interest into is isn't it its it's itself job just keep kept kind knew
know known land language large last late later laugh law lay lead learn least leave left less let letter life light like
line list listen little live long look lost lot love low made main make man many mark matter may maybe me mean meet men
might mile mind minute miss moment money month more morning most mother move much music must my name near need never new
next night no north not note nothing notice now number of off often oh old on once one only open or order other our out
outside over own page paper part party pass past pay people perhaps person picture piece place plan plant play point
possible power present problem product public pull put question quick quite ran reach read ready real really reason
receive red remember rest right river road rock room round rule run said same saw say school sea second see seem seen
sense sentence separate serve set seven several shall she ship short should show side simple since sing sit six size
sleep slow small so some someone something sometimes song soon sound south space speak special spell stand start state
stay step still stood stop story street strong study such sun sure system table take talk tell ten than thank that the
their them then there these they thing think third this those though thought thousand three through time to today
together told too took top toward town travel tree true try turn two under understand until up upon us use usually very
voice wait walk want war was wasn't watch water way we week well went were what when where whether which while white who
whole why will wind window wish with within without woman women won't wonder word work world would write wrong year yes
yet you young your you're
""".split()


# Everyday computing words the SCOWL list of 2011 does not have. An operating system's users write these daily; without them the
# checker underlines half of every technical note. (Words the dictionary has already are skipped.)
EXTRA = """
antivirus API APIs app apps async autocomplete autocorrect backend backends bitmap bitmaps bitrate bitrates blog blogs Bluetooth
boolean booleans bootloader bootloaders changelog changelogs checkbox checkboxes checksum checksums codec codecs config configs CPU
CPUs crypto CSS cybersecurity datacenter datacenters dataset datasets Debian debugger debuggers dropdown dropdowns emoji emojis enum
enums Ethernet executables filename filenames filesystem filesystems firewall firewalls framebuffer framebuffers frontend frontends
GitHub GPU GPUs grayscale hashtag hashtags homepage homepages hostname hostnames HTML HTTP HTTPS initializer initializers iterator
iterators JSON linker linkers Linux localhost login logins malware metadata middleware mutex mutexes namespace namespaces offline ok
parser parsers pathname pathnames PDF PDFs plugin plugins podcast podcasts popup popups precompiled prefetch ransomware readonly
rebase rebased rebases rebasing refactor refactored refactoring refactors reinstall reinstalled reinstalling reinstalls repo repos
runtime runtimes screenshot screenshots selfie selfies smartphone smartphones spellcheck spellchecker spellcheckers spyware stderr
stdin stdout struct structs stylesheet stylesheets subdirectories subdirectory subfolder subfolders sudo symlink symlinks syscall
syscalls timestamp timestamps tokenizer tokenizers toolbar toolbars toolchain toolchains tooltip tooltips touchpad touchpads
touchscreen touchscreens tuple tuples Ubuntu Unicode uninstall uninstalled uninstalling uninstalls unmount unmounted unmounting
unmounts URL URLs USB username usernames UTF webpage webpages wifi wiki wikis workflow workflows XML
""".split()


def parse_aff(path):
    """Returns ({flag: (cross_product, [(strip, add, condition regex)])} for prefixes, the same for suffixes, REP pairs)."""
    prefixes, suffixes, replacements = {}, {}, []
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.split("#")[0].split()
            if len(parts) < 3:
                continue
            kind = parts[0]
            if kind == "REP" and len(parts) == 3:
                replacements.append((parts[1], parts[2].replace("_", " ")))
            elif kind in ("PFX", "SFX"):
                table = prefixes if kind == "PFX" else suffixes
                flag = parts[1]
                if len(parts) == 4 and parts[2] in ("Y", "N"):  # the header line of a flag
                    table[flag] = (parts[2] == "Y", [])
                    continue
                strip = "" if parts[2] == "0" else parts[2]
                add = "" if parts[3] == "0" else parts[3]
                condition = parts[4] if len(parts) > 4 else "."
                if kind == "PFX":
                    pattern = re.compile("^" + ("" if condition == "." else condition))
                else:
                    pattern = re.compile(("" if condition == "." else condition) + "$")
                table[flag][1].append((strip, add, pattern))
    return prefixes, suffixes, replacements


def expand(stem, flags, prefixes, suffixes):
    """Every word hunspell accepts for one dictionary line: the stem, each suffix, each prefix, and prefix+suffix where
    both allow the cross product."""
    words = {stem}
    suffixed = []  # (word, cross product allowed)
    for flag in flags:
        if flag not in suffixes:
            continue
        cross, rules = suffixes[flag]
        for strip, add, pattern in rules:
            if pattern.search(stem) and stem.endswith(strip):
                word = stem[: len(stem) - len(strip)] + add
                words.add(word)
                suffixed.append((word, cross))
    for flag in flags:
        if flag not in prefixes:
            continue
        cross, rules = prefixes[flag]
        for strip, add, pattern in rules:
            if pattern.search(stem) and stem.startswith(strip):
                words.add(add + stem[len(strip):])
                if cross:
                    for word, suffix_cross in suffixed:
                        if suffix_cross:
                            words.add(add + word[len(strip):])
    return words


def read_words(dic, aff):
    prefixes, suffixes, replacements = parse_aff(aff)
    words = {}  # word -> never suggest
    with open(dic, encoding="utf-8") as f:
        lines = f.read().split("\n")[1:]
    for line in lines:
        line = line.strip()
        if not line:
            continue
        stem, _, flags = line.partition("/")
        # The digits are parts of hunspell's ordinal number compounds (1st, 22nd): WordGraph users check numbers themselves.
        if not stem or any(c.isdigit() for c in stem):
            continue
        no_suggest = "!" in flags
        for word in expand(stem, flags, prefixes, suffixes):
            raw = word.encode("utf-8")
            if len(raw) > MAX_WORD_BYTES or any(b < 0x21 or b > 0x7E for b in raw):
                sys.exit(f"word outside the graph's alphabet or too long: {word!r}")
            words[word] = words.get(word, False) or no_suggest
    added = [word for word in EXTRA if word not in words]
    for word in added:
        words[word] = False
    print(f"{len(added)} of {len(EXTRA)} extra words added")
    return words, replacements


def build_graph(words):
    """Returns the edge array (without the header) and the index of the root node."""
    # A plain trie first: node = {byte: [child node, flags]}.
    root = {}
    for word in sorted(words):
        node = root
        raw = word.encode("ascii")
        for i, byte in enumerate(raw):
            entry = node.get(byte)
            if entry is None:
                entry = [{}, 0]
                node[byte] = entry
            if i == len(raw) - 1:
                entry[1] |= EDGE_WORD
                if words[word]:
                    entry[1] |= EDGE_NO_SUGGEST
                if word in COMMON_SET:
                    entry[1] |= EDGE_COMMON
            node = entry[0]

    edges = [0]  # index 0 is "no node": a spare word, so 0 can mean "no children"
    known = {}   # the edges of a node -> where it was written

    def emit(node):
        if not node:
            return 0
        rows = []
        for byte in sorted(node):
            child, flags = node[byte]
            rows.append((byte, flags, emit(child)))
        key = tuple(rows)
        at = known.get(key)
        if at is not None:
            return at
        at = len(edges)
        for i, (byte, flags, child) in enumerate(rows):
            if child >= (1 << (32 - CHILD_SHIFT)):
                sys.exit("the graph has more edges than an edge can address")
            edges.append(byte | flags | (EDGE_LAST if i == len(rows) - 1 else 0) | (child << CHILD_SHIFT))
        known[key] = at
        return at

    sys.setrecursionlimit(10000)
    root_at = emit(root)
    return edges, root_at


def checksum(values):
    """FNV-1a over the words' little-endian bytes (what WordGraph::open computes)."""
    h = 2166136261
    for v in values:
        for shift in (0, 8, 16, 24):
            h = ((h ^ ((v >> shift) & 0xFF)) * 16777619) & 0xFFFFFFFF
    return h


LICENSE_HEADER = """/*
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
"""


def write_words(path, words, replacements):
    edges, root = build_graph(words)
    longest = max(len(w) for w in words)
    header = [MAGIC, VERSION, len(edges), root, len(words), longest, 0, 0]
    header[6] = checksum(edges)
    data = header + edges
    with open(path, "w", encoding="utf-8") as out:
        out.write(LICENSE_HEADER)
        out.write("\n// The US English word list: SCOWL (Spell Checker Oriented Word Lists), Copyright 2000-2011 by Kevin Atkinson, as packaged for\n")
        out.write("// hunspell (en_US), with every affix rule applied. See LICENSE-SCOWL.txt in this folder for the notices that go with it.\n")
        out.write("// GENERATED by scripts/gen_spelling_dictionary.py - do not edit.\n")
        out.write(f"// {len(words)} words, {len(edges)} edges, {len(data) * 4} bytes.\n")
        out.write('#include "Proofing/English/EnglishUsWords.hpp"\n\nnamespace proofing::english {\n\nnamespace {\n')
        out.write(f"constexpr uint32_t kWords[{len(data)}] = {{\n")
        for i in range(0, len(data), 16):
            out.write("  " + ",".join(f"0x{v:x}" for v in data[i:i + 16]) + ",\n")
        out.write("};\n\n")
        out.write("// Spellings that sound alike (hunspell's REP table): a misspelling that becomes a word when one is put in place of the other\n")
        out.write("// is most likely that word.\n")
        out.write(f"constexpr SoundAlike kSoundAlikes[{len(replacements)}] = {{\n")
        for source, target in replacements:
            out.write(f'  {{"{source}", "{target}"}},\n')
        out.write("};\n}  // namespace\n\n")
        out.write("ArrayView<const uint32_t> us_word_graph() { return ArrayView<const uint32_t>(kWords); }\n")
        out.write("ArrayView<const SoundAlike> us_sound_alikes() { return ArrayView<const SoundAlike>(kSoundAlikes); }\n\n")
        out.write("}  // namespace proofing::english\n")
    return len(edges)


def write_fold_table(path):
    """U+00C0..U+017F -> the ASCII letters that stand for it ("" for the two signs in that range that are not letters)."""
    special = {0xC6: "AE", 0xE6: "ae", 0xD0: "D", 0xF0: "d", 0xD8: "O", 0xF8: "o", 0xDE: "Th", 0xFE: "th", 0xDF: "ss",
               0x110: "D", 0x111: "d", 0x126: "H", 0x127: "h", 0x131: "i", 0x132: "IJ", 0x133: "ij", 0x138: "k", 0x13F: "L",
               0x140: "l", 0x141: "L", 0x142: "l", 0x149: "n", 0x14A: "N", 0x14B: "n", 0x152: "OE", 0x153: "oe", 0x166: "T",
               0x167: "t", 0x17F: "s", 0xD7: "", 0xF7: ""}
    with open(path, "w", encoding="utf-8") as out:
        out.write("// GENERATED by scripts/gen_spelling_dictionary.py - do not edit.\n")
        out.write("// The ASCII letters each of U+00C0..U+017F is written with when its accent is dropped (two characters, NUL padded).\n")
        for cp in range(0xC0, 0x180):
            if cp in special:
                text = special[cp]
            else:
                text = "".join(c for c in unicodedata.normalize("NFD", chr(cp)) if ord(c) < 0x80)
                if len(text) != 1 or not text.isalpha():
                    sys.exit(f"no ASCII form for U+{cp:04X}")
            out.write(f'  {{"{text}"}},  // U+{cp:04X}\n')


COMMON_SET = set(COMMON)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--dic", default="/usr/share/hunspell/en_US.dic")
    parser.add_argument("--aff", default="/usr/share/hunspell/en_US.aff")
    parser.add_argument("--out", default=os.path.join(here, "..", "src", "Proofing"))
    args = parser.parse_args()
    words, replacements = read_words(args.dic, args.aff)
    missing = sorted(COMMON_SET - set(words))
    if missing:
        sys.exit(f"common words that are not in the dictionary: {missing}")
    os.makedirs(os.path.join(args.out, "English"), exist_ok=True)
    edges = write_words(os.path.join(args.out, "English", "EnglishUsWords.cpp"), words, replacements)
    write_fold_table(os.path.join(args.out, "LatinFoldTable.inc"))
    print(f"{len(words)} words, {edges} edges")


if __name__ == "__main__":
    main()
