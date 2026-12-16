#!/usr/bin/env python3
"""Makes the tables the PDF reader's fonts need (src/Document/Pdf/Reader/FontNameData.cpp and CMapData.cpp).

  FontNameData.cpp   the encodings of ISO 32000-1 annex D, the Adobe Glyph List (glyph name -> Unicode), the standard strings and charsets of CFF, and the
                     widths of the two symbol fonts every PDF program has to know.
  CMapData.cpp       the predefined character maps of ISO 32000-1 table 118 (character code -> CID) and the CID -> Unicode maps of the four collections, each
                     packed (see pack()) and deflated.

The sources are files of Linux distributions: Ghostscript's Resource/Init (encodings, glyph list), poppler-data (Adobe's CMap resources, BSD licence: see
src/Document/Pdf/Reader/LICENSE-Adobe-CMaps.txt) and the metrics of the URW base 35 fonts. Run it only to make the tables anew:

  scripts/make_pdf_data.py [--ghostscript DIR] [--cmaps DIR] [--metrics DIR]
"""
import argparse, os, re, zlib

# The 391 standard strings of the Compact Font Format (Adobe Technical Note 5176, appendix A), and its predefined charsets and expert encoding (B, C).
CFF_STRINGS = (""".notdef space exclam quotedbl numbersign dollar percent ampersand quoteright parenleft parenright asterisk plus comma hyphen period slash
zero one two three four five six seven eight nine colon semicolon less equal greater question at A B C D E F G H I J K L M N O P Q R S T U V W X Y Z
bracketleft backslash bracketright asciicircum underscore quoteleft a b c d e f g h i j k l m n o p q r s t u v w x y z braceleft bar braceright asciitilde
exclamdown cent sterling fraction yen florin section currency quotesingle quotedblleft guillemotleft guilsinglleft guilsinglright fi fl endash dagger daggerdbl
periodcentered paragraph bullet quotesinglbase quotedblbase quotedblright guillemotright ellipsis perthousand questiondown grave acute circumflex tilde macron
breve dotaccent dieresis ring cedilla hungarumlaut ogonek caron emdash AE ordfeminine Lslash Oslash OE ordmasculine ae dotlessi lslash oslash oe germandbls
onesuperior logicalnot mu trademark Eth onehalf plusminus Thorn onequarter divide brokenbar degree thorn threequarters twosuperior registered minus eth multiply
threesuperior copyright Aacute Acircumflex Adieresis Agrave Aring Atilde Ccedilla Eacute Ecircumflex Edieresis Egrave Iacute Icircumflex Idieresis Igrave Ntilde
Oacute Ocircumflex Odieresis Ograve Otilde Scaron Uacute Ucircumflex Udieresis Ugrave Yacute Ydieresis Zcaron aacute acircumflex adieresis agrave aring atilde
ccedilla eacute ecircumflex edieresis egrave iacute icircumflex idieresis igrave ntilde oacute ocircumflex odieresis ograve otilde scaron uacute ucircumflex
udieresis ugrave yacute ydieresis zcaron exclamsmall Hungarumlautsmall dollaroldstyle dollarsuperior ampersandsmall Acutesmall parenleftsuperior
parenrightsuperior twodotenleader onedotenleader zerooldstyle oneoldstyle twooldstyle threeoldstyle fouroldstyle fiveoldstyle sixoldstyle sevenoldstyle
eightoldstyle nineoldstyle commasuperior threequartersemdash periodsuperior questionsmall asuperior bsuperior centsuperior dsuperior esuperior isuperior lsuperior
msuperior nsuperior osuperior rsuperior ssuperior tsuperior ff ffi ffl parenleftinferior parenrightinferior Circumflexsmall hyphensuperior Gravesmall Asmall
Bsmall Csmall Dsmall Esmall Fsmall Gsmall Hsmall Ismall Jsmall Ksmall Lsmall Msmall Nsmall Osmall Psmall Qsmall Rsmall Ssmall Tsmall Usmall Vsmall Wsmall Xsmall
Ysmall Zsmall colonmonetary onefitted rupiah Tildesmall exclamdownsmall centoldstyle Lslashsmall Scaronsmall Zcaronsmall Dieresissmall Brevesmall Caronsmall
Dotaccentsmall Macronsmall figuredash hypheninferior Ogoneksmall Ringsmall Cedillasmall questiondownsmall oneeighth threeeighths fiveeighths seveneighths onethird
twothirds zerosuperior foursuperior fivesuperior sixsuperior sevensuperior eightsuperior ninesuperior zeroinferior oneinferior twoinferior threeinferior
fourinferior fiveinferior sixinferior seveninferior eightinferior nineinferior centinferior dollarinferior periodinferior commainferior Agravesmall Aacutesmall
Acircumflexsmall Atildesmall Adieresissmall Aringsmall AEsmall Ccedillasmall Egravesmall Eacutesmall Ecircumflexsmall Edieresissmall Igravesmall Iacutesmall
Icircumflexsmall Idieresissmall Ethsmall Ntildesmall Ogravesmall Oacutesmall Ocircumflexsmall Otildesmall Odieresissmall OEsmall Oslashsmall Ugravesmall
Uacutesmall Ucircumflexsmall Udieresissmall Yacutesmall Thornsmall Ydieresissmall 001.000 001.001 001.002 001.003 Black Bold Book Light Medium Regular Roman
Semibold""").split()
def r(*parts):
    out = []
    for p in parts: out += list(range(p[0], p[1] + 1)) if isinstance(p, tuple) else [p]
    return out
