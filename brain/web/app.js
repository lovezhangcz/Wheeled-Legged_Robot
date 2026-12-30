'use strict';
const el = id => document.getElementById(id);
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
function icon(node, name) {
  node.innerHTML = '<svg aria-hidden="true" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><use href="/icons.svg#'+name+'"/></svg>';
}
document.querySelectorAll('[data-icon]').forEach(i => icon(i, i.dataset.icon));
async function request(path, signal, body) {
  const r = await fetch(path, {
    headers:{'X-Wheel-Console':'1'}, cache:'no-store', signal,
    method:body === undefined ? 'GET' : 'POST', body
  });
  if (!r.ok) {
    const err = await r.json().catch(() => ({}));
    throw Error(err.error || '请求失败 ' + r.status);
  }
  return r;
}
let toastTimer;
function toast(message) {
  clearTimeout(toastTimer);
  el('toast').textContent = message;
  el('toast').hidden = false;
  toastTimer = setTimeout(() => el('toast').hidden = true, 3500);
}
function download(blob, extension) {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'wheelrobot-' + new Date().toISOString().replaceAll(':','-') + extension;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 5000);
}

// Keep only the latest 30 seconds in the page, using the controller's clock.
const metrics = Array.from(document.querySelectorAll('[data-key]'));
let historyRows = [], key = 'angle';
const chart = el('chart');
function plot() {
  const dpr = devicePixelRatio, w = chart.clientWidth, h = chart.clientHeight;
  if (!w || !h) return;
  chart.width = Math.round(w*dpr);
  chart.height = Math.round(h*dpr);
  const c = chart.getContext('2d');
  c.scale(dpr,dpr);
  const points = historyRows.filter(p => Number.isFinite(p[key]));
  const values = points.map(p => p[key]);
  const mid = points.length ? (Math.min(...values)+Math.max(...values))/2 : 0;
  const span = Math.max(key === 'speed' ? .05 : .5, ...values.map(v => Math.abs(v-mid)*1.2));
  const digits = span < .5 ? 2 : 1;
  c.font = '12px Segoe UI';
  c.fillStyle = '#708490';
  c.strokeStyle = '#dde7eb';
  c.setLineDash([4,4]);
  for (let i=0; i<=4; i++) {
    const y = 10 + (h-20)*i/4;
    if (i%2 === 0 && points.length) c.fillText((mid+span*(1-i/2)).toFixed(digits),0,y+4,48);
    c.beginPath(); c.moveTo(52,y); c.lineTo(w,y); c.stroke();
  }
  if (!points.length) return;
  const now = points.at(-1).t_ms;
  const x = p => w-5 - (now-p.t_ms)/30000*(w-57);
  const y = p => h/2 - (p[key]-mid)/span*(h/2-10);
  c.setLineDash([]);
  c.strokeStyle = c.fillStyle = '#098b79';
  c.lineWidth = 2;
  c.lineJoin = 'round';
  c.beginPath();
  points.forEach((p,i) => {
    if (!i || p.t_ms-points[i-1].t_ms > 1600) c.moveTo(x(p),y(p));
    else c.lineTo(x(p),y(p));
  });
  c.stroke();
  c.beginPath(); c.arc(x(points.at(-1)),y(points.at(-1)),3.5,0,Math.PI*2); c.fill();
}
new ResizeObserver(plot).observe(chart);
for (const m of metrics) m.onclick = () => {
  key = m.dataset.key;
  metrics.forEach(b => b.setAttribute('aria-pressed', b === m));
  el('series').textContent = m.querySelector('span').textContent + (key === 'speed' ? ' (rad/s)' : ' (°)');
  plot();
};
el('csv').onclick = () => {
  const fields = ['t_ms','balancing','angle','gyro','speed','distance','wheel_speed','yaw_angle',
    'yaw_gyro','lqr_u','yaw_output','servo_l','servo_r','battery_flag','rssi'];
  const rows = historyRows.map(p => fields.map(f => p[f]).join(','));
  download(new Blob([[fields.join(','), ...rows].join('\r\n')], {type:'text/csv'}), '.csv');
};
function robotState(s) {
  const sample = s.robot_ready && Number.isFinite(s.t_ms);
  const status = el('balance');
  status.textContent = !s.role ? '未连接' : s.role === 'boot' ? 'BOOT' :
    s.maintenance ? '维护模式' : s.monitor_mode ? '监测模式' : !sample ? '初始化' :
    s.balancing ? '平衡中' : s.battery_flag === 3 ? '低电待机' : '待机';
  status.classList.toggle('on', !!s.balancing);
  el('battery').textContent = ['电量未知','电量充足','中等电量','电量低'][s.battery_flag] || '—';
  el('battery').parentElement.classList.toggle('warn',s.battery_flag===3);
  const bi = ['BatteryMedium','BatteryFull','BatteryMedium','BatteryLow'][s.battery_flag] || 'BatteryMedium';
  if (bi !== el('batteryIcon').dataset.icon) {
    icon(el('batteryIcon'),bi);
    el('batteryIcon').dataset.icon = bi;
  }
  el('wifi').textContent = s.rssi == null ? '—' : s.rssi + ' dBm';
  const t = Math.floor(s.uptime_ms/1000);
  el('uptime').textContent = Number.isFinite(t) ? [Math.floor(t/3600), Math.floor(t/60)%60, t%60].map(n=>String(n).padStart(2,'0')).join(':') : '—';
  for (const m of metrics) {
    const v = s[m.dataset.key];
    m.querySelector('strong').textContent = sample && Number.isFinite(v) ? v.toFixed(m.dataset.key==='speed'?2:1) : '—';
  }
  if (sample && historyRows.at(-1)?.t_ms !== s.t_ms) {
    if (s.t_ms < historyRows.at(-1)?.t_ms) historyRows = [];
    historyRows.push(s);
    historyRows = historyRows.filter(p => p.t_ms >= s.t_ms-30000);
    plot();
  }
  el('csv').disabled = !historyRows.length;
  el('samples').textContent = !sample ? '采样暂停' : historyRows.length + ' 个采样点';
  chart.style.opacity = sample ? '1' : '.35';
}

