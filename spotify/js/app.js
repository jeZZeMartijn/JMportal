import {login,logout,isLoggedIn,playback,devices,command,transfer,api,token} from './spotify.js';
const $=selector=>document.querySelector(selector);
const admin=document.body.dataset.page==='admin';
const status=$('#status');
let current=null,busy=false,polling=false,webPlayer=null,webDevice=null,lastSample=0;
const show=(text,error=false)=>{status.textContent=text;status.dataset.kind=error?'error':'ok';};
const fmt=ms=>{const s=Math.max(0,Math.floor((Number(ms)||0)/1000));return Math.floor(s/60)+':'+String(s%60).padStart(2,'0');};
const placeholder=(text)=>{const d=document.createElement('div');d.className='empty';d.textContent=text;return d;};
const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
function render(state){
 current=state||null; lastSample=Date.now();
 const song=state?.item;
 $('#track').textContent=song?.name||'Geen nummer actief';
 $('#artist').textContent=song?.artists?.map(a=>a.name).join(', ')||song?.show?.name||'Start muziek in Spotify';
 const cover=song?.album?.images?.[0]?.url||song?.images?.[0]?.url;
 $('#cover').hidden=!cover;$('#coverFallback').hidden=!!cover;
 if(cover)$('#cover').src=cover;
 $('#playingDot').classList.toggle('on',!!state?.is_playing);
 $('#playIcon').textContent=state?.is_playing?'Pauzeren':'Afspelen';
 $('#device').textContent=state?.device?.name||'Geen actief apparaat';
 $('#spotifyLink').href=song?.external_urls?.spotify||'https://open.spotify.com/';
 const length=song?.duration_ms||0,at=state?.progress_ms||0;
 $('#progress').value=length?Math.round(at/length*100):0;
 $('#time').textContent=fmt(at);$('#duration').textContent=fmt(length);
 if(admin){$('#volume').value=state?.device?.volume_percent??50;$('#volumeValue').textContent=$('#volume').value+'%';$('#shuffle').textContent=state?.shuffle_state?'Shuffle aan':'Shuffle uit';$('#repeat').textContent='Herhalen: '+(state?.repeat_state||'off');}
}
async function refresh(quiet=false){if(!isLoggedIn()||busy||polling)return;polling=true;try{const d=await playback();render(d);if(!quiet)show(d?'Spotify verbonden.':'Geen actief apparaat. Start Spotify of activeer je browser.');}catch(e){show(e.message,true);}finally{polling=false;}}
async function act(call,success='Gelukt.'){if(busy)return;busy=true;try{await call();show(success);await wait(450);render(await playback());}catch(e){show(e.message,true);}finally{busy=false;}}
function button(id,cb){$(id)?.addEventListener('click',()=>act(cb));}
$('#login').addEventListener('click',()=>login().catch(e=>show(e.message,true)));
$('#logout').addEventListener('click',logout);
button('#previous',()=>command('previous'));
button('#next',()=>command('next'));
button('#play',()=>current?.is_playing?command('pause','PUT'):command('play','PUT'));
$('#reload').addEventListener('click',()=>refresh());
$('#progress').addEventListener('change',e=>{const length=current?.item?.duration_ms||0;if(length)act(()=>api('/me/player/seek?position_ms='+Math.round(length*Number(e.target.value)/100),{method:'PUT'}));});
function row({name,subtitle,image,primary,secondary,buttonLabel='Afspelen'}){
 const div=document.createElement('div');div.className='row';
 if(image){const img=document.createElement('img');img.src=image;img.alt='';img.loading='lazy';div.append(img);}else{const d=document.createElement('div');d.className='miniart';d.textContent='♫';div.append(d);}
 const info=document.createElement('div');info.className='details';
 const b=document.createElement('b');b.textContent=name;const sm=document.createElement('small');sm.textContent=subtitle;info.append(b,sm);div.append(info);
 const actions=document.createElement('div');actions.className='actions';
 if(primary){const play=document.createElement('button');play.type='button';play.textContent=buttonLabel;play.addEventListener('click',()=>act(primary,'Muziekopdracht verzonden.'));actions.append(play);}
 if(secondary){const queue=document.createElement('button');queue.type='button';queue.textContent='+';queue.title='Voeg toe aan wachtrij';queue.setAttribute('aria-label','Voeg '+name+' toe aan wachtrij');queue.addEventListener('click',()=>act(secondary,'Nummer toegevoegd aan wachtrij.'));actions.append(queue);}
 div.append(actions);return div;
}
$('#searchForm').addEventListener('submit',async e=>{
 e.preventDefault();const q=$('#searchInput').value.trim();if(q.length<2){show('Typ minimaal twee tekens.',true);return;}
 const list=$('#searchResults');list.replaceChildren(placeholder('Zoeken...'));
 try{
 const data=await api('/search?'+new URLSearchParams({q,type:'track',limit:'12'}));
 const songs=data?.tracks?.items||[];list.replaceChildren();
 if(!songs.length)list.append(placeholder('Geen resultaten gevonden.'));
 for(const s of songs){if(!s?.uri)continue;list.append(row({name:s.name,subtitle:s.artists?.map(a=>a.name).join(', ')||'Onbekende artiest',image:s.album?.images?.[0]?.url,primary:()=>api('/me/player/play',{method:'PUT',body:JSON.stringify({uris:[s.uri]})}),secondary:()=>api('/me/player/queue?uri='+encodeURIComponent(s.uri),{method:'POST'})}));}
 }catch(err){list.replaceChildren(placeholder('Zoeken lukt momenteel niet.'));show(err.message,true);}
});
async function loadPlaylists(){const list=$('#playlists');list.replaceChildren(placeholder('Afspeellijsten ophalen...'));
 try{const data=await api('/me/playlists?limit=30');const pls=data?.items||[];list.replaceChildren();if(!pls.length)list.append(placeholder('Geen afspeellijsten gevonden.'));
 for(const p of pls){if(!p?.uri)continue;list.append(row({name:p.name,subtitle:(p.items?.total??p.tracks?.total??0)+' nummers',image:p.images?.[0]?.url,primary:()=>api('/me/player/play',{method:'PUT',body:JSON.stringify({context_uri:p.uri})}),buttonLabel:'Start'}));}
 }catch(err){list.replaceChildren(placeholder('Afspeellijsten niet beschikbaar. Log opnieuw in voor de nieuwe toestemming.'));show(err.message,true);}}
