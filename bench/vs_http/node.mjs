// The six answers, by Node's http. node.mjs PORT
import http from 'node:http';
import { readFile } from 'node:fs/promises';
import { USERS, page, head, TEXT, HTML, JSON_TYPE, CSS } from './common.mjs';

const H = { text: head(TEXT), html: head(HTML), json: head(JSON_TYPE), css: head(CSS, 'no-cache') };
function send(res, headers, body) {
  res.writeHead(200, { ...headers, 'Content-Length': Buffer.byteLength(body) });
  res.end(body);
}
async function bodyOf(req) {
  const parts = [];
  for await (const part of req) parts.push(part);
  return Buffer.concat(parts).toString();
}
http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://localhost'), path = url.pathname;
  if (req.method === 'POST' && path === '/form') {
    const form = new URLSearchParams(await bodyOf(req));
    return send(res, H.text, `${form.get('name')}: ${Number(form.get('price')) * Number(form.get('count'))}`);
  }
  if (path === '/') return send(res, H.text, 'Hello, World!');
  if (path.startsWith('/hello/')) return send(res, H.text, `${url.searchParams.get('greeting')}, ${decodeURIComponent(path.slice(7))}!`);
  if (path === '/users') return send(res, H.json, JSON.stringify(USERS));
  if (path === '/page') return send(res, H.html, page());
  if (path === '/static/app.css') return send(res, H.css, await readFile('public/app.css'));
  res.writeHead(404).end();
}).listen(Number(process.argv[2]), '127.0.0.1');
