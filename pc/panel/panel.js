"use strict";
// The fragment stays in this tab. Only the authenticated same-origin POST
// can get a frame. There is no arbitrary file or desktop capture endpoint.
const id = name => document.getElementById(name);
const key = location.hash.slice(1);
const stage = id("stage"), screen = id("screen"), ime = id("ime");
const mode = id("mode"), ask = id("ask");
const ctx = screen.getContext("2d", {alpha:false});
let stopped = false, busy = false, changing = false, fresh = true, zoom = false, timer = 0;
let immediate = false;
let active = 0, noticeTimer = 0, lastInput = 0, lastContact = performance.now();
let state = {}, events = [], action = "", confirmed = false, width = 0, height = 0;
let failures = 0, composing = false, keepFocus = false;
let stream = null, streamAt = 0, retryAt = 0, needImage = false;
const headers = {"Content-Type":"application/json","X-WirelessCam-Session":key};
const decoder = new TextDecoder();

function cover(title, detail, label = "") {
  id("cover").hidden = !title;
  id("title").textContent = title || "";
  id("detail").textContent = detail || "";
  id("retry").hidden = !label;
  id("retry").textContent = label;
}
function notice(text) {
  if (!text) return;
  id("note").hidden = false;
  id("note").textContent = text;
  clearTimeout(noticeTimer);
  noticeTimer = setTimeout(() => { id("note").hidden = true; }, 3600);
}
function configure() {
  const w = Math.max(1,stage.clientWidth), h = Math.max(1,stage.clientHeight);
  const logical = Math.round(Math.min(2048, Math.max(612, w)));
  const minH = logical < 1280 ? 860 : 720;
  return {w:logical, h:Math.round(Math.max(minH, Math.min(1680, h * logical / w))),
          scale:Math.max(1, Math.min(1.5, window.devicePixelRatio || 1))};
}
function fit() {
  if (!width || !height) return;
  const ratio = zoom ? 1 : Math.min(stage.clientWidth / width, stage.clientHeight / height);
  screen.style.width = Math.floor(width * ratio) + "px";
  screen.style.height = Math.floor(height * ratio) + "px";
}
function schedule(delay = 0) {
  // Keep an already scheduled input poll. Moving a high-rate mouse must
  // replace the queued coordinates without continually postponing delivery.
  if (stopped || busy || immediate) return;
  clearTimeout(timer);
  immediate = delay === 0;
  timer = setTimeout(poll,delay);
}
function send(event) {
  if (stopped || changing || action || ask.open || !id("cover").hidden || state.desktop) return;
  lastInput = performance.now();
  if (event[0] === "move" && events.at(-1)?.[0] === "move") events.pop();
  events.push(event);
  schedule();
}
function command(name, accept = false) {
  if (stopped || changing || action) return;
  // Finish input before switching modes. The native side saves the project
  // during the next request, so the last line of a draft must arrive first.
  if (active) release();
  action = name;
  confirmed = accept;
  schedule();
}
function activateText() {
  if (keepFocus && !ask.open && id("cover").hidden)
    (state.text ? ime : screen).focus({preventScroll:true});
}
function update(meta) {
  const prev = state;
  if (meta.seq < prev.seq) return;
  state = meta;
  if (prev.mode === undefined || prev.desktop !== meta.desktop) {
    mode.disabled = id("quit").disabled = false;
    id("scale").disabled = id("desk").disabled = state.desktop;
  }
  if (document.activeElement !== mode && mode.value !== state.mode) mode.value = state.mode;
  if (meta.desktop && (!prev.desktop || id("cover").hidden)) {
    cover("已切换到桌面窗口","当前工程继续在此电脑上运行。","返回侧栏");
  } else if (!meta.desktop && width && height && !id("cover").hidden) {
    cover();
  }
  if (meta.warning) notice(meta.warning);
  const page = ["","媒体","拍摄","剪辑","提词","交付"][meta.page] || "";
  const status = meta.recording ? "正在录制" : meta.desktop ? "桌面窗口" :
    (meta.connected ? "已连接" : page) + "  ·  " + meta.takes + " 段";
  if (id("status").textContent !== status) id("status").textContent = status;
  if (document.body.dataset.health !== "ok") document.body.dataset.health = "ok";
  if (prev.cursor !== meta.cursor) screen.style.cursor = meta.cursor;
  if (prev.text !== meta.text || prev.desktop !== meta.desktop) activateText();
}

