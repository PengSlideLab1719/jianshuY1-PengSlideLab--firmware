const fontSizes = [11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 44, 48];

function deviceCodes() {
  const codes = new Set();
  const decoder = new TextDecoder('gb2312', {fatal: false});
  for (let high = 0xa1; high <= 0xf7; high++) {
    for (let low = 0xa1; low <= 0xfe; low++) {
      const text = decoder.decode(new Uint8Array([high, low]));
      if (text.length === 1 && text !== '\ufffd') codes.add(text.codePointAt(0));
    }
  }
  for (let code = 0x20; code <= 0x7e; code++) codes.add(code);
  for (const code of [0x2018, 0x2019, 0x201c, 0x201d, 0x2014, 0x2026,
    0x3001, 0x3002, 0xff01, 0xff08, 0xff09, 0xff0c, 0xff1a, 0xff1b, 0xff1f]) codes.add(code);
  return [...codes].sort((a, b) => a - b);
}

function tableOffset(bytes, tag) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const tables = view.getUint16(4);
  for (let i = 0; i < tables; i++) {
    const at = 12 + i * 16;
    if (String.fromCharCode(...bytes.subarray(at, at + 4)) === tag) return view.getUint32(at + 8);
  }
  return 0;
}

function fontCoverage(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const cmap = tableOffset(bytes, 'cmap');
  if (!cmap) throw new Error('字体没有 cmap 字符映射表');
  const count = view.getUint16(cmap + 2);
  let subtable = 0;
  let score = -1;
  for (let i = 0; i < count; i++) {
    const at = cmap + 4 + i * 8;
    const platform = view.getUint16(at), encoding = view.getUint16(at + 2);
    const offset = cmap + view.getUint32(at + 4), format = view.getUint16(offset);
    const candidate = platform === 3 && encoding === 10 && format === 12 ? 4 :
      platform === 3 && encoding === 1 && format === 4 ? 3 : platform === 0 && (format === 4 || format === 12) ? 2 : 0;
    if (candidate > score) { score = candidate; subtable = offset; }
  }
  const supported = new Set();
  if (!subtable) throw new Error('字体的 cmap 格式暂不支持');
  if (view.getUint16(subtable) === 12) {
    const groups = view.getUint32(subtable + 12);
    for (let i = 0; i < groups; i++) {
      const at = subtable + 16 + i * 12;
      for (let code = view.getUint32(at); code <= view.getUint32(at + 4); code++) supported.add(code);
    }
  } else {
    const segments = view.getUint16(subtable + 6) / 2;
    const endAt = subtable + 14;
    const startAt = endAt + segments * 2 + 2;
    for (let i = 0; i < segments; i++) {
      const start = view.getUint16(startAt + i * 2), end = view.getUint16(endAt + i * 2);
      if (start === 0xffff) continue;
      for (let code = start; code <= end && code !== 0xffff; code++) supported.add(code);
    }
  }
  return supported;
}

async function compressPackData(raw) {
  if (typeof CompressionStream === 'function') {
    return new Uint8Array(await new Response(
      new Blob([raw]).stream().pipeThrough(new CompressionStream('deflate'))
    ).arrayBuffer());
  }
  if (globalThis.FontResult && typeof FontResult.compress === 'function') {
    let binary = '';
    for (let offset = 0; offset < raw.length; offset += 0x8000)
      binary += String.fromCharCode(...raw.subarray(offset, offset + 0x8000));
    const encoded = FontResult.compress(btoa(binary));
    if (!encoded) throw new Error('字体压缩失败');
    const compressed = atob(encoded);
    const bytes = new Uint8Array(compressed.length);
    for (let index = 0; index < compressed.length; index++) bytes[index] = compressed.charCodeAt(index);
    return bytes;
  }
  throw new Error('当前环境不支持字体压缩');
}

function rasterize(context, text, size) {
  const pad = size;
  const canvas = context.canvas;
  context.clearRect(0, 0, canvas.width, canvas.height);
  const metrics = context.measureText(text);
  if (!metrics.actualBoundingBoxAscent && !metrics.actualBoundingBoxDescent) return null;
  const minX = Math.max(0, Math.floor(pad - metrics.actualBoundingBoxLeft));
  const minY = Math.max(0, Math.floor(pad + size - metrics.actualBoundingBoxAscent));
  const maxX = Math.min(canvas.width, Math.ceil(pad + metrics.actualBoundingBoxRight));
  const maxY = Math.min(canvas.height, Math.ceil(pad + size + metrics.actualBoundingBoxDescent));
  const width = maxX - minX, height = maxY - minY;
  if (width <= 0 || height <= 0) return null;
  context.fillText(text, pad, pad + size);
  const pixels = context.getImageData(minX, minY, width, height).data;
  const bitmap = new Uint8Array(width * height);
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
    const alpha = pixels[(y * width + x) * 4 + 3];
    bitmap[y * width + x] = Math.min(3, Math.round(alpha / 85));
  }
  return {width, height, x: minX - pad, y: minY - (pad + size), bitmap};
}

