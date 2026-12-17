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

**Classes** is for teachers and parents:

- A class has a name and learners: *Add to Class* (or Enter in the list). Somebody can be in several classes. For a group inside a class, make another class.
- A *lesson* is a list of things from any courses, in the order they are to be done. A *quiz* takes 5 to 50 questions, in turn, from the exercises put into it. *New Lesson* and
  *New Quiz* make one; then find something on the Learn page and choose *Add to "..."* (Ctrl+L, in the Class menu and the list's menu) for a lesson, a topic or a whole course.
  A quiz takes only exercises that are downloaded, and only those of their questions that the computer can check.
- *Give* shows it to the learners of the class, first on their Learn page. The questions of a quiz are chosen then and are the same for everybody. *Close* takes a lesson away again and ends a quiz.
- The learner answers the questions of a quiz in any order, can change an answer until *Hand In*, and sees what was right only after that. Nothing says so before, there are no hints, and quizzes do not
  change the progress in the courses.
- The table below shows how far the class is, by learner or by contents (for a quiz: by question). *Save Report...* writes it as a table (CSV) for a spreadsheet.

All of this is on one computer, where the learners take turns or each has a name to choose; nothing is sent to other computers.

## Where things are

| | |
| --- | --- |
| `/AppStore/Education/content/databases/<channel>.sqlite3` | the table of contents of a course, as Kolibri publishes it |
| `/AppStore/Education/content/storage/a/b/<md5>.<ending>` | the files, as Kolibri names them. One that several lessons use is there once |
| `/AppStore/Education/Downloads` | what is not finished |
| `/AppStore/Education/Learners/<learner>.json` | the name and the progress of a learner |
| `/AppStore/Education/classes.json` | the classes with their lessons and quizzes. The answers are in the files of the learners |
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
| `Classroom`, `ClassService` | the classes; what a learner was given, quizzes, and the reports |
| `H5p` | activities in the H5P format, see below |
| `CoursePages` | a lesson as something the page view can load, see below |
| `Player/*.inc` | the pages made here: the player for videos, sounds and slides, the one for quizzes, and the one for exercises, which draws Khan Academy's questions ("Perseus"): text with formulas, and 38 kinds of parts with their checks |
| `CourseService` | all of it on threads that exist only while there is something to do |
| `EducationWindow`, `ClassesPanel` | the window. Pages are shown by the web browser, embedded in its viewer mode, PDF documents by `gui::PdfView` |

Pages come from three kinds of made-up addresses, and no other is answered, so that a lesson never reaches the network, whatever its scripts ask for:

- `https://<lesson>.lesson.internal/` is the system's own player. Only it may report answers and progress.
- `https://<quiz>.quiz.internal/` is the player again, for a quiz of the learner's class. Only it may hand in answers.
- `https://<lesson>.app.internal/` has the files of an app or a book. Its scripts are the course's: they see only their own files, and cannot report anything.

A link to the Internet asks first and then opens in the web browser. Everything that comes from a file or a server is checked: tables with missing columns, trees that go
round in circles, names, sizes after unpacking.

### Activities in the H5P format

H5P activities carry their own program, but need the core library of [h5p-php-library](https://github.com/h5p/h5p-php-library) around it, which is under the GPL 3 (with jQuery, MIT). It is not in this
repository, so a build has it only if you put it there:

1. `python3 scripts/make_h5p_core.py --list` prints the addresses of the files that are needed, of one fixed version. Put them in `build/h5p-core`, in the folders they have there (`js`, `styles`, ...).
2. Configure again. CMake says "with H5P's core library" when it found them; `-DTCOS_H5P_CORE=<folder>` names another folder.

A build without it says "Cannot be shown here" at these lessons, and does not count them as something to finish.

## Limits

- Activities in the H5P format need a build with H5P's core library, see above. 14 of the 158 courses looked at have some.
- Khan Academy questions whose answer is checked by a program on the Internet (programs to write, embedded pages) are not supported; such a question says so and is not counted. Videos, simulations and Python
  programs that are not in the course are named where they would stand, and the rest of the question counts. An answer in words cannot be checked: a question with nothing else lets the learner go on.
- Courses in Arabic, Persian and Urdu are shown with joined letters from right to left, in one plain style (not the sloping Nastaliq of
  printed Urdu). Some letters of other languages (one of Pashto's, U+06CD, and all of U+0750 to 077F
  and U+08A0 to 08FF) and Quranic reading marks are missing. Titles in the window's own lists and labels use the system's fixed-width font, which has no Arabic:
  they show question marks there.
- Classes are on one computer. Kolibri's sharing with other devices on the network, its accounts with passwords, and groups inside a class are not here.
- Some apps that need newer features of a browser may not run.

## Tests

- `tests/run_host_tests.sh EducationTest EducationThreadTest`: tables of contents, downloads that stop everywhere, checksums, pages, progress and the service, with a
  made-up course (`tests/EducationTestData.hpp`), also cut short and with bits flipped. With `TCOS_EDUCATION_SAMPLES=<folder>` it also reads real ones.
- `UiGuideTest` (`tests/UiGuide/Education.inc`): the window.
- `tests/education_qemu.sh`: in the real kernel under QEMU, on the real network: adds a course, downloads a lesson of each kind and shows them.
