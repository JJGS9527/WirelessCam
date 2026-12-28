// Exercise the shipped client with a deterministic in-memory UI + transport.
// No browser, private session file, camera, clipboard or network is involved.
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';
import assert from 'node:assert/strict';
import test from 'node:test';

const script = readFileSync(new URL('../pc/panel/panel.js', import.meta.url), 'utf8');
const html = readFileSync(new URL('../pc/panel/index.html', import.meta.url), 'utf8');
const secret = 'a'.repeat(64);

function harness(hash = '#' + secret) {
  const visits = [], timers = new Map(), streams = [], patches = [], paints = [];
  let next = 0, rendered = 0, status = 200;
  const meta = { mode:'offline', cursor:'default', page:3, takes:2, text:false };
  const element = () => {
    const handlers = {};
    return {
      addEventListener(name, fn) { (handlers[name] ??= []).push(fn); },
      emit(name, fields = {}) {
        const e = {target:this, preventDefault() { this.prevented = true; }, ...fields};
        for (const fn of handlers[name] ?? []) fn(e);
        return e;
      },
      hidden:false, open:false, style:{}, value:'', classList:{toggle() {}},
      closest() { return null; },
      showModal() { this.open = true; },
      close(value) { this.open = false; this.returnValue = value; this.onclose(); },
      focus() { document.activeElement = this; }, blur() { document.activeElement = null; },
      getContext() { return {
        drawImage() { ++rendered; },
        putImageData(image, x, y) { patches.push({w:image.width,h:image.height,x,y,data:[...image.data]}); }
      }; },
      setPointerCapture() {},
      getBoundingClientRect() { return {x:12,y:5,width:440,height:800}; },
      querySelector() { return element(); },
    };
  };
  const ui = Object.fromEntries([...html.matchAll(/id="([^"]+)"/g)].map(x=>[x[1],element()]));
  const document = Object.assign(element(), {
    hidden:true, body:{dataset:{}}, getElementById:name => ui[name],
    querySelector:element, querySelectorAll:()=>[ui.quit, ui.mode, ui.scale, ui.desk],
  });
  const window = Object.assign(element(), {devicePixelRatio:2});
  Object.assign(ui.stage, {clientWidth:440,clientHeight:800});
  const context = {
    location:{hash}, window, document, TextDecoder, TextEncoder, Blob, performance,
    AbortSignal, AbortController, queueMicrotask,
    requestAnimationFrame(fn) { paints.push(fn); },
    ImageData:class {
      constructor(data,width,height) { Object.assign(this,{data,width,height}); }
    },
    setTimeout(fn,ms) { timers.set(++next, {fn,ms}); return next; },
    clearTimeout(id) { timers.delete(id); },
    async createImageBitmap() { return {width:612,height:1113,close(){}}; },
    async fetch(path, init) {
      assert.ok(path === '/view' || path === '/frames');
      assert.equal(init.method, 'POST');
      assert.equal(init.headers['X-WirelessCam-Session'], secret);
      assert.equal(init.credentials, 'omit');
      assert.ok(Buffer.byteLength(init.body) <= 96*1024);
      assert.ok(!init.body.includes(secret));
      const msg = JSON.parse(init.body);
      if (path === '/frames') {
        assert.deepEqual(msg, {});
        return new Response(new ReadableStream({
          start(c) { streams.push({c,signal:init.signal}); }
        }));
      }
      visits.push(msg);
      if (status !== 200) return new Response(null, {status});
      if (['live','demo','offline'].includes(msg.action)) meta.mode = msg.action;
      if (msg.action === 'desktop') meta.desktop = true;
      if (msg.action === 'panel') meta.desktop = false;
      const data = Buffer.from(JSON.stringify({...meta,w:msg.w,h:msg.h,quit:msg.action==='quit'}));
      const prefix = Buffer.alloc(4);
      prefix.writeUInt32LE(data.length);
      return new Response(Buffer.concat([prefix,data,Buffer.from(msg.inputOnly ? '' : 'frame')]));
    }
  };
  runInNewContext(script, context);
  async function tick() {
    const entry = [...timers].find(([,t])=>t.fn.name==='poll');
    assert.ok(entry, 'client stopped scheduling');
    timers.delete(entry[0]);
    await entry[1].fn();
    return visits.at(-1);
  }
  return {ui,window,document,meta,visits,timers,tick,streams,patches,paints,fail:n=>status=n,frames:()=>rendered};
}

test('a hidden Codex tab paints once, sleeps, then refreshes when shown',async()=>{
  const h = harness();
  const m = await h.tick();
  assert.deepEqual([m.w,m.h,m.scale,m.fresh],[612,1113,1.5,true]);
  assert.equal(h.frames(),1);
  await h.tick();
  assert.equal(h.visits.length,1);
  h.document.hidden=false;
  h.document.emit('visibilitychange');
  assert.equal((await h.tick()).fresh,true);
  assert.equal(h.frames(),2);
  assert.equal(h.ui.cover.hidden,true);
  h.ui.stage.clientWidth=1440;
  h.ui.stage.clientHeight=840;
  h.window.emit('resize');
  const wide = await h.tick();
  assert.deepEqual([wide.w,wide.h],[1440,840]);
});

test('pointer capture uses canvas coordinates and cancels on loss of focus',async()=>{
  const h=harness();
  await h.tick();
  const p={button:0,pointerId:1,clientX:232,clientY:405,ctrlKey:false,shiftKey:true};
  h.ui.screen.emit('pointerdown',p);
  h.ui.screen.emit('pointermove',p);
  h.ui.screen.emit('pointermove',{...p,clientX:122});
  h.window.emit('blur');
  assert.deepEqual((await h.tick()).events,[
    ['down',.5,.5,false,true,0],['move',.25,.5,false,true,0],['cancel']
  ]);
});

test('a burst of playhead moves keeps the first send deadline and the final pointer sample',async()=>{
  const h=harness();
  h.document.hidden=false;
  await h.tick();
  const p={button:0,pointerId:7,clientX:122,clientY:405,ctrlKey:true,shiftKey:false};
  h.ui.screen.emit('pointerdown',p);
  const deadline=[...h.timers].find(([,t])=>t.fn.name==='poll' && t.ms===0);
  assert.ok(deadline);
  for (let x=123;x<=232;x++) h.ui.screen.emit('pointermove',{...p,clientX:x});
  assert.ok(h.timers.has(deadline[0]), 'input must not debounce until the cursor stops');
  assert.deepEqual((await h.tick()).events,[
    ['down',.25,.5,true,false,0],['move',.5,.5,true,false,0]
  ]);
  h.ui.screen.emit('pointermove',{...p,clientX:342});
  h.ui.screen.emit('pointerup',{...p,clientX:452});
  assert.deepEqual((await h.tick()).events,[
    ['move',.75,.5,true,false,0],['up',1,.5,true,false,0]
  ]);
});

test('composition commits once and all queued text is delivered before a mode change',async()=>{
  const h=harness();
  h.meta.text=true;
  await h.tick();
  const input=h.ui.ime;
  input.emit('compositionstart');
  input.value='ti';
  input.emit('input');
  input.value='提词器测试。';
  input.emit('compositionend');
  input.emit('input');
  await Promise.resolve();
  for(const c of ['甲','乙']) {
    input.value=c.repeat(20000);
    input.emit('input');
  }
  h.ui.mode.value='demo';
  h.ui.mode.emit('change');
  const before=await h.tick(), after=await h.tick(), change=await h.tick();
  assert.equal(before.action,'');
  assert.equal(after.action,'');
  assert.deepEqual(before.events,[['text','提词器测试。'],['text','甲'.repeat(20000)]]);
  assert.deepEqual(after.events,[['text','乙'.repeat(20000)]]);
  assert.equal(change.action,'demo');
  assert.equal(h.ui.mode.value,'demo');
});

test('consent, return from desktop, and a clean stop',async()=>{
  const h=harness();
  h.document.hidden=false;
  await h.tick();
  const {mode,ask,desk,quit,retry,cover}=h.ui;
  mode.value='live';
  mode.emit('change');
  assert.ok(ask.open);
  ask.close('no');
  assert.equal((await h.tick()).action,'');
  mode.value='live';
  mode.emit('change');
  ask.close('yes');
  const live=await h.tick();
  assert.equal(live.action,'live');
  assert.equal(live.confirmed,true);
  desk.onclick();
  await h.tick();
  assert.equal(cover.hidden,false);
  assert.equal(retry.textContent,'返回侧栏');
  retry.onclick();
  await h.tick();
  assert.equal(cover.hidden,true);
  quit.onclick();
  ask.close('yes');
  assert.equal((await h.tick()).action,'quit');
  assert.equal(h.ui.status.textContent,'已退出');
  assert.equal(h.timers.size,0);
});

test('no key means no request, rejected keys stop and a lost response never replays a cut',async()=>{
  const empty=harness('');
  assert.equal(empty.timers.size,0);
  assert.match(empty.ui.title.textContent,/需要本次面板地址/);
  const h=harness();
  h.document.hidden=false;
  await h.tick();
  h.document.emit('keydown',{key:'s',keyCode:83});
  h.fail(503);
  assert.equal((await h.tick()).events[0][1],83);
  h.fail(200);
  const retry=await h.tick();
  assert.deepEqual(retry.events,[]);
  assert.ok(retry.fresh);
  h.fail(403);
  await h.tick();
  assert.equal(h.timers.size,0);
  assert.match(h.ui.title.textContent,/失效/);
});

const drain = () => new Promise(resolve => setImmediate(resolve));
function record(seq,x=0,pixels=[255,0,1,255,2,3,4,255],stamp=seq) {
  const meta = Buffer.from(JSON.stringify({stream:1,seq,mode:'offline',cursor:'default',page:3,takes:1,
    pw:2,ph:1,w:612,h:1113,playing:true,videoTime:stamp}));
  const out = Buffer.alloc(8+meta.length+(pixels.length ? 8+pixels.length : 0));
  out.writeUInt32LE(out.length-4);
  out.writeUInt32LE(meta.length,4);
  meta.copy(out,8);
  if (pixels.length) {
    const pos = meta.length+8;
    [x,0,pixels.length/4,1].forEach((v,i)=>out.writeUInt16LE(v,pos+i*2));
    out.set(pixels,pos+8);
  }
  return out;
}

test('stream chunks and coalesced records paint deltas, while input never requests JPEG',async()=>{
  const h=harness();
  h.document.hidden=false;
  h.meta.stream=1;
  await h.tick();
  const {c,signal}=h.streams[0];
  const full=record(1), delta=record(2,1,[9,10,11,255]);
  for (const part of [full.subarray(0,1),full.subarray(1,3),full.subarray(3,19),
    Buffer.concat([full.subarray(19),delta,record(3,0,[],2)])]) c.enqueue(part);
  await drain();
  assert.deepEqual(h.patches,[
    {x:0,y:0,w:2,h:1,data:[255,0,1,255,2,3,4,255]},
    {x:1,y:0,w:1,h:1,data:[9,10,11,255]},
  ]);
  assert.equal(h.paints.length,1);
  h.paints.shift()(100);
  c.enqueue(record(4,0,[1,2,3,255]));
  await drain();
  h.paints.shift()(1100);
  assert.equal(h.ui.fps.textContent,'1 fps');
  h.document.emit('keydown',{key:'s',keyCode:83});
  const msg=await h.tick();
  assert.ok(msg.inputOnly);
  assert.equal(msg.events[0][1],83);
  assert.equal(h.frames(),1);
  h.document.hidden=true;
  h.document.emit('visibilitychange');
  assert.ok(signal.aborted);
  const beforeHidden=h.patches.length;
  assert.equal(beforeHidden,3);
  c.enqueue(record(5));
  await drain();
  assert.equal(h.patches.length,beforeHidden);
  h.document.hidden=false;
  h.document.emit('visibilitychange');
  const visible=await h.tick();
  assert.ok(visible.fresh && !visible.inputOnly);
  assert.equal(h.streams.length,2);
});

test('a missing base or invalid length forces a fresh snapshot, with no input replay',async()=>{
  for (const invalid of [record(1,1,[9,10,11,255]),Buffer.from([0xff,0xff,0xff,0xff])]) {
    const h=harness();
    h.document.hidden=false;
    h.meta.stream=1;
    await h.tick();
    h.document.emit('keydown',{key:'s',keyCode:83});
    await h.tick();
    const {c,signal}=h.streams[0];
    c.enqueue(invalid);
    await drain();
    assert.ok(signal.aborted);
    const next=await h.tick();
    assert.ok(!next.inputOnly && next.forceFrame);
    assert.deepEqual(next.events,[]);
    assert.equal(h.patches.length,0);
    assert.equal(h.frames(),2);
  }
});
