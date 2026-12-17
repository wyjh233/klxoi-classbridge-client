use anyhow::{Context, Result, bail};
use base64::{Engine as _, engine::general_purpose::URL_SAFE_NO_PAD};
use rand::{RngExt, rand_core::UnwrapErr, rngs::SysRng};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    fs::File,
    io::BufReader,
    path::{Path, PathBuf},
    sync::Arc,
    time::Duration,
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::TcpListener,
    sync::watch,
    time::timeout,
};
use tokio_rustls::rustls;
use url::Url;

const CALLBACK_TIMEOUT: Duration = Duration::from_secs(180);

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SavedSession {
    pub issuer: String,
    pub client_id: String,
    pub refresh_token: String,
}

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct SavedLegacyCredentials {
    pub login: String,
    pub password: String,
}

#[derive(Debug, Deserialize)]
pub struct TokenResponse {
    pub access_token: String,
    #[serde(default)]
    pub refresh_token: Option<String>,
    #[serde(default)]
    pub expires_in: Option<u64>,
}

#[derive(Debug, Deserialize)]
struct OAuthErrorReply {
    error: Option<String>,
    error_description: Option<String>,
}

pub fn default_client_id(role: &str) -> &'static str {
    if role == "teacher" {
        "classbridge-teacher"
    } else {
        "classbridge-student"
    }
}

pub fn build_http_client(trusted_ca_file: Option<&Path>) -> Result<reqwest::Client> {
    let _ = rustls::crypto::ring::default_provider().install_default();
    let mut roots = rustls::RootCertStore::empty();
    roots.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    if let Some(ca_path) = trusted_ca_file
        && ca_path.is_file()
    {
        for cert in rustls_pemfile::certs(&mut BufReader::new(File::open(ca_path)?)) {
            roots.add(cert?)?;
        }
    }
    let tls_config = rustls::ClientConfig::builder()
        .with_root_certificates(Arc::new(roots))
        .with_no_client_auth();
    Ok(reqwest::Client::builder()
        .timeout(Duration::from_secs(15))
        .redirect(reqwest::redirect::Policy::none())
        .use_preconfigured_tls(tls_config)
        .build()?)
}

fn random_urlsafe(len_bytes: usize) -> String {
    let mut buf = vec![0u8; len_bytes];
    for chunk in buf.chunks_mut(32) {
        let rnd = UnwrapErr(SysRng).random::<[u8; 32]>();
        chunk.copy_from_slice(&rnd[..chunk.len()]);
    }
    URL_SAFE_NO_PAD.encode(buf)
}

pub struct PendingLogin {
    pub auth_url: String,
    pub redirect_uri: String,
    pub code_verifier: String,
    pub state: String,
    pub client_id: String,
    pub issuer: String,
    listener: TcpListener,
}

pub async fn prepare_loopback_login(issuer: &str, client_id: &str) -> Result<PendingLogin> {
    let parsed = Url::parse(issuer.trim_end_matches('/'))?;
    let is_local = matches!(parsed.host_str(), Some("localhost" | "127.0.0.1" | "[::1]"));
    if parsed.scheme() != "https" && !(parsed.scheme() == "http" && is_local) {
        bail!("OIDC Issuer 须为 HTTPS 或本地回环地址");
    }

    let listener = TcpListener::bind(("127.0.0.1", 0)).await?;
    let port = listener.local_addr()?.port();
    let redirect_uri = format!("http://127.0.0.1:{port}/callback");
    let code_verifier = random_urlsafe(48); // 64 个 base64url 字符，满足 RFC 7636 43..=128
    let challenge = URL_SAFE_NO_PAD.encode(Sha256::digest(code_verifier.as_bytes()));
    let state = random_urlsafe(24);

    let mut auth_url = Url::parse(&format!("{}/oauth/authorize", issuer.trim_end_matches('/')))?;
    {
        let mut q = auth_url.query_pairs_mut();
        q.append_pair("client_id", client_id);
        q.append_pair("response_type", "code");
        q.append_pair("redirect_uri", &redirect_uri);
        q.append_pair("scope", "openid profile roles offline_access");
        q.append_pair("code_challenge", &challenge);
        q.append_pair("code_challenge_method", "S256");
        q.append_pair("state", &state);
    }

    Ok(PendingLogin {
        auth_url: auth_url.into(),
        redirect_uri,
        code_verifier,
        state,
        client_id: client_id.to_owned(),
        issuer: issuer.trim_end_matches('/').to_owned(),
        listener,
    })
}

