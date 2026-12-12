/*
 * wasm_host.js - Minimal browser host page for FastC standalone WASM.
 * Usage: serve this directory + bin/<app>.wasm, open wasm_host.html.
 * Responsibilities: canvas rendering of wire rect/text commands, keyboard/
 * mouse/wheel/text injection into exported fastc_inject_* functions,
 * requestAnimationFrame loop calling fastc_frame(dt), optional WebAudio
 * output for audio_push samples (interleaved f32 stereo 48k).
 *
 * This file is intentionally tiny (no framework): wire it to any canvas.
 */
export async function startFastcWasm(canvas, wasmUrl, opts = {}) {
  const resp = await fetch(wasmUrl);
  const bytes = await resp.arrayBuffer();
  const ctx2d = canvas.getContext('2d');

  const audioCtx = opts.audio === false ? null : new (window.AudioContext || window.webkitAudioContext)();

  const imports = {
    env: {
      wasm_js_now_ms: () => performance.now(),
      wasm_js_random_u32: () => (Math.random() * 0xffffffff) >>> 0,
      wasm_js_save_file: (namePtr, dataPtr, size) => 0, // v1: no persistence
      wasm_js_load_file: (namePtr, bufPtr, cap, outPtr) => 0,
      wasm_js_present_rect: (x, y, w, h, rgba) => {
        ctx2d.fillStyle = `rgba(${(rgba) & 255},${(rgba >> 8) & 255},${(rgba >> 16) & 255},${((rgba >> 24) & 255) / 255})`;
        ctx2d.fillRect(x, y, w, h);
      },
      wasm_js_present_text: (x, y, len, strPtr, rgba) => {
        const mem = new Uint8Array(instance.exports.memory.buffer);
        let end = strPtr; while (mem[end] && end < strPtr + len) end++;
        const s = new TextDecoder().decode(mem.slice(strPtr, end));
        ctx2d.font = '16px sans-serif';
        ctx2d.fillStyle = `rgba(${(rgba) & 255},${(rgba >> 8) & 255},${(rgba >> 16) & 255},${((rgba >> 24) & 255) / 255})`;
        ctx2d.fillText(s, x, y + 16);
      },
      wasm_js_set_title: (strPtr) => {
        const mem = new Uint8Array(instance.exports.memory.buffer);
        let end = strPtr; while (mem[end]) end++;
        document.title = new TextDecoder().decode(mem.slice(strPtr, end));
      },
      wasm_js_clip: (x, y, w, h) => { ctx2d.save(); ctx2d.beginPath(); ctx2d.rect(x, y, w, h); ctx2d.clip(); },
      wasm_js_audio_push: (samplesPtr, frames, channels) => {
        if (!audioCtx) return;
        const mem = new F32Array(instance.exports.memory.buffer, samplesPtr, frames * channels);
        const buf = audioCtx.createBuffer(channels, frames, 48000);
        for (let c = 0; c < channels; c++) {
          const ch = buf.getChannelData(c);
          for (let i = 0; i < frames; i++) ch[i] = mem[i * channels + c];
        }
        const src = audioCtx.createBufferSource();
        src.buffer = buf; src.connect(audioCtx.destination); src.start();
      },
    },
  };

  const { instance } = await WebAssembly.instantiate(bytes, imports);
  const ex = instance.exports;
  if (!ex.fastc_init(canvas.width, canvas.height)) throw new Error('fastc_init failed');

  canvas.addEventListener('keydown', (e) => { ex.fastc_inject_key(e.keyCode < 128 ? e.keyCode : 0, 1); });
  canvas.addEventListener('keyup', (e) => { ex.fastc_inject_key(e.keyCode < 128 ? e.keyCode : 0, 0); });
  canvas.addEventListener('mousemove', (e) => ex.fastc_inject_mouse(e.offsetX, e.offsetY, 0, 1));
  canvas.addEventListener('mousedown', (e) => ex.fastc_inject_mouse(e.offsetX, e.offsetY, e.button + 1, 1));
  canvas.addEventListener('mouseup', (e) => ex.fastc_inject_mouse(e.offsetX, e.offsetY, e.button + 1, 0));
  canvas.addEventListener('wheel', (e) => ex.fastc_inject_wheel(-e.deltaX, -e.deltaY));

  let last = performance.now();
  function loop(now) {
    const dt = Math.min(100, now - last); last = now;
    ex.fastc_frame(dt);
    requestAnimationFrame(loop);
  }
  requestAnimationFrame(loop);
  return ex;
}
