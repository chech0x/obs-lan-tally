//! Local transport: Hyper HTTP/1 framing and Tungstenite RFC 6455 framing.
use crate::{key_valid, Role, Thumbnails, View};
use base64::{engine::general_purpose::STANDARD, Engine as _};
use futures_util::{SinkExt, StreamExt};
use http_body_util::Full;
use hyper::{
    body::{Bytes, Incoming}, header::{self, HeaderName, HeaderValue},
    server::conn::http1, service::service_fn, HeaderMap, Method, Request, Response, StatusCode, Version,
};
use hyper_util::rt::{TokioIo, TokioTimer};
use std::{convert::Infallible, sync::{Arc, Mutex}, time::Duration};
use tokio::{net::TcpListener, sync::{oneshot, watch, Semaphore}, task::JoinSet};
use tokio_tungstenite::{tungstenite::{
    handshake::derive_accept_key, protocol::{frame::coding::CloseCode, CloseFrame, Role as WsRole, WebSocketConfig}, Message,
}, WebSocketStream};

pub(crate) const CLIENT_LIMIT: u32 = 32;
const HTTP_LIMIT: usize = 64;
type Reply = Response<Full<Bytes>>;
type Socket = WebSocketStream<TokioIo<hyper::upgrade::Upgraded>>;