// Count distinct pictures at browser paint time. Metadata, a moving playhead
// and multiple updates before the same refresh must not inflate this number.
let paintPending = false, latestTime = -1, paintedTime = -1, sampleAt = 0, pictures = 0;
function countFrame(meta) {
  if (meta.desktop || !(meta.playing || meta.liveView) || !(meta.videoTime >= 0)) {
    latestTime = paintedTime = -1;
    sampleAt = pictures = 0;
    if (!id("fps").hidden) id("fps").hidden = true;
    return;
  }
  latestTime = meta.videoTime;
  if (paintPending) return;
  paintPending = true;
  requestAnimationFrame(now => {
    paintPending = false;
    if (latestTime < 0 || document.hidden) return;
    if (sampleAt && latestTime !== paintedTime) ++pictures;
    paintedTime = latestTime;
    if (!sampleAt) sampleAt = now;
    if (now - sampleAt >= 1000) {
      id("fps").textContent = Math.round(pictures * 1000 / (now - sampleAt)) + " fps";
      id("fps").hidden = false;
      sampleAt = now;
      pictures = 0;
    }
  });
}
function dimensions(meta) {
  if (width === meta.w && height === meta.h) return;
  width = meta.w;
  height = meta.h;
  fit();
}
function stopStream() {
  if (stream) stream.abort();
  stream = null;
  countFrame({});
}
function fallBack() {
  stopStream();
  needImage = true;
  retryAt = performance.now() + 3000;
  schedule();
}
function drawRecord(bytes, session) {
  const view = new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
  const n = view.getUint32(0,true);
  if (n > 96*1024 || 4+n > bytes.length) throw Error("metadata size");
  const meta = JSON.parse(decoder.decode(bytes.subarray(4,4+n)));
  let offset = 4+n;
  while (offset < bytes.length) {
    const x = view.getUint16(offset,true), y = view.getUint16(offset+2,true);
    const w = view.getUint16(offset+4,true), h = view.getUint16(offset+6,true);
    offset += 8;
    const size = w*h*4;
    if (!w || !h || offset+size > bytes.length || x+w > meta.pw || y+h > meta.ph ||
        meta.pw > 2305 || meta.ph > 1921) throw Error("pixel rectangle");
    if (!session.base || screen.width !== meta.pw || screen.height !== meta.ph) {
      if (x || y || w !== meta.pw || h !== meta.ph) throw Error("missing full frame");
      if (screen.width !== w) screen.width = w;
      if (screen.height !== h) screen.height = h;
      session.base = true;
    }
    const pixels = new Uint8ClampedArray(bytes.buffer,bytes.byteOffset+offset,size);
    ctx.putImageData(new ImageData(pixels,w,h),x,y);
    offset += size;
  }
  if (!session.base && !meta.desktop) throw Error("no image");
  dimensions(meta);
  update(meta);
  countFrame(meta);
  lastContact = streamAt = performance.now();
  if (meta.desktop) {
    stopStream();
    schedule(650);
  }
}
// Fetch may split a length prefix, join frames, or deliver a large first
// picture in many small chunks. Reuse storage without concatenating chunks.
async function openStream() {
  const controller = new AbortController();
  stream = controller;
  streamAt = performance.now();
  try {
    const res = await fetch("/frames", {
      method:"POST", headers, body:"{}", cache:"no-store", credentials:"omit",
      redirect:"error", signal:controller.signal
    });
    if (!res.ok || !res.body) throw Error("stream unavailable");
    const reader = res.body.getReader();
    const session = {base:false};
    const prefix = new Uint8Array(4);
    let size = 0, filled = 0, record = new Uint8Array(0);
    while (stream === controller) {
      const {value,done} = await reader.read();
      if (done || stream !== controller) break;
      let pos = 0;
      while (pos < value.length && stream === controller) {
        if (!size) {
          const n = Math.min(4-filled,value.length-pos);
          prefix.set(value.subarray(pos,pos+n),filled);
          filled += n;
          pos += n;
          if (filled !== 4) continue;
          size = new DataView(prefix.buffer).getUint32(0,true);
          if (size < 4 || size > 18*1024*1024) throw Error("record size");
          filled = 0;
        }
        if (!filled && value.length-pos >= size) {
          drawRecord(value.subarray(pos,pos+size),session);
          pos += size;
          size = 0;
        } else {
          if (record.length < size) record = new Uint8Array(size);
          const n = Math.min(size-filled,value.length-pos);
          record.set(value.subarray(pos,pos+n),filled);
          filled += n;
          pos += n;
          if (filled === size) {
            drawRecord(record.subarray(0,size),session);
            size = filled = 0;
          }
        }
      }
    }
  } catch {
    // Network failure, obsolete session or a missing base image. Recover via
    // one full snapshot and a fresh stream without re-sending any input.
  } finally {
    if (stream === controller) fallBack();
  }
}
async function drawFrame(buf, offset) {
  if (buf.byteLength <= offset) return;
  const image = await createImageBitmap(new Blob([new Uint8Array(buf,offset)],{type:"image/jpeg"}));
  if (image.width !== screen.width || image.height !== screen.height) {
    screen.width = image.width;
    screen.height = image.height;
  }
  ctx.drawImage(image,0,0);
  image.close();
}
async function poll() {
  immediate = false;
  timer = 0;
  if (stopped || busy) return;
  // A tab may be created before the thread becomes visible. Establish its
  // session and draw one frame, then suspend requests until it is shown.
  if (document.hidden && width && !action && !events.length) return schedule(1200);
  busy = true;
  let delay = 80;
  const commandReady = !events.length;
  if (commandReady && action) stopStream();
  if (stream && performance.now() - streamAt > 2200) fallBack();
  const body = {...configure(), fresh, inputOnly:!!stream, forceFrame:needImage, action:commandReady ? action : "",
                confirmed:commandReady && confirmed, events:events.splice(0,96)};
  needImage = false;
  if (commandReady) {
    changing = Boolean(action);
    action = "";
    confirmed = false;
  } else {
    // Leave space for dimensions and envelope in the 96 KiB request.
    const encoder = new TextEncoder();
    let bytes = 0;
    for (let i = 0; i < body.events.length; i++) {
      bytes += encoder.encode(JSON.stringify(body.events[i])).length + 1;
      if (bytes > 94 * 1024) {
        events.unshift(...body.events.splice(i));
        break;
      }
    }
  }
  fresh = false;
  const start = performance.now();
  const switching = body.action && body.action !== "quit";
  const loading = switching ? setTimeout(() => {
    cover("正在切换工作区","正在保存当前工程并加载所选模式。");
  },500) : 0;
  try {
    const response = await fetch("/view", {
      method:"POST", cache:"no-store", credentials:"omit", redirect:"error",
      headers,
      body:JSON.stringify(body), signal:AbortSignal.timeout(switching ? 28000 : 10000)
    });
    if (response.status === 403) {
      stopStream();
      stopped = true;
      document.body.dataset.health = "bad";
      return cover("面板地址已失效","请从系统托盘的无线相机图标复制本次本机面板地址，或重新打开侧栏。");
    }
    if (!response.ok) throw Error(String(response.status));
    const buf = await response.arrayBuffer();
    const n = new DataView(buf).getUint32(0,true);
    const meta = JSON.parse(new TextDecoder().decode(new Uint8Array(buf,4,n)));
    if (meta.quit) {
      stopStream();
      stopped = true;
      id("status").textContent = "已退出";
      for (const el of document.querySelectorAll("header button,header select")) el.disabled = true;
      return cover("无线相机已退出","本地工作已保存。可关闭此标签页。");
    }
    await drawFrame(buf,4+n);
    if (!body.inputOnly) dimensions(meta);
    update(meta);
    lastContact = performance.now();
    failures = 0;
    if (meta.desktop && stream) stopStream();
    if (!stream && !meta.desktop && !document.hidden && !action && meta.stream === 1 &&
        lastContact >= retryAt && typeof AbortController === "function" && typeof ImageData === "function")
      openStream();
    if (!stream) countFrame(meta);
    const hot = events.length || active || meta.recording || meta.playing || meta.connected ||
                lastContact - lastInput < 900;
    delay = meta.desktop ? 650 : stream ? 900 : Math.max(0,(hot ? 33 : 125) - (lastContact - start));
  } catch (error) {
    stopStream();
    ++failures;
    fresh = true;
    active = 0;
    events = []; // Never replay a command after its acknowledgement was lost.
    action = "";
    confirmed = false;
    id("status").textContent = "重新连接中";
    document.body.dataset.health = "bad";
    if (performance.now()-lastContact > 3600 || failures > 3) {
      const dialog = error.message === "503";
      cover(dialog ? "等待桌面程序" : "正在重新连接",
            dialog ? "请检查 Windows 上的文件选择或确认对话框，完成后会自动返回。" :
            "请确认无线相机仍在运行。如已重新启动，请打开新的本机面板地址。","立即重试");
    }
    delay = Math.min(4000, 350 * failures);
  } finally {
    clearTimeout(loading);
    busy = false;
    changing = false;
    schedule(action || events.length || needImage ? 0 : delay);
  }
}

