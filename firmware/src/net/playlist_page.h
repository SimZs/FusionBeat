#pragma once

// Self-contained on-device editor; no LittleFS web assets or external CDN needed.
namespace net {
inline constexpr char kPlaylistPage[] = R"FUSIONBEAT_HTML(<!doctype html>
<html lang="hu">
<head><link rel="icon" href="/favicon.png" type="image/png">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Lejátszási lista</title>
<style>
:root{color-scheme:dark;font:15px system-ui,sans-serif;background:#101827;color:#e7eefb}
*{box-sizing:border-box}body{max-width:1250px;margin:auto;padding:20px}
h1{font-size:1.5rem;margin:0 0 4px}p{line-height:1.4}.hint{color:#aebed4;margin:4px 0 18px}
.bar{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin:14px 0}
button,input,select{font:inherit}button{background:#254666;border:1px solid #597ca5;border-radius:7px;color:#fff;padding:8px 12px;cursor:pointer}
button:hover{background:#31618d}button:disabled{opacity:.5;cursor:default}.primary{background:#006c9d;border-color:#2c9fd3}
input,select{background:#152339;color:#fff;border:1px solid #52647b;border-radius:5px;padding:7px}
input{width:100%}input:focus,select:focus{outline:2px solid #55b6eb}#search{max-width:300px;margin-right:auto}
input[type=checkbox]{width:20px;height:20px;padding:0;accent-color:#2c9fd3}
.player{border:1px solid #3b526d;border-radius:9px;padding:12px 14px;margin:14px 0 20px;background:#17253a}
.player .bar{margin:8px 0}.player select{min-width:220px;max-width:100%;flex:1}
.player h2{font-size:1rem;margin:0}.player p{margin:5px 0}
#player-status{color:#a5dbfb}#player-status.error{color:#ffadad}
#status{min-height:23px;color:#a5dbfb}#status.error{color:#ffadad}#status.ok{color:#98e3b4}
.wrap{overflow-x:auto;border:1px solid #3b526d;border-radius:9px}
table{border-collapse:collapse;width:100%;min-width:920px}th,td{border-bottom:1px solid #304259;padding:7px;text-align:left}
th{background:#1b2d45;position:sticky;top:0}td:first-child{color:#9db2cc;width:38px}
.name{min-width:170px}.url{min-width:300px}.genre{min-width:110px}.meta{min-width:90px}.gain{min-width:86px}
.actions{white-space:nowrap}.actions button{padding:5px 8px;margin-right:3px}.danger{background:#67333c;border-color:#b66a77}
.note{color:#aebed4;font-size:.88rem}#count{color:#aebed4}
.settings{display:flex;flex-wrap:wrap;align-items:center;gap:8px;margin:8px 0 14px}.settings label{color:#aebed4}
.clock-settings,.weather-settings,.led-settings,.nameday-settings,.tts-settings{padding:10px;border:1px solid #3b526d;border-radius:8px}.clock-settings input,.weather-settings input{width:min(100%,220px)}.weather-settings select{max-width:250px}.led-settings input[type=range]{width:min(100%,180px)}.tts-settings input[type=number]{width:100px}.tts-settings input[type=time]{width:125px}
.remote-settings{border:1px solid #3b526d;border-radius:8px;margin:10px 0 18px;padding:10px;background:#131f31}
.remote-settings summary{cursor:pointer;font-weight:650;color:#a5dbfb}.remote-settings .bar{margin:12px 0 7px}
.remote-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(270px,1fr));gap:6px;margin-top:10px}
.remote-row{background:#17253a;border-radius:6px;padding:7px 9px;min-width:0}.remote-row strong{display:block}
.remote-codes{font:12px ui-monospace,monospace;color:#aebed4;overflow-wrap:anywhere}.remote-active{outline:2px solid #55b6eb}
</style>
</head>
<body>
<h1>Lejátszási lista</h1>
<p><a href="/wifi" style="color:#80d2ff">Wi-Fi beállítás és hálózatváltás →</a></p>
<div class="settings"><label for="display-language">Kijelző nyelve:</label>
  <select id="display-language"><option>Nyelvek betöltése…</option></select>
  <label for="display-theme">Kijelző témája:</label>
  <select id="display-theme"><option value="dark">Sötét</option><option value="light">Világos</option></select>
  <label><input id="display-theme-automatic" type="checkbox"> Napszak szerinti mód</label>
  <label><input id="display-brightness-automatic" type="checkbox"> Napszak szerinti fényerő</label>
  <button id="language-template" type="button">Nyelvi minta letöltése</button>
  <button id="language-import" type="button">Nyelvi csomag feltöltése</button>
  <input id="language-file" type="file" accept=".json,application/json" hidden>
  <select id="language-remove" aria-label="Törlendő felhasználói nyelv"><option value="">Felhasználói nyelv…</option></select>
  <button id="language-delete" class="danger" type="button" disabled>Törlés</button>
  <span id="settings-status" class="note" role="status"></span>
</div>
<div class="settings nameday-settings">
  <label><input id="namedays-enabled" type="checkbox" disabled> Névnapok megjelenítése</label>
  <strong id="namedays-current">Nincs névnapfájl telepítve</strong>
  <button id="namedays-import" type="button">Névnapfájl feltöltése / cseréje</button>
  <input id="namedays-file" type="file" accept=".json,application/json" hidden>
  <button id="namedays-delete" class="danger" type="button" disabled>Törlés</button>
  <span id="namedays-status" class="note" role="status"></span>
</div>
<div class="settings clock-settings">
  <label for="ntp-server">NTP időszerver:</label>
  <input id="ntp-server" type="text" maxlength="63" value="pool.ntp.org" spellcheck="false">
  <label for="clock-region">Kontinens</label><select id="clock-region"></select>
  <label for="time-zone">Város</label>
  <select id="time-zone"><option>Időzónák betöltése…</option></select>
  <label for="clock-format">Óraformátum:</label>
  <select id="clock-format"><option value="locale">Nyelv szerinti</option><option value="24">24 órás</option><option value="12">12 órás (AM/PM)</option></select>
  <button id="clock-save" type="button">Órabeállítás mentése</button>
</div>
<div class="settings tts-settings">
  <label><input id="tts-enabled" type="checkbox"> Pontos idő bemondása (TTS)</label>
  <label for="tts-interval">Időköz (perc):</label>
  <select id="tts-interval"><option value="15">15</option><option value="30">30</option><option value="60" selected>60</option></select>
  <label><input id="tts-quiet-enabled" type="checkbox"> Csendes időszak</label>
  <input id="tts-quiet-from" type="time" value="23:00" step="60">
  <label for="tts-quiet-from">-tól</label>
  <input id="tts-quiet-to" type="time" value="07:00" step="60">
  <label for="tts-quiet-to">-ig</label>
  <button id="tts-save" type="button">TTS-beállítás mentése</button>
  <button id="tts-test" class="primary" type="button">Bemondás tesztelése</button>
  <span id="tts-status" class="note" role="status">A bemondás nyelve mindig követi a kijelző nyelvét.</span>
</div>
<div class="settings weather-settings">
  <label for="weather-country">Ország:</label>
  <select id="weather-country"><option value="">Automatikus</option></select>
  <label for="weather-location">Időjárási hely:</label>
  <input id="weather-location" type="text" maxlength="63" placeholder="Település neve" spellcheck="false">
  <button id="weather-save" type="button">Hely keresése és mentése</button>
  <span id="weather-status" class="note" role="status">Open-Meteo · nincs szükség API-kulcsra</span>
</div>
<div id="led-panel" class="settings led-settings" hidden>
  <label><input id="led-enabled" type="checkbox"> LED világítás</label>
  <label for="led-effect">Fényeffekt:</label>
  <select id="led-effect"><option value="0">Sztereó fényjáték</option><option value="1">Lüktető hullám</option><option value="2">Csillámlás</option><option value="3">Fényvonal</option></select>
  <label for="led-brightness">Fényerő:</label>
  <input id="led-brightness" type="range" min="0" max="100" value="60"><output id="led-brightness-value">60%</output>
  <label for="led-count">LED-ek száma:</label>
  <input id="led-count" type="number" min="1" max="144" value="1" style="width:90px">
  <label><input id="led-screensaver" type="checkbox"> Pulzálás képernyővédőnél</label>
  <button id="led-save" type="button">LED-beállítás mentése</button>
</div>
<details class="remote-settings">
  <summary>IR távirányító tanítása</summary>
  <p class="note">A funkciókhoz három külön kód tanítható, így több távirányító vagy alternáló IR-kód is használható. A tanítás közben nyomd meg egyszer a kívánt fizikai gombot.</p>
  <div class="bar">
    <label for="remote-action">Funkció:</label>
    <select id="remote-action"><option>Funkciók betöltése…</option></select>
    <label for="remote-slot">Kódhely:</label>
    <select id="remote-slot"><option value="0">1</option><option value="1">2</option><option value="2">3</option></select>
    <button id="remote-learn" class="primary" type="button" disabled>Tanítás</button>
    <button id="remote-cancel" type="button" disabled>Megszakítás</button>
    <button id="remote-clear" class="danger" type="button" disabled>Kód törlése</button>
  </div>
  <p id="remote-status" class="note" role="status">IR vevő állapotának betöltése…</p>
  <div id="remote-grid" class="remote-grid"></div>
</details>
<p class="hint">A rádió saját playlist-szerkesztője. Ha még nincs FusionBeat-lista, a meglévő Edge-listát olvassa kezdő adatként. Mentéskor külön <code>/data/fusionbeat_playlist.csv</code> készül; az Edge-fájlt nem írja át. Az új lista automatikusan, újraindítás nélkül lép életbe.</p>
<section class="player" aria-label="Lejátszásvezérlés">
  <h2>Lejátszás</h2>
  <div class="bar">
    <button id="previous" type="button" disabled>◀◀ Előző</button>
    <button id="toggle" type="button" disabled>▶ Indítás</button>
    <button id="next" type="button" disabled>Következő ▶▶</button>
    <select id="station-picker" aria-label="Indítandó állomás" disabled><option>Aktív lista betöltése…</option></select>
    <button id="play-selected" class="primary" type="button" disabled>▶ Kiválasztott adó</button>
  </div>
  <p id="player-status" role="status">Lejátszó állapotának betöltése…</p>
  <p class="note">A választó a rádión jelenleg betöltött listát mutatja. Mentés után a lista automatikusan frissül.</p>
</section>
<div class="bar">
  <input id="search" type="search" placeholder="Keresés névben vagy URL-ben" aria-label="Keresés">
  <button id="add" type="button" disabled>+ Állomás</button>
  <button id="import" type="button" disabled>CSV betöltése</button>
  <input id="file" type="file" accept=".csv,.tsv,text/plain" hidden>
  <button id="backup" type="button" disabled>CSV biztonsági másolat</button>
  <button id="save" class="primary" type="button" disabled>Mentés</button>
</div>
<p id="status" role="status">Playlist betöltése…</p>
<p id="count"></p>
<div class="wrap"><table><thead><tr><th>#</th><th>Név</th><th>Stream URL</th><th>Kedvenc</th><th>Műfaj</th><th>MyOnlineRadio ID</th><th>Tanult gain (dB)</th><th>Műveletek</th></tr></thead><tbody id="rows"></tbody></table></div>
<p class="note">A FusionBeat-lista 3. mezője a kedvenc állapot: <code>0</code> vagy <code>1</code>. Régi EDGE-lista betöltésekor az OVOL értékeket biztonságosan figyelmen kívül hagyjuk. Az 5. mező a MyOnlineRadio ID, a 6. mező pedig a lejátszó által tanult automatikus gain. Utóbbi üresen hagyható; első hallgatáskor a rádió kitölti a saját tárában, az export pedig beírja a CSV-be. A mentett lista újraindítás után lép életbe.</p>
<script>
'use strict';
const $=id=>document.getElementById(id);
let rows=[],comments=[],original='',dirty=false,busy=false,editRevision=0;
const PLAYLIST_SCHEMA='#FUSIONBEAT_PLAYLIST_V3';
const PLAYLIST_SCHEMA_V2='#FUSIONBEAT_PLAYLIST_V2';
let activeStations=[],playerBusy=false,pickerEdited=false,playerRefreshBusy=false;
  let installedLanguages=[],availableTimeZones=[],currentLanguage='hu',currentTheme='dark',settingsRevision=-1,settingsRefreshBusy=false;
let remoteActions=[],remoteBusy=false,remoteRefreshBusy=false,remoteRevision=-1;
function status(message,kind=''){$('status').textContent=message;$('status').className=kind;}
function playerStatus(message,kind=''){$('player-status').textContent=message;$('player-status').className=kind;}
function renderLanguages(){
  const display=$('display-language');display.replaceChildren();
  for(const language of installedLanguages){const option=document.createElement('option');option.value=language.code;option.textContent=language.name;display.append(option);}
  display.value=currentLanguage;display.disabled=!installedLanguages.length;
  const remove=$('language-remove');remove.replaceChildren();
  const placeholder=document.createElement('option');placeholder.value='';placeholder.textContent='Felhasználói nyelv…';remove.append(placeholder);
  for(const language of installedLanguages.filter(item=>!item.builtin)){const option=document.createElement('option');option.value=language.code;option.textContent=language.name;remove.append(option);}
  $('language-delete').disabled=true;
}
function renderTimeZones(selected,zones,regions){
  const area=$('clock-region'),city=$('time-zone');
  function option(label,value){
    const o=document.createElement('option');o.textContent=label;o.value=value;return o;
  }
  const current=zones.find(z=>z.id===selected)||zones[0];
  area.replaceChildren();
  (regions||['UTC']).forEach((name,i)=>area.append(option(name,String(i))));
  area.value=String(current?.region??0);
  function cities(){
    const list=zones.filter(z=>(z.region??0)===Number(area.value));
    city.replaceChildren();
    for(const z of list)city.append(option(z.name,z.id));
    city.value=list.find(z=>z.id===selected)?.id||list[0]?.id||'';
    city.disabled=!list.length;
  }
  area.onchange=cities;
  cities();
}
function minutesToTime(value){const minutes=Math.max(0,Math.min(1439,Number(value)||0));return `${String(Math.floor(minutes/60)).padStart(2,'0')}:${String(minutes%60).padStart(2,'0')}`;}
function timeToMinutes(value){const match=/^(\d{2}):(\d{2})$/.exec(value||'');if(!match)return NaN;const hour=Number(match[1]),minute=Number(match[2]);return hour<24&&minute<60?hour*60+minute:NaN;}
const weatherCountryCodes='AD AE AF AG AI AL AM AO AQ AR AS AT AU AW AX AZ BA BB BD BE BF BG BH BI BJ BL BM BN BO BQ BR BS BT BV BW BY BZ CA CC CD CF CG CH CI CK CL CM CN CO CR CU CV CW CX CY CZ DE DJ DK DM DO DZ EC EE EG EH ER ES ET FI FJ FK FM FO FR GA GB GD GE GF GG GH GI GL GM GN GP GQ GR GS GT GU GW GY HK HM HN HR HT HU ID IE IL IM IN IO IQ IR IS IT JE JM JO JP KE KG KH KI KM KN KP KR KW KY KZ LA LB LC LI LK LR LS LT LU LV LY MA MC MD ME MF MG MH MK ML MM MN MO MP MQ MR MS MT MU MV MW MX MY MZ NA NC NE NF NG NI NL NO NP NR NU NZ OM PA PE PF PG PH PK PL PM PN PR PS PT PW PY QA RE RO RS RU RW SA SB SC SD SE SG SH SI SJ SK SL SM SN SO SR SS ST SV SX SY SZ TC TD TF TG TH TJ TK TL TM TN TO TR TT TV TW TZ UA UG UM US UY UZ VA VC VE VG VI VN VU WF WS YE YT ZA ZM ZW'.split(' ');
function renderWeatherCountries(selected=''){
  const select=$('weather-country');select.replaceChildren();
  const automatic=document.createElement('option');automatic.value='';automatic.textContent='Automatikus';select.append(automatic);
  let names=null;try{names=new Intl.DisplayNames([navigator.language||'hu'],{type:'region'});}catch{}
  for(const code of weatherCountryCodes){const option=document.createElement('option');option.value=code;const name=names?.of(code);option.textContent=name&&name!==code?`${code} — ${name}`:code;select.append(option);}
  select.value=weatherCountryCodes.includes(selected)?selected:'';
}
async function loadSettings(showError=true){if(settingsRefreshBusy)return;settingsRefreshBusy=true;try{
  const response=await fetch('/api/settings',{cache:'no-store'});if(!response.ok)throw Error(`HTTP ${response.status}`);
  const settings=await response.json(),revision=Number(settings.revision)||0;
  currentLanguage=settings.language||'hu';currentTheme=settings.theme==='light'?'light':'dark';
  if(settingsRevision!==revision){installedLanguages=Array.isArray(settings.languages)?settings.languages:[];availableTimeZones=Array.isArray(settings.timeZones)?settings.timeZones:[];settingsRevision=revision;renderLanguages();renderTimeZones(settings.timeZone||'Europe/Budapest',availableTimeZones,settings.timeZoneRegions);$('ntp-server').value=settings.ntpServer||'pool.ntp.org';$('clock-format').value=['locale','24','12'].includes(settings.clockFormat)?settings.clockFormat:'locale';}
  else $('display-language').value=currentLanguage;
  const weather=settings.weather||{};renderWeatherCountries(weather.countryCode||'');$('weather-location').value=weather.query||weather.location||'';$('weather-status').textContent=weather.configured?`Open-Meteo · ${weather.location} · ${Number(weather.latitude).toFixed(4)}, ${Number(weather.longitude).toFixed(4)}`:'Open-Meteo · nincs beállított hely, API-kulcs nem szükséges';
  const namedays=settings.namedays||{},namedaysAvailable=Boolean(namedays.available);$('namedays-enabled').checked=namedaysAvailable&&Boolean(namedays.enabled);$('namedays-enabled').disabled=!namedaysAvailable;$('namedays-delete').disabled=!namedaysAvailable;$('namedays-current').textContent=namedaysAvailable?`Aktuális naptár: ${namedays.name||namedays.code}`:'Nincs névnapfájl telepítve';
  const tts=settings.clockTts||{},ttsInterval=Number(tts.intervalMinutes)||60,ttsIntervals=[15,30,60],nearestTtsInterval=ttsIntervals.reduce((best,value)=>Math.abs(value-ttsInterval)<Math.abs(best-ttsInterval)?value:best,ttsIntervals[0]);$('tts-enabled').checked=Boolean(tts.enabled);$('tts-interval').value=String(nearestTtsInterval);$('tts-quiet-enabled').checked=Boolean(tts.quietEnabled);$('tts-quiet-from').value=minutesToTime(tts.quietFrom??1380);$('tts-quiet-to').value=minutesToTime(tts.quietTo??420);$('tts-quiet-from').disabled=!tts.quietEnabled;$('tts-quiet-to').disabled=!tts.quietEnabled;
  const led=settings.ledStrip||{};$('led-panel').hidden=!led.available;if(led.available){$('led-enabled').checked=Boolean(led.enabled);$('led-screensaver').checked=Boolean(led.screensaver);$('led-effect').value=String(Math.max(0,Math.min(3,Number(led.effect)||0)));$('led-brightness').value=String(Math.max(0,Math.min(100,Number(led.brightness)||0)));$('led-brightness-value').value=`${$('led-brightness').value}%`;$('led-count').max=String(Math.max(1,Number(led.maxCount)||144));$('led-count').value=String(Math.max(1,Math.min(Number($('led-count').max),Number(led.count)||1)));}
  $('display-theme-automatic').checked=Boolean(settings.themeAutomatic);$('display-theme-automatic').disabled=!weather.configured;$('display-brightness-automatic').checked=Boolean(settings.brightnessAutomatic);$('display-brightness-automatic').disabled=!weather.configured;$('display-theme').value=currentTheme;$('display-theme').disabled=Boolean(settings.themeAutomatic);
}catch(error){if(showError)$('settings-status').textContent=`Beállítási hiba: ${error.message}`;}
finally{settingsRefreshBusy=false;}}
async function saveDisplayLanguage(){const select=$('display-language');select.disabled=true;$('settings-status').textContent='Mentés…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`language=${select.value}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  currentLanguage=select.value;$('settings-status').textContent='A kijelző nyelve átállítva.';
}catch(error){$('settings-status').textContent=`Mentési hiba: ${error.message}`;await loadSettings();}
  finally{select.disabled=false;}}
async function saveAutomaticTheme(){const toggle=$('display-theme-automatic');toggle.disabled=true;$('settings-status').textContent='Mentés…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`theme_auto=${toggle.checked?1:0}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);$('display-theme').disabled=toggle.checked;$('settings-status').textContent='A napszak szerinti mód mentve.';
}catch(error){$('settings-status').textContent=`Mentési hiba: ${error.message}`;await loadSettings();}finally{toggle.disabled=false;}}
async function saveAutomaticBrightness(){const toggle=$('display-brightness-automatic');toggle.disabled=true;$('settings-status').textContent='Mentés…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`brightness_auto=${toggle.checked?1:0}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);$('settings-status').textContent='A napszak szerinti fényerő mentve.';
}catch(error){$('settings-status').textContent=`Mentési hiba: ${error.message}`;await loadSettings();}finally{toggle.disabled=false;}}
async function saveNamedaysEnabled(){const toggle=$('namedays-enabled'),expected=toggle.checked;toggle.disabled=true;$('namedays-status').textContent='Mentés…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`namedays=${toggle.checked?1:0}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  let applied=false;
  for(let attempt=0;attempt<24&&!applied;attempt++){
    await new Promise(resolve=>setTimeout(resolve,250));await loadSettings(false);
    applied=$('namedays-enabled').checked===expected;
    if(!applied){toggle.checked=expected;toggle.disabled=true;}
  }
  if(!applied)throw Error('A rádió nem igazolta vissza időben a beállítást.');
  $('namedays-status').textContent='A névnap-megjelenítés mentve.';
}catch(error){$('namedays-status').textContent=`Mentési hiba: ${error.message}`;await loadSettings();}finally{await loadSettings(false);}}
async function saveDisplayTheme(){const select=$('display-theme');select.disabled=true;$('settings-status').textContent='Mentés…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`theme=${select.value}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  currentTheme=select.value;$('settings-status').textContent='A kijelző témája átállítva.';
}catch(error){$('settings-status').textContent=`Mentési hiba: ${error.message}`;await loadSettings();}
finally{select.disabled=$('display-theme-automatic').checked;}}
async function saveClockSettings(){const button=$('clock-save');button.disabled=true;$('settings-status').textContent='Órabeállítás mentése…';try{
  const server=$('ntp-server').value.trim(),zone=$('time-zone').value,format=$('clock-format').value;
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`clock=${server}\n${zone}\n${format}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  $('settings-status').textContent='Az órabeállítás mentése folyamatban…';
}catch(error){$('settings-status').textContent=`Órabeállítási hiba: ${error.message}`;await loadSettings();}
finally{button.disabled=false;}}
async function saveClockTts(){const button=$('tts-save'),enabled=$('tts-enabled').checked?1:0,interval=Number($('tts-interval').value),quiet=$('tts-quiet-enabled').checked?1:0,from=timeToMinutes($('tts-quiet-from').value),to=timeToMinutes($('tts-quiet-to').value);if(![15,30,60].includes(interval)||!Number.isInteger(from)||!Number.isInteger(to)){$('tts-status').textContent='Ellenőrizd az időközt és a csendes időszakot.';return;}button.disabled=true;$('tts-status').textContent='TTS-beállítás mentése…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`tts=${enabled}\n${interval}\n${quiet}\n${from}\n${to}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);$('tts-status').textContent='A TTS óra beállítása mentve. A nyelv a kijelző nyelvét követi.';
}catch(error){$('tts-status').textContent=`TTS-beállítási hiba: ${error.message}`;await loadSettings();}finally{button.disabled=false;}}
async function testClockTts(){const button=$('tts-test');button.disabled=true;$('tts-status').textContent='A tesztbemondás előkészítése…';try{
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:'tts_test=1'});if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);$('tts-status').textContent='A tesztbemondás elindult.';
}catch(error){$('tts-status').textContent=`TTS-teszthiba: ${error.message}`;}finally{setTimeout(()=>{button.disabled=false;},2500);}}
async function saveWeatherSettings(){const button=$('weather-save'),country=$('weather-country').value,location=$('weather-location').value.trim();if(location.length<2){$('weather-status').textContent='Adj meg legalább két karaktert.';return;}button.disabled=true;$('weather-status').textContent='Hely keresése az Open-Meteo adatbázisában…';try{
  const previousRevision=settingsRevision;
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`weather=${country}\n${location}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  for(let attempt=0;attempt<15&&settingsRevision===previousRevision;attempt++){await new Promise(resolve=>setTimeout(resolve,800));await loadSettings(false);if(settingsRevision===previousRevision)$('weather-status').textContent='Hely keresése az Open-Meteo adatbázisában…';}
  if(settingsRevision===previousRevision)$('weather-status').textContent='A keresés nem fejeződött be időben. Próbáld újra.';
}catch(error){$('weather-status').textContent=`Időjárás-beállítási hiba: ${error.message}`;}
finally{button.disabled=false;}}
async function saveLedSettings(){const button=$('led-save');button.disabled=true;$('settings-status').textContent='LED-beállítás mentése…';try{
  const enabled=$('led-enabled').checked?1:0,screensaver=$('led-screensaver').checked?1:0,effect=Number($('led-effect').value),brightness=Number($('led-brightness').value),count=Number($('led-count').value);
  const response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`led=${enabled}\n${screensaver}\n${effect}\n${brightness}\n${count}`});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);$('settings-status').textContent='A LED-beállítás mentése folyamatban…';
}catch(error){$('settings-status').textContent=`LED-beállítási hiba: ${error.message}`;await loadSettings();}
finally{button.disabled=false;}}
async function uploadLanguageFile(file){if(!file)return;if(file.size>24*1024)throw Error('A nyelvi csomag legfeljebb 24 KiB lehet.');
  const payload=await file.text();
  const response=await fetch('/api/languages',{method:'POST',headers:{'Content-Type':'application/json','X-FusionBeat-Language':'1'},body:payload});
  const result=await response.text();if(!response.ok)throw Error(result||`HTTP ${response.status}`);return result;
}
async function downloadLanguageTemplate(){
  const response=await fetch('/api/languages',{cache:'no-store'});if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  const blob=await response.blob(),url=URL.createObjectURL(blob),link=document.createElement('a');link.href=url;link.download='FusionBeat-language-template.json';link.click();setTimeout(()=>URL.revokeObjectURL(url),1000);
}
async function removeLanguage(code){
  const response=await fetch('/api/languages/delete',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Language':'1'},body:code});
  const result=await response.text();if(!response.ok)throw Error(result||`HTTP ${response.status}`);return result;
}
async function uploadNamedaysFile(file){if(!file)return;if(file.size>32*1024)throw Error('A névnapfájl legfeljebb 32 KiB lehet.');
  const payload=await file.text();
  const response=await fetch('/api/namedays',{method:'POST',headers:{'Content-Type':'application/json','X-FusionBeat-Namedays':'1'},body:payload});
  const result=await response.text();if(!response.ok)throw Error(result||`HTTP ${response.status}`);return result;
}
async function removeNamedays(){
  const response=await fetch('/api/namedays',{method:'DELETE',headers:{'X-FusionBeat-Namedays':'1'}});
  const result=await response.text();if(!response.ok)throw Error(result||`HTTP ${response.status}`);return result;
}
// The current WebUI is Hungarian as a whole.  Keep this panel consistent until
// the planned full WebUI localization pass can translate every surrounding label.
function remoteLabel(action){return action.label||action.key;}
function selectedRemote(){return {key:$('remote-action').value,slot:Number($('remote-slot').value)||0};}
function renderRemote(state){
  const select=$('remote-action'),previous=select.value;
  if(!select.children.length||remoteActions.length!==select.children.length){select.replaceChildren();for(const action of remoteActions){const option=document.createElement('option');option.value=action.key;option.textContent=remoteLabel(action);select.append(option);}select.value=remoteActions.some(action=>action.key===previous)?previous:(remoteActions[0]?.key||'');}
  const grid=$('remote-grid');grid.replaceChildren();
  for(const action of remoteActions){const row=document.createElement('div');row.className='remote-row'+(state.learning&&state.learningAction===action.key?' remote-active':'');
    const title=document.createElement('strong');title.textContent=remoteLabel(action);row.append(title);
    const codes=document.createElement('div');codes.className='remote-codes';codes.textContent=action.slots.map((slot,index)=>`${index+1}: ${slot?`${slot.protocol} ${slot.code}`:'—'}`).join(' · ');row.append(codes);grid.append(row);}
  const enabled=Boolean(state.enabled);$('remote-learn').disabled=!enabled||remoteBusy;$('remote-clear').disabled=!enabled||remoteBusy;$('remote-cancel').disabled=!state.learning||remoteBusy;
  if(!enabled)$('remote-status').textContent='Az IR vevő nincs engedélyezve vagy nem indult el.';
  else if(state.learning){const action=remoteActions.find(item=>item.key===state.learningAction);$('remote-status').textContent=`Tanítás: ${action?remoteLabel(action):state.learningAction}, ${Number(state.learningSlot)+1}. kódhely — nyomd meg a távirányító gombját.`;}
  else if(state.last)$('remote-status').textContent=`Utolsó vett jel: ${state.last.protocol} ${state.last.code} · ${state.last.symbols} szimbólum`;
  else $('remote-status').textContent='Az IR vevő kész. Válassz funkciót és kódhelyet a tanításhoz.';
}
async function loadRemote(showError=true){if(remoteRefreshBusy)return;remoteRefreshBusy=true;try{
  const response=await fetch('/api/remote',{cache:'no-store'});if(!response.ok)throw Error(`HTTP ${response.status}`);const state=await response.json();remoteActions=Array.isArray(state.actions)?state.actions:[];remoteRevision=Number(state.revision)||0;renderRemote(state);
}catch(error){if(showError)$('remote-status').textContent=`IR állapothiba: ${error.message}`;}finally{remoteRefreshBusy=false;}}
async function remoteCommand(command){if(remoteBusy)return;remoteBusy=true;for(const id of ['remote-learn','remote-clear','remote-cancel'])$(id).disabled=true;try{
  const selected=selectedRemote(),body=command==='cancel'?'cancel':`${command}\n${selected.key}\n${selected.slot}`;
  const response=await fetch('/api/remote',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Remote':'1'},body});if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  $('remote-status').textContent=command==='learn'?'Tanítás elindítva — nyomd meg egyszer a kívánt gombot.':command==='clear'?'A kódhely törölve.':'A tanítás megszakítva.';
}catch(error){$('remote-status').textContent=`IR műveleti hiba: ${error.message}`;}finally{remoteBusy=false;await loadRemote();}}
function markDirty(){editRevision++;dirty=true;$('save').disabled=false;status('Nem mentett változtatások.');}
function safeField(value){return !/[\t\r\n\x00-\x1f]/.test(value);}
function bytes(value){return new TextEncoder().encode(value).length;}
function parse(csv){
  const lines=csv.replace(/^\uFEFF/,'').split(/\r?\n/);
  const fusionBeatV3=lines.some(line=>line===PLAYLIST_SCHEMA);
  const fusionBeatV2=lines.some(line=>line===PLAYLIST_SCHEMA_V2);
  comments=[PLAYLIST_SCHEMA];rows=[];
  for(const line of lines){
    if(!line)continue;
    if(line.startsWith('#')){if(line!==PLAYLIST_SCHEMA&&line!==PLAYLIST_SCHEMA_V2)comments.push(line);continue;}
    const fields=line.split('\t');
    if(!fusionBeatV3&&fields.length>5)fields.splice(5,0,'');
    while(fields.length<6)fields.push('');
    if(!fusionBeatV2&&!fusionBeatV3)fields[2]='0';
    rows.push(fields);
  }
}
function field(row,index,className,placeholder){
  const input=document.createElement('input');
  input.className=className;input.value=row[index]||'';input.placeholder=placeholder;
  input.addEventListener('input',()=>{row[index]=input.value;markDirty();});
  return input;
}
function action(label,title,handler,css=''){
  const button=document.createElement('button');button.type='button';button.textContent=label;
  button.title=title;button.setAttribute('aria-label',title);button.className=css;
  button.addEventListener('click',handler);return button;
}
function favoriteField(row){
  const input=document.createElement('input');input.type='checkbox';input.checked=row[2]==='1';
  input.title='Kedvenc';input.setAttribute('aria-label','Kedvenc');
  input.addEventListener('change',()=>{row[2]=input.checked?'1':'0';markDirty();});return input;
}
function render(){
  const body=$('rows');body.replaceChildren();
  const query=$('search').value.trim().toLocaleLowerCase();
  let visible=0;
  rows.forEach((row,index)=>{
    if(query&&!(`${row[0]} ${row[1]}`).toLocaleLowerCase().includes(query))return;
    visible++;
    const tr=document.createElement('tr');
    const number=document.createElement('td');number.textContent=String(index+1);tr.append(number);
    for(const [column,cls,hint] of [[0,'name','Állomás neve'],[1,'url','http(s)://…']]){
      const td=document.createElement('td');td.append(field(row,column,cls,hint));tr.append(td);
    }
    const favorite=document.createElement('td');favorite.append(favoriteField(row));tr.append(favorite);
    for(const [column,cls,hint] of [[3,'genre','Műfaj'],[4,'meta','pl. 17'],[5,'gain','pl. -3.5']]){
      const td=document.createElement('td');td.append(field(row,column,cls,hint));tr.append(td);
    }
    const td=document.createElement('td');td.className='actions';
    td.append(action('↑','Feljebb',()=>move(index,-1)),action('↓','Lejjebb',()=>move(index,1)),
      action('Törlés','Állomás törlése',()=>remove(index),'danger'));
    tr.append(td);body.append(tr);
  });
  $('count').textContent=`${rows.length} állomás${query?` · ${visible} találat`:''}`;
}
function move(index,direction){const other=index+direction;if(other<0||other>=rows.length)return;
  [rows[index],rows[other]]=[rows[other],rows[index]];markDirty();render();}
function remove(index){if(!confirm(`Törlöd ezt az állomást?\n${rows[index][0]}`))return;
  rows.splice(index,1);markDirty();render();}
function validate(){
  if(rows.length<1||rows.length>512)throw Error('A lista 1–512 állomást tartalmazhat.');
  if(rows.filter(row=>row[2]==='1').length>96)throw Error('Legfeljebb 96 webes kedvenc jelölhető meg.');
  for(let i=0;i<rows.length;i++){
    const row=rows[i],n=i+1;
    if(row.length>16||row.some(value=>!safeField(value)))throw Error(`${n}. sor: tiltott vezérlőkarakter vagy túl sok mező.`);
    if(!row[0]||row[0].startsWith('#')||bytes(row[0])>95)throw Error(`${n}. sor: a név hiányzik, # jellel kezdődik vagy 95 bájtnál hosszabb.`);
    if(!/^https?:\/\//.test(row[1])||bytes(row[1])>255||/\s/.test(row[1]))throw Error(`${n}. sor: érvényes HTTP(S) stream URL szükséges (max. 255 bájt).`);
    try{if(!new URL(row[1]).hostname)throw Error();}catch{throw Error(`${n}. sor: hiányzik a stream URL hosztneve.`);}
    if(row[2]!=='0'&&row[2]!=='1')throw Error(`${n}. sor: a kedvenc mező csak 0 vagy 1 lehet.`);
    if(bytes(row[3]||'')>64)throw Error(`${n}. sor: túl hosszú műfaj.`);
    if(row[4]&&!/^\d{1,9}$/.test(row[4]))throw Error(`${n}. sor: a MyOnlineRadio ID csak számjegy lehet.`);
    if(row[5]&&!/^[+-]?(?:\d+(?:\.\d)?|\.\d)$/.test(row[5]))throw Error(`${n}. sor: a tanult gain egy tizedesjegyű dB érték legyen.`);
    if(row[5]&&(Number(row[5]) < -15||Number(row[5]) > 6))throw Error(`${n}. sor: a tanult gain -15.0 és +6.0 dB közé essen.`);
    if(row.slice(6).some(value=>bytes(value)>64))throw Error(`${n}. sor: túl hosszú további mező.`);
  }
}
async function load(){try{
  const response=await fetch('/api/playlist',{cache:'no-store'});
  if(!response.ok)throw Error(`HTTP ${response.status}`);
  original=await response.text();parse(original);dirty=false;$('save').disabled=true;
  $('add').disabled=false;$('import').disabled=false;$('backup').disabled=false;render();
  status(rows.length?'Playlist betöltve.':'A playlist még üres. Adj hozzá állomást.','ok');
}catch(error){status(`Betöltési hiba: ${error.message}`,'error');}}
async function save(){if(busy)return;try{
  validate();
  const payload=[...comments,...rows.map(row=>row.join('\t'))].join('\n')+'\n';
  if(bytes(payload)>256*1024)throw Error('A playlist nagyobb 256 KiB-nál.');
  busy=true;$('save').disabled=true;status('Mentés…');
  const savingRevision=editRevision;
  const response=await fetch('/api/playlist',{method:'POST',headers:{'Content-Type':'text/plain; charset=utf-8','X-FusionBeat-Editor':'1'},body:payload});
  const result=await response.text();
  if(!response.ok)throw Error(result||`HTTP ${response.status}`);
  original=payload;dirty=editRevision!==savingRevision;
  status(dirty?'Mentve, de közben további módosítás történt: ments újra.':'Mentve. Az új lista betöltése folyamatban…',dirty?'':'ok');
  if(!dirty){setTimeout(async()=>{await startPlayer();status('Mentve. Az új lista újraindítás nélkül aktív.','ok');},700);}
}catch(error){status(`Mentési hiba: ${error.message}`,'error');}
finally{busy=false;$('save').disabled=!dirty;}}
async function refreshPlayer(){if(playerRefreshBusy)return;playerRefreshBusy=true;try{
  const response=await fetch('/api/player',{cache:'no-store'});
  if(!response.ok)throw Error(`HTTP ${response.status}`);
  const state=await response.json();
  const ready=Boolean(state.ready)&&activeStations.length>0;
  for(const id of ['previous','toggle','next','station-picker','play-selected'])$(id).disabled=!ready||playerBusy;
  $('toggle').textContent=state.playing?'⏸ Szünet':'▶ Indítás';
  if(!pickerEdited&&state.station>0)$('station-picker').value=String(state.station);
  const name=activeStations[state.station-1]||'Ismeretlen állomás';
  playerStatus(ready?`${state.playing?'Szól':'Áll'} · ${state.station}/${state.count} · ${name}`:
    'A lejátszó nem érhető el. Ellenőrizd a playlistet és a DAC-ot.',ready?'':'error');
}catch(error){playerStatus(`Állapotlekérdezési hiba: ${error.message}`,'error');}
finally{playerRefreshBusy=false;}}
async function startPlayer(){try{
  const response=await fetch('/api/stations',{cache:'no-store'});
  if(!response.ok)throw Error(`HTTP ${response.status}`);
  activeStations=[];
  const picker=$('station-picker');picker.replaceChildren();
  for(const line of (await response.text()).split(/\r?\n/)){
    if(!line)continue;
    const tab=line.indexOf('\t');if(tab<1)continue;
    const number=Number(line.slice(0,tab));if(!Number.isInteger(number)||number<1)continue;
    const name=line.slice(tab+1);activeStations[number-1]=name;
    const option=document.createElement('option');option.value=String(number);
    option.textContent=`${number}. ${name}`;picker.append(option);
  }
  await refreshPlayer();
}catch(error){playerStatus(`Állomáslista betöltési hiba: ${error.message}`,'error');}
setInterval(refreshPlayer,3000);}
async function playerCommand(action){if(playerBusy)return;playerBusy=true;try{
  const response=await fetch('/api/player',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Player':'1'},body:action});
  if(!response.ok)throw Error((await response.text())||`HTTP ${response.status}`);
  if(action.startsWith('play:')||action==='prev'||action==='next')pickerEdited=false;
  await new Promise(resolve=>setTimeout(resolve,350));
}catch(error){playerStatus(`Lejátszásvezérlési hiba: ${error.message}`,'error');}
finally{playerBusy=false;await refreshPlayer();}}
$('station-picker').addEventListener('change',()=>{pickerEdited=true;});
$('display-language').addEventListener('change',saveDisplayLanguage);
$('display-theme').addEventListener('change',saveDisplayTheme);
$('display-theme-automatic').addEventListener('change',saveAutomaticTheme);
$('display-brightness-automatic').addEventListener('change',saveAutomaticBrightness);
$('namedays-enabled').addEventListener('change',saveNamedaysEnabled);
$('clock-save').addEventListener('click',saveClockSettings);
$('tts-save').addEventListener('click',saveClockTts);
$('tts-test').addEventListener('click',testClockTts);
$('tts-quiet-enabled').addEventListener('change',event=>{$('tts-quiet-from').disabled=!event.target.checked;$('tts-quiet-to').disabled=!event.target.checked;});
$('weather-save').addEventListener('click',saveWeatherSettings);
$('led-save').addEventListener('click',saveLedSettings);
$('led-brightness').addEventListener('input',event=>{$('led-brightness-value').value=`${event.target.value}%`;});
$('remote-learn').addEventListener('click',()=>remoteCommand('learn'));
$('remote-clear').addEventListener('click',()=>remoteCommand('clear'));
$('remote-cancel').addEventListener('click',()=>remoteCommand('cancel'));
$('language-template').addEventListener('click',async()=>{$('settings-status').textContent='Nyelvi minta készítése…';try{await downloadLanguageTemplate();$('settings-status').textContent='A nyelvi minta letöltve.';}catch(error){$('settings-status').textContent=`Minta letöltési hiba: ${error.message}`;}});
$('language-import').addEventListener('click',()=>$('language-file').click());
$('language-file').addEventListener('change',async event=>{const file=event.target.files?.[0];if(!file)return;$('settings-status').textContent='Nyelvi csomag ellenőrzése és mentése…';try{
  await uploadLanguageFile(file);$('settings-status').textContent='A nyelvi csomag elmentve. Az új nyelv újraindítás után jelenik meg.';
}catch(error){$('settings-status').textContent=`Nyelvi csomag hiba: ${error.message}`;}finally{event.target.value='';}});
$('language-remove').addEventListener('change',event=>{$('language-delete').disabled=!event.target.value;});
$('language-delete').addEventListener('click',async()=>{const code=$('language-remove').value;if(!code)return;
  if(!confirm('Biztosan törlöd ezt a felhasználói nyelvet? A lista újraindítás után frissül.'))return;
  $('language-delete').disabled=true;$('settings-status').textContent='Nyelvi csomag törlése…';try{
    await removeLanguage(code);$('settings-status').textContent='A nyelvi csomag törölve. A lista újraindítás után frissül.';installedLanguages=installedLanguages.filter(language=>language.code!==code);renderLanguages();
  }catch(error){$('settings-status').textContent=`Törlési hiba: ${error.message}`;$('language-delete').disabled=false;}});
$('namedays-import').addEventListener('click',()=>$('namedays-file').click());
$('namedays-file').addEventListener('change',async event=>{const file=event.target.files?.[0];if(!file)return;$('namedays-status').textContent='Névnapfájl ellenőrzése és mentése…';try{
  await uploadNamedaysFile(file);$('namedays-status').textContent='A névnapfájl azonnal aktív lett.';await loadSettings(false);
}catch(error){$('namedays-status').textContent=`Névnapfájl-hiba: ${error.message}`;}finally{event.target.value='';}});
$('namedays-delete').addEventListener('click',async()=>{if(!confirm('Biztosan törlöd az aktuális névnapfájlt?'))return;$('namedays-delete').disabled=true;$('namedays-status').textContent='Névnapfájl törlése…';try{
  await removeNamedays();$('namedays-status').textContent='A névnapfájl törölve.';await loadSettings(false);
}catch(error){$('namedays-status').textContent=`Törlési hiba: ${error.message}`;await loadSettings(false);}});
$('previous').addEventListener('click',()=>playerCommand('prev'));
$('toggle').addEventListener('click',()=>playerCommand('toggle'));
$('next').addEventListener('click',()=>playerCommand('next'));
$('play-selected').addEventListener('click',()=>playerCommand(`play:${$('station-picker').value}`));
$('search').addEventListener('input',render);
$('import').addEventListener('click',()=>$('file').click());
$('file').addEventListener('change',async event=>{
  const file=event.target.files?.[0];if(!file)return;
  try{
    if(dirty&&!confirm('A nem mentett változtatásokat eldobod?'))return;
    const previousRows=rows,previousComments=comments;
    parse(await file.text());
    try{validate();}catch(error){rows=previousRows;comments=previousComments;throw error;}
    $('search').value='';markDirty();render();status(`${rows.length} állomás betöltve; még nincs elmentve a rádióra.`);
  }catch(error){status(`CSV betöltési hiba: ${error.message}. Tabulátorral tagolt fájl szükséges.`,'error');}
  finally{event.target.value='';}
});
$('add').addEventListener('click',()=>{rows.push(['','','0','','']);$('search').value='';markDirty();render();
  const inputs=$('rows').lastElementChild?.querySelectorAll('input');if(inputs?.length)inputs[0].focus();});
$('save').addEventListener('click',save);
$('backup').addEventListener('click',async()=>{try{status('Aktuális kedvencek beolvasása…');
  const response=await fetch('/api/playlist',{cache:'no-store'});if(!response.ok)throw Error(`HTTP ${response.status}`);
  const current=await response.text(),blob=new Blob([current],{type:'text/tab-separated-values;charset=utf-8'});
  const url=URL.createObjectURL(blob),link=document.createElement('a');link.href=url;link.download='fusionbeat-playlist-backup.csv';
  link.click();setTimeout(()=>URL.revokeObjectURL(url),1000);status('Biztonsági másolat elkészült.','ok');
}catch(error){status(`CSV exportálási hiba: ${error.message}`,'error');}});
window.addEventListener('beforeunload',event=>{if(dirty){event.preventDefault();event.returnValue='';}});
function boot(){loadSettings();setInterval(()=>loadSettings(false),1500);loadRemote();setInterval(()=>loadRemote(false),1000);load();startPlayer();}
boot();
</script>
</body>
</html>)FUSIONBEAT_HTML";
} // namespace net