async function bakeSize(context, codes, supported, size) {
  const glyphs = [];
  context.canvas.width = context.canvas.height = size * 3;
  context.textBaseline = 'alphabetic';
  context.font = `${size}px y1ImportedFont`;
  for (let index = 0; index < codes.length; index++) {
    const code = codes[index];
    if (!supported.has(code)) continue;
    const text = String.fromCodePoint(code);
    const advance = context.measureText(text).width;
    const glyph = rasterize(context, text, size) || {width: 0, height: 0, x: 0, y: 0, bitmap: new Uint8Array()};
    glyph.code = code;
    glyph.advance = advance;
    glyphs.push(glyph);
    if (index % 128 === 127) await new Promise(resolve => setTimeout(resolve, 0));
  }
  const bitmapBytes = glyphs.reduce((sum, glyph) => sum + Math.ceil(glyph.width / 4) * glyph.height, 0);
  const bytes = new Uint8Array(24 + glyphs.length * 16 + bitmapBytes);
  const view = new DataView(bytes.buffer);
  bytes.set([0x59, 0x31, 0x46, 0x42, 1, size]);
  view.setUint32(8, glyphs.length, true);
  view.setInt16(12, Math.round(size * 0.8), true);
  view.setInt16(14, size - Math.round(size * 0.8), true);
  view.setInt16(16, size, true);
  view.setUint32(18, bitmapBytes, true);
  let bitmapOffset = 0;
  for (let i = 0; i < glyphs.length; i++) view.setUint32(24 + i * 4, glyphs[i].code, true);
  const metadataAt = 24 + glyphs.length * 4;
  const bitmapAt = metadataAt + glyphs.length * 12;
  for (let i = 0; i < glyphs.length; i++) {
    const glyph = glyphs[i], at = metadataAt + i * 12;
    const rowBytes = Math.ceil(glyph.width / 4);
    view.setUint16(at, Math.round(glyph.advance * 16), true);
    view.setUint8(at + 2, glyph.width);
    view.setUint8(at + 3, glyph.height);
    view.setInt8(at + 4, glyph.x);
    view.setInt8(at + 5, glyph.y);
    view.setUint32(at + 6, bitmapOffset, true);
    for (let y = 0; y < glyph.height; y++) for (let x = 0; x < glyph.width; x++) {
      bytes[bitmapAt + bitmapOffset + y * rowBytes + (x >> 2)] |= glyph.bitmap[y * glyph.width + x] << (6 - (x & 3) * 2);
    }
    bitmapOffset += rowBytes * glyph.height;
  }
  const raw = bytes.subarray(24);
  const compressed = await compressPackData(raw);
  const pack = new Uint8Array(28 + compressed.length);
  const packView = new DataView(pack.buffer);
  pack.set([0x59, 0x31, 0x46, 0x42, 2, size]);
  pack.set(bytes.subarray(12, 18), 12);
  packView.setUint32(8, glyphs.length, true);
  packView.setUint32(18, compressed.length, true);
  packView.setUint32(22, raw.length, true);
  pack.set(compressed, 28);
  return pack;
}

export async function prepareFont(source, onProgress = () => {}) {
  const bytes = source instanceof Uint8Array ? source : new Uint8Array(source);
  const coverage = fontCoverage(bytes);
  const codes = deviceCodes();
  const wanted = codes.filter(code => coverage.has(code));
  if (!wanted.length) throw new Error('字体没有设备所需的字形');
  const face = new FontFace('y1ImportedFont', bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
  await face.load();
  document.fonts.add(face);
  const context = document.createElement('canvas').getContext('2d', {willReadFrequently: true});
  const packs = [];
  for (let index = 0; index < fontSizes.length; index++) {
    packs.push(await bakeSize(context, wanted, coverage, fontSizes[index]));
    onProgress(index + 1, fontSizes.length);
  }
  const output = new Uint8Array(packs.reduce((length, pack) => length + pack.length, 0));
  let offset = 0;
  for (const pack of packs) { output.set(pack, offset); offset += pack.length; }
  document.fonts.delete(face);
  return output;
}

