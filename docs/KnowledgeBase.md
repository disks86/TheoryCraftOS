# Knowledge Base

The Knowledge Base (Start menu > Knowledge Base) keeps encyclopedias, guides and medical reference works on this computer and reads and searches them
without a network: Wikipedia, NHS Medicines A to Z, MedlinePlus, repair guides, survival and farming handbooks, textbooks. The idea and the collections come
from the Information Library of [Project N.O.M.A.D.](https://github.com/Crosstalk-Solutions/project-nomad), which serves the same files from a home server;
here the program is part of the system (`src/Knowledge`, `src/Desktop/KnowledgeWindow`). The libraries are the [ZIM](https://wiki.openzim.org/wiki/ZIM_file_format)
archives of the [Kiwix](https://kiwix.org/) project; each has its own authors and licence. Works of reference do not take the place of a doctor, and the
window says so where it offers medical ones.

Everything that was downloaded is read without a network. Courses with videos and exercises are in [Education](Education.md).

## Using it

**Library** lists what is here and what there is to get:

- N.O.M.A.D.'s collections (Medicine, Survival & Preparedness, Education & Reference, DIY & Repair, Agriculture & Food, Computing & Technology) and its choice of Wikipedias, from a few
  megabytes to more than 100 GB. *Download Set...* gets everything of a subject: *Essential*, *Standard* (with the Essential ones) or *Comprehensive*
  (everything). It says how much that is first. *Refresh List* (F5) fetches the collections of today; a library with a newer version says so, and *Download*
  puts that in its place.
- *Drug Labels (openFDA)*, with the Medicine collection: the labels of about 266,000 medicines sold in the United States, as their makers filed them with the
  [FDA](https://open.fda.gov/data/downloads/) (public domain, CC0). Uses, doses, warnings, interactions, side effects, with lists by product and by substance.
  This is a download of 1.8 GB that the computer makes into a library itself; see below.
- *Search Kiwix* looks in the whole Kiwix library (thousands of archives in many languages) for what is in the search box.
- *Import File...* (Ctrl+O), a file dropped on the window or opened in the file explorer: a `.zim` file of your own, or the first part (`.zimaa`) of a split one.

A download can be stopped, goes on where it was (also after the computer was off) and is checked against its SHA-256 checksum. The network is used for nothing
else.

**Read**: choose a library or *All libraries*, type words in the search box (Ctrl+F, Enter). Pages whose title matches come first, then the texts, the best ones
first; the best page is opened, and the list at the left has the others with a few lines of each. Accents and the forms of English words do not matter
("medicines" finds "medicine"; ten other languages have their forms too). Words in quotation marks must be on the page as they stand: `"running water"`. If no page has all the words, those with some of them are shown, and the status line says so. *Start Page* (Alt+Home),
*Random Page*, *Back* and *Forward* (Alt+Left, Alt+Right), bookmarks (Ctrl+D, the list with Ctrl+B) and *Copy Text of Page* are in the menus too. *Dark Colors*
works on pages that have a dark style.

On a page: *Find on Page* (F3) marks every place of the words and goes from one to the next (Enter or F3, with Shift back; Escape closes the bar). *Zoom In*, *Zoom
Out* and *Actual Size* (Ctrl+Plus, Ctrl+Minus, Ctrl+0) lay the page out anew in that size, which is kept. Text is selected with the mouse (a double click takes the
word) or with Shift and the arrow keys, Home and End; Ctrl+A takes the page and Ctrl+C copies. The web browser has the same, with Find on Ctrl+F.

Links lead to pages of the same library. Tables, texts, sounds, PDF files (in the [PDF Viewer](PdfViewer.md)) and other documents open in the program for
them (as copies); what no program here can show can be saved to the Documents folder. A link to the Internet asks first and then opens in the web browser.

## Where things are

| | |
| --- | --- |
| `/AppStore/KnowledgeBase/<library>.zim`, `.json` | a library and what it is (`KnowledgeRecord`). A `.zim` file put there by hand is shown too |
| `/AppStore/KnowledgeBase/<library>.zimaa`, `.zimab`, ... | a library of more than 4 GB, which the disk's file system (FAT32) does not take as one file: parts of 2 GB, named as Kiwix names them |
| `/AppStore/KnowledgeBase/<library>.part`, `.partaa`, ... | a download that is not finished |
| `/AppStore/KnowledgeBase/<library>.made`, `.runs`, `.index` | only while the drug labels are made into a library: the library as it grows, and what its indexes are made of |
| `/AppStore/KnowledgeBase/drug-labels.json` | which drug labels openFDA has, as last seen |
| `/AppStore/KnowledgeBase/collections.json`, `wikipedia.json`, `settings.json` | the lists as they were last fetched; bookmarks and the choice of colours |
| `/AppStore/KnowledgeBase/Opened` | copies of documents that were opened in another program |

Servers: `raw.githubusercontent.com` (N.O.M.A.D.'s collections), `opds.library.kiwix.org` (the Kiwix library: what is searched for with *Search Kiwix* is sent there)
`download.kiwix.org` with its mirrors (the archives), `api.fda.gov` (the list of the FDA's files, asked for with *Refresh List*) and `download.open.fda.gov` (the drug labels). Requests say `TheoryCraftOS-KnowledgeBase/1.0` and nothing about the user.

## How it works

| Part | What it does |
| --- | --- |
| `ZimArchive` | ZIM versions 5 and 6: header, entries, redirections, titles, and clusters (plain, zstd, xz). Finds an entry by its path with a binary search and keeps the last few clusters |
| `CompressedLength` | how long a compressed cluster is, so that no more than that is read from the disk |
| `XapianIndex` | the full-text index inside an archive: a [Xapian](https://xapian.org/) database in the "glass" format, read only |
| `SearchText`, `Stemmers` | small letters without accents, words, and the Snowball stems of eleven languages, as the writers of the archives make them |
| `KnowledgeSearch` | titles, then texts ranked with BM25 over all chosen libraries, phrases (the indexes have no word positions, so the pages are read), and excerpts |
| `Book` | an open archive with its two indexes and its description |
| `KnowledgeCatalog` | the built-in collections, N.O.M.A.D.'s published ones, the Kiwix library (an OPDS feed) and the checksums (Metalink) |
| `KnowledgeStore`, `KnowledgeDownload` | the folder, split archives, imports; downloads that go on, and the newest version when the one in the list is gone from the server |
| `LabelDownload` | openFDA's files, one after the other, each checked before the next; then the library |
| `DrugLabels` | the labels in such a file, read as it is unpacked, and the page of each |
| `LabelLibrary` | the pages, the lists by product and substance, and the two indexes, as a ZIM archive |
| `ZimWriter`, `XapianWriter`, `media::ZstdCompressor` | write ZIM archives, Xapian indexes and zstd; other programs (Kiwix) can read what they write |
| `ArchivePages` | an archive as something the page view can load: `https://<archive's id>.zim.internal/<path>`. It answers no other address, so reading a page never reaches the network, whatever its scripts ask for. A page gets pictures, scripts and data only from its own library (`NetRequest::initiator`). Videos and sounds are read from the archive while they play (`open_source`) |
| `gui::PageText`, `desktop::PageFindBar` | the text of a page that is shown as a picture, for selecting and finding; `paint::DisplayList::zoom` makes a page larger |
| `KnowledgeService` | all of it on threads that exist only while there is something to do (`knowledge-fetch`, `knowledge-lists`, `knowledge-find`) |
| `KnowledgeWindow` | the window. The pages are shown by the web browser, embedded (`gui::Frame::embed`) in its viewer mode: no address bar, its own cookies, and every link is asked about first |

Everything that comes from a file or a server is checked: offsets, counts, sizes after unpacking, redirections that go round in circles, names that become
file names.

### The drug labels

openFDA has no archive but some fourteen zip files with JSON, 24 times as large when unpacked, which are all replaced at every update. They are fetched into
one `.part` file, and the record beside it says which ones were checked, so that a stop costs at most the rest of one file. A file is good if its checksum is right, its labels
are as many as it says, and it is of the same day as the others; a damaged one is fetched once more, and when openFDA has newer ones the download begins anew with those.

Then the library is made, without holding more than a small part in memory: the files are unpacked as a stream, each label becomes a page, and the words go
into sorted runs on the disk that are merged into the index. The openFDA files are deleted only when the library is in its place. Stopping here, or
turning the computer off, loses no download: the library is made anew from the files. During that time about 5 GB of the disk are needed.

openFDA's texts are the labels' without most of their layout. The headings of sections, the lists and the usual phrases of labels are found again where that is
safe; tables are kept; pictures are not in the data.

## Limits

- Some collections (the small "zimgit" libraries on water, food, knots and medicine) are lists of PDF files. The lists can be searched; the text of the files can be
  searched only in the PDF Viewer, one file at a time.
- Of openFDA's data only the drug labels are offered, not its reports of side effects, recalls or devices. An update of the labels fetches all of them again.
- Word forms are known in English, French, German, Spanish, Portuguese, Italian, Dutch, Swedish, Norwegian, Danish and Russian; in other languages only the exact words
  are found (without regard to case and accents).
- For words in quotation marks, the pages that have all the words are read, the best 400 of each library; the status line says when there may be more.
- *Find on Page* looks for the letters as they are typed (without regard to case and accents), not for word forms.
- Very old archives (ZIM version 4 and older, or packed with bzip2 or zlib) are refused with a message.

## Tests

- `tests/run_host_tests.sh KnowledgeTest KnowledgeThreadTest`: archive, index, search, catalogs, store, downloads and service, with the library
  `tests/data/knowledge.zim` written by the reference implementation (`tests/make_knowledge_data.py`), also cut short and with bits flipped.
- `KnowledgeWriterTest`: the writers, and the drug labels with made-up ones (`tests/LabelTestData.hpp`): damaged and cut files, downloads that stop everywhere, newer
  files meanwhile. `tests/check_made_library.py <file.zim> <words>...` checks a library that was made with the reference implementation (Python's `libzim`).
- `UiGuideTest` (`tests/UiGuide/Knowledge.inc`): the window.
- `tests/knowledge_qemu.sh`: in the real kernel under QEMU, on the real network: gets NHS Medicines A to Z (17 MB), searches it and shows a page. With `openfda_en_drug-labels` the
  kernel makes a library of a few made-up labels instead, without the network.
