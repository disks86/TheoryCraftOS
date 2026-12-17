R"PLAYER(/* TheoryCraftOS - the exercise player of the Education application. Copyright (C) 2026 Christopher Schaefer. AGPL-3.0-or-later. */
.tx{line-height:1.2;white-space:normal}
.tx-n{white-space:nowrap}
.tx-v{display:inline-block;text-align:center;white-space:nowrap}
.tx-left{text-align:left}.tx-right{text-align:right}.tx-center{text-align:center}
.tx-r{display:block;line-height:1.2}
.tx-b{display:block;border-top:.05em solid;box-sizing:border-box}
.tx-d{display:block;line-height:0;position:relative}
.tx-fr{margin:0 .1em}
.tx-x{font-size:70%}
.tx-i{display:inline-block}
.tx-sp{display:inline-block}
.tx-s{display:inline-block;overflow:visible}
.tx-a{position:absolute;left:50%;margin-left:-.3em;top:0;width:.6em;height:100%}
.tx-w{left:0;margin-left:0;width:100%}
.tx-o{font-size:150%;line-height:.8;vertical-align:-.12em}
.tx-g{font-size:170%;vertical-align:-.18em}
.tx-c{display:inline-block;position:relative}
.tx-c svg{position:absolute;left:0;top:0;width:100%;height:100%}
.tx-box{border:.06em solid;padding:.2em .25em}
.tx-h{visibility:hidden}
.tx-z{display:inline-block;width:0;white-space:nowrap}
.tx-bf{font-weight:bold}.tx-it{font-style:italic}.tx-tt{font-family:monospace}.tx-ca{font-family:serif;font-style:italic}
.tx i{font-family:serif;font-size:106%}
/* the page */
*{box-sizing:border-box}
body{margin:0;background:#fff;color:#1b1b1b;font:16px/1.5 sans-serif}
header{border-bottom:1px solid #c4c7cc;background:#f3f5f8;padding:8px 20px}
h1{font-size:18px;margin:0 0 4px;line-height:1.3}
.goal-row{display:flex;flex-wrap:wrap;align-items:center;gap:6px 14px;font-size:14px;color:#3c4043}
#dots{display:flex;gap:4px}
.dot{display:block;width:20px;height:20px;line-height:18px;border-radius:10px;text-align:center;font-size:13px;border:1px solid #80868b;background:#fff;color:#1b1b1b}
.dot.yes{background:#2b6e1f;border-color:#2b6e1f;color:#fff}
.dot.no{background:#e4e6ea}
.dot.next{border-style:dashed}
.track{display:block;width:120px;height:10px;border:1px solid #80868b;background:#fff}
#bar{display:block;height:8px;background:#2b6e1f}
main{max-width:760px;padding:16px 20px 90px}
#questions nav{display:flex;flex-wrap:wrap;gap:4px;margin-top:8px}
.number{min-width:32px;padding:2px 6px;border:1px solid #80868b;border-radius:4px;background:#fff;color:#1b1b1b}
.number.done{background:#dbe7f7;border-color:#2a5ea8}
.number.now{outline:2px solid #1b1b1b;font-weight:bold}
.quiz-question[hidden]{display:none}
.score{font-size:24px;font-weight:bold}
.marks li{margin:4px 0}
.marks .yes{color:#2b6e1f}
.marks .no{color:#b3241c}
footer{position:fixed;left:0;right:0;bottom:0;background:#f3f5f8;border-top:1px solid #c4c7cc;padding:8px 20px;display:flex;flex-wrap:wrap;align-items:center;gap:8px}
#said{flex:1 1 200px;min-height:24px}
#said.right{color:#2b6e1f;font-weight:bold}
#said.wrong{color:#b3241c;font-weight:bold}
#said.problem,#said.wait{color:#7a4a00}
button{font:inherit;font-size:15px;padding:6px 14px;border:1px solid #5f6368;border-radius:4px;background:#fff;color:#1b1b1b}
button:hover{background:#eaf1fb}
button:disabled{color:#80868b;border-color:#c4c7cc;background:#f3f5f8}
button:focus,input:focus,select:focus,textarea:focus{outline:3px solid #f0a500;outline-offset:1px}
button.main{background:#1865a8;border-color:#1865a8;color:#fff}
button.main:disabled{background:#9db7cf;border-color:#9db7cf;color:#fff}
button.small{font-size:14px;padding:3px 9px}
button[aria-pressed="true"]{background:#1865a8;border-color:#1865a8;color:#fff}
[hidden]{display:none !important}
/* text */
.p{margin:0 0 14px}
.p.formula{padding:2px 0}
.p.title,.title{font-weight:bold}
h2,h3,h4,h5,h6{margin:16px 0 8px;line-height:1.3}
h2{font-size:20px}h3{font-size:18px}h4,h5,h6{font-size:16px}
ul,ol{margin:0 0 14px;padding-left:28px}
blockquote{margin:0 0 14px;padding:4px 14px;border-left:4px solid #9aa0a6;background:#f7f8fa}
pre{background:#f3f5f8;padding:8px;overflow:auto}
hr{border:0;border-top:1px solid #c4c7cc;margin:16px 0}
img{max-width:100%}
.link{text-decoration:underline}
.columns{display:flex;flex-wrap:wrap;gap:24px}
.columns>div{flex:1 1 300px}
.tables{overflow-x:auto;margin:0 0 14px}
table{border-collapse:collapse}
td,th{padding:5px 10px;border:1px solid #c4c7cc}
th{background:#f3f5f8}
.missing{color:#7a4a00;border:1px dashed #b88a3a;padding:1px 6px}
.note{font-size:14px;color:#3c4043}
/* answers */
.widget.block{display:block;margin:0 0 16px}
.widget.w-definition{position:relative}
input.answer{font:inherit;vertical-align:middle;width:110px;padding:4px 6px;border:1px solid #5f6368;border-radius:3px;background:#fff;color:#1b1b1b}
input.answer.small{width:62px}
.expression input.answer{width:280px;max-width:100%}
.keys{display:flex;flex-wrap:wrap;gap:4px;margin-top:6px}
.read{min-height:26px;font-size:14px;color:#3c4043;margin-top:4px}
select{font:inherit;vertical-align:middle;padding:4px 6px;border:1px solid #5f6368;border-radius:3px;background:#fff;color:#1b1b1b}
fieldset.choices{border:0;margin:0;padding:0}
legend{padding:0 0 6px;font-size:14px;color:#3c4043}
.choice{display:flex;align-items:flex-start;gap:10px;padding:8px 10px;border:1px solid #c4c7cc;margin-top:-1px}
.choice:hover{background:#f5f8fd}
.choice.chosen{background:#e4eefa}
.choice input{margin:5px 0 0;flex:none}
.letter{flex:none;font-weight:bold;width:16px}
.choice-text{flex:1 1 auto;min-width:0}
.choice-text .p:last-child{margin-bottom:0}
.why{margin-top:6px;font-size:14px;color:#3c4043;border-left:3px solid #9aa0a6;padding-left:8px}
.sorting td{text-align:center}
.matrix{display:inline-flex;align-items:center;vertical-align:middle;gap:6px}
.matrix table{border-left:2px solid #1b1b1b;border-right:2px solid #1b1b1b}
.matrix td{border:0;padding:3px}
.cards{display:flex;flex-direction:column;align-items:flex-start;gap:6px;min-height:46px}
.cards.across,.bank{display:flex;flex-direction:row;flex-wrap:wrap;gap:8px}
.bank{margin-bottom:10px}
.card-slot{display:flex;align-items:center}
.card-slot .card{flex:1 1 auto}
.card{display:flex;font-size:16px;align-items:center;gap:8px;min-height:40px;min-width:44px;padding:6px 12px;border:1px solid #5f6368;border-radius:4px;background:#fff;touch-action:none;user-select:none}
.card-text{flex:1 1 auto;text-align:center}
.card-text img{display:block;pointer-events:none}
.card.fixed{background:#f3f5f8;border-color:#c4c7cc}
.card.held{background:#e4eefa;border-color:#1865a8}
.card-x{padding:0 6px;border:0}
.matcher td,.matcher th{border:0;background:none;vertical-align:top;padding:4px 14px 4px 0;text-align:left}
.matcher td .card{margin:0 0 6px}
.matcher .card-slot{align-items:stretch}
.matcher .cards{gap:0;align-items:stretch}
.label-image{position:relative;margin-bottom:8px}
.label-image img{display:block}
.legend{display:flex;justify-content:space-between;gap:12px;font-size:14px;color:#3c4043;margin:0 0 6px}
.before{margin-right:6px}
.marker{position:absolute;width:26px;height:26px;margin:-13px 0 0 -13px;padding:0;line-height:22px;border-radius:13px;border:2px solid #fff;background:#1865a8;color:#fff;font-size:13px;text-align:center}
.marker:hover{background:#0f4c80}
.marker.done{background:#2b6e1f}
.marker-row{display:flex;flex-wrap:wrap;align-items:center;gap:8px;margin:4px 0}
.marker-number{flex:none;font-weight:bold;width:24px}
.group{border:1px solid #c4c7cc;padding:12px}
.said{margin-left:10px}
.said.right{color:#2b6e1f;font-weight:bold}.said.wrong{color:#b3241c;font-weight:bold}
.fold{border:0;background:none;color:#1865a8;text-decoration:underline;padding:0}
.folded{border-left:4px solid #9db7cf;padding:6px 12px;margin:6px 0}
.passage{border:1px solid #c4c7cc;padding:10px 14px;max-height:420px;overflow:auto}
.passage-row{display:flex;gap:10px}
.passage-lines{flex:none;width:34px;font-size:13px;color:#3c4043;text-align:right}
.passage-lines span{display:block;height:24px;line-height:24px}
.passage-text{flex:1 1 auto;min-width:0;line-height:24px}
.passage-text .p{margin:0;text-indent:20px}
.passage-text sup{line-height:0}
.question-mark{background:#5a5a5a;color:#fff;padding:0 8px;margin-right:4px;font-size:14px}
.circle-mark{display:inline-block;width:20px;height:20px;line-height:20px;border-radius:10px;vertical-align:middle;background:#5a5a5a;color:#fff;font-size:13px;text-align:center;text-indent:0;margin-right:4px}
.sentence-mark{color:#3c4043;font-size:14px}
.footnotes{margin-top:10px;border-top:1px solid #c4c7cc;padding-top:6px}
textarea.answer-long{display:block;width:100%;font:inherit;padding:6px 8px;border:1px solid #5f6368;border-radius:3px;background:#fff;color:#1b1b1b}
.note.over{color:#b3241c;font-weight:bold}
.blank{min-width:72px;min-height:30px;padding:2px 10px;border:1px dashed #5f6368;vertical-align:middle;text-indent:0}
.blank.filled{border-style:solid;background:#e4eefa}
.blank[aria-pressed="true"]{border:2px solid #1865a8;background:#e4eefa;color:#1b1b1b}
.blank.up{vertical-align:super;font-size:80%}.blank.down{vertical-align:sub;font-size:80%}
.uses{font-size:13px;color:#3c4043}
.step{margin-bottom:10px}
.widget video{display:block;width:100%;background:#000}
.reaction{display:flex;flex-wrap:wrap;align-items:center;gap:8px}
.reaction-arrow{width:100px;text-align:center;font-size:14px;line-height:18px}
.molecule svg{display:inline-block;vertical-align:middle}
input.answer.wide{width:200px}
.lights-row{display:flex;gap:4px;margin-bottom:4px}
.light{width:52px;height:52px;padding:0;border-radius:4px;background:#115511}
.light:hover{background:#1c6b1c}
.light.on,.light.on:hover{background:#55dd55}
.light:disabled{background:#115511}.light.on:disabled{background:#55dd55}
.simulator label{display:block;margin:0 0 6px}
.simulator button{margin:0 0 10px}
.transformations{margin:6px 0 0}
.transformations li{margin:0 0 6px}
.transformations label{margin-right:8px}
/* pictures and graphs */
figure{margin:0}
.picture-box,.graphie{display:inline-block;position:relative;max-width:100%}
.picture-box>img,.graphie>img{display:block}
.picture-box .graphie{display:block}
figcaption{font-size:14px;color:#3c4043;margin-top:4px}
.plane{position:relative;border:1px solid #9aa0a6;background:#fff;user-select:none;touch-action:none;box-sizing:content-box}
.plane-back,.plane-layer{position:absolute;left:0;top:0}
.plane-back img{display:block;max-width:none}
.plane-layer svg{display:block}
.handle{position:absolute;padding:0;width:18px;height:18px;margin:-9px 0 0 -9px;border-radius:9px;border:2px solid #fff;box-shadow:0 0 0 1px #3c4043;touch-action:none}
.handle.open{background:#fff !important;border-color:#1865a8}
.tick{position:absolute;font-size:12px;line-height:14px;color:#3c4043;background:#fff}
.tick-x{transform:translate(-50%,0)}
.tick-y{transform:translate(-100%,-50%)}
.axis{position:absolute;font-size:15px;line-height:18px}
.plane-label{position:absolute;white-space:nowrap;line-height:1.2;padding:7px;transform:translate(-50%,-50%)}
.plane-label.locked{padding:0;font-size:16px}
.plane-label.locked.small{font-size:14px}
.plane-label.locked.large{font-size:20px}
.at-above{transform:translate(-50%,-100%)}
.at-above-right{transform:translate(0,-100%)}
.at-right{transform:translate(0,-50%)}
.at-below-right{transform:translate(0,0)}
.at-below{transform:translate(-50%,0)}
.at-below-left{transform:translate(-100%,0)}
.at-left{transform:translate(-100%,-50%)}
.at-above-left{transform:translate(-100%,-100%)}
.kinds{display:flex;flex-wrap:wrap;gap:6px;margin:8px 0}
.plot{display:flex}
.plot-ticks{position:relative;width:44px;flex:none;font-size:12px;line-height:14px}
.plot-ticks span{position:absolute;right:6px;transform:translate(0,-50%)}
.plot-names{position:relative;margin-left:44px;font-size:13px;line-height:16px}
.plot-names span{position:absolute;top:4px;text-align:center;transform:translate(-50%,0)}
.plot-x{margin-left:44px;font-size:14px}
.plot-y{font-size:14px;margin-bottom:4px}
.measurer{position:relative;overflow:hidden;border:1px solid #c4c7cc}
.measure{position:absolute}
.measure-body{display:block;padding:0;border:0;background:none;border-radius:0;touch-action:none}
.measure-body:hover{background:none}
.measure-body svg{display:block}
.measure-turn{position:absolute;padding:0;touch-action:none;width:16px;height:16px;border-radius:8px;background:#1865a8;border:2px solid #fff}
/* hints */
.hint{display:flex;gap:12px;border-left:4px solid #9db7cf;padding:6px 0 6px 12px;margin:0 0 12px}
.hint-number{flex:none;font-size:13px;color:#3c4043;padding-top:2px}
.hint-text{flex:1 1 auto;min-width:0}
.hint-text .p:last-child{margin-bottom:0}
/* videos, recordings, slides */
#media video{display:block;width:100%;max-height:calc(100vh - 130px);background:#000}
#media audio{display:block;width:100%}
#media img{display:block;max-width:100%;max-height:70vh;margin:0 auto}
.slide-row{display:flex;align-items:center;justify-content:center;gap:16px;margin:12px 0}
)PLAYER"