CFF_EXPERT = r(0, 1, (229, 238), 13, 14, 15, 99, (239, 248), 27, 28, (249, 266), 109, 110, (267, 318), 158, 155, 163, (319, 326), 150, 164, 169, (327, 378))
CFF_EXPERT_SUBSET = r(0, 1, 231, 232, (235, 238), 13, 14, 15, 99, (239, 248), 27, 28, (249, 251), (253, 266), 109, 110, (267, 270), 272, (300, 302), 305, 314, 315,
                      158, 155, 163, (320, 326), 150, 164, 169, (327, 346))
# The expert encoding as codes 32.. (0: none)
CFF_EXPERT_ENCODING = [0] * 32 + r(1, 229, 230, 0, (231, 238), 13, 14, 15, 99, (239, 248), 27, 28, (249, 252), 0, (253, 257), 0, 0, 0, 258, 0, 0, (259, 262), 0, 0, (263, 265), 0,
                                  266, 109, 110, (267, 269), 0, (270, 303)) + [0] * 34 + \
    r((304, 306), 0, 0, (307, 311), 0, 312, 0, 0, 313, 0, 0, 314, 315, 0, 0, (316, 318), 0, 0, 0, 158, 155, 163, (319, 325), 0, 0, 326, 150, 164, 169, (327, 378))

PREDEFINED = {
    "Adobe-GB1": "GB-EUC GBpc-EUC GBK-EUC GBKp-EUC GBK2K UniGB-UCS2 UniGB-UTF16",
    "Adobe-CNS1": "B5pc HKscs-B5 ETen-B5 ETenms-B5 CNS-EUC UniCNS-UCS2 UniCNS-UTF16",
    "Adobe-Japan1": "83pv-RKSJ 90ms-RKSJ 90msp-RKSJ 90pv-RKSJ Add-RKSJ EUC Ext-RKSJ UniJIS-UCS2 UniJIS-UCS2-HW UniJIS-UTF16 UniJIS2004-UTF16",
    "Adobe-Korea1": "KSC-EUC KSCms-UHC KSCms-UHC-HW KSCpc-EUC UniKS-UCS2 UniKS-UTF16",
}
COLLECTIONS = ["Adobe-GB1", "Adobe-CNS1", "Adobe-Japan1", "Adobe-Korea1"]


def strip(text): return re.sub(r"%.*", "", text)


def read_encodings(init):
    """The encoding vectors of Ghostscript's PostScript: names, and 'OtherEncoding first count getinterval aload pop' for parts of another one."""
    done = {}
    for key, file in (("StandardEncoding", "gs_std_e.ps"), ("ISOLatin1Encoding", "gs_il1_e.ps"), ("WinAnsiEncoding", "gs_wan_e.ps"), ("MacRomanEncoding", "gs_mro_e.ps"),
                      ("MacExpertEncoding", "gs_mex_e.ps"), ("SymbolEncoding", "gs_sym_e.ps"), ("DingbatsEncoding", "gs_dbt_e.ps")):
        text = strip(open(os.path.join(init, file)).read())
        text = text[text.index("/" + key) + len(key) + 1:]
        names = []
        for m in re.finditer(r"(\w+Encoding)\s+(\d+)\s+(\d+)\s+getinterval|/([\w.]+)", text):
            if len(names) >= 256: break
            if m.group(1): names += done[m.group(1)][int(m.group(2)):int(m.group(2)) + int(m.group(3))]
            else: names.append(m.group(4))
        assert len(names) == 256, (key, len(names))
        done[key] = names
    return done