fn escape_html(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    for ch in raw.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&#39;"),
            _ => out.push(ch),
        }
    }
    out
}

fn html_page(title: &str, body: &str) -> Vec<u8> {
    let title = escape_html(title);
    let body = escape_html(body);
    let html = format!(
        "<!doctype html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">\
         <title>{title}</title><style>body{{font-family:system-ui,sans-serif;\
         display:grid;place-items:center;min-height:100vh;margin:0;background:#f8fafc;color:#0f172a;}}\
         .card{{background:#fff;border:1px solid #e2e8f0;border-radius:16px;padding:28px 32px;\
         max-width:420px;text-align:center;box-shadow:0 8px 30px rgba(15,23,42,.08);}}</style></head>\
         <body><div class=\"card\"><h2>{title}</h2><p>{body}</p></div></body></html>"
    );
    format!(
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{html}",
        html.len()
    )
    .into_bytes()
}

pub async fn finish_loopback_login(
    http: &reqwest::Client,
    pending: PendingLogin,
    mut cancel: watch::Receiver<bool>,
) -> Result<TokenResponse> {
    let code = timeout(CALLBACK_TIMEOUT, async {
        loop {
            tokio::select! {
                _ = async { cancel.wait_for(|v| *v).await.ok(); } => {
                    bail!("已取消浏览器登录");
                }
                accepted = pending.listener.accept() => {
                    let (mut stream, _) = accepted?;
                    let mut buf = vec![0u8; 8192];
                    let n = match timeout(Duration::from_secs(3), stream.read(&mut buf)).await {
                        Ok(Ok(n)) if n > 0 => n,
                        _ => continue,
                    };
                    let req = String::from_utf8_lossy(&buf[..n]);
                    let first_line = req.lines().next().unwrap_or("");
                    let path = first_line.split_whitespace().nth(1).unwrap_or("/");
                    let Ok(url) = Url::parse(&format!("http://127.0.0.1{path}")) else {
                        continue;
                    };
                    if url.path() != "/callback" {
                        let _ = stream.write_all(b"HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n").await;
                        continue;
                    }
                    let mut got_code = None;
                    let mut got_state = None;
                    let mut got_err = None;
                    let mut got_desc = None;
                    for (k, v) in url.query_pairs() {
                        match k.as_ref() {
                            "code" => got_code = Some(v.into_owned()),
                            "state" => got_state = Some(v.into_owned()),
                            "error" => got_err = Some(v.into_owned()),
                            "error_description" => got_desc = Some(v.into_owned()),
                            _ => {}
                        }
                    }
                    if let Some(err) = got_err {
                        let msg = got_desc.unwrap_or(err);
                        let _ = stream
                            .write_all(&html_page("登录未完成", &format!("授权被拒绝：{msg}")))
                            .await;
                        bail!("KLXOI 登录失败：{msg}");
                    }
                    if got_state.as_deref() != Some(&pending.state) {
                        let _ = stream
                            .write_all(&html_page("状态校验失败", "登录状态参数不匹配，请回到桌面端重试。"))
                            .await;
                        continue;
                    }
                    if let Some(code) = got_code {
                        let _ = stream
                            .write_all(&html_page("登录成功", "考拉熊电子教室已完成 KLXOI 账号授权，您现在可以关闭此标签页返回客户端。"))
                            .await;
                        return Ok(code);
                    }
                    let _ = stream
                        .write_all(&html_page("缺少授权码", "未收到有效的授权码，请重试。"))
                        .await;
                }
            }
        }
    })
    .await
    .context("等待浏览器完成 KLXOI 登录超时，请重试")??;

    exchange_form(
        http,
        &format!("{}/oauth/token", pending.issuer),
        &[
            ("grant_type", "authorization_code"),
            ("client_id", &pending.client_id),
            ("code", &code),
            ("redirect_uri", &pending.redirect_uri),
            ("code_verifier", &pending.code_verifier),
        ],
    )
    .await
}

pub async fn refresh_tokens(
    http: &reqwest::Client,
    issuer: &str,
    client_id: &str,
    refresh_token: &str,
) -> Result<TokenResponse> {
    exchange_form(
        http,
        &format!("{}/oauth/token", issuer.trim_end_matches('/')),
        &[
            ("grant_type", "refresh_token"),
            ("client_id", client_id),
            ("refresh_token", refresh_token),
        ],
    )
    .await
}

pub async fn revoke_token(
    http: &reqwest::Client,
    issuer: &str,
    client_id: &str,
    token: &str,
) -> Result<()> {
    let body = {
        let mut ser = url::form_urlencoded::Serializer::new(String::new());
        ser.append_pair("client_id", client_id);
        ser.append_pair("token", token);
        ser.finish()
    };
    let _ = http
        .post(format!("{}/oauth/revoke", issuer.trim_end_matches('/')))
        .header("content-type", "application/x-www-form-urlencoded")
        .body(body)
        .send()
        .await;
    Ok(())
}

async fn exchange_form(
    http: &reqwest::Client,
    endpoint: &str,
    params: &[(&str, &str)],
) -> Result<TokenResponse> {
    let body = {
        let mut ser = url::form_urlencoded::Serializer::new(String::new());
        for (k, v) in params {
            ser.append_pair(k, v);
        }
        ser.finish()
    };
    let resp = http
        .post(endpoint)
        .header("content-type", "application/x-www-form-urlencoded")
        .body(body)
        .send()
        .await
        .context("无法连接 KLXOI 认证服务器")?;
    let status = resp.status();
    let bytes = resp.bytes().await.context("读取 KLXOI 令牌响应失败")?;
    if !status.is_success() {
        let msg = serde_json::from_slice::<OAuthErrorReply>(&bytes)
            .ok()
            .and_then(|e| e.error_description.or(e.error))
            .unwrap_or_else(|| format!("KLXOI 登录失败（HTTP {}）", status.as_u16()));
        bail!("{msg}");
    }
    serde_json::from_slice(&bytes).context("KLXOI 令牌响应格式无效")
}

fn state_file_path(prefix: &str, role: &str) -> Result<PathBuf> {
    #[cfg(windows)]
    {
        let base = std::env::var_os("LOCALAPPDATA")
            .or_else(|| std::env::var_os("APPDATA"))
            .context("无法定位用户本地应用数据目录")?;
        let dir = PathBuf::from(base).join("KoalaTeaching");
        std::fs::create_dir_all(&dir)?;
        return Ok(dir.join(format!("{prefix}-{role}.bin")));
    }
    #[cfg(not(windows))]
    {
        let base = std::env::var_os("XDG_STATE_HOME")
            .map(PathBuf::from)
            .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/state")))
            .context("无法定位用户状态目录")?;
        let dir = base.join("KoalaTeaching");
        std::fs::create_dir_all(&dir)?;
        Ok(dir.join(format!("{prefix}-{role}.json")))
    }
}

fn storage_path(role: &str) -> Result<PathBuf> {
    state_file_path("sso", role)
}

fn legacy_credentials_path(role: &str) -> Result<PathBuf> {
    state_file_path("legacy-cred", role)
}

pub fn has_saved_session(role: &str) -> bool {
    storage_path(role).is_ok_and(|p| p.is_file())
}

pub fn clear_saved_session_at(path: &Path) {
    let _ = std::fs::remove_file(path);
}

pub fn clear_saved_session(role: &str) {
    if let Ok(path) = storage_path(role) {
        clear_saved_session_at(&path);
    }
}

fn save_sealed_json_at<T: Serialize>(path: &Path, value: &T) -> Result<()> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let plain = serde_json::to_vec(value)?;
    let encoded = seal_bytes(&plain)?;
    let tmp = path.with_extension("tmp");
    #[cfg(unix)]
    {
        use std::io::Write;
        use std::os::unix::fs::OpenOptionsExt;
        let mut f = std::fs::OpenOptions::new()
            .create(true)
            .write(true)
            .truncate(true)
            .mode(0o600)
            .open(&tmp)?;
        f.write_all(&encoded)?;
        f.sync_all()?;
    }
    #[cfg(not(unix))]
    {
        std::fs::write(&tmp, &encoded)?;
    }
    std::fs::rename(&tmp, path)?;
    Ok(())
}

fn load_sealed_json_at<T: serde::de::DeserializeOwned>(path: &Path) -> Option<T> {
    let raw = std::fs::read(path).ok()?;
    let plain = unseal_bytes(&raw).ok()?;
    serde_json::from_slice(&plain).ok()
}

pub fn save_session_at(path: &Path, session: &SavedSession) -> Result<()> {
    save_sealed_json_at(path, session)
}

pub fn save_session(role: &str, session: &SavedSession) -> Result<()> {
    let path = storage_path(role)?;
    save_session_at(&path, session)
}

pub fn load_session_at(path: &Path) -> Option<SavedSession> {
    load_sealed_json_at(path)
}

pub fn load_session(role: &str) -> Option<SavedSession> {
    let path = storage_path(role).ok()?;
    load_session_at(&path)
}

pub fn clear_legacy_credentials_at(path: &Path) {
    let _ = std::fs::remove_file(path);
}

pub fn clear_legacy_credentials(role: &str) {
    if let Ok(path) = legacy_credentials_path(role) {
        clear_legacy_credentials_at(&path);
    }
}

pub fn save_legacy_credentials_at(path: &Path, cred: &SavedLegacyCredentials) -> Result<()> {
    if cred.login.trim().is_empty() || cred.password.is_empty() {
        bail!("无法保存空的账号或密码");
    }
    save_sealed_json_at(path, cred)
}

pub fn save_legacy_credentials(role: &str, cred: &SavedLegacyCredentials) -> Result<()> {
    let path = legacy_credentials_path(role)?;
    save_legacy_credentials_at(&path, cred)
}

pub fn load_legacy_credentials_at(path: &Path) -> Option<SavedLegacyCredentials> {
    load_sealed_json_at::<SavedLegacyCredentials>(path)
        .filter(|c| !c.login.trim().is_empty() && !c.password.is_empty())
}

pub fn load_legacy_credentials(role: &str) -> Option<SavedLegacyCredentials> {
    let path = legacy_credentials_path(role).ok()?;
    load_legacy_credentials_at(&path)
}

#[cfg(windows)]
fn seal_bytes(plain: &[u8]) -> Result<Vec<u8>> {
    dpapi_transform(plain, true)
}

#[cfg(windows)]
fn unseal_bytes(cipher: &[u8]) -> Result<Vec<u8>> {
    dpapi_transform(cipher, false)
}

#[cfg(windows)]
fn dpapi_transform(input: &[u8], protect: bool) -> Result<Vec<u8>> {
    #[repr(C)]
    struct CryptoApiBlob {
        cb_data: u32,
        pb_data: *mut u8,
    }
    unsafe extern "system" {
        fn CryptProtectData(
            p_data_in: *const CryptoApiBlob,
            sz_data_descr: *const u16,
            p_optional_entropy: *const CryptoApiBlob,
            pv_reserved: *mut core::ffi::c_void,
            p_prompt_struct: *mut core::ffi::c_void,
            dw_flags: u32,
            p_data_out: *mut CryptoApiBlob,
        ) -> i32;
        fn CryptUnprotectData(
            p_data_in: *const CryptoApiBlob,
            ppsz_data_descr: *mut *mut u16,
            p_optional_entropy: *const CryptoApiBlob,
            pv_reserved: *mut core::ffi::c_void,
            p_prompt_struct: *mut core::ffi::c_void,
            dw_flags: u32,
            p_data_out: *mut CryptoApiBlob,
        ) -> i32;
        fn LocalFree(h_mem: *mut core::ffi::c_void) -> *mut core::ffi::c_void;
    }

    const CRYPTPROTECT_UI_FORBIDDEN: u32 = 0x1;
    let in_blob = CryptoApiBlob {
        cb_data: u32::try_from(input.len()).context("凭据数据过长")?,
        pb_data: input.as_ptr() as *mut u8,
    };
    let mut out_blob = CryptoApiBlob {
        cb_data: 0,
        pb_data: std::ptr::null_mut(),
    };
    let ok = unsafe {
        if protect {
            CryptProtectData(
                &in_blob,
                std::ptr::null(),
                std::ptr::null(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                CRYPTPROTECT_UI_FORBIDDEN,
                &mut out_blob,
            )
        } else {
            CryptUnprotectData(
                &in_blob,
                std::ptr::null_mut(),
                std::ptr::null(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                CRYPTPROTECT_UI_FORBIDDEN,
                &mut out_blob,
            )
        }
    };
    if ok == 0 || out_blob.pb_data.is_null() {
        bail!("Windows DPAPI 凭据加解密失败");
    }
    let slice = unsafe { std::slice::from_raw_parts(out_blob.pb_data, out_blob.cb_data as usize) };
    let result = slice.to_vec();
    unsafe {
        LocalFree(out_blob.pb_data.cast());
    }
    Ok(result)
}

#[cfg(not(windows))]
fn seal_bytes(plain: &[u8]) -> Result<Vec<u8>> {
    Ok(plain.to_vec())
}

#[cfg(not(windows))]
fn unseal_bytes(cipher: &[u8]) -> Result<Vec<u8>> {
    Ok(cipher.to_vec())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn callback_html_escapes_error_descriptions() {
        let bytes = html_page("登录<未>完成", "原因：<script>alert('xss')</script> & \"quote\"");
        let text = String::from_utf8(bytes).unwrap();
        assert!(!text.contains("<script>"));
        assert!(text.contains("&lt;script&gt;alert(&#39;xss&#39;)&lt;/script&gt; &amp; &quot;quote&quot;"));
        assert!(text.contains("登录&lt;未&gt;完成"));
    }

    #[test]
    fn saved_session_roundtrip_and_clear() {
        let dir = std::env::temp_dir().join(format!("cb-oidc-sess-{}", std::process::id()));
        let file = dir.join("sso-teacher.json");
        clear_saved_session_at(&file);
        assert!(load_session_at(&file).is_none());

        let sess = SavedSession {
            issuer: "https://oj.example.com".into(),
            client_id: "classbridge-teacher".into(),
            refresh_token: "rt-secret-1".into(),
        };
        save_session_at(&file, &sess).unwrap();
        let loaded = load_session_at(&file).unwrap();
        assert_eq!(loaded.issuer, sess.issuer);
        assert_eq!(loaded.client_id, sess.client_id);
        assert_eq!(loaded.refresh_token, sess.refresh_token);

        clear_saved_session_at(&file);
        assert!(load_session_at(&file).is_none());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn saved_legacy_credentials_roundtrip_and_clear() {
        let dir = std::env::temp_dir().join(format!("cb-legacy-cred-{}", std::process::id()));
        let file = dir.join("legacy-cred-student.json");
        clear_legacy_credentials_at(&file);
        assert!(load_legacy_credentials_at(&file).is_none());

        // 空密码或空账号禁止写入与读取
        let empty_pwd = SavedLegacyCredentials {
            login: "stu1".into(),
            password: String::new(),
        };
        assert!(save_legacy_credentials_at(&file, &empty_pwd).is_err());
        save_sealed_json_at(&file, &empty_pwd).unwrap();
        assert!(load_legacy_credentials_at(&file).is_none());

        let cred = SavedLegacyCredentials {
            login: "stu1".into(),
            password: "secret-password-123".into(),
        };
        save_legacy_credentials_at(&file, &cred).unwrap();
        let loaded = load_legacy_credentials_at(&file).unwrap();
        assert_eq!(loaded, cred);

        clear_legacy_credentials_at(&file);
        assert!(load_legacy_credentials_at(&file).is_none());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[tokio::test]
    async fn loopback_login_validates_state_escapes_errors_and_exchanges_pkce_code() {
        let _ = rustls::crypto::ring::default_provider().install_default();
        let token_listener = TcpListener::bind(("127.0.0.1", 0)).await.unwrap();
        let token_addr = token_listener.local_addr().unwrap();
        let issuer = format!("http://{token_addr}");

        let (req_tx, mut req_rx) = tokio::sync::mpsc::channel::<String>(4);
        let token_server = tokio::spawn(async move {
            for idx in 0..2 {
                let (mut sock, _) = token_listener.accept().await.unwrap();
                let mut raw = Vec::new();
                let mut tmp = [0u8; 2048];
                let header_end = loop {
                    let n = sock.read(&mut tmp).await.unwrap();
                    assert!(n > 0);
                    raw.extend_from_slice(&tmp[..n]);
                    if let Some(pos) = raw.windows(4).position(|w| w == b"\r\n\r\n") {
                        break pos + 4;
                    }
                };
                let head_str = String::from_utf8_lossy(&raw[..header_end]).into_owned();
                let content_len = head_str
                    .lines()
                    .find_map(|l| {
                        let (k, v) = l.split_once(':')?;
                        k.eq_ignore_ascii_case("content-length")
                            .then(|| v.trim().parse::<usize>().ok())
                            .flatten()
                    })
                    .unwrap_or(0);
                while raw.len() < header_end + content_len {
                    let n = sock.read(&mut tmp).await.unwrap();
                    assert!(n > 0);
                    raw.extend_from_slice(&tmp[..n]);
                }
                let body =
                    String::from_utf8_lossy(&raw[header_end..header_end + content_len]).into_owned();
                let _ = req_tx.send(body).await;
                let reply = if idx == 0 {
                    serde_json::json!({
                        "access_token": "at-pkce-1",
                        "refresh_token": "rt-pkce-1",
                        "expires_in": 3600
                    })
                } else {
                    serde_json::json!({
                        "access_token": "at-refreshed-2",
                        "refresh_token": "rt-refreshed-2",
                        "expires_in": 1800
                    })
                }
                .to_string();
                let head = format!(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                    reply.len()
                );
                sock.write_all(head.as_bytes()).await.unwrap();
                sock.write_all(reply.as_bytes()).await.unwrap();
            }
        });

        let http = reqwest::Client::builder().no_proxy().build().unwrap();
        let pending = prepare_loopback_login(&issuer, "classbridge-teacher")
            .await
            .unwrap();
        let parsed_auth = Url::parse(&pending.auth_url).unwrap();
        let auth_pairs: std::collections::HashMap<String, String> = parsed_auth
            .query_pairs()
            .map(|(k, v)| (k.into_owned(), v.into_owned()))
            .collect();
        assert_eq!(auth_pairs["code_challenge_method"], "S256");
        let expected_challenge =
            URL_SAFE_NO_PAD.encode(Sha256::digest(pending.code_verifier.as_bytes()));
        assert_eq!(auth_pairs["code_challenge"], expected_challenge);

        let redirect_uri = pending.redirect_uri.clone();
        let expected_state = pending.state.clone();
        let (_cancel_tx, cancel_rx) = watch::channel(false);
        let login_task = tokio::spawn({
            let http = http.clone();
            async move { finish_loopback_login(&http, pending, cancel_rx).await }
        });

        // 1. 先发送错误的 state，应返回状态校验失败页面且不结束登录
        let bad_resp = http
            .get(format!("{redirect_uri}?code=bad&state=wrong-state"))
            .send()
            .await
            .unwrap()
            .text()
            .await
            .unwrap();
        assert!(bad_resp.contains("状态校验失败"));

        // 2. 再发送正确 state + code，完成 PKCE 换券
        let ok_resp = http
            .get(format!("{redirect_uri}?code=auth-code-123&state={expected_state}"))
            .send()
            .await
            .unwrap()
            .text()
            .await
            .unwrap();
        assert!(ok_resp.contains("考拉熊电子教室"));

        let tok = login_task.await.unwrap().unwrap();
        assert_eq!(tok.access_token, "at-pkce-1");
        assert_eq!(tok.refresh_token.as_deref(), Some("rt-pkce-1"));

        let auth_form_raw = req_rx.recv().await.unwrap();
        let auth_form: std::collections::HashMap<String, String> =
            url::form_urlencoded::parse(auth_form_raw.as_bytes())
                .map(|(k, v)| (k.into_owned(), v.into_owned()))
                .collect();
        assert_eq!(auth_form["grant_type"], "authorization_code");
        assert_eq!(auth_form["code"], "auth-code-123");
        let verifier_hash = URL_SAFE_NO_PAD.encode(Sha256::digest(auth_form["code_verifier"].as_bytes()));
        assert_eq!(verifier_hash, expected_challenge);

        // 3. 测试 OAuth error_description HTML 转义和错误传播
        let pending_err = prepare_loopback_login(&issuer, "classbridge-student")
            .await
            .unwrap();
        let err_redirect = pending_err.redirect_uri.clone();
        let (_cancel2_tx, cancel2_rx) = watch::channel(false);
        let err_task = tokio::spawn({
            let http = http.clone();
            async move { finish_loopback_login(&http, pending_err, cancel2_rx).await }
        });
        let err_html = http
            .get(format!(
                "{err_redirect}?error=access_denied&error_description=%3Cscript%3Ealert(1)%3C/script%3E"
            ))
            .send()
            .await
            .unwrap()
            .text()
            .await
            .unwrap();
        assert!(!err_html.contains("<script>"));
        assert!(err_html.contains("&lt;script&gt;alert(1)&lt;/script&gt;"));
        let login_err = err_task.await.unwrap().unwrap_err();
        assert!(login_err.to_string().contains("KLXOI 登录失败"));

        // 4. 测试 refresh_token 刷新
        let refreshed = refresh_tokens(&http, &issuer, "classbridge-teacher", "rt-pkce-1")
            .await
            .unwrap();
        assert_eq!(refreshed.access_token, "at-refreshed-2");
        assert_eq!(refreshed.refresh_token.as_deref(), Some("rt-refreshed-2"));
        let refresh_form_raw = req_rx.recv().await.unwrap();
        let refresh_form: std::collections::HashMap<String, String> =
            url::form_urlencoded::parse(refresh_form_raw.as_bytes())
                .map(|(k, v)| (k.into_owned(), v.into_owned()))
                .collect();
        assert_eq!(refresh_form["grant_type"], "refresh_token");
        assert_eq!(refresh_form["refresh_token"], "rt-pkce-1");

        token_server.await.unwrap();
    }
}
