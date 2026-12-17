use anyhow::{Context, Result, bail};
use classbridge_relay_protocol::{MessageReader, Packet, send};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::{
    fs::File,
    io::BufReader,
    path::{Path, PathBuf},
    sync::Arc,
    time::Duration,
};
use tokio::{
    net::TcpStream,
    sync::{mpsc, watch},
    task::JoinHandle,
    time::{interval, timeout},
};
use tokio_rustls::{TlsConnector, client::TlsStream, rustls};

#[derive(Debug)]
pub struct SessionExpired;
impl std::fmt::Display for SessionExpired {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("教学登录会话已失效，请重新登录")
    }
}
impl std::error::Error for SessionExpired {}

fn default_true() -> bool {
    true
}

pub(crate) fn validate_https_or_local_url(raw: &str, label: &str) -> Result<url::Url> {
    let parsed = url::Url::parse(raw.trim()).with_context(|| format!("{label}格式无效"))?;
    let is_local = matches!(parsed.host_str(), Some("localhost" | "127.0.0.1" | "[::1]"));
    if parsed.scheme() != "https" && !(parsed.scheme() == "http" && is_local) {
        bail!("{label}须为 HTTPS 或本地回环地址");
    }
    if !parsed.username().is_empty() || parsed.password().is_some() || parsed.fragment().is_some() {
        bail!("{label}不能包含凭据或锚点");
    }
    Ok(parsed)
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Deployment {
    pub server_addr: String,
    pub server_port: u16,
    #[serde(default)]
    pub trusted_ca_file: Option<PathBuf>,
    #[serde(default)]
    pub tls_server_name: Option<String>,
    #[serde(default)]
    pub oidc_issuer: Option<String>,
    #[serde(default)]
    pub oidc_client_id: Option<String>,
    #[serde(default = "default_true")]
    pub legacy_login_enabled: bool,
    #[serde(default)]
    pub update_url: Option<String>,
    #[serde(default)]
    pub app_version: Option<String>,
    #[serde(skip)]
    pub role: String,
}

impl Deployment {
    pub fn oidc_issuer(&self) -> Option<&str> {
        self.oidc_issuer
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
    }

    pub fn update_url(&self) -> Option<&str> {
        self.update_url
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
    }

    pub fn app_version(&self) -> &str {
        self.app_version
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .unwrap_or(env!("CARGO_PKG_VERSION"))
    }

    pub fn resolve_paths(&mut self, directory: &Path) {
        if let Some(ref mut ca) = self.trusted_ca_file
            && ca.is_relative()
        {
            *ca = directory.join(&*ca);
        }
    }

    pub fn validate(&self) -> Result<()> {
        if self.server_addr.trim().is_empty()
            || self.server_port == 0
            || !matches!(self.role.as_str(), "teacher" | "student")
        {
            bail!("教学服务器配置无效");
        }
        if !self.legacy_login_enabled && self.oidc_issuer().is_none() {
            bail!("至少需要启用一种登录方式");
        }
        if let Some(issuer) = self.oidc_issuer() {
            validate_https_or_local_url(issuer, "OIDC Issuer 地址")?;
        }
        if let Some(update_url) = self.update_url() {
            validate_https_or_local_url(update_url, "在线更新清单地址")?;
        }
        if let Some(ref ca) = self.trusted_ca_file
            && !ca.is_file()
        {
            bail!("指定的自定义 TLS CA 证书不存在：{}", ca.display());
        }
        Ok(())
    }

    pub fn effective_client_id(&self) -> &str {
        self.oidc_client_id
            .as_deref()
            .filter(|s| !s.trim().is_empty())
            .unwrap_or_else(|| crate::oidc::default_client_id(&self.role))
    }
}

#[derive(Clone)]
pub struct Relay {
    deployment: Deployment,
    connector: TlsConnector,
}

pub struct Lane {
    pub tx: mpsc::Sender<Packet>,
    task: JoinHandle<()>,
    pub queued: Arc<std::sync::atomic::AtomicUsize>,
}

impl Drop for Lane {
    fn drop(&mut self) {
        self.task.abort();
    }
}

impl Relay {
    pub fn new(deployment: &Deployment) -> Result<Self> {
        let _ = rustls::crypto::ring::default_provider().install_default();
        let mut roots = rustls::RootCertStore::empty();
        roots.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
        if let Some(ref ca_path) = deployment.trusted_ca_file {
            for cert in rustls_pemfile::certs(&mut BufReader::new(File::open(ca_path)?)) {
                roots.add(cert?)?;
            }
        }
        Ok(Self {
            deployment: deployment.clone(),
            connector: TlsConnector::from(Arc::new(
                rustls::ClientConfig::builder()
                    .with_root_certificates(roots)
                    .with_no_client_auth(),
            )),
        })
    }

    async fn connect(&self) -> Result<TlsStream<TcpStream>> {
        let tcp = timeout(
            Duration::from_secs(8),
            TcpStream::connect((
                self.deployment.server_addr.as_str(),
                self.deployment.server_port,
            )),
        )
        .await
        .context("连接教学服务器超时")??;
        tcp.set_nodelay(true)?;
        let name = self
            .deployment
            .tls_server_name
            .as_deref()
            .unwrap_or(&self.deployment.server_addr)
            .to_owned();
        timeout(
            Duration::from_secs(8),
            self.connector
                .connect(rustls::pki_types::ServerName::try_from(name)?, tcp),
        )
        .await
        .context("教学服务器 TLS 握手超时")?
        .context("教学服务器证书验证失败")
    }

    async fn handshake(
        &self,
        kind: &str,
        meta: serde_json::Value,
        timeout_msg: &str,
        error_fallback: &str,
    ) -> Result<(String, TlsStream<TcpStream>)> {
        let mut stream = self.connect().await?;
        send(&mut stream, &Packet::new(kind, meta)).await?;
        let packet = timeout(
            Duration::from_secs(15),
            MessageReader::new(&mut stream).receive(),
        )
        .await
        .context(timeout_msg.to_owned())??;
        let meta = packet.meta()?;
        if packet.kind == "error" {
            bail!("{}", meta["message"].as_str().unwrap_or(error_fallback));
        }
        if packet.kind != "logged_in" {
            bail!("教学服务器登录响应无效");
        }
        let token = meta["session_token"]
            .as_str()
            .context("教学登录凭据缺失")?
            .to_owned();
        let ready = MessageReader::new(&mut stream).receive().await?;
        if ready.kind != "ready" {
            bail!("教学控制通道未就绪");
        }
        Ok((token, stream))
    }

    pub async fn authenticate(
        &self,
        access_token: Option<&str>,
        ticket: Option<&str>,
        course_id: Option<&str>,
    ) -> Result<(String, TlsStream<TcpStream>)> {
        let mut meta = json!({"role": self.deployment.role});
        if let Some(at) = access_token {
            meta["access_token"] = at.into();
        }
        if let Some(tk) = ticket {
            meta["ticket"] = tk.into();
        }
        if let Some(cid) = course_id.filter(|s| !s.trim().is_empty()) {
            meta["course_id"] = cid.into();
        }
        self.handshake("authenticate", meta, "KLXOI 课堂认证超时", "KLXOI 认证失败")
            .await
    }

    pub async fn login(
        &self,
        login: &str,
        password: &str,
    ) -> Result<(String, TlsStream<TcpStream>)> {
        self.handshake(
            "login",
            json!({"role": self.deployment.role, "login": login, "password": password}),
            "OJ 登录超时",
            "OJ 登录失败",
        )
        .await
    }

    pub async fn attach(&self, token: &str, channel: &str) -> Result<TlsStream<TcpStream>> {
        let mut stream = self.connect().await?;
        send(
            &mut stream,
            &Packet::new("attach", json!({"session_token":token,"channel":channel})),
        )
        .await?;
        let reply = timeout(
            Duration::from_secs(10),
            MessageReader::new(&mut stream).receive(),
        )
        .await??;
        if matches!(reply.kind.as_str(), "session_expired" | "error") {
            return Err(SessionExpired.into());
        }
        if reply.kind != "ready" {
            bail!("教学通道响应格式无效");
        }
        Ok(stream)
    }

    pub fn lane(
        stream: TlsStream<TcpStream>,
        channel: &str,
        incoming: mpsc::Sender<(String, Result<Packet, String>)>,
        mut cancel: watch::Receiver<bool>,
    ) -> Lane {
        let (tx, mut rx) =
            mpsc::channel::<Packet>(if channel.ends_with(":media") { 16 } else { 128 });
        let channel = channel.to_owned();
        let queued = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        let pending = queued.clone();
        let task = tokio::spawn(async move {
            let (reader, mut writer) = tokio::io::split(stream);
            let mut reader = MessageReader::new(reader);
            let mut heartbeat = interval(Duration::from_secs(10));
            let result = async {
                loop {
                    tokio::select! {
                        _ = async { cancel.wait_for(|stop| *stop).await.ok(); } => break,
                        packet = reader.receive() => {
                            let packet = packet?;
                            incoming.send((channel.clone(), Ok(packet))).await.map_err(|_| anyhow::anyhow!("客户端已退出"))?;
                        }
                        packet = rx.recv() => {
                            let Some(packet) = packet else { break; };
                            let size = packet.data.len();
                            let _ = pending.try_update(
                                std::sync::atomic::Ordering::Relaxed,
                                std::sync::atomic::Ordering::Relaxed,
                                |value| Some(value.saturating_sub(size)),
                            );
                            timeout(Duration::from_secs(10), send(&mut writer, &packet)).await??;
                        }
                        _ = heartbeat.tick() => {
                            timeout(Duration::from_secs(10), send(&mut writer, &Packet::new("ping", json!({})))).await??;
                        }
                    }
                }
                Ok::<_, anyhow::Error>(())
            }
            .await;
            let message = result
                .err()
                .map_or_else(|| "教学通道已关闭".into(), |error| format!("{error:#}"));
            let _ = incoming.send((channel, Err(message))).await;
        });
        Lane { tx, task, queued }
    }
}

pub fn free_port() -> Result<u16> {
    Ok(std::net::TcpListener::bind(("127.0.0.1", 0))?
        .local_addr()?
        .port())
}

#[cfg(test)]
mod tests {
    use super::Deployment;
    use std::path::PathBuf;

    fn base_deployment(issuer: Option<&str>) -> Deployment {
        Deployment {
            server_addr: "127.0.0.1".into(),
            server_port: 5303,
            trusted_ca_file: None,
            tls_server_name: None,
            oidc_issuer: issuer.map(str::to_owned),
            oidc_client_id: None,
            legacy_login_enabled: true,
            update_url: None,
            app_version: None,
            role: "teacher".into(),
        }
    }

    #[test]
    fn deployment_supports_both_legacy_and_oidc_configs() {
        let legacy = base_deployment(None);
        assert!(legacy.validate().is_ok());
        assert_eq!(legacy.oidc_issuer(), None);
        assert!(legacy.legacy_login_enabled);

        let oidc = base_deployment(Some("https://oj.example.com"));
        assert!(oidc.validate().is_ok());
        assert_eq!(oidc.oidc_issuer(), Some("https://oj.example.com"));

        assert!(base_deployment(Some("http://oj.example.com")).validate().is_err());
        assert!(base_deployment(Some("http://127.0.0.1:8080")).validate().is_ok());

        let mut no_auth = base_deployment(None);
        no_auth.legacy_login_enabled = false;
        assert!(no_auth.validate().is_err());

        let mut with_update = base_deployment(Some("https://dev.klxoi.com"));
        with_update.update_url = Some("https://classroom.klxoi.com/updates/latest.json".into());
        with_update.app_version = Some("1.0.0".into());
        assert!(with_update.validate().is_ok());
        assert_eq!(with_update.app_version(), "1.0.0");

        with_update.update_url = Some("http://insecure.example.com/latest.json".into());
        assert!(with_update.validate().is_err());
    }

    #[test]
    fn deployment_deserializes_legacy_fields_and_resolves_ca_paths() {
        let dir = std::env::temp_dir().join(format!(
            "cb-relay-test-{}-{}",
            std::process::id(),
            super::free_port().unwrap()
        ));
        std::fs::create_dir_all(&dir).unwrap();

        let legacy_json = serde_json::json!({
            "server_addr": "relay.example.com",
            "server_port": 5303,
            "trusted_ca_file": "relay-ca.pem",
            "tls_server_name": "relay.example.com",
            "veyon_server_path": "veyon-server.exe",
            "max_students": 50,
            "teacher_key": "deprecated-legacy-field"
        });
        let mut dep: Deployment = serde_json::from_value(legacy_json).unwrap();
        dep.role = "student".into();
        dep.resolve_paths(&dir);
        assert_eq!(dep.trusted_ca_file, Some(dir.join("relay-ca.pem")));
        assert_eq!(dep.oidc_issuer(), None);
        assert!(dep.validate().is_err());

        std::fs::write(dir.join("relay-ca.pem"), b"dummy-ca").unwrap();
        assert!(dep.validate().is_ok());

        let abs_ca = dir.join("abs-ca.pem");
        std::fs::write(&abs_ca, b"abs-ca").unwrap();
        let oidc_json = serde_json::json!({
            "server_addr": "relay.example.com",
            "server_port": 5303,
            "trusted_ca_file": abs_ca,
            "oidc_issuer": " https://oj.example.com/ "
        });
        let mut oidc_dep: Deployment = serde_json::from_value(oidc_json).unwrap();
        oidc_dep.role = "teacher".into();
        oidc_dep.resolve_paths(&PathBuf::from("/unused"));
        assert_eq!(oidc_dep.trusted_ca_file, Some(abs_ca));
        assert_eq!(oidc_dep.oidc_issuer(), Some("https://oj.example.com/"));
        assert!(oidc_dep.validate().is_ok());

        let _ = std::fs::remove_dir_all(&dir);
    }
}
