/*
 * wasm_host.js - Minimal browser host page for FastC standalone WASM.
 * Usage: serve this directory + bin/<app>.wasm, open wasm_host.html.
 * Responsibilities: canvas rendering of wire rect/sdf/text/icon commands,
 * keyboard/mouse/wheel/text injection into exported fastc_inject_* functions,
 * requestAnimationFrame loop calling fastc_frame(dt), cursor/tooltip updates,
 * and optional WebAudio output for audio_push samples (interleaved f32 stereo 48k).
 */
const DRAW_STREAM_UNCLIPPED = 0x1000000;

const CURSOR_CSS = [
  'default',      // 0: UI_CURSOR_DEFAULT
  'pointer',      // 1: UI_CURSOR_HAND
  'text',         // 2: UI_CURSOR_TEXT
  'ew-resize',    // 3: UI_CURSOR_RESIZE_EW
  'ns-resize',    // 4: UI_CURSOR_RESIZE_NS
  'nwse-resize',  // 5: UI_CURSOR_RESIZE_NWSE
  'nesw-resize',  // 6: UI_CURSOR_RESIZE_NESW
  'move',         // 7: UI_CURSOR_MOVE
  'grab',         // 8: UI_CURSOR_GRAB
  'grabbing',     // 9: UI_CURSOR_GRABBING
  'not-allowed',  // 10: UI_CURSOR_NOT_ALLOWED
];

const SPECIAL_KEY_MAP = {
  ArrowLeft: 1,
  ArrowRight: 2,
  ArrowUp: 3,
  ArrowDown: 4,
  Backspace: 8,
  Tab: 9,
  Enter: 13,
  Shift: 16,
  Control: 17,
  Alt: 18,
  PageUp: 19,
  PageDown: 20,
  Home: 21,
  End: 22,
  Delete: 23,
  MediaTrackPrevious: 24,
  MediaPlayPause: 25,
  MediaTrackNext: 26,
  Escape: 27,
  ' ': 32,
};

function mapDomKey(e) {
  if (e.key in SPECIAL_KEY_MAP) return SPECIAL_KEY_MAP[e.key];
  if (e.code === 'Space') return 32;
  if (e.key && e.key.length === 1) {
    let ch = e.key.charCodeAt(0);
    if (ch >= 65 && ch <= 90) ch += 32; // 'A'..'Z' -> 'a'..'z'
    if (ch > 0 && ch < 128) return ch;
  }
  if (e.code) {
    if (e.code.startsWith('Key') && e.code.length === 4) {
      return e.code.charCodeAt(3) + 32;
    }
    if (e.code.startsWith('Digit') && e.code.length === 6) {
      return e.code.charCodeAt(5);
    }
  }
  return 0;
}

function rgbaCss(rgba) {
  const r = rgba & 255;
  const g = (rgba >>> 8) & 255;
  const b = (rgba >>> 16) & 255;
  const a = ((rgba >>> 24) & 255) / 255;
  return `rgba(${r},${g},${b},${a})`;
}

function traceRoundedRect(ctx, x, y, w, h, r0, r1, r2, r3) {
  const maxR = Math.max(0, Math.min(w, h) * 0.5);
  const tl = Math.max(0, Math.min(r0, maxR));
  const tr = Math.max(0, Math.min(r1, maxR));
  const br = Math.max(0, Math.min(r2, maxR));
  const bl = Math.max(0, Math.min(r3, maxR));
  ctx.beginPath();
  if (typeof ctx.roundRect === 'function') {
    ctx.roundRect(x, y, w, h, [tl, tr, br, bl]);
    return;
  }
  ctx.moveTo(x + tl, y);
  ctx.lineTo(x + w - tr, y);
  if (tr > 0) ctx.arcTo(x + w, y, x + w, y + tr, tr);
  else ctx.lineTo(x + w, y);
  ctx.lineTo(x + w, y + h - br);
  if (br > 0) ctx.arcTo(x + w, y + h, x + w - br, y + h, br);
  else ctx.lineTo(x + w, y + h);
  ctx.lineTo(x + bl, y + h);
  if (bl > 0) ctx.arcTo(x, y + h, x, y + h - bl, bl);
  else ctx.lineTo(x, y + h);
  ctx.lineTo(x, y + tl);
  if (tl > 0) ctx.arcTo(x, y, x + tl, y, tl);
  else ctx.lineTo(x, y);
  ctx.closePath();
}