def read_glyph_list(init):
    text = strip(open(os.path.join(init, "gs_agl.ps")).read())
    text = text[text.index("/AdobeGlyphList"):]
    out = {}
    for name, code in re.findall(r"/(\w+)\s+16#([0-9A-Fa-f]+)\s*\n", text): out.setdefault(name, int(code, 16))
    # The Symbol font's own variants and bracket pieces, which the list puts in Adobe's private area: what Unicode has for them.
    out.update(radicalex=0x203E, arrowvertex=0x2502, arrowhorizex=0x2500, registersans=0xAE, copyrightsans=0xA9, trademarksans=0x2122, registerserif=0xAE,
               copyrightserif=0xA9, trademarkserif=0x2122)
    for i, name in enumerate("parenlefttp parenleftex parenleftbt bracketlefttp bracketleftex bracketleftbt bracelefttp braceleftmid braceleftbt braceex "
                             "integralex".split()): out[name] = [0x239B, 0x239C, 0x239D, 0x23A1, 0x23A2, 0x23A3, 0x23A7, 0x23A8, 0x23A9, 0x23AA, 0x23AE][i]
    for i, name in enumerate("parenrighttp parenrightex parenrightbt bracketrighttp bracketrightex bracketrightbt bracerighttp bracerightmid bracerightbt".split()):
        out[name] = [0x239E, 0x239F, 0x23A0, 0x23A4, 0x23A5, 0x23A6, 0x23AB, 0x23AC, 0x23AD][i]
    return out


def dingbat_code(code):
    """Unicode's Dingbats block is the encoding of ZapfDingbats, but for the characters that were there before."""
    moved = {0x20: 0x20, 0x25: 0x260E, 0x2A: 0x261B, 0x2B: 0x261E, 0x48: 0x2605, 0x6C: 0x25CF, 0x6E: 0x25A0, 0x73: 0x25B2, 0x74: 0x25BC, 0x75: 0x25C6, 0x77: 0x25D7,
             0xA8: 0x2663, 0xA9: 0x2666, 0xAA: 0x2665, 0xAB: 0x2660, 0xD5: 0x2192, 0xD6: 0x2194, 0xD7: 0x2195}
    if code in moved: return moved[code]
    if 0x21 <= code <= 0x7E: return 0x2701 + code - 0x21
    if 0x80 <= code <= 0x8D: return 0x2768 + code - 0x80
    if 0xA1 <= code <= 0xA7: return 0x2761 + code - 0xA1
    if 0xAC <= code <= 0xB5: return 0x2460 + code - 0xAC
    if 0xB6 <= code <= 0xFE: return 0x2776 + code - 0xB6
    return 0


def read_widths(metrics, file):
    out = [0] * 256
    for code, width in re.findall(r"^C (\d+) ; WX (\d+)", open(os.path.join(metrics, file)).read(), re.M): out[int(code)] = int(width)
    return out


