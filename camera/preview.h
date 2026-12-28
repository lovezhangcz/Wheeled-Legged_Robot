#pragma once

static const char previewPage[] PROGMEM = R"HTML(<!doctype html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>WheelCam · 实时预览</title>
<style>
*{box-sizing:border-box}body{margin:0 auto;padding:24px 16px;max-width:832px;color:#ebf1f5;background:#0d1318;font:15px system-ui,sans-serif}
header,footer,.row{display:flex;align-items:center;justify-content:space-between;gap:12px}
h1{font-size:22px;margin:0}small,label,footer{color:#a7bac7;font-size:13px}
section{margin:18px 0;background:#17222b;border-radius:14px;overflow:hidden;border:1px solid #293844}
canvas{display:block;width:100%;aspect-ratio:4/3;background:#060a0e}
.row{padding:12px 16px;font-variant-numeric:tabular-nums;flex-wrap:wrap}
#state{color:#71e6c6}.controls{display:grid;grid-template-columns:1fr 1fr 1fr auto;gap:12px;align-items:end}
button,select{font:inherit;border:1px solid #39505f;border-radius:8px;background:#17222b;color:inherit;padding:10px 12px;cursor:pointer}
select{display:block;width:100%;margin-top:7px;font-size:15px;color:#fff}
#pause{background:#71e6c6;color:#082721;font-weight:600;min-width:94px}
footer{margin-top:24px;border-top:1px solid #293844;padding-top:16px}footer button{white-space:nowrap}
@media(max-width:680px){.controls{grid-template-columns:1fr 1fr}select{padding:10px 4px}.row{font-size:13px;padding:10px}}
</style>
<header><h1>WheelCam</h1><small>ESP32-CAM · 局域网预览</small></header>
<section><canvas id="screen" width="320" height="240" aria-label="摄像头画面"></canvas>
<div class="row"><span id="state" role="status">正在连接…</span><span id="stats">— fps</span></div></section>
<div class="controls">
<label>分辨率<select id="size"><option value="160">160 × 120</option><option selected value="320">320 × 240</option>
<option value="640">640 × 480</option><option value="800">800 × 600</option></select></label>
<label>传输方式<select id="mode"><option value="stream">MJPEG 连续流</option><option value="single">JPEG 逐帧</option></select></label>
<label>JPEG 画质<select id="quality"><option value="12">清晰</option><option value="22" selected>均衡</option><option value="34">省流</option></select></label>
<button id="pause">暂停</button></div>
<footer><span>画面卡顿时可降低分辨率，或把画质调至“省流”。</span><button id="boot">进入 BOOT 升级</button></footer>
<script>
const el=id=>document.getElementById(id), size=el('size'), mode=el('mode'), state=el('state'), stats=el('stats');
const quality=el('quality');
const screenEl=el('screen'),ctx=screenEl.getContext('2d'),pause=el('pause'),boot=el('boot');
let current,paused=false,upgrading=false;
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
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
async function play(){
  current?.abort();
  stats.textContent='— fps';
  if(paused||upgrading||document.hidden){state.textContent='已暂停';return}
  const ctrl=current=new AbortController(),signal=ctrl.signal;
  const stream=mode.value==='stream',url=(stream?'/stream.mjpg':'/capture.jpg')+'?width='+size.value+'&quality='+quality.value;
  let count=0,bytes=0,start=0,timer;
  function watch(){clearTimeout(timer);timer=setTimeout(()=>ctrl.abort(),9000)}
  async function draw(data){
    const bmp=await createImageBitmap(new Blob([data],{type:'image/jpeg'}));
    if(signal.aborted){bmp.close();return}
    if(screenEl.width!==bmp.width){screenEl.width=bmp.width;screenEl.height=bmp.height}
    ctx.drawImage(bmp,0,0);bmp.close();
    const now=performance.now();
    state.textContent='实时 · '+screenEl.width+' × '+screenEl.height;
    if(!start)start=now;
    else{count++;bytes+=data.length}
    if(now-start>=1000){
      stats.textContent=(1000*count/(now-start)).toFixed(1)+' fps · '+(bytes/(now-start)).toFixed(0)+' kB/s';
      count=bytes=0;start=now;
    }
    watch();
  }
  state.textContent='正在连接…';
  try{
    watch();
    while(!signal.aborted){
      const r=await fetch(url,{signal,cache:'no-store'});
      if(!r.ok)throw Error(r.status===409?'预览占用中':r.status===400?'不支持该分辨率':'连接失败');
      if(stream){for await(const frame of parts(r.body.getReader()))await draw(frame)}
      else await draw(new Uint8Array(await r.arrayBuffer()));
    }
  }catch(e){
    if(ctrl!==current||paused||upgrading||document.hidden)return;
    state.textContent=(signal.aborted?'等待超时':e.message)+'，正在重试…';
    await sleep(1200);
    if(ctrl===current)play();
  }finally{clearTimeout(timer)}
}
function change(){
  try{localStorage.setItem('wheelcam',[size.value,mode.value,quality.value].join(','))}catch{}
  play();
}
try{
  const [w,m,q]=localStorage.getItem('wheelcam').split(',');
  if(['160','320','640','800'].includes(w))size.value=w;
  if(['single','stream'].includes(m))mode.value=m;
  if(['12','22','34'].includes(q))quality.value=q;
}catch{}
size.onchange=mode.onchange=quality.onchange=change;
pause.onclick=()=>{paused=!paused;pause.textContent=paused?'继续':'暂停';play()};
document.addEventListener('visibilitychange',play);
boot.onclick=async()=>{
  if(!confirm('停止预览并进入摄像头 BOOT？'))return;
  upgrading=true;play();boot.disabled=true;state.textContent='正在进入 BOOT…';
  try{
    const r=await fetch('/api/ota/enter',{method:'POST'});
    if(!r.ok)throw Error();
    setTimeout(()=>location.reload(),8000);
  }catch{upgrading=false;boot.disabled=false;alert('进入 BOOT 失败');play()}
};
fetch('/api/status').then(r=>r.json()).then(s=>{
  if(!s.psram){
    if(+size.value>320)size.value='320';
    for(const o of size.options)o.disabled=+o.value>320;
  }
}).catch(()=>{}).finally(play);
</script></html>)HTML";
