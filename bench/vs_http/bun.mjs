// The six answers, by Bun.serve. bun.mjs PORT
import { USERS, page, head, TEXT, HTML, JSON_TYPE, CSS } from './common.mjs';

const H = { text: { headers: head(TEXT) }, html: { headers: head(HTML) }, json: { headers: head(JSON_TYPE) }, css: { headers: head(CSS, 'no-cache') } };
Bun.serve({
  port: Number(process.argv[2]), hostname: '127.0.0.1',
  routes: {
    '/': () => new Response('Hello, World!', H.text),
    '/hello/:name': (req) => new Response(`${new URL(req.url).searchParams.get('greeting')}, ${req.params.name}!`, H.text),
    '/form': { POST: async (req) => {
      const form = new URLSearchParams(await req.text());
      return new Response(`${form.get('name')}: ${Number(form.get('price')) * Number(form.get('count'))}`, H.text);
    } },
    '/users': () => new Response(JSON.stringify(USERS), H.json),
    '/page': () => new Response(page(), H.html),
    '/static/app.css': async () => new Response(await Bun.file('public/app.css').bytes(), H.css),
  },
  fetch: () => new Response('', { status: 404 }),
});
