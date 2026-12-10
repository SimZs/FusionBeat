#pragma once

namespace net {

// Shared by every WebUI page. Static and dynamically inserted exact text is
// translated from the same catalog that LVGL uses. The compact state endpoint
// keeps an already open browser synchronized when the language is changed on
// the display without repeatedly downloading the whole dictionary.
inline constexpr char kWebI18nScript[] = R"FB_I18N_JS('use strict';
(()=>{
  const selector=document.getElementById('web-language');
  if(!selector)return;
  let dictionary=Object.create(null),signature='',changing=false;
  const flag=country=>{let c=String(country||'').toUpperCase();return /^[A-Z]{2}$/.test(c)?[...c].map(x=>String.fromCodePoint(127397+x.charCodeAt())).join(''):'🌐'};
  const translateValue=value=>dictionary[value]||value;
  const translateText=node=>{let raw=node.nodeValue||'',match=raw.match(/^(\s*)(.*?)(\s*)$/s);if(!match||!match[2])return;let value=translateValue(match[2]);if(value!==match[2])node.nodeValue=match[1]+value+match[3]};
  const translateTree=root=>{
    if(root.nodeType===Node.TEXT_NODE){translateText(root);return}
    if(root.nodeType!==Node.ELEMENT_NODE&&root.nodeType!==Node.DOCUMENT_NODE)return;
    const translateAttributes=element=>{for(const name of ['title','placeholder','aria-label']){let value=element.getAttribute(name);if(value){let translated=translateValue(value);if(translated!==value)element.setAttribute(name,translated)}}};
    if(root.nodeType===Node.ELEMENT_NODE)translateAttributes(root);
    root.querySelectorAll('[title],[placeholder],[aria-label]').forEach(translateAttributes);
    let walker=document.createTreeWalker(root,NodeFilter.SHOW_TEXT);while(walker.nextNode())translateText(walker.currentNode);
  };
  window.fbTr=source=>translateValue(source);
  const apply=payload=>{
    dictionary=payload.dictionary||Object.create(null);
    signature=`${payload.slot}:${payload.code}`;
    document.documentElement.lang=payload.code==='cz'?'cs':(payload.code||'en');
    selector.replaceChildren(...(payload.languages||[]).map(language=>new Option(`${flag(language.country)} ${language.name}`,language.slot)));
    selector.value=payload.slot;
    selector.setAttribute('aria-label',translateValue('Nyelv'));
    translateTree(document);
    new MutationObserver(records=>{for(const record of records)for(const node of record.addedNodes)translateTree(node)}).observe(document.body,{childList:true,subtree:true});
    window.dispatchEvent(new CustomEvent('fusionbeat-i18n-ready',{detail:payload}));
  };
  const load=async()=>{let response=await fetch('/api/i18n',{cache:'no-store'});if(!response.ok)throw Error(`HTTP ${response.status}`);apply(await response.json())};
  const waitForSlot=async requested=>{
    for(let attempt=0;attempt<40;attempt++){
      let response=await fetch('/api/i18n/state',{cache:'no-store'});
      if(response.ok&&(await response.json()).slot===requested)return true;
      await new Promise(resolve=>setTimeout(resolve,125));
    }
    return false;
  };
  selector.onchange=async()=>{if(changing)return;changing=true;selector.disabled=true;const requested=selector.value;try{let response=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'text/plain','X-FusionBeat-Settings':'1'},body:`language=${requested}`});if(!response.ok)throw Error(await response.text());if(!await waitForSlot(requested))throw Error('Language change timed out');location.reload()}catch(error){selector.value=signature.split(':')[0];selector.disabled=false;changing=false;console.error(error)}};
  load().catch(error=>console.error('FusionBeat i18n:',error));
  setInterval(async()=>{if(changing)return;try{let response=await fetch('/api/i18n/state',{cache:'no-store'});if(!response.ok)return;let state=await response.json();if(signature&&`${state.slot}:${state.code}`!==signature)location.reload()}catch{}},3000);
})();
)FB_I18N_JS";

} // namespace net
