# Bible

Bible is the kernel-mode Bible study program. It reads the modules made for [e-Sword](https://www.e-sword.net): Bibles, commentaries,
dictionaries and lexicons, topic files, reference books and devotionals. It is in the Start menu, and opening a module in the file explorer
adds it. The Modules page also lists the free modules of e-Sword's own repository and downloads the ones this program can read. **No Bible text comes with
the system**: the window starts empty and says how to add modules.

## Folders

| Path | What is there |
| --- | --- |
| `src/Bible/BookNames.hpp` | The books by e-Sword's numbers, references as people write them ("jn 3.16") and as e-Sword links them ("Joh_3:16") |
| `src/Bible/Markup.hpp` | The RTF fragments and the HTML inside modules, into a document with links or into plain words; notes back to RTF |
| `src/Bible/Module.hpp` | One module: what kind it is, how it is laid out, and what a page asks it for |
| `src/Bible/Download.hpp` | e-Sword's module lists, and downloading a free module into the library |
| `src/Bible/Search.hpp` | Searching a Bible |
| `src/Bible/Library.hpp` | The modules folder, the study notes, the settings |
| `src/WordProcessor/Bidi.hpp` | Text that runs from right to left (shared with the word processor) |
| `src/Gui/Controls/ReadingView.hpp` | The control: rich text with links, to read |
| `src/Desktop/BibleReader.hpp` | The window |
| `tests/BibleTest.cpp` | Host test of the engine, with damaged modules and failing allocations |
| `tests/UiGuide/Bible.inc` | Host test of the window (in `UiGuideTest`) |

The modules are SQLite files and are read by the kernel's own SQLite engine (`src/Database/Sqlite`).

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

## Downloading from e-Sword

The Modules page has the list of what e-Sword offers: a box to find a module, a kind box (All kinds, Bibles, Commentaries, Dictionaries, Devotions,
Topics), **Refresh List**, the list itself, and **Download Module** and **Stop**. The list is read once when the page is first shown, when a network is
available. `Download Module` (or Enter on a row) downloads the files of the chosen offer; **Stop** stops the download (and any other work beside the
window). A file already in the library is only replaced after a question, with Cancel as the default. A change in the list goes into the modules folder
as a `.adding` file, is opened as a module, and only then gets its name, like a module added by hand.

The lists are the XML feeds of e-Sword's repository service: `/bibles.xml`, `/commentaries.xml`, `/dictionaries.xml`, `/lexicons.xml`, `/devotions.xml`
and `/topics.xml` under `https://www.e-sword.net/`. The server answers only requests that give `https://www.e-sword.net/` as their Referer; the
network makes those requests with the user agent `TheoryCraftOS-Bible/1.0`. An offer whose `<Link>` is a readable module file is downloaded directly.
An offer with a `<Files>` path has a secondary `<Files>` list of files and sizes; that list is read and its readable files are downloaded in turn.
Offers with `<Premium>True</Premium>`, locked files under `/files/locked/`, and files this program cannot open (such as the packed `.refx` files of
many topics) are not in the list. No lock is bypassed.

## Files

Everything is under `/AppStore/Bible` ([FileSystemLayout.md](FileSystemLayout.md)). Adding a module copies it there; removing it deletes that copy and
not the file it came from. A copy gets its name only when it is complete; a module being downloaded has `.adding` after it until it has been checked.

| Ending | Read as |
| --- | --- |
| `.bblx`, `.bbli` | A Bible |
| `.cmtx`, `.cmti`, `.notx`, `.noti` | A commentary |
| `.dctx`, `.dcti`, `.lexx`, `.lexi` | A dictionary or lexicon |
| `.topx`, `.topi`, `.refi` | Topics |
| `.devx`, `.devi` | A devotional |

Endings in "x" are those of e-Sword 9 and 10 (the text is RTF without a header), endings in "i" those since version 11 (HTML). What is in the
file decides where the two disagree.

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

- **Locked modules.** Modules whose publisher encrypted them are named as locked and not opened. The program does not try to get round the lock.
- **`.refx` files.** They are compressed in a way that is not published.
- **Modules from before e-Sword 9** are Microsoft Access files. e-Sword's own converter makes new ones of them.
- Superscripts (Strong's numbers, note marks) are set in small type but not raised. Pictures and tables in HTML modules are not shown (the text
  of a table is).
- **Premium (locked) modules of e-Sword.** They are not in the download list. Maps, prayer lists, reading plans and audio are not read either.

The tests use small modules made by `tests/BibleTestModules.hpp`, and a pretended network with small feeds. No module published for e-Sword has been
tried in the window yet; the repository's lists and the download address of `esv.bblx` were tried with `curl`.

## Threads

A search, the copy of a module, reading e-Sword's lists and a download run on a thread of their own, with a `Module` of their own where they need
one, and can be stopped. `BibleReader.hpp` says which lock protects what.
