//! Saved state: paired phones (address and token) and the chosen microphone.
//! Kept in `state.json` in the app's data folder.

use std::path::{Path, PathBuf};

use serde_json::{Value, json};

#[derive(Clone, Debug, PartialEq)]
pub struct Phone {
    pub name: String,
    pub ip: String,
    pub hint: String,
    pub token: String,
    pub last_ms: i64,
}

pub struct Store {
    path: Option<PathBuf>,
    pub phones: Vec<Phone>,
    pub mic_device: String,
}

impl Store {
    /// Loads `state.json` from `dir`; missing or broken files give an empty store.
    pub fn load(dir: Option<&Path>) -> Store {
        let path = dir.map(|d| d.join("state.json"));
        let mut store = Store { path: path.clone(), phones: Vec::new(), mic_device: String::new() };
        if let Some(v) = path.and_then(|p| std::fs::read(p).ok()).and_then(|b| serde_json::from_slice::<Value>(&b).ok()) {
            store.parse(&v);
        }
        store
    }

    fn parse(&mut self, v: &Value) {
        if let Some(list) = v["phones"].as_array() {
            for p in list {
                let s = |k: &str| p[k].as_str().unwrap_or_default().to_string();
                if !s("token").is_empty() {
                    self.phones.push(Phone { name: s("name"), ip: s("ip"), hint: s("hint"), token: s("token"), last_ms: p["lastMs"].as_i64().unwrap_or(0) });
                }
            }
        }
        self.mic_device = v["micDevice"].as_str().unwrap_or_default().to_string();
    }

    pub fn to_json(&self) -> Value {
        let phones: Vec<Value> = self
            .phones
            .iter()
            .map(|p| json!({"name": p.name, "ip": p.ip, "hint": p.hint, "token": p.token, "lastMs": p.last_ms}))
            .collect();
        json!({"phones": phones, "micDevice": self.mic_device})
    }

    /// Writes the file (through a temporary file, so a crash cannot leave half a file).
    pub fn save(&self) {
        let Some(path) = &self.path else { return };
        if let Some(dir) = path.parent() {
            let _ = std::fs::create_dir_all(dir);
        }
        let tmp = path.with_extension("json.tmp");
        if let Ok(text) = serde_json::to_vec_pretty(&self.to_json()) {
            if std::fs::write(&tmp, text).is_ok() {
                let _ = std::fs::rename(&tmp, path);
            }
        }
    }

    /// Never route a token by model alone. Legacy peers have no public hint,
    /// so they need a new PIN after an address change.
    pub fn paired(&self, ip: &str, name: &str, hint: &str) -> Option<&Phone> {
        self.phones.iter().find(|p| {
            if !hint.is_empty() {
                p.hint == hint && p.name == name
            } else {
                p.hint.is_empty() && p.ip == ip && (name.is_empty() || p.name == name)
            }
        })
    }

    pub fn remember(&mut self, name: &str, ip: &str, hint: &str, token: &str, now_ms: i64) {
        // A new DHCP lease can occupy another phone's previous address.
        self.phones.retain(|p| {
            p.token != token && if !hint.is_empty() && !p.hint.is_empty() { p.hint != hint } else { p.ip != ip }
        });
        self.phones.push(Phone {
            name: name.to_string(), ip: ip.to_string(), hint: hint.to_string(), token: token.to_string(), last_ms: now_ms,
        });
        self.phones.sort_by_key(|p| std::cmp::Reverse(p.last_ms));
        self.phones.truncate(8);
    }

    pub fn forget(&mut self, ip: &str, hint: &str) {
        self.phones.retain(|p| if hint.is_empty() { p.ip != ip } else { p.hint != hint });
    }

    /// Most recently used phone.
    pub fn last(&self) -> Option<&Phone> {
        self.phones.iter().max_by_key(|p| p.last_ms)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn remember_and_reload() {
        let dir = std::env::temp_dir().join(format!("wcam-store-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let mut s = Store::load(Some(&dir));
        assert!(s.phones.is_empty());
        s.remember("Phone", "192.0.2.10", "first", "tok1", 10);
        s.remember("Phone", "192.0.2.20", "first", "tok2", 20);
        s.remember("Phone", "192.0.2.30", "second", "tok3", 15);
        s.mic_device = "{mic}".into();
        s.save();
        let r = Store::load(Some(&dir));
        assert_eq!(r.phones.len(), 2);
        assert_eq!(r.last().unwrap().ip, "192.0.2.20");
        assert_eq!(r.paired("192.0.2.30", "Phone", "first").unwrap().token, "tok2");
        assert_eq!(r.paired("192.0.2.20", "Phone", "second").unwrap().token, "tok3");
        assert!(r.paired("192.0.2.20", "Phone", "unknown").is_none());
        assert!(r.paired("192.0.2.20", "Phone", "").is_none());
        assert!(r.paired("192.0.2.99", "other", "first").is_none());
        assert_eq!(r.mic_device, "{mic}");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn legacy_store_is_scoped_to_address() {
        let mut s = Store::load(None);
        s.parse(&json!({"phones": [{"name":"Phone","ip":"192.0.2.10","token":"a"}]}));
        assert_eq!(s.paired("192.0.2.10", "Phone", "").unwrap().token, "a");
        assert!(s.paired("192.0.2.10", "Different", "").is_none());
        assert!(s.paired("192.0.2.20", "Phone", "").is_none());
        s.remember("Phone", "192.0.2.20", "", "b", 20);
        assert_eq!(s.phones.len(), 2);
        s.remember("Phone", "192.0.2.10", "one", "c", 30);
        s.remember("Phone", "192.0.2.10", "two", "d", 40);
        s.forget("192.0.2.30", "one");
        assert_eq!(s.paired("192.0.2.10", "Phone", "two").unwrap().token, "d");
        assert_eq!(s.phones.len(), 2);
    }

    #[test]
    fn broken_file_gives_empty_store() {
        let dir = std::env::temp_dir().join(format!("wcam-store-bad-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("state.json"), b"{not json").unwrap();
        let s = Store::load(Some(&dir));
        assert!(s.phones.is_empty());
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
