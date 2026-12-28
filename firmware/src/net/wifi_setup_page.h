#pragma once

namespace net {
inline constexpr char kWifiSetupPage[] = R"FUSIONBEAT_WIFI(<!doctype html>
<html lang="hu"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Wi-Fi beállítás</title><link rel="icon" href="/favicon.png" type="image/png">
<style>
:root{color-scheme:dark;font:16px system-ui,sans-serif;background:#101827;color:#e7eefb}
*{box-sizing:border-box}body{max-width:660px;margin:auto;padding:22px}h1{font-size:1.6rem;margin:0 0 8px}
p{line-height:1.45;color:#b7c9df}.card{background:#17253a;border:1px solid #3b526d;border-radius:10px;padding:16px;margin:16px 0}
button,input{font:inherit}button{background:#254666;border:1px solid #597ca5;border-radius:7px;color:white;padding:10px 12px;cursor:pointer}
button:hover{background:#31618d}button:disabled{opacity:.55}input{width:100%;background:#101827;color:white;border:1px solid #617793;border-radius:6px;padding:10px}
label{display:block;margin:12px 0 5px}.network{width:100%;display:flex;justify-content:space-between;margin:5px 0;text-align:left}.muted{color:#9eafc7}
.saved-row{display:flex;align-items:center;justify-content:space-between;gap:10px;border-top:1px solid #334760;padding:9px 0}.saved-row button{background:#67333c;border-color:#b66a77}
#status{min-height:25px;color:#a5dbfb}.error{color:#ffadad!important}.ok{color:#98e3b4!important}
[hidden]{display:none!important}a{color:#80d2ff}.language-bar{display:flex;justify-content:flex-end}.web-language select{width:150px;background:#17253a;color:#e7eefb;border:1px solid #3b526d;border-radius:7px;padding:8px}
</style></head><body>
<div class="language-bar"><label class="web-language"><select id="web-language" aria-label="Nyelv"><option>🌐</option></select></label></div>
<h1>Wi-Fi beállítás</h1>
<p>Válassz hálózatot, majd a következő oldalon írd be a jelszót. A készülék csak sikeres csatlakozás után menti az új kapcsolatot. Az Edge Wi-Fi fájlt nem módosítja.</p>
<p id="current" class="muted">Kapcsolat ellenőrzése…</p>
<p id="playlist-link"><a href="/">← Playlist és lejátszás</a></p>
<div class="card"><strong>Mentett hálózatok</strong><div id="saved" class="muted">Betöltés…</div><button type="button" id="wifi-import">wifi.csv importálása</button><input id="wifi-file" type="file" accept=".csv,text/csv,text/plain" hidden><div id="wifi-import-status" role="status"></div>
<p class="muted">Az „Elfelejtés” a FusionBeat beállítását módosítja, az Edge eredeti fájlját nem. A jelenlegi kapcsolat újraindításig megmarad; az utolsó hálózat elfelejtése után indítsd újra a rádiót az AP képernyő teszteléséhez.</p></div>
<div id="network-page" class="card"><strong>Közeli hálózatok</strong><div id="networks" class="muted">Keresés…</div>
<button id="refresh" type="button">Hálózatok keresése</button>
<button id="manual" type="button">Rejtett SSID megadása</button>
<p class="muted">A keresés leállítja az aktuális rádiólejátszást.</p></div>
<form id="form" class="card" autocomplete="off" hidden><strong>Wi-Fi jelszó megadása</strong>
<label for="ssid">Hálózat neve (rejtett SSID is megadható)</label><input id="ssid" maxlength="32" required>
<label for="password">Wi-Fi jelszó</label><input id="password" type="password" minlength="8" maxlength="63" autocomplete="new-password" placeholder="Nyílt hálózatnál maradjon üresen">
<p class="muted">A jelszó nem jelenik meg a hálózatlistában vagy a naplóban.</p>
<button id="back" type="button">← Vissza</button>
<button id="submit" type="submit">Csatlakozás és mentés</button></form>
<p id="status" role="status">Állapot betöltése…</p>
<script src="/i18n.js"></script><script defer src="/wifi-import.js"></script><script>
'use strict';
const $=id=>document.getElementById(id),tr=text=>window.fbTr?window.fbTr(text):text;let previous='',previousSaved='',busy=false;
function showForm(ssid){$('ssid').value=ssid;$('password').value='';$('network-page').hidden=true;$('form').hidden=false;
  (ssid?$('password'):$('ssid')).focus();}
async function forget(ssid,current){
  const warning=tr(current?'Ez a jelenlegi Wi-Fi. A kapcsolat újraindításig megmarad, utána az AP indulhat.':'Ezt a hálózatot a FusionBeat többé nem próbálja automatikusan.');
  if(!confirm(`Elfelejted: ${ssid}?\n${warning}`))return;
  try{const response=await fetch('/api/wifi/forget',{method:'POST',headers:{'X-FusionBeat-Wifi':'1','Content-Type':'text/plain'},body:ssid});
    if(!response.ok)throw Error(await response.text());previousSaved='';await refresh();
    $('status').textContent=tr('Hálózat elfelejtve. Ha ez volt az utolsó mentett kapcsolat, indítsd újra a rádiót az AP képernyőhöz.');
  }catch(error){$('status').textContent=`Elfelejtés sikertelen: ${error.message}`;$('status').className='error';}}
window.fbWifiUpdated=()=>{previousSaved='';refresh()};
function render(data){
  $('playlist-link').hidden=!data.connected;
  $('current').textContent=data.connected?`${tr('Kapcsolódva')}: ${data.ssid||'Wi-Fi'} · IP: ${location.host}`:
    data.ap?tr('Beállító AP: 192.168.4.1'):tr('Nincs Wi-Fi-kapcsolat.');
  $('status').textContent=data.message||tr('Várakozás…');
  $('status').className=/failed|hiba|error/i.test(data.message||'')?'error':data.connected?'ok':'';
  $('submit').disabled=busy||data.connecting;
  const savedSignature=JSON.stringify(data.saved||[]);
  if(savedSignature!==previousSaved){previousSaved=savedSignature;const box=$('saved');box.replaceChildren();
    if(!data.saved?.length){box.textContent=tr('Nincs mentett hálózat.');}
    else for(const item of data.saved){const row=document.createElement('div');row.className='saved-row';
      const name=document.createElement('span');name.textContent=`${item.ssid} · ${item.source}`;
      const button=document.createElement('button');button.type='button';button.textContent=tr('Elfelejtés');
      button.onclick=()=>forget(item.ssid,data.connected&&data.ssid===item.ssid);
      row.append(name,button);box.append(row);}}
  const signature=JSON.stringify(data.networks||[]);if(signature===previous)return;previous=signature;
  const box=$('networks');box.replaceChildren();
  if(!data.networks?.length){box.textContent=tr('Még nincs találat. Később próbáld újra, vagy írd be kézzel az SSID-t.');return;}
  for(const network of data.networks){
    const button=document.createElement('button');button.type='button';button.className='network';
    const name=document.createElement('span');name.textContent=network.ssid;
    const signal=document.createElement('span');signal.textContent=`${network.rssi} dBm · ${network.secure?'🔒':tr('nyílt')}`;
    button.append(name,signal);button.onclick=()=>showForm(network.ssid);box.append(button);
  }
}
async function refresh(){try{const response=await fetch('/api/wifi',{cache:'no-store'});if(!response.ok)throw Error(`HTTP ${response.status}`);render(await response.json());}
  catch(error){$('status').textContent=`Állapotlekérés sikertelen: ${error.message}`;$('status').className='error';}}
async function scan(){try{$('status').textContent=tr('Hálózatok keresése…');
  const response=await fetch('/api/wifi/scan',{method:'POST',headers:{'X-FusionBeat-Wifi':'1'}});
  if(!response.ok)throw Error(await response.text());}catch(error){$('status').textContent=`Keresés sikertelen: ${error.message}`;$('status').className='error';}}
$('refresh').onclick=scan;
$('manual').onclick=()=>showForm('');
$('back').onclick=()=>{$('password').value='';$('form').hidden=true;$('network-page').hidden=false;};
$('form').onsubmit=async event=>{event.preventDefault();if(busy)return;const ssid=$('ssid').value,password=$('password').value;
  if(!ssid||ssid.includes('\n')||ssid.includes('\t')||(password.length>0&&password.length<8)){return;}
  busy=true;$('submit').disabled=true;$('status').textContent=tr('Csatlakozás folyamatban…');$('status').className='';
  try{const response=await fetch('/api/wifi',{method:'POST',headers:{'X-FusionBeat-Wifi':'1','Content-Type':'text/plain'},body:ssid+'\n'+password});
    if(!response.ok)throw Error(await response.text());$('password').value='';$('status').textContent='Kapcsolódás… Ha új hálózatra váltasz, ezen az IP-címen megszakadhat a WebUI; az új címet a kijelzőn vagy a soros logban keresd.';}
  catch(error){$('status').textContent=`Nem sikerült elindítani: ${error.message}`;$('status').className='error';}
  finally{busy=false;$('submit').disabled=false;}};
refresh();setInterval(refresh,2500);
</script></body></html>)FUSIONBEAT_WIFI";
}
