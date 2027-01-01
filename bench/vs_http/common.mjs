// What the JavaScript servers share: the data, the page, and the headers Lube sends with every answer.
export const SECURITY = process.env.BARE ? {} : {
  'Content-Security-Policy': "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'",
  'X-Content-Type-Options': 'nosniff', 'Referrer-Policy': 'same-origin', 'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Resource-Policy': 'same-origin', 'X-Frame-Options': 'DENY',
};
const range = (a, b) => Array.from({ length: b - a }, (_, i) => a + i);
export const USERS = range(1, 21).map((i) => ({ id: i, name: `User ${i} "Ace"`, email: `user${i}@example.com`, active: i % 3 !== 0 }));
export const ROWS = range(1, 101).map((i) => ({ id: i, name: `Item <${i}> & "co"`, price: i * 3 }));
const ESC = { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' };
export const esc = (s) => s.replace(/[&<>"']/g, (c) => ESC[c]);
const pageRow = (r) => `<tr><td>${r.id}</td><td>${esc(r.name)}</td><td>${r.price}</td></tr>`;
export const page = () => `<!doctype html>\n<table><tbody>${ROWS.map(pageRow).join('')}</tbody></table>`;
export const head = (type, cache = 'no-store') => ({ ...SECURITY, 'Content-Type': type, 'Cache-Control': cache });
export const TEXT = 'text/plain; charset=utf-8', HTML = 'text/html; charset=utf-8', JSON_TYPE = 'application/json', CSS = 'text/css; charset=utf-8';