function fontCssFor(fontTag, fontPx) {
  const base = fontPx > 0 ? fontPx : 16;
  let scale = 1.0;
  let weight = '400';
  let family = 'sans-serif';
  switch (fontTag) {
    case 1: weight = '700'; break;                      // FONT_BOLD
    case 2: scale = 0.85; break;                        // FONT_SMALL
    case 3: scale = 1.35; break;                        // FONT_LARGE
    case 4: scale = 1.65; weight = '700'; break;        // FONT_TITLE
    case 5: family = 'monospace'; break;                // FONT_MONO
    default: break;                                     // FONT_REGULAR
  }
  const px = Math.max(1, base * scale);
  return { css: `${weight} ${px}px ${family}`, px };
}

function drawUiIcon(ctx, id, x, y, w, h, rgba) {
  const cx = x + w * 0.5;
  const cy = y + h * 0.5;
  const s = Math.max(1, Math.min(w, h)) / 20;
  const color = rgbaCss(rgba);
  ctx.save();
  ctx.translate(cx, cy);
  ctx.scale(s, s);
  ctx.strokeStyle = color;
  ctx.fillStyle = color;
  ctx.lineWidth = 1.35;
  ctx.lineCap = 'round';
  ctx.lineJoin = 'round';

  const seg = (x0, y0, x1, y1) => {
    ctx.beginPath();
    ctx.moveTo(x0, y0);
    ctx.lineTo(x1, y1);
    ctx.stroke();
  };

  switch (id) {
    case 1: // UI_ICON_CHEVRON_LEFT
      ctx.beginPath(); ctx.moveTo(2, -3.5); ctx.lineTo(-1.5, 0); ctx.lineTo(2, 3.5); ctx.stroke();
      break;
    case 2: // UI_ICON_CHEVRON_RIGHT
      ctx.beginPath(); ctx.moveTo(-2, -3.5); ctx.lineTo(1.5, 0); ctx.lineTo(-2, 3.5); ctx.stroke();
      break;
    case 3: // UI_ICON_CHEVRON_DOWN
      ctx.beginPath(); ctx.moveTo(-3.5, -1.5); ctx.lineTo(0, 2); ctx.lineTo(3.5, -1.5); ctx.stroke();
      break;
    case 4: // UI_ICON_CHEVRON_UP
      ctx.beginPath(); ctx.moveTo(-3.5, 1.5); ctx.lineTo(0, -2); ctx.lineTo(3.5, 1.5); ctx.stroke();
      break;
    case 5: // UI_ICON_CLOSE
      seg(-3.5, -3.5, 3.5, 3.5);
      seg(3.5, -3.5, -3.5, 3.5);
      break;
    case 6: // UI_ICON_SPLIT_V
      ctx.strokeRect(-5.5, -4.5, 11, 9);
      seg(0.5, -4.5, 0.5, 4.5);
      ctx.globalAlpha *= 0.28;
      ctx.fillRect(0.8, -4, 4.4, 8);
      break;
    case 7: // UI_ICON_SPLIT_H
      ctx.strokeRect(-5.5, -4.5, 11, 9);
      seg(-5.5, 0.5, 5.5, 0.5);
      ctx.globalAlpha *= 0.28;
      ctx.fillRect(-5, 0.7, 10, 3.6);
      break;
    case 8: // UI_ICON_MORE
      for (const ox of [-4.5, 0.5, 5.5]) {
        ctx.beginPath(); ctx.arc(ox, 0.5, 1.15, 0, Math.PI * 2); ctx.fill();
      }
      break;
    case 9: // UI_ICON_CHECK
      ctx.beginPath(); ctx.moveTo(-4, 0.5); ctx.lineTo(-1.2, 3.3); ctx.lineTo(4.2, -3.2); ctx.stroke();
      break;
    case 10: // UI_ICON_PLUS
      seg(-3.8, 0.5, 4.8, 0.5);
      seg(0.5, -3.8, 0.5, 4.8);
      break;
    case 11: // UI_ICON_FLOAT
      ctx.strokeRect(-5.5, -2, 8, 7);
      ctx.strokeRect(-2.5, -5, 8, 7);
      ctx.fillRect(-2.5, -5, 8, 2);
      break;
    case 12: // UI_ICON_DOCK
      ctx.strokeRect(-5.5, -4.5, 11, 9);
      seg(-5.5, -2.5, 5.5, -2.5);
      seg(0.5, 3.2, 0.5, -0.5);
      seg(-1.8, 1.4, 0.5, -0.5);
      seg(2.8, 1.4, 0.5, -0.5);
      break;
    case 13: // UI_ICON_PLAY
      ctx.beginPath(); ctx.moveTo(-3, -5); ctx.lineTo(5, 0); ctx.lineTo(-3, 5); ctx.closePath(); ctx.fill();
      break;
    case 14: // UI_ICON_PAUSE
      ctx.fillRect(-4, -5, 3, 10);
      ctx.fillRect(1, -5, 3, 10);
      break;
    case 15: // UI_ICON_SKIP_PREV
      ctx.fillRect(-5, -4.5, 2, 9);
      ctx.beginPath(); ctx.moveTo(-2.4, 0); ctx.lineTo(5, -4.5); ctx.lineTo(5, 4.5); ctx.closePath(); ctx.fill();
      break;
    case 16: // UI_ICON_SKIP_NEXT
      ctx.beginPath(); ctx.moveTo(-5, -4.5); ctx.lineTo(2.4, 0); ctx.lineTo(-5, 4.5); ctx.closePath(); ctx.fill();
      ctx.fillRect(3, -4.5, 2, 9);
      break;
    case 17: // UI_ICON_VOLUME
    case 18: // UI_ICON_VOLUME_MUTE
      ctx.fillRect(-6, -2, 3, 4);
      ctx.beginPath(); ctx.moveTo(-3.4, -2); ctx.lineTo(0.5, -5); ctx.lineTo(0.5, 5); ctx.lineTo(-3.4, 2); ctx.closePath(); ctx.fill();
      if (id === 17) {
        ctx.beginPath(); ctx.arc(0.4, 0, 3.0, -0.78, 0.78); ctx.stroke();
        ctx.beginPath(); ctx.arc(0.4, 0, 5.5, -0.82, 0.82); ctx.stroke();
      } else {
        seg(2.5, -2.5, 6.5, 2.5);
        seg(6.5, -2.5, 2.5, 2.5);
      }
      break;
    case 19: // UI_ICON_REPEAT
    case 20: // UI_ICON_REPEAT_ONE
      seg(-4, -3.5, 4, -3.5);
      seg(2.2, -5.4, 4.4, -3.5);
      seg(2.2, -1.6, 4.4, -3.5);
      seg(-5.5, -2, -5.5, -0.5);
      seg(4, 3.5, -4, 3.5);
      seg(-2.2, 1.6, -4.4, 3.5);
      seg(-2.2, 5.4, -4.4, 3.5);
      seg(5.5, 2, 5.5, 0.5);
      if (id === 20) seg(0.5, -1.5, 0.5, 1.5);
      break;
    case 21: // UI_ICON_SHUFFLE
      ctx.beginPath(); ctx.moveTo(-5.5, 3.5); ctx.lineTo(-2.4, 3.5); ctx.lineTo(2, -3.5); ctx.lineTo(4.8, -3.5); ctx.stroke();
      seg(3, -5.3, 5.2, -3.5); seg(3, -1.7, 5.2, -3.5);
      ctx.beginPath(); ctx.moveTo(-5.5, -3.5); ctx.lineTo(-2.4, -3.5); ctx.lineTo(2, 3.5); ctx.lineTo(4.8, 3.5); ctx.stroke();
      seg(3, 1.7, 5.2, 3.5); seg(3, 5.3, 5.2, 3.5);
      break;
    case 22: // UI_ICON_FOLDER
      ctx.beginPath();
      ctx.moveTo(-5.5, -4.5); ctx.lineTo(-1.5, -4.5); ctx.lineTo(0.2, -2.5);
      ctx.lineTo(5.5, -2.5); ctx.lineTo(5.5, 4.5); ctx.lineTo(-5.5, 4.5);
      ctx.closePath();
      ctx.stroke();
      ctx.globalAlpha *= 0.2;
      ctx.fill();
      break;
    case 23: // UI_ICON_REFRESH
      ctx.beginPath(); ctx.arc(0, 0, 4.5, -0.35, 4.55); ctx.stroke();
      {
        const ax = Math.cos(-0.35) * 4.5;
        const ay = Math.sin(-0.35) * 4.5;
        seg(ax - 2.8, ay - 0.5, ax + 0.3, ay + 0.3);
        seg(ax + 0.2, ay - 2.8, ax + 0.3, ay + 0.3);
      }
      break;
    case 24: // UI_ICON_SEARCH
      ctx.beginPath(); ctx.arc(-1.2, -1.2, 3.6, 0, Math.PI * 2); ctx.stroke();
      seg(1.6, 1.6, 5.2, 5.2);
      break;
    case 25: // UI_ICON_CROP_IN
      seg(-3.5, -4.5, -3.5, 4.5); seg(-3.5, -4.5, 0.2, -4.5); seg(-3.5, 4.5, 0.2, 4.5);
      seg(0, 0.5, 4.4, 0.5); seg(2.2, -1.7, 4.5, 0.5); seg(2.2, 2.7, 4.5, 0.5);
      break;
    case 26: // UI_ICON_CROP_OUT
      seg(3.5, -4.5, 3.5, 4.5); seg(-0.2, -4.5, 3.5, -4.5); seg(-0.2, 4.5, 3.5, 4.5);
      seg(-4.4, 0.5, 0, 0.5); seg(-2.2, -1.7, -4.5, 0.5); seg(-2.2, 2.7, -4.5, 0.5);
      break;
    case 27: // UI_ICON_COMMAND
      ctx.beginPath(); ctx.moveTo(-5, -3.3); ctx.lineTo(-1.2, 0); ctx.lineTo(-5, 3.3); ctx.stroke();
      seg(0.6, 3.5, 5.2, 3.5);
      break;
    case 28: // UI_ICON_ARROW_RIGHT
      seg(-4.2, 0.5, 3.8, 0.5);
      seg(1.2, -2.3, 4.1, 0.5);
      seg(1.2, 3.3, 4.1, 0.5);
      break;
    case 29: // UI_ICON_PIN_UP
      ctx.beginPath(); ctx.arc(0.5, 2.6, 4, 0, Math.PI * 2); ctx.fill();
      ctx.beginPath(); ctx.moveTo(0.5, -6.2); ctx.lineTo(-3.06, 0.78); ctx.lineTo(4.06, 0.78); ctx.closePath(); ctx.fill();
      break;
    case 30: // UI_ICON_GEAR
      ctx.lineWidth = 2.0;
      ctx.beginPath(); ctx.arc(0, 0, 3.6, 0, Math.PI * 2); ctx.stroke();
      ctx.lineWidth = 2.1;
      for (let ti = 0; ti < 8; ti++) {
        const a = (ti * Math.PI) / 4;
        seg(Math.cos(a) * 3.9, Math.sin(a) * 3.9, Math.cos(a) * 5.8, Math.sin(a) * 5.8);
      }
      break;
    default:
      break;
  }
  ctx.restore();
}