def read_cmap(path):
    text = strip(open(path, encoding="latin-1").read())
    spaces, ranges, uni = [], [], {}
    use = re.search(r"/([\w-]+)\s+usecmap", text)
    vertical = re.search(r"/WMode\s+1\s+def", text) is not None
    for block in re.findall(r"begincodespacerange(.*?)endcodespacerange", text, re.S):
        for a, b in re.findall(r"<([0-9A-Fa-f]+)>\s*<([0-9A-Fa-f]+)>", block): spaces.append((len(a) // 2, int(a, 16), int(b, 16)))
    for block in re.findall(r"begincidrange(.*?)endcidrange", text, re.S):
        for a, b, c in re.findall(r"<([0-9A-Fa-f]+)>\s*<([0-9A-Fa-f]+)>\s*(\d+)", block): ranges.append((len(a) // 2, int(a, 16), int(b, 16), int(c)))
    for block in re.findall(r"begincidchar(.*?)endcidchar", text, re.S):
        for a, c in re.findall(r"<([0-9A-Fa-f]+)>\s*(\d+)", block): ranges.append((len(a) // 2, int(a, 16), int(a, 16), int(c)))
    first = lambda h: int(h[:4], 16) if not 0xD800 <= int(h[:4], 16) < 0xDC00 or len(h) < 8 else 0x10000 + ((int(h[:4], 16) - 0xD800) << 10) + int(h[4:8], 16) - 0xDC00
    for block in re.findall(r"beginbfchar(.*?)endbfchar", text, re.S):
        for a, u in re.findall(r"<([0-9A-Fa-f]+)>\s*<([0-9A-Fa-f]+)>", block): uni[int(a, 16)] = first(u)
    for block in re.findall(r"beginbfrange(.*?)endbfrange", text, re.S):
        for a, b, u, many in re.findall(r"<([0-9A-Fa-f]+)>\s*<([0-9A-Fa-f]+)>\s*(?:<([0-9A-Fa-f]+)>|\[(.*?)\])", block, re.S):
            a, b = int(a, 16), int(b, 16)
            if u:
                for i in range(a, b + 1): uni[i] = first(u) + i - a
            else:
                for i, v in enumerate(re.findall(r"<([0-9A-Fa-f]+)>", many)): uni[a + i] = first(v)
    return use.group(1) if use else "", vertical, spaces, ranges, uni


def varint(v):
    out = bytearray()
    while v >= 0x80:
        out.append(v & 0x7F | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def signed(v): return varint(v << 1 if v >= 0 else (-v << 1) - 1)


def pack(spaces, ranges):
    """Numbers of 7 bits a byte, lowest first. The code spaces: their count, then bytes, low, high of each. The ranges, sorted by the bytes of their codes and the codes:
    their count, then for each the bytes, the gap since the end of the one before (from 0 again when the bytes change), the length less 1, and the value less the one
    that would follow the range before (signed, the sign in the lowest bit). Ranges that go on from the one before are joined."""
    out = varint(len(spaces)) + b"".join(varint(n) + varint(a) + varint(b) for n, a, b in spaces)
    joined = []
    for n, a, b, v in sorted(ranges):
        if joined and joined[-1][0] == n and joined[-1][2] + 1 == a and joined[-1][3] + a - joined[-1][1] == v and (n == 1 or a & 0xFF): joined[-1][2] = b
        else: joined.append([n, a, b, v])
    out += varint(len(joined))
    bytes_, next_code, next_value = 0, 0, 0
    for n, a, b, v in joined:
        if n != bytes_: bytes_, next_code = n, 0
        assert a >= next_code
        out += varint(n) + varint(a - next_code) + varint(b - a) + signed(v - next_value)
        next_code, next_value = b + 1, v + b - a + 1
    return out


def c_bytes(f, name, data):
    f.write("constexpr uint8_t %s[] = {\n" % name)
    for i in range(0, len(data), 40): f.write("  " + ",".join(str(b) for b in data[i:i + 40]) + ",\n")
    f.write("};\n")


def c_numbers(f, kind, name, values):
    f.write("constexpr %s %s[%d] = {\n" % (kind, name, len(values)))
    for i in range(0, len(values), 24): f.write("    " + ", ".join(str(v) for v in values[i:i + 24]) + ",\n")
    f.write("};\n")


def c_names(f, name, values):
    f.write("const char* const %s[%d] = {\n" % (name, len(values)))
    line = "   "
    for v in values:
        item = " nullptr," if v in (None, ".notdef") else ' "%s",' % v
        if len(line) + len(item) > 158:
            f.write(line + "\n")
            line = "   "
        line += item
    f.write(line + "\n};\n")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--ghostscript", default="/usr/share/ghostscript/10.05.1/Resource/Init")
    p.add_argument("--cmaps", default="/usr/share/poppler/cMap")
    p.add_argument("--metrics", default="/usr/share/fonts/type1/urw-base35")
    a = p.parse_args()
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    target = os.path.join(here, "src/Document/Pdf/Reader")
    licence = open(os.path.join(here, "src/Document/Pdf/PdfWriter.hpp")).read().split(" */\n")[0] + " */\n"
    assert len(CFF_STRINGS) == 391 and len(CFF_EXPERT_ENCODING) == 256, len(CFF_EXPERT_ENCODING)

    encodings, glyphs = read_encodings(a.ghostscript), read_glyph_list(a.ghostscript)
    for code, name in enumerate(encodings["DingbatsEncoding"]):
        if name != ".notdef" and dingbat_code(code): glyphs.setdefault(name, dingbat_code(code))
    with open(os.path.join(target, "FontNameData.cpp"), "w") as f:
        f.write(licence + "\n// Made by scripts/make_pdf_data.py: do not edit.\n#include \"Document/Pdf/Reader/FontNames.hpp\"\n\nnamespace document::pdf::font_names {\n\n")
        for out, key in (("kStandard", "StandardEncoding"), ("kWinAnsi", "WinAnsiEncoding"), ("kMacRoman", "MacRomanEncoding"), ("kMacExpert", "MacExpertEncoding"),
                         ("kSymbol", "SymbolEncoding"), ("kZapfDingbats", "DingbatsEncoding")):
            c_names(f, out, encodings[key])
        c_numbers(f, "uint16_t", "kSymbolWidths", read_widths(a.metrics, "StandardSymbolsPS.afm"))
        c_numbers(f, "uint16_t", "kZapfDingbatsWidths", read_widths(a.metrics, "D050000L.afm"))
        names = CFF_STRINGS
        f.write("const char* const kCffStrings[%d] = {\n" % len(names))
        for i in range(0, len(names), 10): f.write("    " + ", ".join('"%s"' % n for n in names[i:i + 10]) + ",\n")
        f.write("};\n")
        c_numbers(f, "uint16_t", "kCffExpertEncoding", CFF_EXPERT_ENCODING)
        c_numbers(f, "uint16_t", "kCffExpertCharset", CFF_EXPERT)
        c_numbers(f, "uint16_t", "kCffExpertSubsetCharset", CFF_EXPERT_SUBSET)
        items = sorted((n.encode(), c) for n, c in glyphs.items())
        f.write("const GlyphName kGlyphNames[%d] = {\n" % len(items))
        for i in range(0, len(items), 6): f.write("    " + ", ".join('{"%s", 0x%X}' % (n.decode(), c) for n, c in items[i:i + 6]) + ",\n")
        f.write("};\nconst uint32_t kGlyphNameCount = %d;\n\n}  // namespace document::pdf::font_names\n" % len(items))

    table, total = [], 0
    with open(os.path.join(target, "CMapData.cpp"), "w") as f:
        f.write(licence + "\n// Made by scripts/make_pdf_data.py out of Adobe's CMap resources (LICENSE-Adobe-CMaps.txt): do not edit.\n#include \"Document/Pdf/Reader/CMap.hpp\"\n\nnamespace document::pdf {\n\nnamespace {\n\n")
        def put(name, use, collection, vertical, spaces, ranges):
            nonlocal total
            raw = pack(spaces, ranges)
            small = zlib.compress(raw, 9)
            c_bytes(f, "kMap%d" % len(table), small)
            table.append('    {"%s", "%s", %d, %s, %d, ConstByteView(kMap%d)},\n' % (name, use, collection, "true" if vertical else "false", len(raw), len(table)))
            total += len(small)
        for index, collection in enumerate(COLLECTIONS):
            names = [n + d for n in PREDEFINED[collection].split() for d in ("-H", "-V")]
            if collection == "Adobe-Japan1": names += ["H", "V"]
            for name in names:
                path = os.path.join(a.cmaps, collection, name)
                if not os.path.exists(path): continue   # (83pv-RKSJ has no vertical form)
                use, vertical, spaces, ranges, _ = read_cmap(path)
                put(name, use, index, vertical, spaces, ranges)
            uni = read_cmap(os.path.join(a.cmaps, collection, collection + "-UCS2"))[4]
            put(collection + "-UCS2", "", index, False, [], [(2, cid, cid, u) for cid, u in uni.items() if u and u != 0xFFFD])
        f.write("constexpr PackedCMap kMaps[] = {\n" + "".join(table) + "};\n\n}  // namespace\n\nArrayView<const PackedCMap> packed_cmaps() { return kMaps; }\n\n}  // namespace document::pdf\n")
    print("%d character maps, %d bytes; %d glyph names" % (len(table), total, len(glyphs)))


if __name__ == "__main__":
    main()
