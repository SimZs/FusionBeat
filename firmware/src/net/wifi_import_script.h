#pragma once

namespace net {
inline constexpr char kWifiImportScript[] = R"FB_WIFI_JS(
(() => {
  const button = document.getElementById('wifi-import');
  const picker = document.getElementById('wifi-file');
  const feedback = document.getElementById('wifi-import-status');
  const tr = text => window.fbTr ? window.fbTr(text) : text;
  const full = 'Legfeljebb 8 hálózat menthető.';
  const invalid = 'Hibás wifi.csv. UTF-8 és tabulátor szükséges.';
  const failed = 'Az importálás sikertelen. Próbáld újra.';
  function parse(text) {
    const rows = new Map(), length = s => new TextEncoder().encode(s).length;
    for (const line of text.split(/\r\n?|\n/)) {
      if (!line || line.startsWith('#')) continue;
      const fields = line.split('\t'), [ssid, password = ''] = fields;
      if (fields.length > 2 || (fields.length === 1 && (!ssid.trim() || /[,;]/.test(ssid))) ||
          !ssid || ssid.startsWith('\uFEFF') || length(ssid) > 32 || /[\x00-\x1f]/.test(ssid + password) ||
          (password && (length(password) < 8 || length(password) > 63)) ||
          (rows.has(ssid) && rows.get(ssid) !== password)) throw Error(invalid);
      rows.set(ssid, password);
    }
    if (!rows.size) throw Error(invalid);
    return rows;
  }
  button.onclick = () => picker.click();
  picker.onchange = async () => {
    const file = picker.files[0];
    picker.value = '';
    if (!file || button.disabled) return;
    button.disabled = true;
    feedback.textContent = '';
    try {
      if (file.size > 65536) throw Error(invalid);
      const bytes = await file.arrayBuffer();
      let text;
      try { text = new TextDecoder('utf-8', {fatal:true}).decode(bytes); }
      catch { throw Error(invalid); }
      const rows = parse(text);
      const response = await fetch('/api/wifi', {cache:'no-store'});
      if (!response.ok) throw Error(failed);
      const state = await response.json();
      const saved = new Set(state.saved.map(item => item.ssid));
      const fresh = [...rows].filter(([name]) => !saved.has(name));
      if (!fresh.length) { feedback.textContent = tr('Nincs új hálózat.'); return; }
      if (saved.size + fresh.length > 8) throw Error(full);
      const names = fresh.map(([name, pwd]) => (pwd ? '🔒 ' : '🔓 ') + name).join('\n');
      if (!window.confirm(tr('Új hálózatok mentése? A meglévők változatlanok maradnak.') +
          '\n\n' + names + '\n\n' + tr('A jelszavak HTTP-n jutnak el a rádióra. Csak megbízható hálózaton folytasd.'))) return;
      const result = await fetch('/api/wifi/import', {method:'POST',
        headers:{'X-FusionBeat-Wifi':'1','Content-Type':'text/plain;charset=UTF-8'},
        body:fresh.map(pair => pair.join('\t')).join('\n')});
      if (!result.ok) throw Error(result.status === 409 && await result.text() === 'full' ? full : failed);
      const data = await result.json();
      feedback.textContent = tr('Új hálózatok száma') + ': ' + data.added;
      window.fbWifiUpdated?.();
    } catch (e) {
      feedback.textContent = tr([full, invalid].includes(e.message) ? e.message : failed);
    } finally { button.disabled = false; }
  };
})();
)FB_WIFI_JS";
} // namespace net
