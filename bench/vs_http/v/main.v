// The six answers, by V's own web server, veb. main PORT
module main

import json2
import os
import strings
import veb

struct User {
	id     int
	name   string
	email  string
	active bool
}

struct Row {
	id    int
	name  string
	price int
}

pub struct Context {
	veb.Context
}

pub struct App {
	users []User
	rows  []Row
	bare  bool
}

const security = [
	['Content-Security-Policy', "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'"],
	['X-Content-Type-Options', 'nosniff'],
	['Referrer-Policy', 'same-origin'],
	['Cross-Origin-Opener-Policy', 'same-origin'],
	['Cross-Origin-Resource-Policy', 'same-origin'],
	['X-Frame-Options', 'DENY'],
]
const escapes = ['&', '&amp;', '<', '&lt;', '>', '&gt;', '"', '&quot;', "'", '&#39;'] // (as Lube writes them)

fn (app &App) send(mut ctx Context, kind string, cache string, body string) veb.Result {
	if !app.bare {
		for s in security {
			ctx.set_custom_header(s[0], s[1]) or {}
		}
	}
	ctx.set_custom_header('Cache-Control', cache) or {}
	return ctx.send_response_to_client(kind, body)
}

fn (app &App) send_text(mut ctx Context, s string) veb.Result {
	return app.send(mut ctx, 'text/plain; charset=utf-8', 'no-store', s)
}

@['/'; get]
pub fn (app &App) hello(mut ctx Context) veb.Result {
	return app.send_text(mut ctx, 'Hello, World!')
}

@['/hello/:name'; get]
pub fn (app &App) greet(mut ctx Context, name string) veb.Result {
	return app.send_text(mut ctx, '${ctx.query['greeting']}, ${name}!')
}

@['/form'; post]
pub fn (app &App) form(mut ctx Context) veb.Result {
	return app.send_text(mut ctx, '${ctx.form['name']}: ${ctx.form['price'].int() * ctx.form['count'].int()}')
}

@['/users'; get]
pub fn (app &App) list(mut ctx Context) veb.Result {
	return app.send(mut ctx, 'application/json', 'no-store', json2.encode(app.users))
}

@['/page'; get]
pub fn (app &App) page(mut ctx Context) veb.Result {
	mut b := strings.new_builder(8192)
	b.write_string('<!doctype html>\n<table><tbody>')
	for r in app.rows {
		b.write_string('<tr><td>${r.id}</td><td>${r.name.replace_each(escapes)}</td><td>${r.price}</td></tr>')
	}
	b.write_string('</tbody></table>')
	return app.send(mut ctx, 'text/html; charset=utf-8', 'no-store', b.str())
}

@['/static/app.css'; get]
pub fn (app &App) css(mut ctx Context) veb.Result {
	return app.send(mut ctx, 'text/css; charset=utf-8', 'no-cache', os.read_file('public/app.css') or { '' })
}

fn main() {
	mut app := &App{
		users: []User{len: 20, init: User{index + 1, 'User ${index + 1} "Ace"', 'user${index + 1}@example.com', (
			index + 1) % 3 != 0}}
		rows:  []Row{len: 100, init: Row{index + 1, 'Item <${index + 1}> & "co"', (index + 1) * 3}}
		bare:  os.getenv('BARE') != ''
	}
	veb.run_at[App, Context](mut app, host: '127.0.0.1', port: os.args[1].int(), family: .ip, show_startup_message: false)!
}