// MJPEG frames can cross arbitrary HTTP chunk boundaries.
async function* parts(reader){
  let buf=new Uint8Array(0),len=0;
  const decoder=new TextDecoder();
  for(;;){
    const {value,done}=await reader.read();
    if(done)throw Error('连接已断开');
    let data=new Uint8Array(buf.length+value.length);
    data.set(buf);data.set(value,buf.length);buf=data;
    for(;;){
      if(!len){
        const head=decoder.decode(buf.subarray(0,256)),end=head.indexOf('\r\n\r\n');
        if(end<0){if(buf.length>256)throw Error('帧头异常');break}
        len=Number(/Content-Length: (\d+)/i.exec(head.slice(0,end))?.[1]);
        if(!len||len>512000)throw Error('帧长度异常');
        buf=buf.subarray(end+4);
      }
      if(buf.length<len)break;
      yield buf.subarray(0,len);
      buf=buf.subarray(len);len=0;
    }
  }
}

const screenEl=el('screen'), ctx=screenEl.getContext('2d'), stage=el('stage');
let video, paused=false, cameraReady=false, audioReady=false;
function feed(message) {
  el('feed').classList.toggle('on',!message);
  el('feed').textContent = !message ? 'LIVE' : paused ? '已暂停' : '等待画面';
  el('overlay').textContent = message;
  if (message) {
    el('stats').textContent = el('pixels').textContent = '';
    ctx.clearRect(0,0,screenEl.width,screenEl.height);
  }
  el('shot').disabled = !!message;
}
async function preview() {
  video?.abort();
  if (paused || document.hidden) return feed('预览已暂停');
  if (!cameraReady) return feed('等待摄像头连接');
  const ctrl = video = new AbortController();
  const stream = el('mode').value === 'stream';
  const url = (stream ? '/stream.mjpg' : '/capture.jpg')+'?width='+el('size').value+'&quality='+el('quality').value;
  let start=0, count=0, bytes=0, timer;
  function watch() {
    clearTimeout(timer);
    timer=setTimeout(()=>ctrl.abort(),10000);
  }
  async function draw(data) {
    const bmp = await createImageBitmap(new Blob([data],{type:'image/jpeg'}));
    if (ctrl.signal.aborted) { bmp.close(); return; }
    if (!start) {
      screenEl.width=bmp.width;
      screenEl.height=bmp.height;
      el('pixels').textContent=bmp.width+' × '+bmp.height;
      feed('');
    }
    ctx.drawImage(bmp,0,0);
    bmp.close();
    const now=performance.now();
    if (!start) start=now;
    else { count++; bytes+=data.length; }
    if (now-start>=1000) {
      el('stats').textContent=(1000*count/(now-start)).toFixed(1)+' fps · '+(bytes/(now-start)).toFixed(0)+' kB/s';
      count=bytes=0; start=now;
    }
    watch();
  }
  feed('正在连接视频流…');
  try {
    watch();
    while (!ctrl.signal.aborted) {
      const r=await request(url,ctrl.signal);
      if (stream) {
        for await (const frame of parts(r.body.getReader())) await draw(frame);
      } else await draw(new Uint8Array(await r.arrayBuffer()));
    }
  } catch(e) {
    if (ctrl!==video || paused || !cameraReady || document.hidden) return;
    feed((ctrl.signal.aborted?'等待超时':e.message)+'，正在重试…');
    clearTimeout(timer);
    ctrl.abort();
    await sleep(1400);
    if (ctrl===video) preview();
  } finally { clearTimeout(timer); }
}
for (const id of ['size','mode','quality']) el(id).onchange=preview;
el('pause').onclick=()=>{
  paused=!paused;
  el('pause').title=paused?'继续预览':'暂停预览';
  icon(el('pause').firstChild,paused?'Play':'Pause');
  preview();
};
el('full').onclick=()=>document.fullscreenElement?document.exitFullscreen():stage.requestFullscreen();
document.onfullscreenchange=()=>icon(el('full').firstChild,document.fullscreenElement?'Minimize':'Maximize');
el('shot').onclick=()=>screenEl.toBlob(blob=>download(blob,'.jpg'),'image/jpeg',.95);

