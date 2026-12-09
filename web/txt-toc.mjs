const ProbeBytes = 64 * 1024;
const ChunkBytes = 256 * 1024;
const MaxTitle = 72;
const MaxTitleBytes = MaxTitle * 3;
const MaxChapters = 10000;
const cnNumber = '[0-9零〇一二三四五六七八九十百千万两壹贰叁肆伍陆柒捌玖拾佰仟廿卅]+';
const numbered = new RegExp('^(?:正文\\s+)?(?:第\\s*' + cnNumber +
  '\\s*[章节回话篇集卷部幕]|卷\\s*' + cnNumber + ')(.*)$', 'u');
const english = /^(?:(?:chapter|part|book|section)\s+(?:\d+|[ivxlcdm]+)(?=$|[\s.:\-–—])|prolog(?:ue)?\b|epilogue\b)(.*)$/i;
const special = /^(?:序章|序言|楔子|引子|前言|尾声|后记|终章|番外)(?=$|[\s:·.、\-—(0-9一二三四五六七八九十])(.*)$/u;

function heading(title) {
  if (title.length > MaxTitle || /[�\u0000-\u0008]/u.test(title)) return false;
  const normalized = title.normalize('NFKC')
    .replace(/^(?:【(.+)】|\[(.+)\])$/u, (_, a, b) => a || b).trim();
  const match = numbered.exec(normalized) || english.exec(normalized) || special.exec(normalized);
  if (!match) return false;
  const tail = match[1];
  if (!tail.trim()) return true;
  if (/[。！？!?；;]$/u.test(tail) || /[。；;]/u.test(tail)) return false;
  if (/^(?:的|里|中|末尾|开始后|结束后)/u.test(tail)) return false;
  return true;
}

// Scan original line boundaries so the same byte offset works with any reader layout.
export async function findTxtChapters(file) {
  if (!file.size || file.size > 0xffffffff) return [];
  const probe = new Uint8Array(await file.slice(0, ProbeBytes).arrayBuffer());
  if (probe.includes(0)) return []; // UTF-16 and binary files are not supported by the TXT reader.
  const bom = probe[0] === 0xef && probe[1] === 0xbb && probe[2] === 0xbf ? 3 : 0;
  let decoder = new TextDecoder('utf-8', {ignoreBOM: true});
  if (!bom) {
    try {
      new TextDecoder('utf-8', {fatal: true}).decode(probe, {stream: probe.length < file.size});
    } catch {
      decoder = new TextDecoder('gbk');
    }
  }

  let lineStart = bom, length = 0, run = 0;
  const line = new Uint8Array(MaxTitleBytes);
  const candidates = [];
  function finishLine() {
    if (length > line.length) ++run;
    else {
      const title = decoder.decode(line.subarray(0, length)).trim();
      if (title) {
        if (heading(title)) candidates.push({title, offset: lineStart, run});
        else ++run;
      }
    }
    length = 0;
  }
  for (let at = 0; at < file.size; at += ChunkBytes) {
    const bytes = new Uint8Array(await file.slice(at, at + ChunkBytes).arrayBuffer());
    for (let i = at === 0 ? bom : 0; i < bytes.length; ++i) {
      const byte = bytes[i];
      if (byte === 10) {
        finishLine();
        lineStart = at + i + 1;
      } else if (length <= line.length) {
        if (length < line.length) line[length] = byte;
        ++length;
      }
    }
  }
  if (length) finishLine();

  // Ignore a compact contents list at the front if its headings recur in the body.
  let first = 0;
  if (candidates.length && candidates[0].offset < ProbeBytes) {
    const key = title => title.normalize('NFKC').replace(/\s+/gu, '').toLowerCase();
    const firstTitle = key(candidates[0].title);
    const end = candidates.findIndex((row, i) => i > 0 &&
      (row.run !== candidates[0].run || key(row.title) === firstTitle));
    if (end >= 2) {
      const body = new Set(candidates.slice(end).map(row => key(row.title)));
      if (candidates.slice(0, end).every(row => body.has(key(row.title)))) first = end;
    }
  }
  return candidates.slice(first, first + MaxChapters).map(({title, offset}) => ({title, offset}));
}

export async function prepareTxtToc(file) {
  const chapters = await findTxtChapters(file);
  if (!chapters.length) return null;
  // YTC1, source size, then repeated (byte offset, title byte length, UTF-8 title).
  const header = new Uint8Array(8);
  header.set([0x59, 0x54, 0x43, 0x31]);
  new DataView(header.buffer).setUint32(4, file.size, true);
  const records = [header];
  const encoder = new TextEncoder();
  for (const {title, offset} of chapters) {
    const text = encoder.encode(title);
    const row = new Uint8Array(6 + text.length);
    const view = new DataView(row.buffer);
    view.setUint32(0, offset, true);
    view.setUint16(4, text.length, true);
    row.set(text, 6);
    records.push(row);
  }
  return {blob: new Blob(records, {type: 'application/octet-stream'}), count: chapters.length};
}
