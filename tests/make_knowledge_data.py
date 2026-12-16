#!/usr/bin/env python3
"""Makes tests/data/knowledge.zim, the small library the host tests of the Knowledge Base read, with the reference implementation of the format (libzim, from
PyPI: pip install libzim==4.1.0). All of its text is made up here. Run it again only to change what is in the library: each run gives the archive a new identity.

    python3 tests/make_knowledge_data.py tests/data/knowledge.zim
"""
import struct
import sys
import zlib
from pathlib import Path

from libzim.writer import Creator, Hint, Item, StringProvider

PLANTS = ["Basil", "Chamomile", "Dandelion", "Elder", "Fennel", "Ginger", "Hawthorn", "Iris", "Juniper", "Kelp", "Lavender", "Mint", "Nettle", "Oregano", "Parsley"]


def page(title, body):
    return f'<!DOCTYPE html><html><head><meta charset="utf-8"><title>{title}</title><link rel="stylesheet" href="style.css"></head><body><h1>{title}</h1>{body}</body></html>'


def png(width, height, color):
    rows = b"".join(b"\0" + bytes(color) * width for _ in range(height))
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


class Entry(Item):
    def __init__(self, path, title, mime, content, front=False):
        super().__init__()
        self.path, self.title, self.mime, self.content, self.front = path, title, mime, content, front

    def get_path(self):
        return self.path

    def get_title(self):
        return self.title

    def get_mimetype(self):
        return self.mime

    def get_contentprovider(self):
        return StringProvider(self.content)

    def get_hints(self):
        return {Hint.FRONT_ARTICLE: self.front}


entries = [
    Entry("index", "Field Guide", "text/html", page("Field Guide", '<p>First aid and plants.</p><ul><li><a href="burns">Burns</a></li><li><a href="sheet.pdf">Sheet</a></li><li><a href="notes.txt">Notes</a></li><li><a href="data.csv">Table</a></li>'
          '<li><a href="picture.png">Picture</a></li><li><a href="https://example.org/more">More</a></li><li><a href="nowhere">Nowhere</a></li></ul><p><img src="picture.png" alt="A red square"></p>'), True),
    Entry("burns", "Burns", "text/html", page("Burns", "<p>Cool the burn with running water for twenty minutes. Do not use ice or butter.</p><script>var hidden = 'zebrawood';</script><p>Cover it with a clean dressing &amp; get help for a large burn.</p>"), True),
    Entry("burn_creams", "Burn creams", "text/html", page("Burn creams", "<p>Creams are for later, when the skin is healing. They are not for a fresh burn.</p>"), True),
    Entry("water/boiling", "Boiling water", "text/html", page("Boiling water", '<p>Bring the water to a rolling boil for one minute. Above 2000 metres boil it for three minutes.</p><p><a href="../burns">Burns</a></p>'), True),
    Entry("creme_brulee", "Crème brûlée", "text/html", page("Crème brûlée", "<p>A dessert with a burned sugar crust. Nothing to do with first aid.</p>"), True),
    Entry("list?page=2", "List, page 2", "text/html", page("List, page 2", "<p>The second page of a list.</p>"), True),
    Entry("plain", "Plain text", "text/plain", "Only text. Größe: 5 µm."),
    Entry("notes.txt", "Notes", "text/plain", "Notes about nothing."),
    Entry("data.csv", "Table", "text/csv", "plant,use\nMint,tea\n"),
    Entry("sheet.pdf", "Sheet", "application/pdf", b"%PDF-1.4 not really one"),
    Entry("style.css", "", "text/css", "h1 { color: #204080; }"),
    Entry("picture.png", "", "image/png", png(8, 8, (200, 30, 30))),
]
for i, plant in enumerate(PLANTS):
    uses = " ".join(f"{plant} is used for tea number {n}." for n in range(1, i + 2))
    entries.append(Entry(f"plants/{plant}", plant, "text/html", page(plant, f"<p>{uses}</p><p>Gather the leaves of {plant.lower()} in the {'spring' if i % 2 else 'autumn'}.</p>"), True))

target = Path(sys.argv[1])
target.unlink(missing_ok=True)
with Creator(target).config_indexing(True, "eng") as creator:
    creator.set_mainpath("index")
    for entry in entries:
        creator.add_item(entry)
    creator.add_redirection("scalds", "Scalds", "burns", {Hint.FRONT_ARTICLE: True})
    creator.add_redirection("hot_things", "Hot things", "scalds", {Hint.FRONT_ARTICLE: True})
    for name, value in {"Name": "fieldguide_en_all", "Title": "Field Guide", "Description": "First aid and plants, made up for tests", "Language": "eng", "Creator": "Nobody", "Publisher": "Nobody", "Date": "2026-01-15"}.items():
        creator.add_metadata(name, value)
