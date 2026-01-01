// Shows a page made by `web_publish.py swap-code` before it is pushed: the page and the new data files from this machine, every other data file from the published commit.
//   node Tools/swap_view.mjs --page <new page> --data <new data> [--port 8080]
import { createServer } from 'node:http';
import { createReadStream, existsSync, readFileSync, statSync } from 'node:fs';
import { extname, resolve, sep } from 'node:path';

const arg = (name, other) => { const i = process.argv.indexOf('--' + name); return i > 0 ? process.argv[i + 1] : other; };
const page = resolve(arg('page', '.')), data = resolve(arg('data', '.')), port = Number(arg('port', 8080));
const list = JSON.parse(readFileSync(resolve(page, 'ondemand.json'), 'utf8')), base = list.base;
if (!/^https:/.test(base)) { console.error('the page\'s ondemand.json names no published data'); process.exit(2); }
const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript', '.json': 'application/json', '.wasm': 'application/wasm', '.txt': 'text/plain' };
const HEADERS = { 'Cross-Origin-Opener-Policy': 'same-origin', 'Cross-Origin-Embedder-Policy': 'require-corp', 'Cross-Origin-Resource-Policy': 'same-origin', 'Cache-Control': 'no-store', 'Accept-Ranges': 'bytes' };
const inside = (root, rel) => { const f = resolve(root, rel); return f.startsWith(root + sep) && existsSync(f) && statSync(f).isFile() ? f : null; };

createServer(async (q, r) => {
	const rel = decodeURIComponent(new URL(q.url, 'http://localhost').pathname).slice(1) || 'index.html';
	try {
		if (rel === 'ondemand.json') { r.writeHead(200, { ...HEADERS, 'Content-Type': 'application/json' }); r.end(JSON.stringify({ ...list, base: `http://localhost:${port}/data-1/` })); return; }
		const name = rel.startsWith('data-1/') ? rel.slice(7) : null;
		const file = name === null ? inside(page, rel) : inside(data, name);
		if (file) {
			const size = statSync(file).size, m = /^bytes=(\d+)-(\d*)$/.exec(q.headers.range || '');
			const from = m ? Number(m[1]) : 0, to = m && m[2] ? Math.min(Number(m[2]), size - 1) : size - 1;
			r.writeHead(m ? 206 : 200, { ...HEADERS, 'Content-Type': TYPES[extname(file)] || 'application/octet-stream', 'Content-Length': to - from + 1, ...(m ? { 'Content-Range': `bytes ${from}-${to}/${size}` } : {}) });
			createReadStream(file, { start: from, end: to }).pipe(r);
			return;
		}
		if (name === null) { r.writeHead(404, HEADERS); r.end(); return; }
		const a = await fetch(base + name.split('/').map(encodeURIComponent).join('/'), { headers: q.headers.range ? { Range: q.headers.range } : {} });
		const body = Buffer.from(await a.arrayBuffer());
		r.writeHead(a.status, { ...HEADERS, 'Content-Type': 'application/octet-stream', 'Content-Length': body.length, ...(a.headers.get('content-range') ? { 'Content-Range': a.headers.get('content-range') } : {}) });
		r.end(body);
	} catch (e) { console.error(rel, String(e)); if (!r.headersSent) r.writeHead(502, HEADERS); r.end(); }
}).listen(port, 'localhost', () => console.log(`http://localhost:${port}/ (assets from ${base})`));