function point(type,e,d = 0) {
  const b = screen.getBoundingClientRect();
  if (!b.width || !b.height) return;
  send([type,(e.clientX-b.x)/b.width,(e.clientY-b.y)/b.height,e.ctrlKey,e.shiftKey,d]);
}
screen.addEventListener("pointerdown", e => {
  if (e.button !== 0 || active || action || changing) return;
  e.preventDefault();
  active = e.pointerId;
  screen.setPointerCapture(active);
  keepFocus = true;
  activateText();
  point("down",e);
});
screen.addEventListener("pointermove", e => {
  if (!active || e.pointerId === active) point("move",e);
});
screen.addEventListener("pointerleave", () => {
  if (!active) send(["move",-1,-1]);
});
screen.addEventListener("pointerup", e => {
  if (active !== e.pointerId) return;
  point("up",e);
  active = 0;
});
function release() {
  if (active) send(["cancel"]);
  active = 0;
}
screen.addEventListener("lostpointercapture",release);
screen.addEventListener("pointercancel",release);
screen.addEventListener("contextmenu",e=>e.preventDefault());
screen.addEventListener("wheel",e => {
  e.preventDefault();
  let horizontal = Math.abs(e.deltaX) > Math.abs(e.deltaY);
  const step = e.deltaMode === 0 ? 100 : e.deltaMode === 1 ? 3 : 1;
  point(horizontal ? "pan" : "wheel",e,(horizontal ? e.deltaX : -e.deltaY)/step);
},{passive:false});
window.addEventListener("blur",release);
document.addEventListener("visibilitychange",()=> {
  if (document.hidden) { release(); stopStream(); }
  else { fresh = true; schedule(); }
});
window.addEventListener("resize",()=>{fit(); schedule()});
document.querySelector("header").addEventListener("pointerdown",()=>{keepFocus = false});
ime.addEventListener("compositionstart",()=>{composing = true});
ime.addEventListener("compositionend",()=>{
  composing = false;
  queueMicrotask(readText);
});
function readText() {
  if (!composing && ime.value) {
    const value = ime.value;
    ime.value = "";
    if (new TextEncoder().encode(JSON.stringify(value)).length > 82000) return notice("文字较长，请用提词器的“打开”导入文稿。");
    send(["text",value]);
  }
}
ime.addEventListener("input",readText);
document.addEventListener("keydown",e=>{
  if (e.isComposing || composing || ask.open || state.desktop || !id("cover").hidden ||
      e.altKey || e.metaKey || e.target.closest("button,select")) return;
  const k = e.keyCode;
  if (e.ctrlKey && k === 86) return;
  if (state.text && !e.ctrlKey && (e.key.length === 1 || k === 229)) return;
  if (!(k === 8 || k === 9 || k === 13 || k === 27 || k === 32 || (k>=33 && k<=40) ||
        k === 46 || (k>=48 && k<=90) || k===112 || k===116 || (state.page===6 && [107,109,120,187,189].includes(k)))) return;
  e.preventDefault();
  send(["key",k,e.ctrlKey,e.shiftKey,e.repeat]);
});
function confirmAction(name,title,detail,label) {
  ask.querySelector("h1").textContent = title;
  ask.querySelector("p").textContent = detail;
  ask.querySelector(".primary").textContent = label;
  ask.returnValue = "no";
  ask.onclose = () => {
    if (ask.returnValue === "yes") command(name,true);
    mode.value = state.mode;
  };
  ask.showModal();
}
mode.addEventListener("change",()=>{
  const name = mode.value;
  mode.value = state.mode;
  mode.blur();
  if (name === "live") confirmAction(name,"启用联机拍摄？",
    "将搜索同一网络的手机并打开电脑麦克风。连接后会自动传输手机中的待处理文件，处理完成后请求手机清理原件。","启用联机");
  else if (name !== state.mode) command(name);
});
id("scale").onclick = () => {
  zoom = !zoom;
  stage.classList.toggle("zoom",zoom);
  id("scale").textContent = zoom ? "原始大小" : "适应窗口";
  id("scale").blur();
  fit();
};
id("desk").onclick = () => command("desktop");
id("quit").onclick = () => confirmAction("quit","退出无线相机？",
  "将结束当前本机面板会话。要在另一个窗口继续编辑，请选择“桌面窗口”。","保存并退出");
id("retry").onclick = () => {
  if (state.desktop) command("panel");
  else {fresh = true; schedule();}
};
window.addEventListener("dragover",e=>e.preventDefault());
window.addEventListener("drop",e=>{
  e.preventDefault();
  notice("点击素材库的“打开视频”或“导入素材”，在 Windows 中选择文件。");
});
if (/^[a-f0-9]{64}$/.test(key)) schedule();
else {
  stopped = true;
  cover("需要本次面板地址","请从系统托盘的无线相机图标复制完整的本机面板地址。");
}