#[derive(Clone)]
pub(crate) struct Project {
    pub(crate) key: watch::Receiver<Arc<str>>,
    pub(crate) host: Arc<str>,
    pub(crate) alt: Arc<str>,
    pub(crate) snapshots: watch::Receiver<View>,
    pub(crate) images: Arc<Mutex<Thumbnails>>,
    pub(crate) clients: Arc<Semaphore>,
    pub(crate) stopping: watch::Receiver<bool>,
    pub(crate) probe_key: Arc<str>,
    pub(crate) local_address: std::net::IpAddr,
    pub(crate) use_producer: bool,
}
fn reply(status: StatusCode) -> Reply {
    let mut response = Response::new(Full::new(Bytes::new()));
    *response.status_mut() = status;
    response
}
fn only(headers: &HeaderMap, name: HeaderName) -> Option<&str> {
    let mut values = headers.get_all(name).iter();
    let first = values.next()?.to_str().ok()?;
    values.next().is_none().then_some(first)
}
fn asset(content_type: &'static str, body: &'static str) -> Reply {
    let mut response = Response::new(Full::new(Bytes::from_static(body.as_bytes())));
    let headers = response.headers_mut();
    headers.insert(header::CONTENT_TYPE, HeaderValue::from_static(content_type));
    headers.insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    headers.insert(header::REFERRER_POLICY, HeaderValue::from_static("no-referrer"));
    headers.insert(header::X_CONTENT_TYPE_OPTIONS, HeaderValue::from_static("nosniff"));
    headers.insert(header::CONTENT_SECURITY_POLICY, HeaderValue::from_static(
        "default-src 'none'; style-src 'self'; script-src 'self'; img-src 'self'; connect-src ws:; frame-ancestors 'none'",
    ));
    response
}
fn thumbnail(st: &Project, path: &str, query: &str) -> Reply {
    if !key_valid(query, &st.key.borrow()) {
        return reply(StatusCode::FORBIDDEN);
    }
    let Some((name, revision)) = path.split_once('/') else { return reply(StatusCode::NOT_FOUND) };
    let (Some(role), Ok(revision)) = (Role::parse(name), revision.parse()) else {
        return reply(StatusCode::NOT_FOUND);
    };
    let Some(bytes) = st.images.lock().ok().and_then(|s| s.bytes(role, revision)) else {
        return reply(StatusCode::NOT_FOUND);
    };
    let mut response = Response::new(Full::new(Bytes::copy_from_slice(bytes.as_ref())));
    let headers = response.headers_mut();
    headers.insert(header::CONTENT_TYPE, HeaderValue::from_static("image/jpeg"));
    headers.insert(header::CACHE_CONTROL, HeaderValue::from_static("private, no-store"));
    headers.insert(header::X_CONTENT_TYPE_OPTIONS, HeaderValue::from_static("nosniff"));
    headers.insert(HeaderName::from_static("cross-origin-resource-policy"), HeaderValue::from_static("same-origin"));
    response
}
fn route(mut request: Request<Incoming>, st: Project, peer: std::net::IpAddr) -> Reply {
    let headers = request.headers();
    let Some(host) = only(headers, header::HOST) else { return reply(StatusCode::FORBIDDEN) };
    if *st.stopping.borrow() || !(host == st.host.as_ref() || (!st.alt.is_empty() && host == st.alt.as_ref()))
        || request.uri().authority().is_some() || request.uri().scheme().is_some()
    {
        return reply(StatusCode::FORBIDDEN);
    }
    if request.method() != Method::GET {
        return reply(StatusCode::METHOD_NOT_ALLOWED);
    }
    let path = request.uri().path();
    let query = request.uri().query().unwrap_or_default();
    match path {
        "/_tally/health" => {
            let authorized=peer==st.local_address && only(headers,HeaderName::from_static("x-tally-probe"))
                .is_some_and(|token|crate::exact_token(token,&st.probe_key));
            return reply(if authorized{StatusCode::NO_CONTENT}else{StatusCode::NOT_FOUND});
        }
        "/" => asset("text/html; charset=utf-8", include_str!("../web/index.html")),
        "/screen.css" => asset("text/css; charset=utf-8", include_str!("../web/screen.css")),
        "/screen.js" => asset("text/javascript; charset=utf-8", include_str!("../web/screen.js")),
        "/tally" => {
            let mut keys=st.key.clone();
            if !key_valid(query, &keys.borrow_and_update()) || only(headers, header::ORIGIN) != Some(format!("http://{host}").as_str()) {
                return reply(StatusCode::FORBIDDEN);
            }
            if request.version() != Version::HTTP_11
                || !only(headers, header::CONNECTION).is_some_and(|v| v.split(',').any(|t| t.trim().eq_ignore_ascii_case("upgrade")))
                || !only(headers, header::UPGRADE).is_some_and(|v| v.eq_ignore_ascii_case("websocket"))
                || only(headers, header::SEC_WEBSOCKET_VERSION) != Some("13")
                || headers.contains_key(header::TRANSFER_ENCODING)
                || (headers.contains_key(header::CONTENT_LENGTH) && only(headers, header::CONTENT_LENGTH) != Some("0"))
            {
                return reply(StatusCode::BAD_REQUEST);
            }
            let Some(key) = only(headers, header::SEC_WEBSOCKET_KEY) else { return reply(StatusCode::BAD_REQUEST) };
            if key.len() != 24 || !STANDARD.decode(key).is_ok_and(|v| v.len() == 16) {
                return reply(StatusCode::BAD_REQUEST);
            }
            // Tungstenite computes the RFC key; Hyper controls the HTTP byte-stream handoff.
            let accept = derive_accept_key(key.as_bytes());
            let Ok(client) = st.clients.try_acquire_owned() else {
                return reply(StatusCode::SERVICE_UNAVAILABLE);
            };
            let upgrade = hyper::upgrade::on(&mut request);
            tokio::spawn(async move {
                let _lease = client;
                if let Ok(Ok(io)) = tokio::time::timeout(Duration::from_secs(1), upgrade).await {
                    let limits = WebSocketConfig::default().max_message_size(Some(1024))
                        .max_frame_size(Some(1024)).write_buffer_size(0).max_write_buffer_size(16 * 1024);
                    let socket = WebSocketStream::from_raw_socket(TokioIo::new(io), WsRole::Server, Some(limits)).await;
                    serve_socket(socket, st.snapshots, st.stopping, keys, st.use_producer).await;
                }
            });
            let mut response = reply(StatusCode::SWITCHING_PROTOCOLS);
            response.headers_mut().insert(header::UPGRADE, HeaderValue::from_static("websocket"));
            response.headers_mut().insert(header::CONNECTION, HeaderValue::from_static("upgrade"));
            response.headers_mut().insert(header::SEC_WEBSOCKET_ACCEPT, HeaderValue::from_str(&accept).expect("ASCII handshake"));
            response
        }
        other => match other.strip_prefix("/thumb/") {
            Some(tail) => thumbnail(&st, tail, query),
            None => reply(StatusCode::NOT_FOUND),
        },
    }
}

