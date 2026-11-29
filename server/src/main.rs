use axum::{
    extract::{ws::{Message, WebSocket, WebSocketUpgrade}, Query, State},
    http::{HeaderMap, StatusCode},
    response::{IntoResponse, Response},
    routing::get,
    Json, Router,
};
use futures_util::{SinkExt, StreamExt};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::{collections::{HashMap, HashSet}, env, sync::Arc, time::{SystemTime, UNIX_EPOCH}};
use tokio::sync::{mpsc, RwLock};
use tower_http::{services::ServeDir, trace::TraceLayer};
mod pairing;
use pairing::{Pairing, Route};

#[derive(Clone)]
struct AppState {
    admin_token: String,
    agent_token: String,
    peers: Arc<RwLock<HashMap<String, Peer>>>,
    pairing: Arc<RwLock<Pairing>>,
}

#[derive(Clone)]
struct Peer {
    name: String,
    desired_peer_id: Option<String>,
    tx: mpsc::Sender<String>,
    path: String,
    local_candidate: String,
    remote_candidate: String,
    rtt_ms: Option<u32>,
    tx_bps: Option<u64>,
    rx_bps: Option<u64>,
    jitter_ms: Option<f32>,
    loss_percent: Option<f32>,
    target_bitrate_bps: Option<u64>,
    fec_percent: Option<u8>,
    frame_queue_drops: Option<u64>,
    last_seen: u64,
}

#[derive(Serialize)]
struct DeviceView {
    id: String,
    name: String,
    os: &'static str,
    online: bool,
    status: &'static str,
    connection_type: &'static str,
    latency_ms: Option<u32>,
    tx_bps: Option<u64>,
    rx_bps: Option<u64>,
    jitter_ms: Option<f32>,
    loss_percent: Option<f32>,
    target_bitrate_bps: Option<u64>,
    fec_percent: Option<u8>,
    frame_queue_drops: Option<u64>,
    local_candidate: String,
    remote_candidate: String,
    resolution: &'static str,
    last_seen: u128,
}

#[derive(Deserialize)]
struct Register {
    #[serde(rename = "type")]
    kind: String,
    token: String,
    device_id: String,
    #[serde(rename = "peer_id")]
    _peer_id: Option<String>,
    name: Option<String>,
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs()
}

fn authorized(headers: &HeaderMap, expected: &str) -> bool {
    headers.get(axum::http::header::AUTHORIZATION)
        .and_then(|v| v.to_str().ok())
        .and_then(|v| v.strip_prefix("Bearer ")) == Some(expected)
}

async fn health_with_state(State(state): State<AppState>) -> Json<Value> {
    let peers = state.peers.read().await;
    let mut sessions: HashSet<(String, String)> = HashSet::new();
    for (id, peer) in peers.iter() {
        let Some(other_id) = peer.desired_peer_id.as_ref() else { continue; };
        let Some(other) = peers.get(other_id) else { continue; };
        if peer.path == "waiting" || other.path == "waiting" { continue; }
        let pair = if id < other_id { (id.clone(), other_id.clone()) } else { (other_id.clone(), id.clone()) };
        sessions.insert(pair);
    }
    let relay_sessions = sessions.iter().filter(|(a, b)| {
        peers.get(a).is_some_and(|p| p.path == "relay") || peers.get(b).is_some_and(|p| p.path == "relay")
    }).count();
    let direct_sessions = sessions.len().saturating_sub(relay_sessions);
    let rtts: Vec<u32> = peers.values().filter(|p| p.path != "waiting").filter_map(|p| p.rtt_ms).collect();
    let avg_latency_ms = if rtts.is_empty() { None } else {
        Some(rtts.iter().map(|v| *v as u64).sum::<u64>() / rtts.len() as u64)
    };
    let direct_rate = if sessions.is_empty() { None } else {
        Some((direct_sessions * 100 / sessions.len()) as u32)
    };
    Json(json!({
        "ok": true,
        "status": "healthy",
        "service": "relay-control",
        "version": env!("CARGO_PKG_VERSION"),
        "server_version": env!("CARGO_PKG_VERSION"),
        "access_protocol": 1,
        "active_sessions": sessions.len(),
        "direct_sessions": direct_sessions,
        "relay_sessions": relay_sessions,
        "avg_latency_ms": avg_latency_ms,
        "direct_rate_percent": direct_rate
    }))
}

