// All book resources are read from the selected EPUB. No network is required.
const epubXml = new XMLSerializer();
const svgNS = 'http://www.w3.org/2000/svg';
const xlinkNS = 'http://www.w3.org/1999/xlink';
function parseBookXml(text, path) {
  const doc = new DOMParser().parseFromString(text, 'application/xml');
  if (doc.getElementsByTagName('parsererror').length) throw new Error(`无法解析 ${path}`);
  return doc;
}
function bookPath(base, ref) {
  if (!ref || /^(?:[a-z][\w+.-]*:|\/\/|#)/i.test(ref)) return '';
  const url = new URL(ref, 'https://epub.invalid/' + base.split('/').map(encodeURIComponent).join('/'));
  return decodeURIComponent(url.pathname.slice(1));
}
function relativePath(base, target) {
  const dir = base.split('/').slice(0, -1), parts = target.split('/');
  while (dir.length && parts.length && dir[0] === parts[0]) { dir.shift(); parts.shift(); }
  return '../'.repeat(dir.length) + parts.map(encodeURIComponent).join('/');
}
function loadImage(blob) {
  return new Promise((resolve, reject) => {
    const url = URL.createObjectURL(blob), img = new Image();
    img.onload = () => { URL.revokeObjectURL(url); resolve(img); };
    img.onerror = () => { URL.revokeObjectURL(url); reject(new Error('浏览器无法打开图片')); };
    img.src = url;
  });
}
function dataUrl(blob) {
  return new Promise((resolve, reject) => {
    const reader = new FileReader(); reader.onload = () => resolve(reader.result);
    reader.onerror = () => reject(reader.error); reader.readAsDataURL(blob);
  });
}
async function svgForCanvas(zip, path, types, parents = new Set()) {
  if (parents.has(path)) throw new Error('SVG 图片循环引用');
  const doc = parseBookXml(await zip.file(path).async('string'), path), root = doc.documentElement;
  for (const image of root.getElementsByTagNameNS(svgNS, 'image')) {
    const href = image.getAttribute('href') || image.getAttributeNS(xlinkNS, 'href');
    if (!href || href.startsWith('data:') || href.startsWith('#')) continue;
    const target = bookPath(path, href), entry = zip.file(target);
    if (!entry) throw new Error(`找不到 SVG 引用的图片 ${href}`);
    const type = types.get(target) || ({png:'image/png', jpg:'image/jpeg',jpeg:'image/jpeg',gif:'image/gif',webp:'image/webp',svg:'image/svg+xml'})[target.split('.').pop().toLowerCase()];
    const blob = type === 'image/svg+xml' ? await svgForCanvas(zip, target, types, new Set([...parents, path])) : new Blob([await entry.async('uint8array')], {type});
    const ref = await dataUrl(blob);
    image.setAttribute('href', ref); image.setAttributeNS(xlinkNS, 'xlink:href', ref);
  }
  // Give viewBox-only/percentage SVGs a definite viewport before decoding as an image.
  const box = (root.getAttribute('viewBox') || '').trim().split(/[\s,]+/).map(Number);
  if (box.length === 4 && box[2] > 0 && box[3] > 0) {
    const auto = name => !root.hasAttribute(name) || /%$/.test(root.getAttribute(name));
    const aw = auto('width'), ah = auto('height');
    if (aw && ah) { root.setAttribute('width', box[2]); root.setAttribute('height', box[3]); }
  }
  return new Blob([epubXml.serializeToString(doc)], {type:'image/svg+xml'});
}
async function screenJpeg(img) {
  const scale = Math.min(1, 758 / Math.max(img.naturalWidth, img.naturalHeight));
  const canvas = document.createElement('canvas');
  canvas.width = Math.max(1, Math.round(img.naturalWidth * scale));
  canvas.height = Math.max(1, Math.round(img.naturalHeight * scale));
  const ctx = canvas.getContext('2d'); ctx.fillStyle = 'white'; ctx.fillRect(0, 0, canvas.width, canvas.height);
  ctx.imageSmoothingQuality = 'high'; ctx.drawImage(img, 0, 0, canvas.width, canvas.height);
  const blob = await new Promise(resolve => canvas.toBlob(resolve, 'image/jpeg', 0.94));
  canvas.width = canvas.height = 0;
  if (!blob) throw new Error('图片转换失败');
  return blob;
}
async function prepareEpub(file, progress = () => {}) {
  const zip = await JSZip.loadAsync(await file.arrayBuffer());
  async function xml(path) {
    const entry = zip.file(path); if (!entry) throw new Error(`书中缺少 ${path}`);
    return parseBookXml(await entry.async('string'), path);
  }
  const container = await xml('META-INF/container.xml');
  const opf = container.getElementsByTagNameNS('*','rootfile')[0]?.getAttribute('full-path');
  const doc = await xml(opf), items = [...doc.getElementsByTagNameNS('*','item')];
  const ids = new Set(items.map(i => i.id)), spine = new Set([...doc.getElementsByTagNameNS('*','itemref')].map(i => i.getAttribute('idref')));
  const types = new Map(items.map(i => [bookPath(opf,i.getAttribute('href')), i.getAttribute('media-type')]));
  const images = items.filter(i => /^image\/(jpeg|png|gif|webp|svg\+xml)$/i.test(i.getAttribute('media-type')));
  const renamed = new Map(), pages = new Map();
  const unique = (path, suffix) => { let result = path + suffix, n = 1; while (zip.file(result)) result = path + '.' + n++ + suffix; return result; };
  for (const [i, item] of images.entries()) {
    const path = bookPath(opf, item.getAttribute('href')), type = types.get(path);
    progress(`正在检查插图 ${i + 1}/${images.length}`);
    try {
      const blob = type === 'image/svg+xml' ? await svgForCanvas(zip,path,types) : new Blob([await zip.file(path).async('uint8array')], {type});
      const img = await loadImage(blob);
      if (!/webp|svg/.test(type) && img.naturalWidth <= 1536 && img.naturalHeight <= 1536 && img.naturalWidth * img.naturalHeight <= 800000) continue;
      const target = unique(path, '.y1.jpg');
      zip.file(target, await (await screenJpeg(img)).arrayBuffer(), {createFolders:false,compression:'STORE'});
      renamed.set(path, target);
      if (spine.has(item.id)) {
        const page = unique(path, '.y1.xhtml'); pages.set(path, page);
        const pageDoc = parseBookXml('<html xmlns="http://www.w3.org/1999/xhtml"><head><title>插图</title></head><body><img alt=""/></body></html>',page);
        pageDoc.getElementsByTagNameNS('*','img')[0].setAttribute('src',relativePath(page,target));
        zip.file(page, epubXml.serializeToString(pageDoc), {createFolders:false});
        const picture = item.cloneNode(false); let id = item.id + '-y1'; while (ids.has(id)) id += '-'; ids.add(id);
        picture.setAttribute('id',id); picture.setAttribute('media-type','image/jpeg'); picture.setAttribute('href',relativePath(opf,target));
        item.parentNode.appendChild(picture); item.removeAttribute('properties');
        item.setAttribute('href',relativePath(opf,page)); item.setAttribute('media-type','application/xhtml+xml');
      } else {
        item.setAttribute('href',relativePath(opf,target)); item.setAttribute('media-type','image/jpeg');
      }
    } catch (error) { throw new Error(`${path}：${error.message}`); }
  }
  if (!renamed.size) return {file,count:0};
  function rewrite(base, ref, navigation = false) {
    const old = bookPath(base, ref), to = (navigation && pages.get(old)) || renamed.get(old);
    return to ? relativePath(base,to) + (ref.match(/[?#].*$/)?.[0] || '') : ref;
  }
  function css(base, text) {
    return text.replace(/url\(\s*(['"]?)([^)'"\n]+)\1\s*\)/gi, (all,quote,ref) => {
      const value = rewrite(base,ref); return value === ref ? all : `url("${value}")`;
    });
  }
  for (const [path,type] of types) {
    if (type === 'text/css') {
      const old = await zip.file(path).async('string'), value = css(path,old); if (old !== value) zip.file(path,value);
    } else if (/xhtml|dtbncx|^text\/html$/.test(type)) {
      const page = await xml(path); let changed = false;
      for (const el of page.getElementsByTagName('*')) {
        for (const attr of [...el.attributes]) {
          let value = attr.value;
          if (['href','src','data','poster'].includes(attr.localName)) value = rewrite(path,value,['a','content','area'].includes(el.localName));
          if (attr.localName === 'style') value = css(path,value);
          if (value !== attr.value) { attr.value = value; changed = true; }
        }
        if (el.localName === 'style') { const value = css(path,el.textContent); if (value !== el.textContent) { el.textContent = value; changed = true; } }
      }
      if (changed) zip.file(path,epubXml.serializeToString(page));
    }
  }
  for (const ref of doc.getElementsByTagNameNS('*','reference')) ref.setAttribute('href',rewrite(opf,ref.getAttribute('href'),true));
  for (const old of renamed.keys()) zip.remove(old);
  zip.file(opf,epubXml.serializeToString(doc));
  zip.file('mimetype','application/epub+zip',{compression:'STORE'});
  progress('正在保存兼容版 EPUB');
  const result = await zip.generateAsync({type:'blob',compression:'DEFLATE',compressionOptions:{level:3},mimeType:'application/epub+zip'});
  return {file:new File([result],file.name,{type:result.type}),count:renamed.size};
}


// Build a reader-ready text and chapter index on the phone so the device can
// import it at upload time instead of parsing every XHTML file when first opened.
async function prepareEpubReaderCache(file, progress = () => {}) {
  const zip = await JSZip.loadAsync(await file.arrayBuffer());
  async function xml(path) {
    const entry = zip.file(path);
    if (!entry) throw new Error(`书中缺少 ${path}`);
    return parseBookXml(await entry.async('string'), path);
  }
  const container = await xml('META-INF/container.xml');
  const opfPath = container.getElementsByTagNameNS('*', 'rootfile')[0]?.getAttribute('full-path');
  if (!opfPath) throw new Error('EPUB 缺少 OPF 书籍信息');
  const opf = await xml(opfPath), items = [...opf.getElementsByTagNameNS('*', 'item')];
  const byId = new Map(items.map(item => [item.getAttribute('id'), item]));
  const spine = [...opf.getElementsByTagNameNS('*', 'itemref')]
    .filter(ref => ref.getAttribute('linear') !== 'no').map(ref => byId.get(ref.getAttribute('idref'))).filter(Boolean);
  if (!spine.length) throw new Error('EPUB 没有可阅读的章节');
  const metadata = {v:1, title:opf.getElementsByTagNameNS('*','title')[0]?.textContent?.trim() || '',
    author:opf.getElementsByTagNameNS('*','creator')[0]?.textContent?.trim() || '', cover:'', chapters:[], illustrations:[], ruby:[], tableDividers:[]};
  const coverId = [...opf.getElementsByTagNameNS('*','meta')].find(el => el.getAttribute('name') === 'cover')?.getAttribute('content');
  const coverItem = items.find(item => item.getAttribute('properties')?.split(/\s+/).includes('cover-image') || item.getAttribute('id') === coverId);
  if (coverItem) metadata.cover = bookPath(opfPath, coverItem.getAttribute('href'));
  const encoder = new TextEncoder(), chunks = [];
  const anchors = new Map(), documentStarts = new Map();
  const blocks = new Set(['p','li','div','section','blockquote','tr','h1','h2','h3','h4','h5','h6']);
  let textBytes = 0;
  for (const [i, item] of spine.entries()) {
    const path = bookPath(opfPath, item.getAttribute('href'));
    const start = textBytes, firstImage = metadata.illustrations.length, spineIndex = metadata.chapters.length;
    let output = '', heading = '', headingText = false, hasText = false;
    let lineEmpty = true, space = false, cellEnded = false, inNote = false, ruby = null;
    const put = value => { output += value; textBytes += encoder.encode(value).length; };
    const newline = () => {
      space = cellEnded = false;
      if (!lineEmpty) put('\n');
      lineEmpty = true;
    };
    const putSpace = () => {
      if (!space) return;
      if (cellEnded) metadata.tableDividers.push(textBytes);
      put(' ');
      space = cellEnded = false;
    };
    const picture = (source, alt, fullPage) => {
      const offset = textBytes;
      put(alt ? `[图片 ${alt}]\n` : '[图片]\n');
      if (source) metadata.illustrations.push({offset,after:textBytes,path:source,fullPage});
    };
    function walk(node) {
      if (node.nodeType === Node.TEXT_NODE || node.nodeType === Node.CDATA_SECTION_NODE) {
        for (const part of node.nodeValue.match(/[ \t\r\n]+|[^ \t\r\n]+/g) || []) {
          if (/^[ \t\r\n]/.test(part)) { space = !lineEmpty; continue; }
          if (space) {
            putSpace();
            if (headingText && !inNote) heading += ' ';
          }
          if (/[^ ]/.test(part)) hasText = true;
          put(part);
          if (headingText && !inNote && heading.length < 180) heading += part;
          lineEmpty = space = false;
        }
        return;
      }
      if (node.nodeType !== Node.ELEMENT_NODE) return;
      const tag = node.localName;
      if (tag === 'script' || tag === 'style' || tag === 'rp') return;
      if (blocks.has(tag) || tag === 'br') newline();
      const id = node.getAttribute('id');
      const anchor = `${path}#${id}`;
      if (id && anchors.size < 4096 && !anchors.has(anchor)) anchors.set(anchor, textBytes);
      if (/^h[1-6]$/.test(tag) && !heading) headingText = true;
      if (tag === 'img' || tag === 'image') {
        newline();
        const source = node.getAttribute(tag === 'img' ? 'src' : 'xlink:href') || node.getAttribute('href');
        picture(bookPath(path, source), node.getAttribute('alt'), node.getAttribute('data-y1-page') === '1');
      }
      if (tag === 'ruby') { putSpace(); ruby = {start:textBytes}; }
      if (tag === 'rt') {
        if (ruby) ruby.baseEnd = textBytes;
        put('（');
        if (ruby) ruby.noteStart = textBytes;
        inNote = true;
      }
      for (const child of node.childNodes) walk(child);
      if (/^h[1-6]$/.test(tag)) headingText = false;
      if (tag === 'rt') {
        const noteEnd = textBytes;
        put('）');
        if (ruby && ruby.start < ruby.baseEnd && ruby.noteStart < noteEnd)
          metadata.ruby.push([ruby.start, ruby.baseEnd, ruby.noteStart, noteEnd, textBytes]);
        if (ruby) ruby.start = textBytes;
        inNote = false;
      }
      if (tag === 'ruby') ruby = null;
      if (tag === 'td' || tag === 'th') space = cellEnded = !lineEmpty;
      if (blocks.has(tag) || tag === 'body') newline();
    }
    if (i === 0 || (i + 1) % 10 === 0 || i + 1 === spine.length) {
      progress(`正在整理章节 ${i + 1}/${spine.length}`);
      await new Promise(requestAnimationFrame);
    }
    if (item.getAttribute('media-type') === 'image/svg+xml') {
      if (!zip.file(path)) throw new Error(`书中缺少 ${path}`);
      picture(path, '', true);
    } else {
      const body = (await xml(path)).getElementsByTagNameNS('*','body')[0];
      if (body) walk(body);
    }
    if (start === textBytes) continue;
    if (!hasText && firstImage < metadata.illustrations.length) {
      metadata.illustrations[firstImage].offset = start;
      for (let j = firstImage; j < metadata.illustrations.length; j++) {
        const image = metadata.illustrations[j];
        image.fullPage = true;
        image.after = metadata.illustrations[j + 1]?.offset ?? textBytes;
      }
    }
    chunks.push(output);
    if (!documentStarts.has(path)) documentStarts.set(path, {position:start, spineIndex});
    metadata.chapters.push({name:heading.trim() || `章节 ${spineIndex + 1}`, position:start, spineIndex});
  }
  if (!chunks.length) throw new Error('EPUB 没有可提取的正文');
  // Prefer the publisher's navigation labels and anchors when present.
  const tocItems = items.filter(item => item.getAttribute('properties')?.split(/\s+/).includes('nav'));
  const navId = opf.getElementsByTagNameNS('*','spine')[0]?.getAttribute('toc');
  const ncxItem = items.find(item => item.getAttribute('id') === navId);
  if (ncxItem) tocItems.push(ncxItem);
  for (const item of tocItems) {
    const path = bookPath(opfPath, item.getAttribute('href'));
    let nav;
    try { nav = await xml(path); } catch { continue; }
    const isNcx = item === ncxItem;
    const links = [];
    if (isNcx) {
      for (const point of nav.getElementsByTagNameNS('*','navPoint')) {
        const label = point.getElementsByTagNameNS('*','navLabel')[0]?.textContent?.trim() || '';
        const href = point.getElementsByTagNameNS('*','content')[0]?.getAttribute('src') || '';
        if (label && href) links.push({name:label, href});
      }
    } else {
      for (const element of nav.getElementsByTagNameNS('*','nav')) {
        const type = element.getAttributeNS('http://www.idpf.org/2007/ops','type') || element.getAttribute('epub:type');
        if (type !== 'toc' && element.getAttribute('role') !== 'doc-toc') continue;
        for (const link of element.getElementsByTagNameNS('*','a')) {
          const name = link.textContent.trim(), href = link.getAttribute('href') || '';
          if (name && href) links.push({name, href});
        }
      }
    }
    const mapped = [];
    for (const link of links) {
      const split = link.href.indexOf('#');
      const targetPath = split < 0 ? bookPath(path, link.href) : (link.href.slice(0, split) ? bookPath(path, link.href.slice(0, split)) : path);
      const document = documentStarts.get(targetPath);
      if (!document) continue;
      let position = document.position;
      if (split >= 0) position = anchors.get(`${targetPath}${link.href.slice(split)}`) ?? position;
      if (position >= textBytes) continue;
      mapped.push({name:link.name, position, spineIndex:document.spineIndex});
    }
    mapped.sort((a,b) => a.position - b.position);
    const unique = mapped.filter((chapter,index) => !index || chapter.position !== mapped[index - 1].position);
    if (unique.length) { metadata.chapters = unique; break; }
  }
  zip.file('mimetype', 'application/epub+zip', {compression:'STORE'});
  zip.file('META-INF/y1-reader-cache.json', JSON.stringify(metadata), {compression:'DEFLATE', compressionOptions:{level:3}});
  zip.file('META-INF/y1-reader-cache.txt', encoder.encode(chunks.join('')), {compression:'DEFLATE', compressionOptions:{level:3}});
  progress('正在保存阅读索引');
  const result = await zip.generateAsync({type:'blob',compression:'DEFLATE',compressionOptions:{level:3},mimeType:'application/epub+zip'});
  return new File([result], file.name, {type:result.type});
}
window.prepareEpubReaderCache = prepareEpubReaderCache;
