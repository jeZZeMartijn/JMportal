import {login,logout,isLoggedIn,playback,devices,command,transfer,api,token} from './spotify.js';
const $=s=>document.querySelector(s), admin=document.body.dataset.page==='admin';
const status=$('#status'),loginBtn=$('#login'),logoutBtn=$('#logout'),app=$('#app'),guest=$('#guest');let state=null,changeBusy=false,refreshing=false,webPlayer=null,webDevice=null;
function message(text,kind=''){status.textContent=text;status.dataset.kind=kind;}
function fmt(ms){if(!Number.isFinite(ms)||ms<0)ms=0;const n=Math.floor(ms/1000);return `${Math.floor(n/60)}:${String(n%60).padStart(2,'0')}`;}
function render(s){state=s||null;const item=s?.item,title=item?.name||'Nog niets aan het afspelen',artist=(item?.artists||[]).map(a=>a.name).join(', ')||item?.show?.name||'Start muziek op Spotify';$('#track').textContent=title;$('#artist').textContent=artist;const cover=item?.album?.images?.[0]?.url||item?.images?.[0]?.url;const img=$('#cover');if(cover){img.src=cover;img.hidden=false;$('#coverFallback').hidden=true}else{img.hidden=true;$('#coverFallback').hidden=false}const position=s?.progress_ms||0,duration=item?.duration_ms||0;$('#progress').value=duration?Math.min(100,Math.round(position/duration*100)):0;$('#time').textContent=fmt(position);$('#duration').textContent=fmt(duration);$('#playIcon').textContent=s?.is_playing?'Pauzeren':'Afspelen';$('#device').textContent=s?.device?.name||'Geen actief apparaat';$('#spotifyLink').href=item?.external_urls?.spotify||'https://open.spotify.com/';if(admin){$('#volume').value=s?.device?.volume_percent??50;$('#volumeValue').textContent=$('#volume').value+'%';$('#shuffle').textContent=s?.shuffle_state?'Shuffle aan':'Shuffle uit';$('#repeat').textContent='Herhalen: '+(s?.repeat_state||'uit');}}
async function refresh(silent=false){if(!isLoggedIn()||refreshing||changeBusy)return;refreshing=true;try{const s=await playback();render(s);if(!silent)message(s?'Verbonden met Spotify.':'Geen actieve speler. Start Spotify of kies een apparaat.');}catch(e){message(e.message,'error')}finally{refreshing=false}}
async function act(fn){if(changeBusy)return;changeBusy=true;try{await fn();message('Opdracht verstuurd.');await new Promise(r=>setTimeout(r,500));const s=await playback();render(s)}catch(e){message(e.message,'error')}finally{changeBusy=false}}
function wire(button,fn){$(button)?.addEventListener('click',()=>act(fn))}
loginBtn?.addEventListener('click',async()=>{try{await login()}catch(e){message(e.message,'error')}});
logoutBtn?.addEventListener('click',logout);
wire('#play',()=>state?.is_playing?command('pause','PUT'):command('play','PUT'));
wire('#previous',()=>command('previous'));
wire('#next',()=>command('next'));
$('#reload')?.addEventListener('click',()=>refresh());
if(admin){
wire('#shuffle',()=>api('/me/player/shuffle?state='+(!state?.shuffle_state),{method:'PUT'}));
wire('#repeat',()=>{const cur=state?.repeat_state||'off',next=cur==='off'?'context':cur==='context'?'track':'off';return api('/me/player/repeat?state='+next,{method:'PUT'})});
$('#volume')?.addEventListener('change',e=>act(()=>api('/me/player/volume?volume_percent='+Number(e.target.value),{method:'PUT'})));
$('#progress')?.addEventListener('change',e=>{const dur=state?.item?.duration_ms||0;if(dur)act(()=>api('/me/player/seek?position_ms='+Math.round(Number(e.target.value)*dur/100),{method:'PUT'}))});
$('#loadDevices')?.addEventListener('click',loadDevices);
$('#deviceList')?.addEventListener('change',e=>{if(e.target.value)act(()=>transfer(e.target.value))});
$('#startBrowser')?.addEventListener('click',startBrowser);
}
async function loadDevices(){try{const d=await devices(),select=$('#deviceList');select.replaceChildren();const list=d?.devices||[];select.add(new Option('Kies een apparaat',''));for(const dev of list)select.add(new Option(dev.name+(dev.is_active?' (actief)':''),dev.id));message(list.length?`${list.length} apparaat/apparaten gevonden.`:'Geen apparaten gevonden. Open Spotify op een apparaat.')}catch(e){message(e.message,'error')}}
async function loadSDK(){if(window.Spotify)return;await new Promise((resolve,reject)=>{window.onSpotifyWebPlaybackSDKReady=resolve;const s=document.createElement('script');s.src='https://sdk.scdn.co/spotify-player.js';s.onerror=()=>reject(Error('Spotify SDK kon niet laden.'));document.head.append(s)})}
async function startBrowser(){try{if(webPlayer){message('Browserspeler is al actief.');return}message('Browserspeler wordt gestart...');await loadSDK();webPlayer=new Spotify.Player({name:'JMPortal Web Player',getOAuthToken:async cb=>{try{cb(await token())}catch(e){message(e.message,'error')}},volume:0.6});webPlayer.addListener('ready',({device_id})=>{webDevice=device_id;message('Browserspeler beschikbaar. Klik op “Gebruik deze browser” om geluid hierheen te verplaatsen.');$('#transferBrowser').hidden=false});webPlayer.addListener('not_ready',()=>message('Browserspeler niet beschikbaar.','error'));webPlayer.addListener('initialization_error',({message:m})=>message(m,'error'));webPlayer.addListener('authentication_error',({message:m})=>message(m,'error'));webPlayer.addListener('account_error',({message:m})=>message(m,'error'));const ok=await webPlayer.connect();if(!ok)throw Error('Kon browserspeler niet verbinden.')}catch(e){webPlayer?.disconnect();webPlayer=null;message(e.message,'error')}}
$('#transferBrowser')?.addEventListener('click',()=>act(async()=>{if(!webDevice)throw Error('Start eerst de browserspeler.');await webPlayer.activateElement();await transfer(webDevice,true)}));
if(isLoggedIn()){guest.hidden=true;app.hidden=false;logoutBtn.hidden=false;refresh();if(admin)loadDevices();setInterval(()=>refresh(true),12000)}else{app.hidden=true;guest.hidden=false;logoutBtn.hidden=true;message('Log in met Spotify om te beginnen.');}
