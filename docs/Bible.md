# Bible

Bible is the kernel-mode Bible study program. It reads the modules made for [e-Sword](https://www.e-sword.net): Bibles, commentaries,
dictionaries and lexicons, topic files, reference books and devotionals. It is in the Start menu, and opening a module in the file explorer
adds it. **No Bible text comes with the system**: the window starts empty and says how to add modules.

## Folders

| Path | What is there |
| --- | --- |
| `src/Bible/BookNames.hpp` | The books by e-Sword's numbers, references as people write them ("jn 3.16") and as e-Sword links them ("Joh_3:16") |
| `src/Bible/Markup.hpp` | The RTF fragments and the HTML inside modules, into a document with links or into plain words; notes back to RTF |
| `src/Bible/Module.hpp` | One module: what kind it is, how it is laid out, and what a page asks it for |
| `src/Bible/Sword.hpp` | A SWORD module of CrossWire in a `.zip`: its `.conf`, RawText/zText files, KJV order and OSIS text |
| `src/Bible/Search.hpp` | Searching a Bible |
| `src/Bible/Library.hpp` | The modules folder, the study notes, the settings |
| `src/WordProcessor/Bidi.hpp` | Text that runs from right to left (shared with the word processor) |
| `src/Gui/Controls/ReadingView.hpp` | The control: rich text with links, to read |
| `src/Desktop/BibleReader.hpp` | The window |
| `tests/BibleTest.cpp` | Host test of the engine, with damaged modules and failing allocations |
| `tests/UiGuide/Bible.inc` | Host test of the window (in `UiGuideTest`) |

The e-Sword modules are SQLite files and are read by the kernel's own SQLite engine (`src/Database/Sqlite`). A SWORD module is a `.zip` archive of
the SWORD project (CrossWire), read with the zip and zlib readers in `src/Media`.

## The window

The books and chapters are on the left, the chapter in the middle, and on the right the pages: Commentary, Dictionary, Topics, Devotions,
Compare (the verse in every Bible, or the chapter in another one), Search, Notes and Modules. The bar at the left edge of the chapter marks the
verse the pages are about; a click on a verse, or Up and Down, moves it.

| Keys | |
| --- | --- |
| Ctrl+G | Go to a verse: type "John 3:16", "1 cor 13", "ps 23.1" |
| Ctrl+Page Up, Ctrl+Page Down | The chapter before, the next one |
| Alt+Left, Alt+Right | Back, Forward |
| Left, Right, Enter | In a text: from link to link, and follow it |
| Up, Down | In the chapter: the verse. In other texts: scroll |
| Ctrl+F | Search |
| Ctrl+D | Look the selected word up in the dictionary |
| Ctrl+C, Ctrl+Shift+C | Copy the selection (or the verse); copy the verse with its reference |
| Ctrl+O | Add a module |
| Ctrl+S | Save the note |
| Ctrl+=, Ctrl+-, Ctrl+0 | Larger, smaller, actual size |

A search takes all the words, any of them, or a phrase; a Strong's number among them (`love G25`) finds the verses that carry it. Case, accents,
breathings and Hebrew points do not matter. It stops at 2000 verses, and says so.

A Strong's number or a morphology code opens the dictionary on view, or else the first one that has the entry.

**Notes** belong to a verse or (with the chapter's title marked) to a chapter. They are saved when another verse is chosen, by Ctrl+S, and when the
window closes; if that fails the program says so and keeps the note open. They are kept in `Study Notes.cmtx`, which has the tables and the
text of an e-Sword commentary.

## Where modules come from

The program downloads SWORD Bibles from CrossWire's repository from inside the Bible window: choose File > Download Modules..., or open the Modules
page. It reads CrossWire's list of `.zip` modules and the configuration of every module, and lists the Bibles this program can read (driver RawText
or zText, ZIP compression, KJV order and OSIS text). Choose a Bible, then Download Module; it is copied into the modules folder and opened. Refresh
List reads the list again. The list can be searched and stopped while it downloads.

The program does not download modules from e-Sword's own repository. Every module that e-Sword publishes there (its free ones included, such as the
King James Version and the American Standard Version) is encrypted by e-Sword: it carries a `sqliteplus_license` table and its text is stored in
encrypted blobs. The program does not open locked modules and does not try to get around that lock, so a download from there could never be read. Add
modules that are not locked instead: user-made e-Sword modules, for example, with Add Module or by opening the file in the file explorer, or a SWORD
`.zip` module made by another program.

## Files

Everything is under `/AppStore/Bible` ([FileSystemLayout.md](FileSystemLayout.md)). Adding a module copies it there; removing it deletes that copy and
not the file it came from. A copy gets its name only when it is complete; a module being copied has `.adding` after it until it has been checked.

