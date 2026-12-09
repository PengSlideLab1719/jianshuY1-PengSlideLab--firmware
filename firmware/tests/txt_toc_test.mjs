import test from 'node:test';
import assert from 'node:assert/strict';
import {findTxtChapters, prepareTxtToc} from '../../web/txt-toc.mjs';

const encoded = new TextEncoder();
const bytes = text => encoded.encode(text).length;

test('UTF-8 with BOM and CRLF: titles and original byte offsets', async () => {
  const prefix = '\uFEFF书名\r\n作者：某某\r\n\r\n　　';
  const middle = '第一章 起程\r\n山上还有雪。\r\n\r\n';
  const file = new Blob([prefix, middle, '第２章：入城\r\nChapter III: A New Day']);
  const rows = [
    {title: '第一章 起程', offset: bytes(prefix) - bytes('　　')},
    {title: '第２章：入城', offset: bytes(prefix + middle)},
    {title: 'Chapter III: A New Day', offset: bytes(prefix + middle + '第２章：入城\r\n')},
  ];
  assert.deepEqual(await findTxtChapters(file), rows);
  const toc = await prepareTxtToc(file);
  assert.equal(toc.count, rows.length);
  const payload = await toc.blob.arrayBuffer();
  const view = new DataView(payload);
  const utf8 = new TextDecoder();
  assert.equal(utf8.decode(payload.slice(0, 4)), 'YTC1');
  assert.equal(view.getUint32(4, true), file.size);
  let at = 8;
  for (const row of rows) {
    assert.equal(view.getUint32(at, true), row.offset);
    const length = view.getUint16(at + 4, true);
    assert.equal(utf8.decode(payload.slice(at + 6, at + 6 + length)), row.title);
    at += 6 + length;
  }
  assert.equal(at, payload.byteLength);
});

test('GBK titles and original byte offsets', async () => {
  const first = Uint8Array.from(Buffer.from('b5dad2bbd5c220c6f4b3cc', 'hex')); // 第一章 启程
  const second = Uint8Array.from(Buffer.from('b5dab6fed5c220c8ebb3c7', 'hex')); // 第二章 入城
  const body = '\r\nordinary text\r\n';
  assert.deepEqual(await findTxtChapters(new Blob([first, body, second])), [
    {title: '第一章 启程', offset: 0}, {title: '第二章 入城', offset: first.length + body.length},
  ]);
});

test('contents list is ignored, while repeated chapter titles in volumes are kept', async () => {
  const catalog = '全书目录\n第一章 起程\n第二章 山中\n\n';
  const body = '第一章 起程\n遇见了一个人。\n第二章 山中\n山色渐暗。\n第２卷\n第一章 起程\n';
  const rows = await findTxtChapters(new Blob([catalog, body]));
  assert.equal(rows[0].offset, bytes(catalog));
  assert.deepEqual(rows.map(row => row.title), ['第一章 起程', '第二章 山中', '第２卷', '第一章 起程']);
});

test('long prose is skipped; a heading crossing a chunk is still captured', async () => {
  const prefix = 'x'.repeat(256 * 1024 - 3) + '\n';
  assert.deepEqual(await findTxtChapters(new Blob([prefix, '【第二回 山门】'])), [
    {title: '【第二回 山门】', offset: prefix.length},
  ]);
});

test('ordinary text gets no index', async () => {
  assert.equal(await prepareTxtToc(new Blob(['他翻开了第一章。\n第三章的内容很长。\n没有标题'])), null);
});
