use serde_json::Value;
use std::collections::{HashMap, HashSet};

const HANDSHAKE_SECONDS: u64 = 30;
#[derive(Default)]
pub struct Pairing {
    pending: HashMap<(String, String), Pending>,
    grants: HashSet<(String, String)>,
    attempts: HashMap<String, Vec<u64>>,
}
struct Pending { expires: u64, nonce: Option<String>, proof_seen: bool }
#[derive(Debug, PartialEq)]
pub enum Route { Forward, Granted, Disconnected }
fn pair(a: &str, b: &str) -> (String, String) {
    if a < b { (a.into(), b.into()) } else { (b.into(), a.into()) }
}
fn hex64(value: Option<&Value>) -> Option<&str> {
    let s = value?.as_str()?;
    (s.len() == 64 && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))).then_some(s)
}
impl Pairing {
    pub fn route(&mut self, from: &str, to: &str, message: &Value, now: u64) -> Result<Route, &'static str> {
        if from == to { return Err("invalid_target"); }
        self.pending.retain(|_, p| p.expires > now);
        self.attempts.retain(|_, times| { times.retain(|t| now.saturating_sub(*t) < 60); !times.is_empty() });
        let direct = (from.to_owned(), to.to_owned());
        let reverse = (to.to_owned(), from.to_owned());
        let kind = message.get("type").and_then(Value::as_str).unwrap_or("");
        match kind {
            "auth_request" => {
                if self.grants.iter().any(|(a,b)| a == from || b == from || a == to || b == to) { return Err("peer_busy"); }
                if self.pending.len() >= 256 || self.attempts.len() >= 2048 { return Err("server_busy"); }
                if self.pending.contains_key(&reverse) { return Err("authentication_busy"); }
                // Target-wide protection cannot be bypassed by rotating requester IDs.
                let times = self.attempts.entry(to.to_owned()).or_default();
                if times.len() >= 5 || times.last().is_some_and(|t| now.saturating_sub(*t) < 2) { return Err("authentication_rate_limited"); }
                times.push(now);
                self.pending.insert(direct, Pending { expires: now + HANDSHAKE_SECONDS, nonce: None, proof_seen: false });
                Ok(Route::Forward)
            }
            "auth_challenge" => {
                let nonce = hex64(message.get("nonce")).ok_or("invalid_nonce")?;
                let p = self.pending.get_mut(&reverse).ok_or("authentication_not_pending")?;
                if p.nonce.is_some() { return Err("challenge_already_issued"); }
                p.nonce = Some(nonce.into());
                Ok(Route::Forward)
            }
            "auth_proof" => {
                let nonce = hex64(message.get("nonce")).ok_or("invalid_nonce")?;
                hex64(message.get("proof")).ok_or("invalid_proof")?;
                let p = self.pending.get_mut(&direct).ok_or("authentication_not_pending")?;
                if p.nonce.as_deref() != Some(nonce) || p.proof_seen { return Err("invalid_authentication_state"); }
                p.proof_seen = true;
                Ok(Route::Forward)
            }
            "auth_authorized" => {
                if self.grants.iter().any(|(a,b)| a == from || b == from || a == to || b == to) { return Err("peer_busy"); }
                let nonce = hex64(message.get("nonce")).ok_or("invalid_nonce")?;
                let p = self.pending.get(&reverse).ok_or("authentication_not_pending")?;
                if !p.proof_seen || p.nonce.as_deref() != Some(nonce) { return Err("invalid_authentication_state"); }
                self.pending.remove(&reverse);
                self.grants.insert(pair(from,to));
                self.pending.retain(|(a,b),_| a != from && b != from && a != to && b != to);
                Ok(Route::Granted)
            }
            "auth_rejected" => {
                let nonce = hex64(message.get("nonce")).ok_or("invalid_nonce")?;
                let p = self.pending.get(&reverse).ok_or("authentication_not_pending")?;
                if p.nonce.as_deref() != Some(nonce) { return Err("invalid_authentication_state"); }
                self.pending.remove(&reverse);
                Ok(Route::Forward)
            }
            "session_disconnect" => {
                if !self.grants.remove(&pair(from,to)) { return Err("authentication_required"); }
                Ok(Route::Disconnected)
            }
            "offer" | "answer" | "candidate" => {
                if self.grants.contains(&pair(from,to)) { Ok(Route::Forward) } else { Err("authentication_required") }
            }
            _ => Err("unsupported_message"),
        }
    }
    pub fn disconnect(&mut self, id: &str) {
        self.pending.retain(|(a,b),_| a != id && b != id);
        self.grants.retain(|(a,b)| a != id && b != id);
        // Keep bounded recent attempts across reconnects to limit guessing.
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    fn challenge(p: &mut Pairing, now:u64) {
        assert_eq!(p.route("a","b",&json!({"type":"auth_request"}),now),Ok(Route::Forward));
        assert_eq!(p.route("b","a",&json!({"type":"auth_challenge","nonce":"a".repeat(64)}),now),Ok(Route::Forward));
    }
    #[test] fn directional_one_time_grant() {
        let mut p=Pairing::default();
        assert!(p.route("a","b",&json!({"type":"offer"}),0).is_err());
        challenge(&mut p,0);
        let grant=json!({"type":"auth_authorized","nonce":"a".repeat(64)});
        assert!(p.route("b","a",&grant,1).is_err());
        let proof=json!({"type":"auth_proof","nonce":"a".repeat(64),"proof":"b".repeat(64)});
        assert!(p.route("b","a",&proof,1).is_err());
        assert_eq!(p.route("a","b",&proof,1),Ok(Route::Forward));
        assert!(p.route("a","b",&grant,1).is_err());
        assert!(p.route("b","a",&json!({"type":"auth_authorized","nonce":"c".repeat(64)}),1).is_err());
        assert_eq!(p.route("b","a",&grant,1),Ok(Route::Granted));
        assert!(p.route("b","a",&grant,1).is_err());
        assert_eq!(p.route("a","b",&json!({"type":"offer"}),1),Ok(Route::Forward));
        assert_eq!(p.route("b","a",&json!({"type":"candidate"}),1),Ok(Route::Forward));
        p.disconnect("a");
        assert!(p.route("b","a",&json!({"type":"offer"}),2).is_err());
    }
    #[test] fn expiration_rejection_and_rate_limit() {
        let mut p=Pairing::default(); challenge(&mut p,0);
        assert!(p.route("a","b",&json!({"type":"auth_proof","nonce":"a".repeat(64),"proof":"b".repeat(64)}),30).is_err());
        for now in [31,33,35,37] { assert!(p.route("a","b",&json!({"type":"auth_request"}),now).is_ok()); }
        assert_eq!(p.route("new-id","b",&json!({"type":"auth_request"}),39),Err("authentication_rate_limited"));
        assert!(p.route("a","b",&json!({"type":"auth_request"}),61).is_ok());
    }
}
