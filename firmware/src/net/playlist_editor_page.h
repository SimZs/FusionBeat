#pragma once

namespace net {
inline constexpr char kPlaylistEditorPage[] = R"FB_EDITOR(<!doctype html>
<html lang="hu"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover"><title>FusionBeat Playlist editor</title><link rel="icon" href="/favicon.png" type="image/png"><style>
:root {
  color-scheme:dark; --bg:#090e16; --panel:#111a27; --panel2:#172334; --line:#293a50;
  --text:#edf5ff; --muted:#95a8bd; --blue:#03a9f4; font:15px system-ui,-apple-system,Segoe UI,sans-serif;
  --columns:32px minmax(150px,1.2fr) minmax(225px,2fr) 58px minmax(94px,.8fr) minmax(120px,1fr) 75px 128px;
}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text)}
.shell{max-width:1240px;height:100vh;height:100dvh;margin:auto;padding:0 18px;display:flex;flex-direction:column}
header,.toolbar,.summary{display:flex;align-items:center;gap:8px;flex:none}
header{border-bottom:1px solid var(--line);padding:8px 0;gap:12px}
.brand{font-weight:800;margin-right:auto}.brand i{color:var(--blue);font-style:normal}
nav{display:flex;gap:5px}nav a{color:var(--muted);text-decoration:none;border-radius:9px;padding:9px 11px;min-height:42px;display:grid;place-items:center}
nav a.active,nav a:hover{color:white;background:var(--panel2)}
.web-language select{width:142px;min-height:40px}
h1{font-size:1.4rem;margin:8px 0 4px}
.note,#status,#count,.column-head{color:var(--muted);line-height:1.4}
.toolbar{flex-wrap:wrap;margin:5px 0}
.toolbar input[type=search]{flex:1;min-width:190px}
input,select,button{font:inherit}
input,select{min-height:42px;border:1px solid var(--line);border-radius:9px;background:var(--panel2);color:var(--text);padding:8px 10px;width:100%}
input[type=checkbox]{width:22px;min-height:22px;accent-color:var(--blue)}
button{min-height:42px;border:1px solid var(--line);border-radius:9px;background:var(--panel2);color:var(--text);padding:8px 12px;cursor:pointer}
button:hover{border-color:var(--blue)}button:disabled{opacity:.45;cursor:not-allowed}
button.primary{background:var(--blue);border-color:var(--blue);color:#00131c;font-weight:700}
button.danger{color:#ffc3ca;border-color:#773945}
.summary{align-items:baseline;justify-content:space-between;border-bottom:1px solid var(--line);padding:5px 0;gap:12px}
.summary p{margin:0}#status{overflow-wrap:anywhere}#count{font-variant-numeric:tabular-nums;flex-shrink:0}
.list-scroll{flex:1;min-height:0;overflow:auto;overscroll-behavior:contain;scroll-padding-top:2.3rem}
.stations{display:grid;gap:6px}
.station,.column-head{display:grid;grid-template-columns:var(--columns);gap:8px;align-items:center;padding:8px;border:1px solid transparent}
.column-head{position:sticky;top:0;z-index:1;background:var(--bg);font-size:.8rem;font-weight:600}
.station{background:var(--panel);border-color:var(--line);border-radius:10px}
.station>span,.favorite{text-align:center;color:var(--muted)}
.field{min-width:0}.field label{display:none}
.input-action{display:flex;gap:5px;min-width:0}.input-action input{min-width:0;flex:1}
.test-play{position:relative;flex:0 0 43px;width:43px;padding:0;color:#8bdcff}
.test-play::before{content:'';position:absolute;left:16px;top:13px;border-left:12px solid currentColor;border-top:8px solid transparent;border-bottom:8px solid transparent}
.test-play.stopping::before{left:14px;top:13px;width:15px;height:15px;border:0;background:currentColor}
.actions{display:flex;gap:4px}.actions button{padding:5px 8px;min-width:40px}
.empty{text-align:center;padding:25px;color:var(--muted);background:var(--panel);border-radius:12px}
@media(max-width:1120px){
  .station{grid-template-columns:36px 1fr 1fr}
  .column-head{display:none}.list-scroll{scroll-padding-top:4px}
  .field label{display:block;color:var(--muted);font-size:.74rem;margin:0 0 3px}
  .station .url,.station .name{grid-column:2/4}.station .actions{grid-column:2/4;justify-content:flex-end}
  .station .favorite,.station .meta{grid-column:2}.station .genre,.station .gain{grid-column:3}
}
@media(max-width:850px){
  .shell{padding:0 10px}header{gap:6px}.brand{font-size:.9rem}
  nav a{font-size:0;padding:7px;min-width:42px}nav a:nth-child(1)::after{content:'▶';font-size:16px}nav a:nth-child(2)::after{content:'☷';font-size:20px}nav a:nth-child(3)::after{content:'⚙';font-size:18px}
  .web-language select{width:54px;padding:5px}
}
@media(max-width:580px){
  h1{display:none}.toolbar{display:grid;grid-template-columns:1fr 1fr;gap:4px}
  .toolbar input[type=search]{grid-column:1/-1;min-width:0}
  .toolbar button{padding:4px;font-size:.86rem}.summary{font-size:.85rem;gap:6px}
}
@media(max-height:480px){
  h1{display:none}header,.toolbar,.summary{padding-block:2px;margin-block:0}
  header nav a,.web-language select,.toolbar button,.toolbar input{min-height:30px;padding-block:3px}
}
</style></head><body><div class="shell">
<header><div class="brand"><i>FUSION</i>BEAT</div><nav><a href="/">Player</a><a class="active" aria-current="page" href="/playlist">Playlist editor</a><a href="/settings">Beállítások</a></nav><label class="web-language"><select id="web-language" aria-label="Nyelv"><option>🌐</option></select></label></header>
<h1>Playlist editor</h1>
<div class="toolbar"><input id="search" type="search" aria-label="Keresés névben vagy URL-ben" placeholder="Keresés névben vagy URL-ben"><button id="add">＋ Állomás</button><button id="import">CSV betöltése</button><input id="file" type="file" accept=".csv,.tsv,text/plain" hidden><button id="backup">Biztonsági másolat</button><button class="primary" id="save" disabled>Mentés</button></div>
<div class="summary"><p id="status" role="status" aria-live="polite">Playlist betöltése…</p><p id="count"></p></div>
<main class="list-scroll" id="list-scroll" aria-label="Playlist editor" tabindex="0">
<div class="column-head" aria-hidden="true"><span>#</span><span>Név</span><span>Stream URL</span><span class="favorite">Kedvenc</span><span>Műfaj</span><span>META ID / URL</span><span>Gain dB</span></div>
<div class="stations" id="stations"></div>
<p class="note">Mezők: név, HTTPS/HTTP stream URL, kedvenc, műfaj, MyOnlineRadio ID / Icecast JSON URL és a tanult automatikus gain. A gain üresen hagyható; a FusionBeat hallgatás közben megtanulja és exportkor visszaírja.</p></main></div>
<script src="/i18n.js"></script><script>'use strict';const $=id=>document.getElementById(id),tr=text=>window.fbTr?window.fbTr(text):text;const SCHEMA='#FUSIONBEAT_PLAYLIST_V3',GENRES=['','Custom','Pop','Blues','Rock','Metal','Jazz','Country','Reggae','Swing','Voice','Soul','DrumAndBass','Techno','Disco'];let rows=[],comments=[],dirty=false,saving=false,editNumber=0,noticeNumber=0,lastRevision,awaitingRevision,browserPreview=null,browserPreviewButton=null;const enc=new TextEncoder(),sleep=ms=>new Promise(resolve=>setTimeout(resolve,ms));
function message(s,error=false) {
  awaitingRevision=undefined;
  $('status').textContent=s;
  $('status').style.color=error?'#ffadb8':'';
  return ++noticeNumber;
}
function observeRevision(revision) {
  lastRevision=revision;
  if (revision!==undefined && awaitingRevision!==undefined && revision!==awaitingRevision)
    message(tr('Mentve, újraindítás nélkül aktív.'));
}
function mark(){dirty=true;editNumber++;$('save').disabled=saving}
function genreCode(value){let raw=String(value||'').trim();if(!raw)return '';return GENRES.find(code=>code&&code.toLowerCase()===raw.toLowerCase())||''}function normalize(row){while(row.length<6)row.push('');row[3]=genreCode(row[3]);return row.slice(0,16)}
function parse(text){rows=[];comments=[];for(let line of text.replace(/^\uFEFF/,'').split(/\r?\n/)){if(!line)continue;if(line.startsWith('#')){if(!line.startsWith('#FUSIONBEAT_PLAYLIST_'))comments.push(line);continue}let r=line.split('\t');if(r.length>=2){if(r[2]!=='0'&&r[2]!=='1')r.splice(2,0,'0');rows.push(normalize(r))}}}
function input(value,cls,placeholder){let x=document.createElement('input');x.value=value||'';x.className=cls;x.placeholder=placeholder;x.oninput=mark;return x}function genreSelect(value){let x=document.createElement('select'),labels=[tr('Alap / semleges'),tr('Egyéni'),'Pop','Blues','Rock','Metal','Jazz','Country','Reggae','Swing',tr('Beszéd'),'Soul','Drum & Bass','Techno','Disco'];x.replaceChildren(...GENRES.map((code,i)=>new Option(labels[i],code)));x.value=genreCode(value);return x}function field(label,node,cls=''){let d=document.createElement('div');d.className=`field ${cls}`;let l=document.createElement('label');l.textContent=label;const control=node.matches('input,select')?node:node.querySelector('input');control.setAttribute('aria-label',label);d.append(l,node);return d}function actionField(label,node,action,title,cls=''){let wrap=document.createElement('div'),button=document.createElement('button');wrap.className='input-action';button.type='button';button.className='test-play';button.title=title;button.setAttribute('aria-label',title);button.onclick=()=>action(button);wrap.append(node,button);return field(label,wrap,cls)}
function stopBrowserPreview(){if(browserPreview){browserPreview.pause();browserPreview.removeAttribute('src');browserPreview.load();browserPreview=null}if(browserPreviewButton){browserPreviewButton.classList.remove('stopping');browserPreviewButton=null}}
async function playInBrowser(url,button){if(browserPreviewButton===button){stopBrowserPreview();message(tr('Böngészős próba leállítva.'));return}stopBrowserPreview();let parsed;try{parsed=new URL(url);if(!/^https?:$/.test(parsed.protocol))throw 0}catch{message(tr('Hibás HTTP(S) stream URL.'),true);return}let audio=new Audio(parsed.href);audio.preload='none';browserPreview=audio;browserPreviewButton=button;button.classList.add('stopping');audio.onerror=()=>{if(browserPreview===audio){stopBrowserPreview();message(tr('A böngésző nem tudta lejátszani ezt a streamet.'),true)}};try{await audio.play();if(browserPreview===audio)message(`${tr('Böngészős próba')}: ${parsed.host}`)}catch(error){if(browserPreview===audio){stopBrowserPreview();message(error?.message||tr('A böngészős lejátszás nem indult el.'),true)}}}
async function radioCommand(body){let response=await fetch('/api/player',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Player':'1'},body});if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`)}
async function editorAllowed(){try{let response=await fetch('/api/player',{cache:'no-store'});if(!response.ok)return true;let current=await response.json();if(current.source!=='dlna'){observeRevision(current.playlistRevision);return true;}stopBrowserPreview();location.replace('/');return false}catch{return true}}
async function playOnRadio(index){if(dirty){message(tr('A rádiós próbához előbb mentsd el a módosított lejátszási listát.'),true);return}if(!await editorAllowed())return;try{await radioCommand('source:web');for(let attempt=0;attempt<15;attempt++){await sleep(100);let state=await fetch('/api/player',{cache:'no-store'}).then(r=>r.ok?r.json():null);if(state?.source==='web'&&state.count>=index+1)break}await radioCommand(`play:${index+1}`);message(`${tr('Lejátszás a rádión')}: ${rows[index][0]}`)}catch(error){message(error.message||tr('A rádiós lejátszás nem indult el.'),true)}}

function render() {
  stopBrowserPreview();
  const query = $('search').value.trim().toLowerCase();
  const items = document.createDocumentFragment();
  let matches = 0;
  rows.forEach((row, index) => {
    if (query && !row.some(value => value.toLowerCase().includes(query))) return;
    items.append(stationCard(row, index));
    matches++;
  });
  $('count').textContent = `${rows.length} ${tr('állomás')}${query ? ` · ${matches} ${tr('találat')}` : ''}`;
  if (!matches) {
    const empty = document.createElement('div');
    empty.className = 'empty';
    empty.textContent = tr('Nincs megjeleníthető állomás.');
    items.append(empty);
  }
  $('stations').replaceChildren(items);
}
function stationCard(r, i) {
  const card = document.createElement('article');
  card.className = 'station';
  card.dataset.index = i;
  const no = document.createElement('span');
  no.textContent = i+1;
  const name = input(r[0],'',tr('Rádió neve')), url = input(r[1],'','https://…');
  const meta = input(r[4],'','ID / https://…'), gain = input(r[5],'','pl. -2.5');
  for (const [node,col] of [[name,0],[url,1],[meta,4],[gain,5]]) {
    node.oninput = () => { r[col]=node.value; mark(); };
  }
  meta.title = 'MyOnlineRadio ID / Icecast status-json.xsl URL';
  meta.onblur = () => { meta.value = r[4] = meta.value.trim(); };
  url.onblur = () => { url.value = r[1] = url.value.trim(); };
  const fav = document.createElement('input');
  fav.type='checkbox';
  fav.checked=r[2]==='1';
  fav.onchange=()=>{r[2]=fav.checked?'1':'0';mark()};
  const genre=genreSelect(r[3]);
  genre.onchange=()=>{r[3]=genre.value;mark()};
  const actions=document.createElement('div');
  actions.className='actions';
  for (const [txt,fn,cl] of [['↑',()=>move(i,-1)],['↓',()=>move(i,1)],['🗑',()=>remove(i),'danger']]) {
    const button=document.createElement('button');
    button.textContent=txt;
    button.className=cl||'';
    button.onclick=fn;
    actions.append(button);
  }
  card.append(no,actionField(tr('Név'),name,()=>playOnRadio(i),tr('Lejátszás a rádión'),'name'),
    actionField('Stream URL',url,button=>playInBrowser(url.value,button),tr('Lejátszás a böngészőben'),'url'),
    field(tr('Kedvenc'),fav,'favorite'),field(tr('Műfaj'),genre,'genre'),field('META ID / URL',meta,'meta'),
    field('Gain dB',gain,'gain'),actions);
  return card;
}
function revealRow(index, selector) {
  const card = $('stations').querySelector(`[data-index="${index}"]`);
  if (!card) return;
  card.querySelector(selector)?.focus({preventScroll:true});
  card.scrollIntoView({block:'nearest'});
}
function move(i,d){let j=i+d;if(j<0||j>=rows.length)return;[rows[i],rows[j]]=[rows[j],rows[i]];mark();render();revealRow(j,d<0?'.actions button:first-child':'.actions button:nth-child(2)')}function remove(i){if(confirm(`Törlöd?\n${rows[i][0]}`)){rows.splice(i,1);mark();render()}}
function validate(){if(!rows.length||rows.length>512)throw Error('A lista 1–512 állomást tartalmazhat.');rows.forEach((r,i)=>{
  r[1] = r[1].trim();
  r[4] = r[4].trim();
  if (r[4] && !/^\d{1,9}$/.test(r[4])) {
    try {
      const u = new URL(r[4]);
      if (!/^https?:\/\/[^/:?#]/.test(r[4]) || /[^\x21-\x7e]|[#\\]/.test(r[4]) ||
          u.username || u.password || r[4].length > 255) throw Error();
    } catch { throw Error('#'+(i+1)+' – META: MyOnlineRadio ID / Icecast HTTP(S) URL (max. 255)'); }
  }
  if(!r[0]||enc.encode(r[0]).length>95)throw Error(`${i+1}. sor: hibás név.`);try{let u=new URL(r[1]);if(!/^https?:$/.test(u.protocol))throw 0}catch{throw Error(`${i+1}. sor: hibás HTTP(S) URL.`)}if(!['0','1'].includes(r[2]))throw Error(`${i+1}. sor: hibás kedvenc mező.`);if(!GENRES.includes(r[3]))throw Error(`${i+1}. sor: ismeretlen műfaj.`);if(r[5]&&(isNaN(r[5])||Number(r[5])< -15||Number(r[5])>6))throw Error(`${i+1}. sor: a gain -15 és +6 dB között lehet.`)})}
async function load(){try{if(!await editorAllowed())return;let r=await fetch('/api/playlist',{cache:'no-store'});if(!r.ok)throw Error(`HTTP ${r.status}`);parse(await r.text());dirty=false;$('save').disabled=true;render();message(tr('Playlist betöltve.'))}catch(e){message(e.message,true)}}

async function save() {
  if (saving) return;
  saving = true;
  $('save').disabled = true;
  try {
    if (!await editorAllowed()) return;
    validate();
    const text = [SCHEMA,...comments,...rows.map(r=>r.join('\t'))].join('\n')+'\n';
    if (enc.encode(text).length>256*1024) throw Error(tr('A lista túl nagy.'));
    const revisionBeforeSave = lastRevision, submittedEdit = editNumber;
    const savingNotice = message(tr('Mentés…'));
    const response = await fetch('/api/playlist',{method:'POST',headers:{'Content-Type':'text/plain; charset=utf-8','X-FusionBeat-Editor':'1'},body:text});
    if (!response.ok) throw Error(await response.text());
    dirty = submittedEdit !== editNumber;
    if (noticeNumber === savingNotice) {
      message(tr('Mentve. Az új playlist betöltése folyamatban…'));
      awaitingRevision = revisionBeforeSave;
      observeRevision(lastRevision);
    }
  } catch (e) {
    message(e.message,true);
  } finally {
    saving = false;
    $('save').disabled = !dirty;
  }
}
$('search').oninput=()=>{render();$('list-scroll').scrollTop=0};
$('add').onclick=()=>{
  $('search').value='';
  rows.push(['','','0','','','']);
  mark();
  render();
  revealRow(rows.length-1,'.name input');
};
$('save').onclick=save;$('import').onclick=()=>$('file').click();$('file').onchange=async e=>{let f=e.target.files[0];if(!f)return;if(dirty&&!confirm(tr('Eldobod a nem mentett módosításokat?')))return;try{parse(await f.text());validate();mark();render();message(tr('Fájl betöltve; a rádióra még nincs elmentve.'))}catch(x){message(x.message,true)}e.target.value=''};$('backup').onclick=async()=>{if(!await editorAllowed())return;let r=await fetch('/api/playlist',{cache:'no-store'}),b=new Blob([await r.text()],{type:'text/tab-separated-values'}),u=URL.createObjectURL(b),a=document.createElement('a');a.href=u;a.download='fusionbeat-playlist.csv';a.click();setTimeout(()=>URL.revokeObjectURL(u),1000)};window.onbeforeunload=e=>{if(dirty){e.preventDefault();e.returnValue=''}};window.addEventListener('fusionbeat-i18n-ready',render);load();setInterval(editorAllowed,1000);
</script></body></html>)FB_EDITOR";
} // namespace net