// I2S monitor. Never start automatically or keep listening in a hidden tab.
let mic, context, upload;
function endMic() {
  mic?.abort(); mic=null;
  context?.close().catch(()=>{}); context=null;
  el('level').style.width='0';
  el('listen').lastElementChild.textContent='开始监听';
  el('listen').setAttribute('aria-pressed','false');
}
async function monitor() {
  endMic();
  const ctrl=mic=new AbortController();
  try {
    const audio=context=new AudioContext();
    el('listen').lastElementChild.textContent='关闭监听';
    el('listen').setAttribute('aria-pressed','true');
    await audio.resume();
    const r=await request('/audio.pcm?slot='+el('side').value,ctrl.signal);
    const reader=r.body.getReader();
    let tail=new Uint8Array(), next=0;
    while (!ctrl.signal.aborted) {
      const {value,done}=await reader.read();
      if (done) throw Error('监听已断开');
      if (ctrl!==mic) return;
      const data=new Uint8Array(tail.length+value.length);
      data.set(tail); data.set(value,tail.length);
      const n=Math.floor(data.length/2);
      if (n<320) {tail=data; continue;}
      tail=data.slice(2*n);
      const pcm=new DataView(data.buffer), buf=audio.createBuffer(1,n,8000), samples=buf.getChannelData(0);
      let peak=0;
      for (let i=0;i<n;i++) {
        samples[i]=pcm.getInt16(i*2,true)/32768;
        peak=Math.max(peak,Math.abs(samples[i]));
      }
      el('level').style.width=Math.sqrt(peak)*100+'%';
      if (next>audio.currentTime+0.5) continue;
      const player=audio.createBufferSource();
      player.buffer=buf; player.connect(audio.destination);
      if (next<audio.currentTime) next=audio.currentTime+0.12;
      player.start(next); next+=buf.duration;
    }
  } catch(e) { if (ctrl===mic) {endMic(); toast(e.message);} }
}
el('listen').onclick=()=>mic?endMic():monitor();
el('side').onchange=()=>{if(mic) monitor();};
el('volume').oninput=()=>el('vol').textContent=el('volume').value+'%';
function audioButtons() {
  el('say').disabled=el('tone').disabled=el('file').disabled=!!upload || !audioReady;
  el('stop').disabled=el('listen').disabled=!audioReady;
}
async function clips(source, signal) {
  if (source==='text') {
    const r=await request('/speech',signal,el('words').value.trim());
    return (await r.json()).map(b64=>new Int16Array(Uint8Array.from(atob(b64),c=>c.charCodeAt(0)).buffer));
  }
  if (source==='tone') {
    return [Int16Array.from({length:4800},(_,i)=>4000*Math.sin(i*Math.PI/10)*Math.min(1,i/160,(4799-i)/160))];
  }
  if (source.size>10*1024*1024) throw Error('请选择小于 10 MB 的音频');
  const offline=new OfflineAudioContext(1,80000,16000);
  const decoded=await offline.decodeAudioData(await source.arrayBuffer());
  const src=offline.createBufferSource();
  src.buffer=decoded; src.connect(offline.destination); src.start();
  const samples=(await offline.startRendering()).getChannelData(0).subarray(0,decoded.length);
  return [Int16Array.from(samples,v=>32767*Math.max(-1,Math.min(1,v)))];
}
async function speaker(source) {
  if (upload || !audioReady) return;
  if (source==='text' && !el('words').value.trim()) return el('words').focus();
  const ctrl=upload=new AbortController();
  audioButtons();
  el('sound').textContent=source==='text'?'正在合成…':'准备播放…';
  try {
    const parts=await clips(source,ctrl.signal);
    const volume=+el('volume').value/100;
    let peak=1;
    if (source==='text') for (const part of parts) for (const x of part) peak=Math.max(peak,Math.abs(x));
    const gain=volume*(source==='text'?28000/peak:1);
    for (const [i,part] of parts.entries()) {
      if (ctrl.signal.aborted) return;
      el('sound').textContent='播放中 '+(i+1)+' / '+parts.length;
      await request('/play',ctrl.signal,part.map(x=>Math.round(x*gain)));
      await sleep(part.length/16+130);
    }
  } catch(e) { if (!ctrl.signal.aborted) toast(e.message); }
  finally {
    if (upload===ctrl) {
      upload=null; audioButtons();
      el('sound').textContent='喇叭空闲';
    }
  }
}
function cancelLocal() {
  endMic(); upload?.abort(); upload=null;
  el('sound').textContent='喇叭空闲';
  audioButtons();
}
el('stop').onclick=async()=>{
  cancelLocal();
  try { await request('/stop',null,''); }
  catch(e) { toast('停止失败 · '+e.message); }
};
el('tone').onclick=()=>speaker('tone');
el('say').onclick=()=>speaker('text');
el('file').onclick=()=>el('clip').click();
el('clip').onchange=e=>{
  const file=e.target.files[0];
  e.target.value='';
  if (file) speaker(file);
};

