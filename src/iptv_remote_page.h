/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */
R"REMOTE(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#190807"><title>ProsperoTV Remote</title>
<link rel="icon" type="image/png" href="/icon.png"><link rel="apple-touch-icon" href="/icon.png">
<style>
:root{color-scheme:dark;font:16px system-ui,sans-serif;background:#190807;color:#fff2df}
*{box-sizing:border-box}body{margin:0;padding:24px 20px max(24px,env(safe-area-inset-bottom))}
main{max-width:420px;margin:auto}header{display:flex;align-items:center;gap:14px;margin-bottom:24px}
.logo{width:56px;height:56px;border-radius:14px;flex-shrink:0;object-fit:cover}
h1{font-size:23px;margin:0}header p{margin:3px 0 0;color:#d3b6a8;font-size:14px}
.card{background:#2b100d;border:1px solid #633428;border-radius:20px;padding:20px;margin:16px 0}
label{display:block;color:#e8b968;font-size:13px;font-weight:700;letter-spacing:.08em;margin-bottom:10px}
input,button,select{font:inherit;border:1px solid #81503e;border-radius:12px;color:inherit;min-height:52px}
input,select{background:#190807;padding:13px;width:100%;font-size:18px}button{background:#3e1812;padding:12px;cursor:pointer;touch-action:manipulation}
button:hover{background:#7d2412}button:active{transform:scale(.96)}button:focus-visible,input:focus-visible{outline:3px solid #fff2df;outline-offset:3px}
button:disabled{opacity:.5;cursor:wait}.primary{background:#ff9445;color:#190807;font-weight:750}.primary:hover{background:#ffc276}
.row{display:flex;gap:10px;margin-top:12px}.row>*{flex:1}.muted{font-size:13px;color:#d3b6a8;line-height:1.5}
#status{min-height:24px;color:#e8b968;font-size:14px;margin:0 2px}.pad{display:grid;grid-template-columns:repeat(3,1fr);gap:10px;max-width:310px;margin:22px auto}
.pad button{height:76px;font-size:26px}.pad .ok{font-size:18px}#up{grid-column:2}#left{grid-column:1}#down{grid-column:2}
fieldset{border:0;padding:0;margin:0;min-width:0}[hidden]{display:none!important}footer{text-align:center;color:#d3b6a8;font-size:12px;margin-top:20px}
input[type=range]{padding:0;min-height:44px;accent-color:#ff9445;cursor:pointer}output{float:right;font-variant-numeric:tabular-nums}
</style></head><body><main>
<header><img class="logo" src="/icon.png" width="56" height="56" alt=""><div><h1>ProsperoTV</h1><p>Your phone. Your remote.</p></div></header>
<p id="status" role="status" aria-live="polite">Pair with the code on your TV</p>
<form id="pair" class="card"><label for="pin">TV PAIRING CODE</label>
<input id="pin" inputmode="numeric" pattern="[0-9]{6}" maxlength="6" autocomplete="off" required placeholder="6-digit code">
<div class="row"><button class="primary" type="submit">Connect to TV</button></div>
<p class="muted">On the TV, open Settings → Pair a phone. Enter the code before it expires. This browser will be remembered.</p></form>
<fieldset id="remote" disabled hidden>
<div class="pad" aria-label="Directional controls">
<button id="up" data-key="up" aria-label="Up">↑</button>
<button id="left" data-key="left" aria-label="Left">←</button>
<button class="primary ok" data-key="enter" aria-label="Enter">OK</button>
<button data-key="right" aria-label="Right">→</button>
<button id="down" data-key="down" aria-label="Down">↓</button></div>
<div class="row"><button data-key="back">← Back</button><button data-key="favorite">☆ Favorite</button></div>
<div class="row"><button data-key="previous">‹ Section</button><button data-key="next">Section ›</button></div>
<div class="row"><button data-key="pause">Pause / resume live TV</button><button data-key="live">Back to live</button></div>
<div class="row"><button data-key="tracks">Audio &amp; subtitles</button><button data-key="channels">Channel list</button></div>
<p class="muted">During live playback, Left and Right move through the retained programme in 30-second steps.</p>
<div class="card"><label for="volume">VOLUME <output id="volume-value" for="volume">100%</output></label><input id="volume" type="range" min="0" max="100" step="1" value="100" aria-valuetext="100 percent"><p class="muted">Controls ProsperoTV sound. Set to 0 to mute.</p></div>
<form id="search" class="card"><label for="query">FIND A CHANNEL</label>
<input id="query" type="search" maxlength="78" enterkeyhint="search" autocomplete="off" placeholder="Type with your phone keyboard">
<div class="row"><button class="primary" type="submit">Search on TV</button><button id="clear" type="button">Clear</button></div>
<div class="row"><button type="button" data-key="search">Search &amp; filters on TV</button></div>
<p class="muted">Up to 39 characters. Search the current channel list; Back also stops playback.</p></form>
<section class="card" aria-label="Channel browser">
<button id="browse-open" type="button" style="width:100%">Channels and guide</button>
<div id="browse-panel" hidden>
<form id="browse-search"><p><label for="browse-query">FIND ON THIS PHONE</label><input id="browse-query" type="search" maxlength="78" autocomplete="off" placeholder="Channel or programme on now"></p><button type="submit">Find channels</button></form>
<p class="muted" id="browse-label">Current source, with the TV's parental and hidden-channel rules.</p>
<div id="browse-results" style="max-height:65vh;overflow:auto" aria-live="polite"></div>
<div class="row"><button id="browse-prev" type="button">Previous page</button><button id="browse-next" type="button">Next page</button></div>
<p class="muted">Browse while watching. Tap a channel name to switch the TV.</p>
</div></section>
<section class="card"><button id="manage-sources" type="button" style="width:100%" aria-expanded="false" aria-controls="source-editor">Manage sources</button>
<div id="source-editor" hidden>
<p class="muted">Save playlists and accounts with this keyboard. Return to the TV menu before editing.</p>
<label for="source-list">SAVED SOURCE</label><select id="source-list"></select>
<form id="source-form">
<p><label for="source-kind">SOURCE TYPE</label><select id="source-kind"><option value="1">Playlist</option><option value="2">Xtream Codes account</option><option value="3">MAC-code portal</option><option value="4">HDHomeRun tuner</option><option value="5">Tvheadend server</option></select></p>
<p><label for="source-name">NAME</label><input id="source-name" maxlength="128" required autocomplete="off"></p>
<p><label for="source-url">ADDRESS</label><input id="source-url" type="url" maxlength="4096" required autocapitalize="none" spellcheck="false" autocomplete="off" placeholder="http://server/playlist.m3u"></p>
<div id="source-account"><p><label for="source-user">USER NAME</label><input id="source-user" maxlength="255" autocapitalize="none" autocomplete="off"></p>
<p><label for="source-password">PASSWORD</label><input id="source-password" type="password" maxlength="255" autocomplete="new-password"><span class="muted" id="source-password-hint">Enter the account password.</span></p></div>
<p id="source-portal"><label for="source-mac">MAC CODE</label><input id="source-mac" maxlength="17" placeholder="00:1A:79:12:34:56" autocomplete="off"></p>
<p><label for="source-agent">USER AGENT (OPTIONAL)</label><input id="source-agent" maxlength="512" autocomplete="off" placeholder="Default when empty"></p>
<p><label for="source-referrer">REFERRER (OPTIONAL)</label><input id="source-referrer" type="url" maxlength="2048" autocomplete="off" placeholder="https://provider.example/"></p>
<p><label for="source-headers">CUSTOM HEADERS (OPTIONAL)</label><textarea id="source-headers" maxlength="4096" rows="4" autocomplete="off" placeholder="X-Token: value"></textarea></p>
<p><label><input id="source-headers-clear" type="checkbox"> Clear saved custom headers</label></p>
<p id="source-headers-state" class="muted"></p>
<p class="muted">One Name: value per line, up to 16. Blank keeps saved values. Custom headers stay on the source origin; built-in fields take priority.</p>
<p class="muted">Used for this source's downloads and playback. A channel's own user agent or referrer takes priority.</p>
<p><label for="source-schedule">REFRESH</label><select id="source-schedule"><option value="0">Daily</option><option value="1">Weekly</option><option value="2">Only when asked</option></select></p>
<div class="row"><button id="source-save" class="primary" type="submit">Save on TV</button><button id="source-select" type="button">Use on TV</button></div>
<div class="row"><button id="source-remove" type="button">Remove source</button></div>
</form></div></section>
<button id="disconnect" type="button" style="width:100%">Forget this phone</button>
</fieldset><footer>Local network remote · ProsperoTV</footer></main>
<script>
const $=id=>document.getElementById(id);
let paired=false,busy=false,volumeEditing=false,volumePending=null,volumeSending=false;
function unpair(){clearBrowse();paired=false;volumePending=null;sourceRows=[];$('source-form').reset();$('source-list').replaceChildren();$('remote').disabled=true;$('remote').hidden=true;$('pair').hidden=false}
async function request(path,body){
 const response=await fetch('/api/'+path,{method:body===undefined?'GET':'POST',headers:{'X-ProsperoTV-Remote':'1','Content-Type':'text/plain;charset=UTF-8'},credentials:'same-origin',body,signal:AbortSignal.timeout(4000)});
 const text=await response.text();
 if(!response.ok){if(response.status===401)unpair();throw Error(text)}return text;
}
async function connect(){
 try{$('status').textContent=await request('status');paired=true;$('remote').disabled=false;$('remote').hidden=false;$('pair').hidden=true;showVolume(await request('volume'))}
 catch(error){$('status').textContent=error.message||'Cannot connect. Check the TV and Wi-Fi.'}
}
$('pair').onsubmit=async event=>{event.preventDefault();try{await request('pair',$('pin').value);$('pin').value='';await connect()}catch(error){$('status').textContent=error.message}};
let browseSource='',browseMode='list',browseChannel='',browseOffset=0,browseNext=null,browsePrevious=[],browseGeneration=0;
function clearBrowse(){browseSource='';browsePrevious=[];$('browse-results').replaceChildren()}
function browseButton(label,action){const button=document.createElement('button');button.type='button';button.textContent=label;button.onclick=action;return button}
async function browsePlay(id){
 try{await request('browse',JSON.stringify({operation:'play',source:browseSource,channel:id}));$('status').textContent='Opening channel on TV'}
 catch(error){clearBrowse();$('status').textContent=error.message}
}
async function loadBrowse(reset=false){
 if(!paired)return;if(reset){browseMode='list';browseChannel='';browseOffset=0;browsePrevious=[];browseSource=''}
 const query=$('browse-query').value;if([...query].length>39){$('status').textContent='Use up to 39 characters.';return}
 const generation=++browseGeneration;
 try{
  const data=JSON.parse(await request('browse',JSON.stringify({operation:browseMode,source:browseSource,channel:browseChannel,offset:browseOffset,query})));
  if(generation!==browseGeneration)return;
  browseSource=data.source;browseNext=data.next;$('browse-results').replaceChildren();
  $('browse-label').textContent=browseMode==='guide'?data.name+' - programme guide':'Current source - tap a channel to watch';
  if(browseMode==='guide')$('browse-results').append(browseButton('Watch '+data.name,()=>browsePlay(browseChannel)),browseButton('Back to channels',()=>loadBrowse(true)));
  for(const item of data.channels||data.programmes||[]){
   const row=document.createElement('div');row.className='card';row.style.padding='12px';
   if(browseMode==='list'){
    const play=browseButton(item.name,()=>browsePlay(item.id));play.style.width='100%';row.append(play);
    const text=document.createElement('p');text.className='muted';text.textContent=[item.group,item.now?'Now: '+item.now:'',item.next?'Next: '+item.next:''].filter(Boolean).join(' | ');row.append(text);
    row.append(browseButton('Guide',()=>{browseMode='guide';browseChannel=item.id;browseOffset=0;browsePrevious=[];loadBrowse()}));
   }else{const title=document.createElement('strong');title.textContent=item.title;const time=document.createElement('p');time.className='muted';time.textContent=new Date(item.start*1000).toLocaleString()+' - '+new Date(item.end*1000).toLocaleTimeString();row.append(title,time)}
   $('browse-results').append(row);
  }
  if(!(data.channels||data.programmes||[]).length){const empty=document.createElement('p');empty.className='muted';empty.textContent=browseMode==='guide'?'No upcoming programmes in the saved guide.':'No matching channels.';$('browse-results').append(empty)}
  $('browse-prev').disabled=!browsePrevious.length;$('browse-next').disabled=browseNext===null;
 }catch(error){if(generation!==browseGeneration)return;clearBrowse();$('status').textContent=error.message;$('browse-label').textContent=error.message}
}
$('browse-open').onclick=()=>{$('browse-panel').hidden=!$('browse-panel').hidden;if(!$('browse-panel').hidden)loadBrowse(true)};
$('browse-search').onsubmit=event=>{event.preventDefault();loadBrowse(true)};
$('browse-next').onclick=()=>{if(browseNext===null)return;browsePrevious.push(browseOffset);browseOffset=browseNext;loadBrowse()};
$('browse-prev').onclick=()=>{if(!browsePrevious.length)return;browseOffset=browsePrevious.pop();loadBrowse()};
async function command(path,body){
 if(busy||!paired)return;busy=true;
 try{$('status').textContent=await request(path,body)}catch(error){$('status').textContent=error.message||'Connection lost. Check the TV and Wi-Fi.'}finally{busy=false}
}
document.querySelectorAll('[data-key]').forEach(button=>button.onclick=()=>command('key',button.dataset.key));
$('search').onsubmit=event=>{event.preventDefault();const text=$('query').value;if([...text].length>39){$('status').textContent='Use up to 39 characters.';return}command('search',text)};
$('clear').onclick=()=>{$('query').value='';command('search','')};
$('disconnect').onclick=async()=>{try{await request('disconnect','');unpair();$('status').textContent='Phone forgotten'}catch(error){$('status').textContent=error.message}};
let sourceRows=[];
function sourceFields(){
 const kind=Number($('source-kind').value);
 $('source-account').hidden=kind!==2&&kind!==5;$('source-portal').hidden=kind!==3;
 $('source-user').required=kind===2;$('source-mac').required=kind===3;
 $('source-url').placeholder=kind===4?'http://192.168.1.10':kind===5?'http://192.168.1.10:9981':'http://server/playlist.m3u';
}
function editSource(){
 const source=sourceRows.find(s=>String(s.id)===$('source-list').value);
 $('source-kind').value=source&&source.kind?source.kind:1;$('source-kind').disabled=!!source;
 $('source-headers').value='';$('source-headers-clear').checked=false;$('source-headers-state').textContent=source&&source.extraHeadersSet?'Custom headers saved (values hidden).':'';
 for(const [id,key] of [['name','name'],['url','url'],['user','username'],['mac','mac'],['schedule','schedule'],['agent','userAgent'],['referrer','referrer']])$('source-'+id).value=source?source[key]:(id==='schedule'?'0':'');
 $('source-password').value='';$('source-password-hint').textContent=source&&source.passwordSet?'Leave blank to keep the saved password.':'Enter the account password.';
 $('source-save').disabled=!!source&&source.kind===0;$('source-select').disabled=!source||!source.url;$('source-remove').disabled=!source||source.id<=4;sourceFields();
}
async function loadSources(id){
 sourceRows=JSON.parse(await request('sources'));$('source-list').replaceChildren(new Option('Add a source','0'));
 for(const s of sourceRows)$('source-list').add(new Option(s.name+(s.selected?' (in use)':'')+(s.off?' (off)':''),String(s.id)));
 $('source-list').value=String(id===undefined?(sourceRows.find(s=>s.selected)?.id||0):id);editSource();
}
$('manage-sources').onclick=async()=>{
 if(!$('source-editor').hidden){$('source-editor').hidden=true;$('manage-sources').setAttribute('aria-expanded','false');return}
 try{await loadSources();$('source-editor').hidden=false;$('manage-sources').setAttribute('aria-expanded','true')}catch(error){$('status').textContent=error.message}
};
$('source-list').onchange=editSource;$('source-kind').onchange=sourceFields;
async function sourceAction(details){
 if(busy)return;busy=true;
 try{const message=await request('sources',JSON.stringify(details));$('source-password').value='';await loadSources();$('status').textContent=message}
 catch(error){$('status').textContent=error.message||'Could not save. Check the TV and Wi-Fi.'}finally{busy=false}
}
$('source-form').onsubmit=event=>{
 event.preventDefault();const details={operation:'save',id:Number($('source-list').value),kind:Number($('source-kind').value),name:$('source-name').value,url:$('source-url').value,username:$('source-user').value,mac:$('source-mac').value,schedule:Number($('source-schedule').value),userAgent:$('source-agent').value,referrer:$('source-referrer').value};
 if($('source-headers-clear').checked)details.extraHeaders='';else if($('source-headers').value)details.extraHeaders=$('source-headers').value;
 if($('source-password').value)details.password=$('source-password').value;sourceAction(details);
};
$('source-select').onclick=()=>sourceAction({operation:'select',id:Number($('source-list').value)});
$('source-remove').onclick=()=>{if(confirm('Remove this saved source?'))sourceAction({operation:'remove',id:Number($('source-list').value)})};
function showVolume(value){$('volume').value=value;$('volume-value').textContent=Number(value)===0?'Muted':value+'%';$('volume').setAttribute('aria-valuetext',Number(value)===0?'Muted':value+' percent')}
async function sendVolume(){
 if(volumeSending||!paired)return;volumeSending=true;
 try{while(volumePending!==null&&paired){const value=volumePending;volumePending=null;$('status').textContent=await request('volume',value)}}
 catch(error){volumePending=null;$('status').textContent=error.message;try{showVolume(await request('volume'))}catch{}}
 finally{volumeSending=false}
}
$('volume').onpointerdown=()=>{volumeEditing=true};
$('volume').oninput=()=>{showVolume($('volume').value);volumePending=$('volume').value;sendVolume()};
$('volume').onchange=()=>{volumeEditing=false};
$('volume').onpointerup=$('volume').onpointercancel=()=>{volumeEditing=false};
$('volume').onblur=()=>{volumeEditing=false};
document.addEventListener('keydown',event=>{
 if(event.target.matches('input,button,select')||event.ctrlKey||event.altKey||event.metaKey)return;
 const key={ArrowUp:'up',ArrowDown:'down',ArrowLeft:'left',ArrowRight:'right',Enter:'enter',Escape:'back',Backspace:'back'}[event.key];
 if(key&&paired){event.preventDefault();command('key',key)}
});
setInterval(async()=>{if(paired&&!volumeEditing&&!volumeSending){try{showVolume(await request('volume'))}catch(error){$('status').textContent=error.message||'Connection lost. Check the TV and Wi-Fi.'}}},1500);
connect();
</script></body></html>)REMOTE"