export async function startFastcWasm(canvas, wasmUrl, opts = {}) {
  const resp = await fetch(wasmUrl);
  const bytes = await resp.arrayBuffer();
  const ctx2d = canvas.getContext('2d');
  const decoder = new TextDecoder();
  const encoder = new TextEncoder();

  const audioCtx = opts.audio === false ? null : new (window.AudioContext || window.webkitAudioContext)();

  let isClipped = false;
  let tooltipText = '';
  let tooltipX = 0;
  let tooltipY = 0;
  let instance = null;

  const restoreClip = () => {
    if (isClipped) {
      ctx2d.restore();
      isClipped = false;
    }
  };

  const readCString = (strPtr, maxLen = 0) => {
    const mem = new Uint8Array(instance.exports.memory.buffer);
    let end = strPtr;
    if (maxLen > 0) {
      const limit = Math.min(mem.length, strPtr + maxLen);
      while (end < limit && mem[end]) end++;
    } else {
      while (end < mem.length && mem[end]) end++;
    }
    return decoder.decode(mem.subarray(strPtr, end));
  };

  const renderTooltip = () => {
    if (!tooltipText) return;
    const lines = tooltipText.split('\n');
    const padX = 8;
    const padY = 5;
    const lineH = 16;
    ctx2d.save();
    ctx2d.font = '400 12px sans-serif';
    ctx2d.textBaseline = 'top';
    let maxW = 0;
    for (const line of lines) {
      const w = ctx2d.measureText(line).width;
      if (w > maxW) maxW = w;
    }
    const bw = Math.ceil(maxW + padX * 2);
    const bh = Math.ceil(lines.length * lineH + padY * 2);
    let tx = tooltipX + 12;
    let ty = tooltipY + 16;
    if (tx + bw > canvas.width - 4) tx = Math.max(4, canvas.width - bw - 4);
    if (ty + bh > canvas.height - 4) ty = Math.max(4, tooltipY - bh - 8);
    traceRoundedRect(ctx2d, tx, ty, bw, bh, 4, 4, 4, 4);
    ctx2d.fillStyle = 'rgba(26,30,36,0.95)';
    ctx2d.fill();
    ctx2d.lineWidth = 1;
    ctx2d.strokeStyle = 'rgba(76,86,104,1)';
    ctx2d.stroke();
    ctx2d.fillStyle = 'rgba(226,232,240,1)';
    for (let i = 0; i < lines.length; i++) {
      ctx2d.fillText(lines[i], tx + padX, ty + padY + i * lineH + 1);
    }
    ctx2d.restore();
  };

  const imports = {
    env: {
      wasm_js_now_ms: () => performance.now(),
      wasm_js_random_u32: () => (Math.random() * 0xffffffff) >>> 0,
      wasm_js_save_file: (namePtr, dataPtr, size) => 0, // v1: no persistence
      wasm_js_load_file: (namePtr, bufPtr, cap, outPtr) => 0,
      wasm_js_begin_frame: (winW, winH) => {
        restoreClip();
        ctx2d.setTransform(1, 0, 0, 1, 0, 0);
        ctx2d.fillStyle = 'rgb(23,25,29)';
        ctx2d.fillRect(0, 0, winW || canvas.width, winH || canvas.height);
      },
      wasm_js_end_frame: () => {
        restoreClip();
        renderTooltip();
      },
      wasm_js_present_rect: (x, y, w, h, rgba) => {
        ctx2d.fillStyle = rgbaCss(rgba);
        ctx2d.fillRect(x, y, w, h);
      },
      wasm_js_present_sdf: (x, y, w, h, c0, c1, c2, c3, r0, r1, r2, r3, border, softness) => {
        if (w <= 0 || h <= 0) return;
        const inset = border > 0 ? border * 0.5 : 0;
        const rx = x + inset;
        const ry = y + inset;
        const rw = Math.max(0, w - border);
        const rh = Math.max(0, h - border);
        if (rw <= 0 || rh <= 0) return;

        traceRoundedRect(ctx2d, rx, ry, rw, rh, r0, r1, r2, r3);

        let paint;
        if (c0 === c1 && c1 === c2 && c2 === c3) {
          paint = rgbaCss(c0);
        } else if (c0 === c1 && c2 === c3) {
          const g = ctx2d.createLinearGradient(x, y, x, y + h);
          g.addColorStop(0, rgbaCss(c0));
          g.addColorStop(1, rgbaCss(c2));
          paint = g;
        } else if (c0 === c3 && c1 === c2) {
          const g = ctx2d.createLinearGradient(x, y, x + w, y);
          g.addColorStop(0, rgbaCss(c0));
          g.addColorStop(1, rgbaCss(c1));
          paint = g;
        } else {
          const g = ctx2d.createLinearGradient(x, y, x + w, y + h);
          g.addColorStop(0, rgbaCss(c0));
          g.addColorStop(1, rgbaCss(c2));
          paint = g;
        }

        if (border > 0) {
          ctx2d.lineWidth = border;
          ctx2d.strokeStyle = paint;
          ctx2d.stroke();
        } else {
          ctx2d.fillStyle = paint;
          ctx2d.fill();
        }
      },
      wasm_js_present_text: (x, y, len, strPtr, rgba, fontTag, fontPx) => {
        const s = readCString(strPtr, len);
        if (!s) return;
        const font = fontCssFor(fontTag, fontPx);
        ctx2d.font = font.css;
        ctx2d.textBaseline = 'top';
        ctx2d.fillStyle = rgbaCss(rgba);
        ctx2d.fillText(s, x, y);
      },
      wasm_js_present_icon: (id, x, y, w, h, rgba) => {
        if (id > 0 && w > 0 && h > 0) {
          drawUiIcon(ctx2d, id, x, y, w, h, rgba);
        }
      },
      wasm_js_set_title: (strPtr) => {
        document.title = readCString(strPtr);
      },
      wasm_js_set_cursor: (cursorKind) => {
        canvas.style.cursor = CURSOR_CSS[cursorKind] || 'default';
      },
      wasm_js_set_tooltip: (strPtr, mx, my) => {
        tooltipText = strPtr ? readCString(strPtr) : '';
        tooltipX = mx;
        tooltipY = my;
      },
      wasm_js_clip: (x, y, w, h) => {
        restoreClip();
        if (w >= DRAW_STREAM_UNCLIPPED || h >= DRAW_STREAM_UNCLIPPED) return;
        ctx2d.save();
        ctx2d.beginPath();
        ctx2d.rect(x, y, Math.max(0, w), Math.max(0, h));
        ctx2d.clip();
        isClipped = true;
      },
      wasm_js_audio_push: (samplesPtr, frames, channels) => {
        if (!audioCtx || frames <= 0 || channels <= 0) return;
        const mem = new Float32Array(instance.exports.memory.buffer, samplesPtr, frames * channels);
        const buf = audioCtx.createBuffer(channels, frames, 48000);
        for (let c = 0; c < channels; c++) {
          const ch = buf.getChannelData(c);
          for (let i = 0; i < frames; i++) ch[i] = mem[i * channels + c];
        }
        const src = audioCtx.createBufferSource();
        src.buffer = buf;
        src.connect(audioCtx.destination);
        src.start();
      },
    },
  };

  ({ instance } = await WebAssembly.instantiate(bytes, imports));
  const ex = instance.exports;
  if (!ex.fastc_init(canvas.width, canvas.height)) throw new Error('fastc_init failed');

  if (!canvas.hasAttribute('tabindex')) canvas.tabIndex = 0;

  const injectText = (text) => {
    if (!text || !ex.fastc_inject_text || !ex.fastc_text_scratch) return;
    const encoded = encoder.encode(text);
    const scratch = ex.fastc_text_scratch();
    const maxBytes = 256;
    const n = Math.min(encoded.length, maxBytes);
    if (n > 0) {
      new Uint8Array(ex.memory.buffer, scratch, n).set(encoded.subarray(0, n));
      ex.fastc_inject_text(scratch, n);
    }
  };

  canvas.addEventListener('keydown', (e) => {
    const keyCode = mapDomKey(e);
    if (keyCode > 0 && keyCode < 128) {
      ex.fastc_inject_key(keyCode, 1);
      if (keyCode <= 27 || keyCode === 32) e.preventDefault();
    }
    if (!e.ctrlKey && !e.metaKey && !e.altKey && e.key && [...e.key].length === 1) {
      injectText(e.key);
    }
  });
  canvas.addEventListener('keyup', (e) => {
    const keyCode = mapDomKey(e);
    if (keyCode > 0 && keyCode < 128) {
      ex.fastc_inject_key(keyCode, 0);
    }
  });
  canvas.addEventListener('mousemove', (e) => ex.fastc_inject_mouse(e.offsetX, e.offsetY, 0, 1));
  canvas.addEventListener('mousedown', (e) => {
    canvas.focus();
    if (e.button === 3 || e.button === 4) e.preventDefault();
    ex.fastc_inject_mouse(e.offsetX, e.offsetY, e.button + 1, 1);
  });
  canvas.addEventListener('mouseup', (e) => {
    if (e.button === 3 || e.button === 4) e.preventDefault();
    ex.fastc_inject_mouse(e.offsetX, e.offsetY, e.button + 1, 0);
  });
  canvas.addEventListener('wheel', (e) => {
    e.preventDefault();
    ex.fastc_inject_wheel(-e.deltaX, -e.deltaY);
  }, { passive: false });

  let last = performance.now();
  function loop(now) {
    const dt = Math.min(100, now - last);
    last = now;
    ex.fastc_frame(dt);
    requestAnimationFrame(loop);
  }
  requestAnimationFrame(loop);
  return ex;
}
