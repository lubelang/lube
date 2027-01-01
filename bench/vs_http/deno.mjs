// The six answers, by Deno.serve. deno.mjs PORT
import { USERS, page, head, TEXT, HTML, JSON_TYPE, CSS } from './common.mjs';

const H = { text: { headers: head(TEXT) }, html: { headers: head(HTML) }, json: { headers: head(JSON_TYPE) }, css: { headers: head(CSS, 'no-cache') } };
Deno.serve({ port: Number(Deno.args[0]), hostname: '127.0.0.1', onListen() {} }, async (req) => {
  const url = new URL(req.url), path = url.pathname;
  if (req.method === 'POST' && path === '/form') {
    const form = new URLSearchParams(await req.text());
    return new Response(`${form.get('name')}: ${Number(form.get('price')) * Number(form.get('count'))}`, H.text);
  }
  if (path === '/') return new Response('Hello, World!', H.text);
  if (path.startsWith('/hello/')) return new Response(`${url.searchParams.get('greeting')}, ${decodeURIComponent(path.slice(7))}!`, H.text);
  if (path === '/users') return new Response(JSON.stringify(USERS), H.json);
  if (path === '/page') return new Response(page(), H.html);
  if (path === '/static/app.css') return new Response(await Deno.readFile('public/app.css'), H.css);
  return new Response('', { status: 404 });
});