$('#loadPlaylists').addEventListener('click',loadPlaylists);
async function loadDevices(){if(!admin)return;try{const list=(await devices()).devices||[];const select=$('#deviceList');select.replaceChildren(new Option('Kies een apparaat',''));for(const d of list)select.add(new Option(d.name+(d.is_active?' (actief)':''),d.id));show(list.length?list.length+' apparaten gevonden.':'Geen apparaten gevonden.');}catch(e){show(e.message,true);}}
async function sdk(){if(window.Spotify)return;if(!window._spotifySdkPromise){window._spotifySdkPromise=new Promise((resolve,reject)=>{window.onSpotifyWebPlaybackSDKReady=resolve;const s=document.createElement('script');s.src='https://sdk.scdn.co/spotify-player.js';s.onerror=()=>reject(Error('Spotify SDK kon niet starten.'));document.head.append(s);});}return window._spotifySdkPromise;}
async function startBrowser(){try{if(webPlayer){show('Browserspeler is al gestart.');return;}show('Browserspeler starten...');await sdk();webPlayer=new Spotify.Player({name:'JMPortal Web Player',getOAuthToken:async cb=>{try{cb(await token());}catch(e){show(e.message,true);}},volume:0.65});webPlayer.addListener('ready',({device_id})=>{webDevice=device_id;$('#transferBrowser').hidden=false;show('Browserspeler klaar. Klik op Gebruik deze browser.');});webPlayer.addListener('not_ready',()=>show('Browserspeler offline.',true));for(const key of ['initialization_error','authentication_error','account_error','playback_error'])webPlayer.addListener(key,({message})=>show(message,true));if(!await webPlayer.connect())throw Error('Kon niet verbinden met de Spotify Web Playback SDK.');}catch(e){webPlayer?.disconnect();webPlayer=null;show(e.message,true);}}
if(admin){button('#shuffle',()=>api('/me/player/shuffle?state='+(!current?.shuffle_state),{method:'PUT'}));button('#repeat',()=>{const c=current?.repeat_state||'off';const next=c==='off'?'context':c==='context'?'track':'off';return api('/me/player/repeat?state='+next,{method:'PUT'});});$('#volume').addEventListener('change',e=>act(()=>api('/me/player/volume?volume_percent='+Math.round(Number(e.target.value)),{method:'PUT'})));$('#deviceList').addEventListener('change',e=>{if(e.target.value)act(()=>transfer(e.target.value));});$('#loadDevices').addEventListener('click',loadDevices);$('#startBrowser').addEventListener('click',startBrowser);$('#transferBrowser').addEventListener('click',()=>act(async()=>{if(!webDevice)throw Error('Start eerst de browserspeler.');await webPlayer.activateElement();await transfer(webDevice,true);}));}
if(isLoggedIn()){$('#guest').hidden=true;$('#app').hidden=false;$('#logout').hidden=false;refresh();loadPlaylists();if(admin)loadDevices();setInterval(()=>refresh(true),12000);}else{$('#app').hidden=true;$('#guest').hidden=false;$('#logout').hidden=true;show('Log in om te beginnen.');}