async fn devices(State(state): State<AppState>, headers: HeaderMap) -> Response {
    if !authorized(&headers, &state.admin_token) {
        return (StatusCode::UNAUTHORIZED, Json(json!({"error":"unauthorized"}))).into_response();
    }
    let peers = state.peers.read().await;
    let mut result: Vec<DeviceView> = peers.iter().map(|(id, peer)| DeviceView {
        id: id.clone(), name: peer.name.clone(), os: "Windows", online: true,
        status: "online", connection_type: match peer.path.as_str() { "direct" => "P2P", "relay" => "TURN", _ => "waiting" },
        latency_ms: peer.rtt_ms, tx_bps: peer.tx_bps, rx_bps: peer.rx_bps,
        jitter_ms: peer.jitter_ms, loss_percent: peer.loss_percent,
        target_bitrate_bps: peer.target_bitrate_bps, fec_percent: peer.fec_percent,
        frame_queue_drops: peer.frame_queue_drops,
        local_candidate: peer.local_candidate.clone(), remote_candidate: peer.remote_candidate.clone(),
        resolution: "—", last_seen: (peer.last_seen as u128) * 1000,
    }).collect();
    result.sort_by(|a, b| a.id.cmp(&b.id));
    Json(json!({"devices": result})).into_response()
}

async fn ws_upgrade(
    ws: WebSocketUpgrade,
    State(state): State<AppState>,
    Query(query): Query<HashMap<String, String>>,
) -> Response {
    let Some(id) = query.get("device_id").filter(|v| !v.is_empty() && v.len() <= 128).cloned() else {
        return (StatusCode::BAD_REQUEST, "device_id required").into_response();
    };
    ws.max_message_size(64 * 1024).max_frame_size(64 * 1024)
        .write_buffer_size(16 * 1024).max_write_buffer_size(512 * 1024)
        .on_upgrade(move |socket| handle_socket(socket, state, id))
}

