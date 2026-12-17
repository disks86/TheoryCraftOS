#!/usr/bin/env python3
"""Lets the reference implementation (libzim, from PyPI: pip install libzim==4.1.0) read a library the Knowledge Base made: its checksum, every entry, and
searches in both indexes. KnowledgeWriterTest leaves such files in build/.

    python3 -I tests/check_made_library.py build/made-labels.zim [word ...]
"""
import sys
from pathlib import Path

from libzim.reader import Archive
from libzim.search import Query, Searcher
from libzim.suggestion import SuggestionSearcher

archive = Archive(Path(sys.argv[1]))
assert archive.check(), "the checksum is wrong"
size = 0
for i in range(archive.all_entry_count):
    entry = archive.get_entry_by_id(i)
    if not entry.is_redirect:
        size += len(bytes(entry.get_item().content))
print(f"{archive.entry_count} entries, {archive.article_count} pages, {size} bytes, start: {archive.main_entry.get_item().path}; {', '.join(archive.metadata_keys)}")
print(f"index of the text: {archive.has_fulltext_index}, of the titles: {archive.has_title_index}")
for word in sys.argv[2:]:
    if archive.has_fulltext_index:
        search = Searcher(archive).search(Query().set_query(word))
        print(f"{word!r}: {search.get_estimated_matches()} in the text:", [archive.get_entry_by_path(getattr(p, "path", p)).title for p in search.get_results(0, 5)])
    if archive.has_title_index:
        search = SuggestionSearcher(archive).suggest(word)
        print(f"{word!r}: {search.get_estimated_matches()} in the titles:", [archive.get_entry_by_path(getattr(p, "path", p)).title for p in search.get_results(0, 5)])
