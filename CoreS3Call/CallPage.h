#pragma once

constexpr char kCallPage[] = R"CALLHTML(<!doctype html>
<html lang="zh-CN">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>CoreS3 通话</title>
<style>
:root{color-scheme:dark;font:1rem system-ui;background:#101a20;color:#ecf4f5}
body{max-width:52rem;margin:2rem auto;padding:0 1rem}
h1{font-size:1.45rem}
.views{display:grid;grid-template-columns:repeat(auto-fit,minmax(13rem,1fr));gap:1rem}
figure{margin:0;background:#19282f;padding:.8rem;border-radius:.65rem}
img,video{width:100%;aspect-ratio:4/3;object-fit:contain;background:#091216;border-radius:.35rem}
figcaption{margin-top:.4rem;color:#c0d6d6}
form,.controls{display:flex;gap:.6rem;flex-wrap:wrap;margin:1rem 0;align-items:center}
button,input{font:inherit;padding:.65rem;border:1px solid #618187;border-radius:.4rem}
button{background:#a9e5d4;color:#12242a}button:disabled{opacity:.45}#end{background:#f1b4a5}
[hidden]{display:none!important}
</style>
<h1>CoreS3 通话</h1>
<div class="views">
  <figure><img id="remote" alt="CoreS3 画面"><figcaption>CoreS3</figcaption></figure>
  <figure><video id="local" muted playsinline autoplay></video><figcaption>手机</figcaption></figure>
</div>
<form id="dial">
  <label for="pin">板上通话码</label>
  <input id="pin" inputmode="numeric" pattern="[0-9]{6}" maxlength="6" required>
  <button id="call">呼叫</button>
</form>
<div class="controls"><button id="end" hidden>挂断</button></div>
<p id="status" role="status">等待呼叫</p>
<script>
const local = document.querySelector('#local');
const remote = document.querySelector('#remote');
const status = document.querySelector('#status');
const dial = document.querySelector('#dial');
const call = document.querySelector('#call');
const end = document.querySelector('#end');
const canvas = Object.assign(document.createElement('canvas'), {width:320, height:208});
const ctx = canvas.getContext('2d');
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
let session, remoteUrl;

async function request(path, options) {
  const response = await fetch(path, {cache:'no-store', ...options});
  if (!response.ok) throw Error(await response.text() || response.status);
  return response;
}
const headers = s => ({'X-Call-Token':s.token});

function close(s, label, notify=true) {
  if (session !== s) return;
  session = null;
  if (notify && s.token) fetch('/hangup', {method:'POST',headers:headers(s),keepalive:true}).catch(()=>{});
  s.stream?.getTracks().forEach(track => track.stop());
  s.audio?.close();
  local.srcObject = null;
  remote.removeAttribute('src');
  if (remoteUrl) URL.revokeObjectURL(remoteUrl);
  remoteUrl = null;
  call.disabled = false;
  end.hidden = true;
  status.textContent = label;
}

async function audioLoop(s) {
  let nextPlay = 0;
  while (session === s) {
    const chunks = s.queue.splice(0,5);
    const pcm = new Int16Array(chunks.length * 320);
    chunks.forEach((chunk, i) => pcm.set(chunk, i * 320));
    const response = await request('/audio', {method:'POST',headers:headers(s),body:pcm});
    const samples = new Int16Array(await response.arrayBuffer());
    if (session !== s) return;
    if (samples.length) {
      const buffer = s.audio.createBuffer(1,samples.length,16000);
      const output = buffer.getChannelData(0);
      for (let i=0; i<samples.length; ++i) output[i]=samples[i]/32768;
      const source = s.audio.createBufferSource();
      source.buffer = buffer;
      source.connect(s.audio.destination);
      if (nextPlay > s.audio.currentTime + .25) nextPlay = s.audio.currentTime + .05;
      nextPlay = Math.max(nextPlay,s.audio.currentTime+.035);
      source.start(nextPlay);
      nextPlay += buffer.duration;
    }
    await delay(52);
  }
}

async function videoLoop(s) {
  while (session === s) {
    let jpeg;
    if (local.videoWidth) {
      const ratio = Math.min(320/local.videoWidth,208/local.videoHeight);
      const width = local.videoWidth*ratio, height=local.videoHeight*ratio;
      ctx.fillStyle='#000';
      ctx.fillRect(0,0,320,208);
      ctx.drawImage(local,(320-width)/2,(208-height)/2,width,height);
      jpeg=await new Promise(resolve=>canvas.toBlob(resolve,'image/jpeg',.56));
    }
    if (session !== s) return;
    const reply=await request('/video',{method:'POST',headers:headers(s),body:jpeg?.size<=49152?jpeg:null});
    if (session!==s) return;
    if (reply.status===200) {
      const image=await reply.blob();
      if (session!==s) return;
      if (remoteUrl) URL.revokeObjectURL(remoteUrl);
      remoteUrl=URL.createObjectURL(image);
      remote.src=remoteUrl;
    }
    await delay(230);
  }
}

async function stateLoop(s) {
  while (session===s) {
    const state=await (await request('/state',{headers:headers(s)})).json();
    if (session!==s) return;
    if (state.state==='active') status.textContent=state.camera==='ready'?'通话中':
      state.camera==='camera unavailable'?'通话中，CoreS3 摄像头启动失败':'通话中，正在启动 CoreS3 摄像头';
    await delay(850);
  }
}

dial.addEventListener('submit',async event=>{
  event.preventDefault();
  if (session) return;
  const s={queue:[]};
  session=s;
  call.disabled=true;
  end.hidden=false;
  status.textContent='正在请求手机摄像头和麦克风';
  try {
    if (!isSecureContext || !navigator.mediaDevices) throw Error('请通过手机信任的 HTTPS 地址打开');
    s.audio=new AudioContext();
    await s.audio.resume();
    if (session!==s) return;
    const stream=await navigator.mediaDevices.getUserMedia({
      video:{width:{ideal:320},height:{ideal:240},facingMode:'user'},
      audio:{echoCancellation:true,noiseSuppression:true}
    });
    if (session!==s) {stream.getTracks().forEach(track=>track.stop());return;}
    s.stream=stream;
    local.srcObject=stream;
    await s.audio.audioWorklet.addModule('/pcm.js');
    const mic=s.audio.createMediaStreamSource(stream);
    const pipe=new AudioWorkletNode(s.audio,'call-pcm');
    pipe.port.onmessage=event=>{
      if (s.queue.length>=5) s.queue.shift();
      s.queue.push(new Int16Array(event.data));
    };
    mic.connect(pipe).connect(s.audio.destination);
    if (session!==s) return;
    s.token=await (await request('/call',{
      method:'POST',headers:{'X-Call-PIN':document.querySelector('#pin').value}
    })).text();
    if (session!==s) {
      await request('/hangup',{method:'POST',headers:headers(s)});
      return;
    }
    status.textContent='等待 CoreS3 接听';
    while (session===s) {
      const state=await (await request('/state',{headers:headers(s)})).json();
      if (state.state==='active') break;
      await delay(400);
    }
    s.queue.length=0;
    if (session===s) await Promise.all([audioLoop(s),videoLoop(s),stateLoop(s)]);
  } catch (error) {
    close(s,'通话结束 · '+error.message);
  }
});
end.onclick=()=>session && close(session,'已挂断');
window.addEventListener('pagehide',()=>session && close(session,'已挂断'));
</script>
</html>)CALLHTML";

constexpr char kPcmWorklet[] = R"CALLJS(
class CallPcm extends AudioWorkletProcessor {
  constructor() {
    super();
    this.phase=0;
    this.sum=0;
    this.count=0;
    this.pcm=new Int16Array(320);
    this.used=0;
  }
  process(inputs) {
    const channel=inputs[0]?.[0];
    if (!channel) return true;
    for (const sample of channel) {
      this.sum+=sample;
      ++this.count;
      this.phase+=16000;
      if (this.phase<sampleRate) continue;
      this.phase-=sampleRate;
      const mono=this.sum/this.count;
      this.sum=this.count=0;
      this.pcm[this.used++]=Math.max(-32768,Math.min(32767,mono*32768));
      if (this.used===320) {
        this.port.postMessage(this.pcm.buffer,[this.pcm.buffer]);
        this.pcm=new Int16Array(320);
        this.used=0;
      }
    }
    return true;
  }
}
registerProcessor('call-pcm',CallPcm);
)CALLJS";