async fn handle_socket(mut socket: WebSocket, state: AppState, device_id: String) {
    let Ok(Some(Ok(Message::Text(first)))) = tokio::time::timeout(std::time::Duration::from_secs(10), socket.recv()).await else { return; };
    let Ok(reg) = serde_json::from_str::<Register>(&first) else { return; };
    if reg.kind != "register" || reg.device_id != device_id || reg.token != state.agent_token {
        let _ = socket.send(Message::Text(json!({"type":"error","error":"registration_failed"}).to_string().into())).await;
        return;
    }

    let (tx, mut rx) = mpsc::channel::<String>(16);
    let name = reg.name.filter(|n| !n.trim().is_empty() && n.len() <= 128).unwrap_or_else(|| device_id.clone());
    let registration_tx = tx.clone();
    let mut peers = state.peers.write().await;
    if peers.contains_key(&device_id) || peers.len() >= 256 {
        drop(peers);
        let _ = socket.send(Message::Text(json!({"type":"error","error":"device_id_in_use_or_capacity"}).to_string().into())).await;
        return;
    }
    peers.insert(device_id.clone(), Peer {
        name, desired_peer_id: None, tx,
        path: "waiting".into(), local_candidate: "unknown".into(), remote_candidate: "unknown".into(),
        rtt_ms: None, tx_bps: None, rx_bps: None, jitter_ms: None, loss_percent: None,
        target_bitrate_bps: None, fec_percent: None, frame_queue_drops: None, last_seen: now(),
    });
    drop(peers);
    let (mut sink, mut stream) = socket.split();
    let _ = sink.send(Message::Text(json!({"type":"registered","device_id":device_id,"access_protocol":1}).to_string().into())).await;
    let mut message_window = (now(), 0u32);

    loop {
        tokio::select! {
            outgoing = rx.recv() => match outgoing {
                Some(text) => if sink.send(Message::Text(text.into())).await.is_err() { break; },
                None => break,
            },
            incoming = stream.next() => match incoming {
                Some(Ok(Message::Text(text))) => {
                    if now().saturating_sub(message_window.0) >= 1 { message_window = (now(), 0); }
                    message_window.1 += 1;
                    if message_window.1 > 100 { break; }
                    let Ok(mut msg) = serde_json::from_str::<Value>(&text) else { continue; };
                    if !msg.is_object() { continue; }
                    if msg.get("type").and_then(Value::as_str) == Some("telemetry") {
                        let mut peers = state.peers.write().await;
                        if let Some(peer) = peers.get_mut(&device_id) {
                            peer.path = match msg.get("path").and_then(Value::as_str) {
                                Some("direct") => "direct",
                                Some("relay") => "relay",
                                _ => "waiting",
                            }.into();
                            peer.local_candidate = msg.get("local_candidate").and_then(Value::as_str).unwrap_or("unknown").to_string();
                            peer.remote_candidate = msg.get("remote_candidate").and_then(Value::as_str).unwrap_or("unknown").to_string();
                            peer.rtt_ms = msg.get("rtt_ms").and_then(Value::as_u64).and_then(|v| u32::try_from(v).ok());
                            peer.tx_bps = msg.get("tx_bps").and_then(Value::as_u64);
                            peer.rx_bps = msg.get("rx_bps").and_then(Value::as_u64);
                            peer.jitter_ms = msg.get("jitter_ms").and_then(Value::as_f64).map(|v| v as f32);
                            peer.loss_percent = msg.get("loss_percent").and_then(Value::as_f64).map(|v| v as f32);
                            peer.target_bitrate_bps = msg.get("target_bitrate_bps").and_then(Value::as_u64);
                            peer.fec_percent = msg.get("fec_percent").and_then(Value::as_u64).and_then(|v| u8::try_from(v).ok());
                            peer.frame_queue_drops = msg.get("frame_queue_drops").and_then(Value::as_u64);
                            peer.last_seen = now();
                        }
                        continue;
                    }
                    let Some(target) = msg.get("to").and_then(Value::as_str).map(str::to_owned) else { continue; };
                    if target.is_empty() || target.len() > 128 || target == device_id { continue; }
                    let destination = state.peers.read().await.get(&target).map(|p| p.tx.clone());
                    let Some(dst) = destination else {
                        let _ = sink.send(Message::Text(json!({"type":"peer_unavailable","peer_id":target}).to_string().into())).await;
                        continue;
                    };
                    let route = state.pairing.write().await.route(&device_id, &target, &msg, now());
                    let route = match route {
                        Ok(route) => route,
                        Err(error) => {
                            let _ = sink.send(Message::Text(json!({"type":"error","error":error,"peer_id":target}).to_string().into())).await;
                            continue;
                        }
                    };
                    msg["from"] = Value::String(device_id.clone());
                    let payload = msg.to_string();
                    if dst.try_send(payload).is_err() { break; }
                    if route == Route::Granted {
                        let mut peers = state.peers.write().await;
                        if let Some(peer) = peers.get_mut(&device_id) { peer.desired_peer_id = Some(target.clone()); }
                        if let Some(peer) = peers.get_mut(&target) { peer.desired_peer_id = Some(device_id.clone()); }
                        drop(peers);
                        let _ = registration_tx.try_send(json!({"type":"peer_online","peer_id":target}).to_string());
                        let _ = dst.try_send(json!({"type":"peer_online","peer_id":device_id}).to_string());
                    } else if route == Route::Disconnected {
                        let mut peers = state.peers.write().await;
                        for id in [&device_id, &target] {
                            if let Some(peer) = peers.get_mut(id) { peer.desired_peer_id = None; peer.path = "waiting".into(); }
                        }
                    }
                }
                Some(Ok(Message::Ping(data))) => if sink.send(Message::Pong(data)).await.is_err() { break; },
                Some(Ok(Message::Close(_))) | None | Some(Err(_)) => break,
                _ => {}
            }
        }
    }
    state.pairing.write().await.disconnect(&device_id);
    let mut peers = state.peers.write().await;
    if peers.get(&device_id).is_some_and(|p| p.tx.same_channel(&registration_tx)) {
        peers.remove(&device_id);
        for peer in peers.values_mut() {
            if peer.desired_peer_id.as_deref() == Some(device_id.as_str()) {
                peer.desired_peer_id = None; peer.path = "waiting".into();
                let _ = peer.tx.try_send(json!({"type":"peer_disconnected","peer_id":device_id}).to_string());
            }
        }
    }
}

#[tokio::main]
async fn main() {
    tracing_subscriber::fmt().with_env_filter(
        env::var("RUST_LOG").unwrap_or_else(|_| "relay_control=info,tower_http=info".into())
    ).init();
    let admin_token = env::var("ADMIN_TOKEN").expect("ADMIN_TOKEN must be set to a long random value");
    let agent_token = env::var("AGENT_TOKEN").expect("AGENT_TOKEN must be set to a long random value");
    let state = AppState { admin_token, agent_token, peers: Arc::new(RwLock::new(HashMap::new())), pairing: Arc::new(RwLock::new(Pairing::default())) };
    let app = Router::new()
        .route("/api/health", get(health_with_state))
        .route("/api/devices", get(devices))
        .route("/ws", get(ws_upgrade))
        .fallback_service(ServeDir::new("web"))
        .layer(TraceLayer::new_for_http())
        .with_state(state);
    let addr = env::var("BIND_ADDR").unwrap_or_else(|_| "127.0.0.1:8080".into());
    let listener = tokio::net::TcpListener::bind(&addr).await.expect("bind failed");
    tracing::info!("listening on http://{addr}");
    axum::serve(listener, app).await.expect("server failed");
}
