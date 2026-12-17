R"PLAYER(// TheoryCraftOS - the exercise player of the Education application: a quiz.
// Copyright (C) 2026 Christopher Schaefer. GNU Affero General Public License, version 3 or later.
//
// The page has its state as JSON in <script id="state">: {title, quiz: {questions: [{item, from}], answered: [true, ...], over, right: [true, ...] (when it is over)}}.
// The questions are q<number>/files/<item>.json. An answer is sent to /answer as {question, correct} when it changes and can be told right from wrong; the learner
// is not told which it is before the quiz is over. What is written into a question stays while the page is open.
'use strict';
(function () {
  const state = JSON.parse(document.getElementById('state').textContent), quiz = state.quiz, $ = (id) => document.getElementById(id);
  if (!quiz) return;
  const Exercise = window.Exercise, count = quiz.questions.length, pages = [], answered = quiz.answered.slice(), sent = [], asking = new Set();
  const plural = (n, one, many) => (n === 1 ? one : many.replace('%', n));
  const say = (kind, text) => { $('said').className = kind; $('said').textContent = text; };
  let at = 0, sure = false, later = 0;

  const list = element('nav', 'questions');
  list.setAttribute('aria-label', 'Questions');
  const numbers = quiz.questions.map((q, n) => {
    const b = element('button', 'number', String(n + 1));
    b.type = 'button';
    b.addEventListener('click', () => show(n));
    list.appendChild(b);
    return b;
  });
  $('questions').appendChild(list);
  function element(tag, name, text) { const e = document.createElement(tag); if (name) e.className = name; if (text !== undefined) e.textContent = text; return e; }

  function draw() {
    const done = answered.filter(Boolean).length;
    $('goal').textContent = 'Question ' + (at + 1) + ' of ' + count + ': ' + quiz.questions[at].from;
    $('part').textContent = plural(done, '1 answer', '% answers');
    numbers.forEach((b, n) => {
      b.className = 'number' + (n === at ? ' now' : '') + (answered[n] ? ' done' : '');
      b.setAttribute('aria-label', 'Question ' + (n + 1) + (answered[n] ? ', answered' : ', not answered'));
      if (n === at) b.setAttribute('aria-current', 'true'); else b.removeAttribute('aria-current');
    });
    $('back').disabled = at === 0;
    $('next').disabled = at + 1 >= count;
  }

  // What the question that is shown has as its answer is sent if it is another one than before.
  function keep() {
    clearTimeout(later);
    const n = at, page = pages[n];
    if (!page || !page.question) return Promise.resolve();
    const s = page.question.score();
    if (s.kind !== 'right' && s.kind !== 'wrong') return Promise.resolve();
    const right = s.kind === 'right';
    if (sent[n] === right) return Promise.resolve();
    sent[n] = right;
    const work = fetch('answer', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ question: n, correct: right }) })
      .then((r) => { if (!r.ok) throw new Error('refused'); answered[n] = true; draw(); })
      .catch(() => { sent[n] = undefined; say('problem', 'This answer could not be saved. It may be that the quiz has ended.'); })
      .finally(() => asking.delete(work));
    asking.add(work);
    return work;
  }
  function changed() {
    sure = false;
    $('hand-in').textContent = 'Hand In';
    if ($('said').className !== 'problem') say('', '');
    clearTimeout(later);
    later = setTimeout(keep, 400);
  }

  function show(n) {
    if (n < 0 || n >= count) return;
    keep();
    if (pages[at]) pages[at].box.hidden = true;
    at = n;
    Exercise.files('q' + n + '/files/');      // (where the pictures of this one are)
    if (pages[n]) { pages[n].box.hidden = false; enter(n); } else load(n);
    draw();
    window.scrollTo(0, 0);
  }
  function enter(n) { const first = at === n && pages[n].question && pages[n].box.querySelector('input.answer'); if (first) first.focus({ preventScroll: true }); }
  function load(n) {
    const page = pages[n] = { box: element('div', 'quiz-question'), question: null };
    $('question').appendChild(page.box);
    page.box.textContent = 'Opening the question...';
    fetch('q' + n + '/files/' + encodeURIComponent(quiz.questions[n].item) + '.json').then((r) => (r.ok ? r.json() : Promise.reject(new Error('missing')))).then((data) => {
      Exercise.files('q' + n + '/files/');
      page.box.textContent = '';
      const question = Exercise.fill(page.box, data.question, () => { if (at === n) changed(); });
      Exercise.files('q' + at + '/files/');
      if (question.unsupported || !question.checkable) page.box.appendChild(element('p', 'note', 'This question has a part that cannot be shown here. Leave it out and tell your teacher.'));
      else page.question = question;
      if (page.question && answered[n]) page.box.insertBefore(element('p', 'note', 'You have answered this question before. A new answer takes its place.'), page.box.firstChild);
      enter(n);
    }).catch(() => { page.box.textContent = 'This question could not be read. Leave it out and tell your teacher.'; });
  }

  function handIn() {
    keep();
    Promise.all(Array.from(asking)).then(() => {
      const open = count - answered.filter(Boolean).length;
      if (!sure) {
        sure = true;
        $('hand-in').textContent = 'Hand In Now';
        say('wait', (open ? plural(open, '1 question has no answer. ', '% questions have no answer. ') : '') + 'After that the answers cannot be changed. Choose Hand In Now to finish.');
        return;
      }
      fetch('finish', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{}' }).then((r) => (r.ok ? r.json() : Promise.reject(new Error('refused')))).then(result)
        .catch(() => say('problem', 'The quiz could not be handed in. Try again.'));
    });
  }

  function result(now) {
    const right = now.right.filter(Boolean).length, box = $('question');
    document.querySelector('footer').hidden = true;
    $('questions').hidden = true;
    $('goal').textContent = 'This quiz is over.';
    $('part').textContent = '';
    box.textContent = '';
    const line = element('p', 'score', right + ' of ' + count + ' right');
    line.tabIndex = -1;
    box.appendChild(line);
    const table = element('ol', 'marks');
    quiz.questions.forEach((q, n) => {
      const how = now.right[n] ? 'right' : now.answered[n] ? 'wrong' : 'no answer';
      const row = element('li', now.right[n] ? 'yes' : 'no', q.from + ': ' + how);
      table.appendChild(row);
    });
    box.appendChild(table);
    line.focus();
  }

  $('title').textContent = state.title || '';
  if (quiz.over) { result(quiz); return; }
  $('back').addEventListener('click', () => show(at - 1));
  $('next').addEventListener('click', () => show(at + 1));
  $('hand-in').addEventListener('click', handIn);
  document.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && !e.defaultPrevented && e.target && e.target.tagName === 'INPUT') { e.preventDefault(); if (at + 1 < count) show(at + 1); else keep(); }
  });
  const first = answered.indexOf(false);
  show(first < 0 ? 0 : first);
})();
)PLAYER"
