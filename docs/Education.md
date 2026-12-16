# Education

Education (Start menu > Education) keeps courses on this computer: videos, exercises, interactive apps, books, slides and sounds, for children and adults, in many
languages. What was downloaded works without a network, and each learner has a progress of their own. The idea comes from the education module of
[Project N.O.M.A.D.](https://github.com/Crosstalk-Solutions/project-nomad), which runs [Kolibri](https://learningequality.org/kolibri/) on a home server; here the
program is part of the system (`src/Education`, `src/Desktop/EducationWindow`), and needs neither a server nor an account. The courses are the public channels of
Kolibri's content library: Khan Academy, PhET and about 170 others. Each lesson says who made it and what its licence is.

For encyclopedias and works of reference without a network see the [Knowledge Base](KnowledgeBase.md).

## Using it

**Library** lists what is here and what there is to get, by language. *Refresh List* (F5) fetches the list of today.

- *Add* gets the table of contents of a course (some KB to some ten MB). Then *Open* it and *Download* the topics or lessons you want, or *Download* all of it from here. Each
  topic, lesson and course says how much there is to download; more than 500 MB are asked about first.
- *Download Small Videos* (Library menu) takes the version of the videos with fewer pixels, where there is one.
- A course with a newer version says so. *Update* puts that in its place and fetches again what changed; the progress stays.
- *Import...* (Ctrl+O) copies courses from a drive that Kolibri wrote (its *Export channels*): choose any file in `KOLIBRI_DATA/content/databases`. A folder `KOLIBRI_DATA`
  can also be dropped on the window. This needs no network at all.

A download can be stopped, and goes on where it was, also after the computer was off. Each file is checked against its MD5 checksum, which is also its name.

**Learn** has the courses as folders at the left and the lesson at the right. *All Courses* (Alt+Home) also has what was begun, to go on with. *Search* (Ctrl+F) finds lessons by
their titles in all courses. *Next* (Ctrl+N) goes on to the next lesson that is here. Space plays and pauses a video, the left and right arrow keys go 10 seconds back and on. Videos go on where they were left, and have subtitles where the course has them.
*Materials for Teachers* (View menu) shows what courses have for teachers only.

A lesson is finished when

- a video or sound was played nearly to its end (90 %),
- enough of the last questions of an exercise were answered right, without a hint (the course says how many, most often 3 of 5 or 5 of 7),
- every page of a document, book or slide show was seen,
- an app was used for five minutes,

or when the learner says so: *Finished* (Ctrl+D). *Start Over* forgets the progress of a lesson.

**Learners** lists who learns here, how much each has finished and how long that took. There are no passwords.

## Where things are

| | |
| --- | --- |
| `/AppStore/Education/content/databases/<channel>.sqlite3` | the table of contents of a course, as Kolibri publishes it |
| `/AppStore/Education/content/storage/a/b/<md5>.<ending>` | the files, as Kolibri names them. One that several lessons use is there once |
| `/AppStore/Education/Downloads` | what is not finished |
| `/AppStore/Education/Learners/<learner>.json` | the name and the progress of a learner |
| `/AppStore/Education/channels.json`, `files.list`, `queue.json`, `settings.json` | the list as it was last fetched, what is here, the downloads that wait, settings |

The only server is `studio.learningequality.org` (the list, the tables of contents and the files). Requests say `TheoryCraftOS-Education/1.0` and nothing about the user;
progress never leaves the computer.

## How it works

| Part | What it does |
| --- | --- |
| `Channel` | a table of contents, read from its SQLite database into flat arrays: a course of 34,000 lessons is walked without touching the disk |
| `Catalog` | the list of the courses there are |
| `CourseStore`, `CourseDownload` | the folder, which files are here; downloads that go on, with their checksums |
| `Learners` | names, progress, and when a lesson is finished |
| `CoursePages` | a lesson as something the page view can load, see below |
| `Player/*.inc` | the pages made here: the player for videos, sounds and slides, and the one for exercises, which draws Khan Academy's questions ("Perseus"): text with formulas, and 38 kinds of parts with their checks |
| `CourseService` | all of it on threads that exist only while there is something to do |
| `EducationWindow` | the window. Pages are shown by the web browser, embedded in its viewer mode, PDF documents by `gui::PdfView` |

Pages come from two kinds of made-up addresses, and no other is answered, so that a lesson never reaches the network, whatever its scripts ask for:

- `https://<lesson>.lesson.internal/` is the system's own player. Only it may report answers and progress.
- `https://<lesson>.app.internal/` has the files of an app or a book. Its scripts are the course's: they see only their own files, and cannot report anything.

A link to the Internet asks first and then opens in the web browser. Everything that comes from a file or a server is checked: tables with missing columns, trees that go
round in circles, names, sizes after unpacking.

## Limits

- Activities in the H5P format cannot be shown: they need H5P's own program library, which is not part of this system. 14 of the 158 courses looked at have some; the lists say so, and they are not counted
  as lessons to finish.
- Khan Academy questions whose answer is checked by a program on the Internet (programs to write, embedded pages) are not supported; such a question says so and is not counted. Videos, simulations and Python
  programs that are not in the course are named where they would stand, and the rest of the question counts. An answer in words cannot be checked: a question with nothing else lets the learner go on.
- Courses in Arabic, Persian and Urdu are shown with joined letters from right to left, in one plain style (not the sloping Nastaliq of
  printed Urdu). Some letters of other languages (one of Pashto's, U+06CD, and all of U+0750 to 077F
  and U+08A0 to 08FF) and Quranic reading marks are missing. Titles in the window's own lists and labels use the system's fixed-width font, which has no Arabic:
  they show question marks there.
- Kolibri's tools for a class (lessons and quizzes put together by a teacher, reports for coaches, sharing with other devices on the network) are not here.
- Apps that write on a canvas do so with the system's bitmap font, so their text looks coarse. Some that need newer features of a browser may not run.

## Tests

- `tests/run_host_tests.sh EducationTest EducationThreadTest`: tables of contents, downloads that stop everywhere, checksums, pages, progress and the service, with a
  made-up course (`tests/EducationTestData.hpp`), also cut short and with bits flipped. With `TCOS_EDUCATION_SAMPLES=<folder>` it also reads real ones.
- `UiGuideTest` (`tests/UiGuide/Education.inc`): the window.
- `tests/education_qemu.sh`: in the real kernel under QEMU, on the real network: adds a course, downloads a lesson of each kind and shows them.