// Local service state and per-device connection settings.
let devices={}, revision=0;
function render(state) {
  devices=state;
  for (const [board,name] of [['robot','主板'],['camera','相机']]) {
    const device=devices[board], node=el(board+'Node'), info=el(board+'Detail');
    node.classList.toggle('on',device.live);
    node.textContent=name+(device.live?'在线':'离线');
    node.title=device.live?device.addr:device.message;
    const s=device.status;
    info.textContent=device.live?[device.addr,s.running,s.build,s.sha256?.slice(0,10)].filter(Boolean).join(' · '):device.message;
  }
  el('config').disabled=state.robot.status.role!=='app';
  robotState(state.robot.status);
  const cam=state.camera.status;
  el('camInfo').textContent=state.camera.live?state.camera.addr:state.camera.message;
  audioReady=!!cam.audio && cam.role==='app';
  if (!audioReady && (mic||upload)) cancelLocal();
  if (!upload) el('sound').textContent=!audioReady?'音频未连接':
    cam.audio.error?'音频异常':cam.audio.playing?'喇叭播放中':'喇叭空闲';
  audioButtons();
  const ready=!!cam.camera_ready && cam.role==='app';
  if (ready!==cameraReady) {
    cameraReady=ready;
    if (ready) {
      for (const o of el('size').options) o.disabled=!cam.psram && +o.value>320;
      if (el('size').selectedOptions[0]?.disabled) el('size').value='320';
    }
    preview();
  }
}
async function poll() {
  const gen=revision;
  try {
    const state=await (await request('/state',AbortSignal.timeout(3000))).json();
    if (gen===revision) render(state);
  } catch(e) {
    const lost={live:false,status:{},message:'本机服务未连接'};
    if (gen===revision) render({robot:{...devices.robot,...lost},camera:{...devices.camera,...lost}});
  }
  setTimeout(poll,document.hidden?3000:320);
}
el('defaults').onclick=()=>{
  el('robotHost').value='wheelrobot.local';
  el('cameraHost').value='wheelcam.local';
};
el('settings').onclick=()=>{
  el('defaults').click();
  for (const k of ['robot','camera']) if (devices[k]?.host) el(k+'Host').value=devices[k].host;
  el('error').textContent='';
  el('dialog').showModal();
};
el('close').onclick=()=>el('dialog').close();
el('config').onclick=async()=>{
  try {
    const data=await (await request('/config')).json();
    download(new Blob([JSON.stringify(data,null,2)],{type:'application/json'}),'.json');
  } catch(e) { el('error').textContent=e.message; }
};
el('connection').onsubmit=async e=>{
  e.preventDefault();
  try {
    await request('/connect',null,JSON.stringify({robot:el('robotHost').value,camera:el('cameraHost').value}));
    revision++;
    historyRows=[]; plot();
    cancelLocal(); cameraReady=false; preview();
    el('dialog').close();
  } catch(err) { el('error').textContent=err.message; }
};
document.addEventListener('visibilitychange',()=>{
  if (document.hidden) endMic();
  preview();
});
window.addEventListener('pagehide',()=>{cancelLocal(); video?.abort();});
poll();
