// The six answers, by axum (hyper, tokio). vs_http PORT [THREADS]
use axum::{body::Body, extract::{Form, Path, Query}, http::{header::*, HeaderName, HeaderValue}, response::Response, routing::{get, post}, Router};
use serde::{Deserialize, Serialize};
use std::{fmt::Write, sync::OnceLock};

#[derive(Serialize)]
struct User { id: u32, name: String, email: String, active: bool }
struct Row { id: u32, name: String, price: u32 }
#[derive(Deserialize)]
struct Greeting { greeting: String }
#[derive(Deserialize)]
struct Order { name: String, price: u64, count: u64 }

static USERS: OnceLock<Vec<User>> = OnceLock::new();
static ROWS: OnceLock<Vec<Row>> = OnceLock::new();
static SECURITY: OnceLock<Vec<(HeaderName, HeaderValue)>> = OnceLock::new();

const TEXT: &str = "text/plain; charset=utf-8";

fn send(kind: &'static str, cache: &'static str, body: impl Into<Body>) -> Response {
    let mut r = Response::new(body.into());
    let h = r.headers_mut();
    for (k, v) in SECURITY.get().unwrap() { h.insert(k.clone(), v.clone()); }
    h.insert(CONTENT_TYPE, HeaderValue::from_static(kind));
    h.insert(CACHE_CONTROL, HeaderValue::from_static(cache));
    r
}

fn escape(out: &mut String, s: &str) {
    for c in s.chars() {
        match c {
            '&' => out.push_str("&amp;"), '<' => out.push_str("&lt;"), '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"), '\'' => out.push_str("&#39;"), c => out.push(c),
        }
    }
}

fn page() -> String {
    let mut b = String::from("<!doctype html>\n<table><tbody>");
    for r in ROWS.get().unwrap() {
        write!(b, "<tr><td>{}</td><td>", r.id).unwrap();
        escape(&mut b, &r.name);
        write!(b, "</td><td>{}</td></tr>", r.price).unwrap();
    }
    b.push_str("</tbody></table>");
    b
}

async fn serve(port: u16) {
    let app = Router::new()
        .route("/", get(|| async { send(TEXT, "no-store", "Hello, World!") }))
        .route("/hello/{name}", get(|Path(name): Path<String>, Query(q): Query<Greeting>| async move { send(TEXT, "no-store", format!("{}, {}!", q.greeting, name)) }))
        .route("/form", post(|Form(o): Form<Order>| async move { send(TEXT, "no-store", format!("{}: {}", o.name, o.price * o.count)) }))
        .route("/users", get(|| async { send("application/json", "no-store", serde_json::to_vec(USERS.get().unwrap()).unwrap()) }))
        .route("/page", get(|| async { send("text/html; charset=utf-8", "no-store", page()) }))
        .route("/static/app.css", get(|| async { send("text/css; charset=utf-8", "no-cache", tokio::fs::read("public/app.css").await.unwrap()) }));
    let listener = tokio::net::TcpListener::bind(("127.0.0.1", port)).await.unwrap();
    axum::serve(axum::serve::ListenerExt::tap_io(listener, |s| { let _ = s.set_nodelay(true); }), app).await.unwrap();
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let threads = args.get(2).map_or(1, |n| n.parse().unwrap());
    let _ = USERS.set((1..=20).map(|i| User { id: i, name: format!("User {i} \"Ace\""), email: format!("user{i}@example.com"), active: i % 3 != 0 }).collect());
    let _ = ROWS.set((1..=100).map(|i| Row { id: i, name: format!("Item <{i}> & \"co\""), price: i * 3 }).collect());
    let list: &[(&str, &str)] = if std::env::var("BARE").is_ok() { &[] } else { &[
        ("content-security-policy", "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'"),
        ("x-content-type-options", "nosniff"), ("referrer-policy", "same-origin"), ("cross-origin-opener-policy", "same-origin"),
        ("cross-origin-resource-policy", "same-origin"), ("x-frame-options", "DENY")] };
    let _ = SECURITY.set(list.iter().map(|(k, v)| (k.parse().unwrap(), v.parse().unwrap())).collect());
    let mut rt = if threads == 1 { tokio::runtime::Builder::new_current_thread() } else { tokio::runtime::Builder::new_multi_thread() };
    if threads > 1 { rt.worker_threads(threads); }
    rt.enable_all().build().unwrap().block_on(serve(args[1].parse().unwrap()));
}