| Ending | Read as |
| --- | --- |
| `.bblx`, `.bbli` | A Bible |
| `.cmtx`, `.cmti`, `.notx`, `.noti` | A commentary |
| `.dctx`, `.dcti`, `.lexx`, `.lexi` | A dictionary or lexicon |
| `.topx`, `.topi`, `.refi` | Topics |
| `.devx`, `.devi` | A devotional |
| `.zip` | A SWORD Bible (see below) |

Endings in "x" are those of e-Sword 9 and 10 (the text is RTF without a header), endings in "i" those since version 11 (HTML). What is in the
file decides where the two disagree.

### SWORD modules

A SWORD module of the [SWORD project](https://www.crosswire.org/sword/) (CrossWire) is one `.zip` file, as CrossWire publishes them. Add Module
shows both e-Sword and SWORD modules under its default "All Modules" file type. It holds
a configuration file (for example `mods.d/kjv.conf`) and the files of the text under `modules/`. The program reads:

- **Bibles only**, with `ModDrv=RawText`, `RawText4`, `zText` or `zText4`.
- **RawText**: the index files `ot.vss` and `nt.vss` (6 bytes a verse, or 8 in the `4` form) and the text files `ot` and `nt`.
- **zText**: one block of verses per book, chapter or verse (`BlockType`), compressed with zlib (`CompressType=ZIP`). The index files are
  `ot.<b|c|v>zv` (10 bytes a verse, or 12 in the `4` form), `...zs` (12 bytes a block) and `...zz` (the compressed blocks).
- **The KJV versification** (`Versification=KJV` or absent), whose slots are two headings, then for every book its heading, for every chapter
  its heading, and its verses. `src/Bible/Sword.cpp` holds the chapter and verse counts of the KJV.
- **OSIS text** (`SourceType=OSIS`), in UTF-8 or Latin-1. Strong's numbers (`<w lemma="strong:...">`), morphology codes, the words of Jesus
  (`<q who="Jesus">`), added words (`<transChange>`), notes (`<note>`), paragraphs and titles are read; other elements give their text.
- **A locked module** (`CipherKey` in its `.conf`) is named as locked and not opened, as for e-Sword modules.

Other SWORD drivers (commentaries, dictionaries, devotionals, generic books), other compressions (LZSS, BZIP2, XZ), other versifications and
other markup (ThML, GBF) are refused with `Unsupported`. A SWORD module installed as a folder is not read; zip it first.

### Layouts

Names of tables and columns differ between versions and between the programs that make modules, so a module is identified by the tables and columns it
has (`Module::identify`). How sure each layout is:

| Module | Tables | Known from |
| --- | --- | --- |
| Bibles | `Bible(Book, Chapter, Verse, Scripture)`, `Notes(Book, Chapter, Verse, ID, Note)`, `Details` | Published converters (below) |
| Commentaries, `.cmtx` | `Books`, `Chapters`, `Verses(Book, ChapterBegin, ChapterEnd, VerseBegin, VerseEnd, Comments)` | Published converters |
| Commentaries, `.cmti` | `BookCommentary`, `ChapterCommentary`, `VerseCommentary` | The table names are published; their columns are **assumed** to be those of `.cmtx` |
| Dictionaries, topics, devotionals, `.notx` | Any table with a headword (or a month and day) and a text | **Not confirmed**: found by the role of the columns |

The numbers of the books after Revelation (67 to 78, the Apocrypha) are those BibleMultiConverter uses.

Sources: [BibleOrgSys](https://github.com/Freely-Given-org/BibleOrgSys), [BibleMultiConverter](https://github.com/schierlm/BibleMultiConverter),
[Bible Drop Box](https://freely-given.org/Software/BibleDropBox/Formats/ESwordBibles.html), [bblx2epub](https://github.com/lukecaputo/bblx2epub),
[e-sword-bblx-generator](https://github.com/buric/e-sword-bblx-generator).

## What it does not do

- **Locked modules.** Modules whose publisher encrypted them are named as locked and not opened. The program does not try to get round the lock. This
  includes every module of e-Sword's own repository, free ones included, so the program does not offer to download them.
- **`.refx` files.** They are compressed in a way that is not published.
- **Most SWORD modules.** Only Bibles in a `.zip` with RawText or zText (ZIP), the KJV order and OSIS text are read. Commentaries,
  dictionaries, devotionals, LZSS compression and other versifications are not.
- **Modules from before e-Sword 9** are Microsoft Access files. e-Sword's own converter makes new ones of them.
- Superscripts (Strong's numbers, note marks) are set in small type but not raised. Pictures and tables in HTML modules are not shown (the text
  of a table is).
- **Premium (locked) modules of e-Sword.** Maps, prayer lists, reading plans and audio are not read either.

The tests use small modules made by `tests/BibleTestModules.hpp` and small SWORD `.zip` modules made by `tests/BibleTest.cpp`.

## Threads

A search and the copy of a module run on a thread of their own, with a `Module` of their own where they need one, and can be stopped. `BibleReader.hpp` says which lock protects what.