pub(crate) async fn serve(listener: TcpListener, project: Project, stopped: oneshot::Receiver<()>, shutdown: watch::Sender<bool>) {
    let admissions = Arc::new(Semaphore::new(HTTP_LIMIT));
    let mut http = JoinSet::new();
    tokio::pin!(stopped);
    loop {
        tokio::select! {
            biased;
            _ = &mut stopped => break,
            _ = http.join_next(), if !http.is_empty() => {},
            accepted = listener.accept() => {
                let (stream, peer) = match accepted {
                    Ok(pair) => pair,
                    Err(err) if matches!(err.kind(), std::io::ErrorKind::Interrupted | std::io::ErrorKind::ConnectionAborted) => continue,
                    Err(_) => break,
                };
                let Ok(slot) = admissions.clone().try_acquire_owned() else { continue };
                let project = project.clone();
                http.spawn(async move {
                    let _slot = slot;
                    let mut quit = project.stopping.clone();
                    let mut builder = http1::Builder::new();
                    builder.timer(TokioTimer::new()).header_read_timeout(Duration::from_secs(3))
                        .max_buf_size(8192).max_headers(32).keep_alive(false);
                    let service = builder.serve_connection(TokioIo::new(stream), service_fn(move |req| {
                        let response = route(req, project.clone(), peer.ip());
                        async { Ok::<_, Infallible>(response) }
                    })).with_upgrades();
                    tokio::pin!(service);
                    tokio::select! {
                        _ = wait_until_stopping(&mut quit) => {
                            service.as_mut().graceful_shutdown();
                            let _ = service.await;
                        },
                        _ = &mut service => {},
                    }
                });
            }
        }
    }
    drop(listener);
    shutdown.send_replace(true);
    let _ = tokio::time::timeout(Duration::from_millis(600), async {
        while http.join_next().await.is_some() {}
        // Every admitted WebSocket sends its Close/1001 before returning its lease.
        let _ = project.clients.acquire_many(CLIENT_LIMIT).await;
    }).await;
}
async fn wait_until_stopping(stopping: &mut watch::Receiver<bool>) {
    let _ = stopping.wait_for(|value| *value).await;
}
async fn serve_socket(mut socket: Socket, mut snapshots: watch::Receiver<View>, mut stopping: watch::Receiver<bool>, mut keys: watch::Receiver<Arc<str>>, use_producer:bool) {
    let cadence = Duration::from_secs(1);
    if *stopping.borrow() {
        close_for_exit(&mut socket).await;
        return;
    }
    if keys.has_changed().unwrap_or(true) {
        close_for_rotation(&mut socket).await;
        return;
    }
    if !send_snapshot(&mut socket, &mut snapshots, use_producer).await {
        return;
    }
    let mut heartbeat = tokio::time::interval_at(tokio::time::Instant::now() + cadence, cadence);
    heartbeat.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
    loop {
        tokio::select! {
            biased;
            _ = wait_until_stopping(&mut stopping) => { close_for_exit(&mut socket).await; break },
            _ = keys.changed() => { close_for_rotation(&mut socket).await; break },
            incoming = socket.next() => match incoming {
                Some(Ok(Message::Pong(_))) => continue,
                // Tungstenite queues the reply automatically; flush it before waiting.
                Some(Ok(Message::Ping(_))) => {
                    if !matches!(tokio::time::timeout(Duration::from_millis(150), socket.flush()).await, Ok(Ok(()))) { break }
                    continue;
                }
                Some(Ok(Message::Close(_))) => { let _ = tokio::time::timeout(Duration::from_millis(150), socket.flush()).await; break }
                _ => break, // No client application writes.
            },
            _ = heartbeat.tick() => {},
            changed = snapshots.changed() => { if changed.is_err() { break } },
        }
        if !send_snapshot(&mut socket, &mut snapshots, use_producer).await { break }
    }
}
async fn close_for_rotation(socket: &mut Socket) {
    let _ = tokio::time::timeout(Duration::from_millis(150), socket.send(Message::Close(Some(CloseFrame {
        code: CloseCode::Policy, reason: "Tally access key changed".into(),
    })))).await;
}
async fn close_for_exit(socket: &mut Socket) {
    let _ = tokio::time::timeout(Duration::from_millis(150), socket.send(Message::Close(Some(CloseFrame {
        code: CloseCode::Away, reason: "OBS Tally stopped".into(),
    })))).await;
}
async fn send_snapshot(socket: &mut Socket, snapshots: &mut watch::Receiver<View>, use_producer:bool) -> bool {
    #[derive(serde::Serialize)]
    struct Frame<'a>{ #[serde(flatten)] view:&'a View, producer_ok:bool }
    let payload={
    let state=snapshots.borrow_and_update();
    let empty=View::default();
    let fresh=!use_producer||crate::producer_is_fresh();
    let frame=Frame{view:if fresh{&state}else{&empty},producer_ok:fresh};
    serde_json::to_string(&frame).unwrap_or_default()
    };
    matches!(tokio::time::timeout(Duration::from_millis(300), socket.send(Message::Text(payload.into()))).await, Ok(Ok(())))
}
