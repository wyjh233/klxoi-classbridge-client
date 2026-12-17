use crate::relay::validate_https_or_local_url;
use anyhow::{Context, Result, bail};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    cmp::Ordering,
    fs::File,
    io::{BufReader, BufWriter, Read, Write},
    path::{Path, PathBuf},
    sync::Arc,
    time::Duration,
};
use tokio::time::timeout;
use tokio_rustls::rustls;
use url::Url;

const MAX_MANIFEST_BYTES: usize = 256 * 1024;
const MAX_INSTALLER_BYTES: u64 = 300 * 1024 * 1024;
const CHECK_TIMEOUT: Duration = Duration::from_secs(15);
const CHUNK_TIMEOUT: Duration = Duration::from_secs(30);
const DOWNLOAD_TIMEOUT: Duration = Duration::from_secs(600);

#[derive(Clone, Debug, Serialize)]
pub struct UpdateState {
    pub status: String,
    pub current_version: String,
    pub latest_version: String,
    pub release_notes: String,
    pub downloaded_bytes: u64,
    pub total_bytes: u64,
    pub installer_path: String,
    pub error: String,
}

impl UpdateState {
    pub fn idle(current_version: &str) -> Self {
        Self {
            status: "idle".into(),
            current_version: current_version.to_owned(),
            latest_version: String::new(),
            release_notes: String::new(),
            downloaded_bytes: 0,
            total_bytes: 0,
            installer_path: String::new(),
            error: String::new(),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PendingUpdate {
    pub version: String,
    pub notes: String,
    pub filename: String,
    pub url: String,
    pub sha256: String,
    pub size: u64,
}

#[derive(Deserialize)]
struct ReleaseAsset {
    filename: String,
    url: String,
    sha256: String,
    size: u64,
}

#[derive(Deserialize)]
struct ReleaseManifest {
    version: String,
    #[serde(default)]
    notes: String,
    teacher: Option<ReleaseAsset>,
    student: Option<ReleaseAsset>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct SemVer {
    major: u64,
    minor: u64,
    patch: u64,
    pre: Vec<PreIdent>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum PreIdent {
    Num(u64),
    Alpha(String),
}

impl Ord for PreIdent {
    fn cmp(&self, other: &Self) -> Ordering {
        match (self, other) {
            (Self::Num(a), Self::Num(b)) => a.cmp(b),
            (Self::Num(_), Self::Alpha(_)) => Ordering::Less,
            (Self::Alpha(_), Self::Num(_)) => Ordering::Greater,
            (Self::Alpha(a), Self::Alpha(b)) => a.cmp(b),
        }
    }
}

impl PartialOrd for PreIdent {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}

impl Ord for SemVer {
    fn cmp(&self, other: &Self) -> Ordering {
        (self.major, self.minor, self.patch)
            .cmp(&(other.major, other.minor, other.patch))
            .then_with(|| match (self.pre.is_empty(), other.pre.is_empty()) {
                (true, true) => Ordering::Equal,
                (true, false) => Ordering::Greater,
                (false, true) => Ordering::Less,
                (false, false) => self.pre.cmp(&other.pre),
            })
    }
}

impl PartialOrd for SemVer {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}

impl SemVer {
    fn parse(raw: &str) -> Option<Self> {
        let stripped = raw.trim().strip_prefix(['v', 'V']).unwrap_or(raw.trim());
        let without_build = stripped.split_once('+').map_or(stripped, |(a, _)| a);
        let (core, pre_raw) = without_build
            .split_once('-')
            .map_or((without_build, None), |(c, p)| (c, Some(p)));
        let mut nums = core.split('.');
        let major = parse_numeric_segment(nums.next()?)?;
        let minor = parse_numeric_segment(nums.next()?)?;
        let patch = parse_numeric_segment(nums.next()?)?;
        if nums.next().is_some() {
            return None;
        }
        let mut pre = Vec::new();
        if let Some(p) = pre_raw {
            if p.is_empty() {
                return None;
            }
            for seg in p.split('.') {
                if seg.is_empty() || !seg.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') {
                    return None;
                }
                if seg.bytes().all(|b| b.is_ascii_digit()) {
                    pre.push(PreIdent::Num(parse_numeric_segment(seg)?));
                } else {
                    pre.push(PreIdent::Alpha(seg.to_owned()));
                }
            }
        }
        Some(Self {
            major,
            minor,
            patch,
            pre,
        })
    }
}

fn parse_numeric_segment(seg: &str) -> Option<u64> {
    if seg.is_empty()
        || !seg.bytes().all(|b| b.is_ascii_digit())
        || (seg.len() > 1 && seg.starts_with('0'))
    {
        return None;
    }
    seg.parse::<u64>().ok()
}

pub fn is_newer_version(current: &str, remote: &str) -> Result<bool> {
    let remote_ver = SemVer::parse(remote).context("更新清单中的版本号格式无效")?;
    match SemVer::parse(current) {
        Some(cur_ver) => Ok(remote_ver > cur_ver),
        // 旧版基于提交短哈希打包的客户端无 SemVer 版本，允许直接升级到正式 SemVer 版本
        None => Ok(true),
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
        .connect_timeout(Duration::from_secs(15))
        .redirect(reqwest::redirect::Policy::none())
        .use_preconfigured_tls(tls_config)
        .build()?)
}

fn same_origin(a: &Url, b: &Url) -> bool {
    a.scheme() == b.scheme()
        && a.host_str() == b.host_str()
        && a.port_or_known_default() == b.port_or_known_default()
}

fn valid_filename(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= 128
        && !name.contains("..")
        && name.ends_with(".exe")
        && name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b'.'))
}

fn normalize_sha256(raw: &str) -> Result<String> {
    let normalized = raw.trim().to_ascii_lowercase();
    if normalized.len() != 64 || !normalized.bytes().all(|b| b.is_ascii_hexdigit()) {
        bail!("更新安装包校验和格式无效");
    }
    Ok(normalized)
}

pub fn updates_dir() -> PathBuf {
    #[cfg(target_os = "windows")]
    if let Some(local) = std::env::var_os("LOCALAPPDATA")
        && !local.is_empty()
    {
        return PathBuf::from(local)
            .join("KoalaTeaching")
            .join("updates");
    }
    std::env::temp_dir().join("KoalaTeaching-updates")
}

fn parse_cached_installer_version(name: &str) -> Option<&str> {
    let rest = name
        .strip_prefix("koala-teaching-teacher-")
        .or_else(|| name.strip_prefix("koala-teaching-student-"))?;
    rest.strip_suffix("-setup.exe")
}

pub fn cleanup_stale_files_in(dir: &Path, current_version: &str) {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if !path.is_file() {
            continue;
        }
        let Some(name) = path.file_name().and_then(|n| n.to_str()) else {
            continue;
        };
        let is_temp = path
            .extension()
            .and_then(|e| e.to_str())
            .is_some_and(|e| matches!(e, "part" | "tmp"));
        let is_obsolete_installer = parse_cached_installer_version(name)
            .is_some_and(|ver| matches!(is_newer_version(current_version, ver), Ok(false)));
        if is_temp || is_obsolete_installer {
            let _ = std::fs::remove_file(path);
        }
    }
}

pub fn cleanup_stale_files(current_version: &str) {
    cleanup_stale_files_in(&updates_dir(), current_version);
}

fn format_sha256_hex(digest: &[u8]) -> String {
    let mut hex = String::with_capacity(digest.len() * 2);
    for b in digest {
        use std::fmt::Write;
        let _ = write!(&mut hex, "{b:02x}");
    }
    hex
}

fn file_matches_expected(path: &Path, expected_size: u64, expected_sha256: &str) -> bool {
    let Ok(meta) = std::fs::metadata(path) else {
        return false;
    };
    if !meta.is_file() || meta.len() != expected_size {
        return false;
    }
    let Ok(file) = File::open(path) else {
        return false;
    };
    let mut reader = BufReader::new(file);
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 64 * 1024];
    loop {
        match reader.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => hasher.update(&buf[..n]),
            Err(_) => return false,
        }
    }
    format_sha256_hex(&hasher.finalize()) == expected_sha256
}

pub async fn check_for_update(
    http: &reqwest::Client,
    manifest_url: &str,
    current_version: &str,
    role: &str,
) -> Result<Option<PendingUpdate>> {
    if !matches!(role, "teacher" | "student") {
        bail!("客户端角色无效");
    }
    let manifest_parsed = validate_https_or_local_url(manifest_url, "在线更新清单地址")?;
    let mut response = http
        .get(manifest_parsed.clone())
        .timeout(CHECK_TIMEOUT)
        .send()
        .await
        .context("无法连接在线更新服务器")?;
    if !response.status().is_success() {
        bail!("获取更新清单失败（HTTP {}）", response.status().as_u16());
    }
    let mut body = Vec::new();
    while let Some(chunk) = timeout(CHECK_TIMEOUT, response.chunk())
        .await
        .context("读取更新清单超时")?
        .context("读取更新清单失败")?
    {
        if body.len() + chunk.len() > MAX_MANIFEST_BYTES {
            bail!("更新清单体积过大");
        }
        body.extend_from_slice(&chunk);
    }
    let manifest: ReleaseManifest =
        serde_json::from_slice(&body).context("更新清单 JSON 格式无效")?;
    if !is_newer_version(current_version, &manifest.version)? {
        return Ok(None);
    }
    let asset = if role == "teacher" {
        manifest.teacher
    } else {
        manifest.student
    }
    .context("更新清单缺少当前端对应的安装包信息")?;

    if !valid_filename(&asset.filename) {
        bail!("更新清单中的安装包文件名不安全");
    }
    if asset.size == 0 || asset.size > MAX_INSTALLER_BYTES {
        bail!("更新安装包大小超出允许范围");
    }
    let sha256 = normalize_sha256(&asset.sha256)?;
    let asset_url = validate_https_or_local_url(&asset.url, "安装包下载地址")?;
    if !same_origin(&manifest_parsed, &asset_url) {
        bail!("安装包下载地址与更新清单来源不一致，已拒绝下载");
    }
    let clean_ver = manifest
        .version
        .trim()
        .strip_prefix(['v', 'V'])
        .unwrap_or(manifest.version.trim())
        .to_owned();
    Ok(Some(PendingUpdate {
        version: clean_ver,
        notes: manifest.notes.trim().to_owned(),
        filename: asset.filename,
        url: asset_url.into(),
        sha256,
        size: asset.size,
    }))
}

pub async fn download_and_verify<F>(
    http: &reqwest::Client,
    pending: &PendingUpdate,
    dir: Option<&Path>,
    mut on_progress: F,
) -> Result<PathBuf>
where
    F: FnMut(u64, u64) + Send,
{
    if !valid_filename(&pending.filename) {
        bail!("更新安装包文件名不安全");
    }
    if pending.size == 0 || pending.size > MAX_INSTALLER_BYTES {
        bail!("更新安装包大小无效");
    }
    let expected_sha = normalize_sha256(&pending.sha256)?;
    let base_dir = dir.map(Path::to_path_buf).unwrap_or_else(updates_dir);
    std::fs::create_dir_all(&base_dir).context("创建更新缓存目录失败")?;

    let final_path = base_dir.join(&pending.filename);
    if file_matches_expected(&final_path, pending.size, &expected_sha) {
        on_progress(pending.size, pending.size);
        return Ok(final_path);
    }

    let part_path = base_dir.join(format!("{}.part", pending.filename));
    let _ = std::fs::remove_file(&part_path);

    let result = timeout(DOWNLOAD_TIMEOUT, async {
        let mut response = http
            .get(&pending.url)
            .send()
            .await
            .context("无法连接安装包下载服务器")?;
        if !response.status().is_success() {
            bail!("下载更新安装包失败（HTTP {}）", response.status().as_u16());
        }
        if let Some(cl) = response.content_length()
            && cl != pending.size
        {
            bail!(
                "更新安装包体积与清单不一致（预期 {} 字节，响应 {} 字节）",
                pending.size,
                cl
            );
        }

        let file = File::create(&part_path).context("创建更新临时文件失败")?;
        let mut writer = BufWriter::new(file);
        let mut hasher = Sha256::new();
        let mut downloaded: u64 = 0;
        let mut last_reported: u64 = 0;

        while let Some(chunk) = timeout(CHUNK_TIMEOUT, response.chunk())
            .await
            .context("下载更新安装包超时")?
            .context("下载更新安装包失败")?
        {
            let next_total = downloaded
                .checked_add(chunk.len() as u64)
                .context("更新安装包体积溢出")?;
            if next_total > pending.size {
                bail!("更新安装包实际体积超过清单声明");
            }
            writer.write_all(&chunk).context("写入更新临时文件失败")?;
            hasher.update(&chunk);
            downloaded = next_total;
            if downloaded.saturating_sub(last_reported) >= 128 * 1024 || downloaded == pending.size {
                last_reported = downloaded;
                on_progress(downloaded, pending.size);
            }
        }

        writer.flush().context("刷新更新临时文件失败")?;
        drop(writer);

        if downloaded != pending.size {
            bail!(
                "更新安装包下载不完整（预期 {} 字节，实际 {} 字节）",
                pending.size,
                downloaded
            );
        }
        let actual_sha = format_sha256_hex(&hasher.finalize());
        if actual_sha != expected_sha {
            bail!("更新安装包 SHA-256 校验失败，已中止安装");
        }
        on_progress(downloaded, pending.size);
        Ok::<_, anyhow::Error>(())
    })
    .await;

    match result {
        Ok(Ok(())) => {
            if final_path.exists() {
                let _ = std::fs::remove_file(&final_path);
            }
            if let Err(err) = std::fs::rename(&part_path, &final_path) {
                let _ = std::fs::remove_file(&part_path);
                return Err(err).context("保存更新安装包失败");
            }
            Ok(final_path)
        }
        Ok(Err(err)) => {
            let _ = std::fs::remove_file(&part_path);
            Err(err)
        }
        Err(_) => {
            let _ = std::fs::remove_file(&part_path);
            bail!("下载更新安装包总耗时超时");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    use tokio::net::TcpListener;

    #[test]
    fn semver_comparison_and_legacy_sha_handling() {
        assert!(is_newer_version("1.0.0", "1.0.1").unwrap());
        assert!(is_newer_version("1.0.0", "v1.1.0").unwrap());
        assert!(is_newer_version("1.2.3-beta.1", "1.2.3").unwrap());
        assert!(is_newer_version("1.2.3-alpha.1", "1.2.3-alpha.2").unwrap());
        assert!(!is_newer_version("1.0.0", "1.0.0").unwrap());
        assert!(!is_newer_version("1.2.0", "1.1.9").unwrap());
        assert!(!is_newer_version("1.0.0", "1.0.0-rc.1").unwrap());

        // 非 SemVer 的旧版 Git 短哈希可升级到任意合法 SemVer
        assert!(is_newer_version("eb25e2c", "1.0.0").unwrap());
        assert!(is_newer_version("", "1.0.0").unwrap());

        // 非法远程版本号必须被拒绝
        assert!(is_newer_version("1.0.0", "not-a-version").is_err());
        assert!(is_newer_version("1.0.0", "01.0.0").is_err());
    }

    #[test]
    fn validates_security_constraints() {
        assert!(valid_filename("koala-teaching-teacher-1.0.0-setup.exe"));
        assert!(!valid_filename("../evil.exe"));
        assert!(!valid_filename("subdir/app.exe"));
        assert!(!valid_filename("bad\\app.exe"));
        assert!(!valid_filename("installer.msi"));
        assert!(!valid_filename("中文.exe"));

        assert_eq!(normalize_sha256(&"A".repeat(64)).unwrap(), "a".repeat(64));
        assert!(normalize_sha256("abc").is_err());
        assert!(normalize_sha256(&"z".repeat(64)).is_err());

        let a = Url::parse("https://classroom.klxoi.com/updates/latest.json").unwrap();
        let b = Url::parse("https://classroom.klxoi.com/updates/releases/1.0.0/t.exe").unwrap();
        let c = Url::parse("https://evil.example.com/t.exe").unwrap();
        let d = Url::parse("https://classroom.klxoi.com:8443/t.exe").unwrap();
        assert!(same_origin(&a, &b));
        assert!(!same_origin(&a, &c));
        assert!(!same_origin(&a, &d));
    }

    async fn spawn_mock_update_server(
        manifest_body: String,
        payload: Vec<u8>,
        override_content_len: Option<usize>,
    ) -> (u16, tokio::task::JoinHandle<()>) {
        let listener = TcpListener::bind(("127.0.0.1", 0)).await.unwrap();
        let port = listener.local_addr().unwrap().port();
        let handle = tokio::spawn(async move {
            loop {
                let Ok((mut sock, _)) = listener.accept().await else {
                    break;
                };
                let manifest_body = manifest_body.clone();
                let payload = payload.clone();
                tokio::spawn(async move {
                    let mut buf = [0u8; 4096];
                    let Ok(n) = sock.read(&mut buf).await else {
                        return;
                    };
                    let req = String::from_utf8_lossy(&buf[..n]);
                    let first = req.lines().next().unwrap_or("");
                    if first.contains("/latest.json") {
                        let head = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            manifest_body.len()
                        );
                        let _ = sock.write_all(head.as_bytes()).await;
                        let _ = sock.write_all(manifest_body.as_bytes()).await;
                    } else if first.contains("/setup.exe") {
                        let cl = override_content_len.unwrap_or(payload.len());
                        let head = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            cl
                        );
                        let _ = sock.write_all(head.as_bytes()).await;
                        let _ = sock.write_all(&payload).await;
                    } else {
                        let _ = sock
                            .write_all(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                            .await;
                    }
                });
            }
        });
        (port, handle)
    }

    #[tokio::test]
    async fn check_and_download_verifies_hash_and_cleans_bad_parts() {
        let dir = tempfile::tempdir().unwrap();
        let http = build_http_client(None).unwrap();
        let payload = vec![0x5Au8; 256 * 1024 + 77];
        let sha = format_sha256_hex(&Sha256::digest(&payload));

        let manifest = serde_json::json!({
            "version": "1.2.0",
            "notes": "修复若干问题",
            "teacher": {
                "filename": "koala-teacher-1.2.0-setup.exe",
                "url": "",
                "sha256": sha,
                "size": payload.len()
            },
            "student": {
                "filename": "koala-student-1.2.0-setup.exe",
                "url": "",
                "sha256": sha,
                "size": payload.len()
            }
        });
        let mut m = manifest;
        let listener = TcpListener::bind(("127.0.0.1", 0)).await.unwrap();
        let real_port = listener.local_addr().unwrap().port();
        m["teacher"]["url"] =
            format!("http://127.0.0.1:{real_port}/releases/teacher-setup.exe").into();
        m["student"]["url"] =
            format!("http://127.0.0.1:{real_port}/releases/student-setup.exe").into();
        let manifest_text = m.to_string();
        let payload_clone = payload.clone();
        let server = tokio::spawn(async move {
            loop {
                let Ok((mut sock, _)) = listener.accept().await else {
                    break;
                };
                let manifest_text = manifest_text.clone();
                let payload_clone = payload_clone.clone();
                tokio::spawn(async move {
                    let mut buf = [0u8; 4096];
                    let Ok(n) = sock.read(&mut buf).await else {
                        return;
                    };
                    let req = String::from_utf8_lossy(&buf[..n]);
                    let first = req.lines().next().unwrap_or("");
                    if first.contains("/latest.json") {
                        let head = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            manifest_text.len()
                        );
                        let _ = sock.write_all(head.as_bytes()).await;
                        let _ = sock.write_all(manifest_text.as_bytes()).await;
                    } else if first.contains("/teacher-setup.exe") {
                        let head = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            payload_clone.len()
                        );
                        let _ = sock.write_all(head.as_bytes()).await;
                        let _ = sock.write_all(&payload_clone).await;
                    } else if first.contains("/student-setup.exe") {
                        let mut bad = payload_clone.clone();
                        bad[0] ^= 0xFF;
                        let head = format!(
                            "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            bad.len()
                        );
                        let _ = sock.write_all(head.as_bytes()).await;
                        let _ = sock.write_all(&bad).await;
                    }
                });
            }
        });

        let manifest_url = format!("http://127.0.0.1:{real_port}/latest.json");
        assert!(
            check_for_update(&http, &manifest_url, "1.2.0", "teacher")
                .await
                .unwrap()
                .is_none()
        );
        let pending_t = check_for_update(&http, &manifest_url, "1.0.0", "teacher")
            .await
            .unwrap()
            .unwrap();
        assert_eq!(pending_t.version, "1.2.0");

        let mut progress_steps = Vec::new();
        let saved = download_and_verify(&http, &pending_t, Some(dir.path()), |done, total| {
            progress_steps.push((done, total));
        })
        .await
        .unwrap();
        assert!(saved.is_file());
        assert_eq!(progress_steps.last().copied(), Some((payload.len() as u64, payload.len() as u64)));

        // 二次调用复用已校验本地缓存
        let cached = download_and_verify(&http, &pending_t, Some(dir.path()), |_, _| {})
            .await
            .unwrap();
        assert_eq!(cached, saved);

        // SHA-256 损坏的安装包必须失败，且不残留 .part 文件
        let pending_s = check_for_update(&http, &manifest_url, "1.0.0", "student")
            .await
            .unwrap()
            .unwrap();
        let err = download_and_verify(&http, &pending_s, Some(dir.path()), |_, _| {})
            .await
            .unwrap_err();
        assert!(err.to_string().contains("SHA-256"));
        assert!(!dir.path().join(format!("{}.part", pending_s.filename)).exists());
        assert!(!dir.path().join(&pending_s.filename).exists());

        server.abort();
    }

    #[tokio::test]
    async fn rejects_cross_origin_and_size_mismatch() {
        let dir = tempfile::tempdir().unwrap();
        let http = build_http_client(None).unwrap();
        let payload = vec![1u8; 1024];
        let sha = format_sha256_hex(&Sha256::digest(&payload));

        // 跨源 manifest 应被拒绝
        let cross_manifest = serde_json::json!({
            "version": "2.0.0",
            "teacher": {
                "filename": "teacher.exe",
                "url": "https://other.example.com/teacher.exe",
                "sha256": sha,
                "size": payload.len()
            }
        })
        .to_string();
        let (port, srv) = spawn_mock_update_server(cross_manifest, payload.clone(), None).await;
        let err = check_for_update(
            &http,
            &format!("http://127.0.0.1:{port}/latest.json"),
            "1.0.0",
            "teacher",
        )
        .await
        .unwrap_err();
        assert!(err.to_string().contains("来源不一致"));
        srv.abort();

        // 1. 响应 Content-Length 与清单声明不符，应直接拒绝且不创建 .part
        let (port2, srv2) =
            spawn_mock_update_server("{}".into(), vec![1u8; 500], None).await;
        let pending = PendingUpdate {
            version: "2.0.0".into(),
            notes: String::new(),
            filename: "size-mismatch.exe".into(),
            url: format!("http://127.0.0.1:{port2}/setup.exe"),
            sha256: sha.clone(),
            size: 1024,
        };
        let err = download_and_verify(&http, &pending, Some(dir.path()), |_, _| {})
            .await
            .unwrap_err();
        assert!(err.to_string().contains("体积与清单不一致"), "unexpected err: {err}");
        assert!(!dir.path().join("size-mismatch.exe.part").exists());
        srv2.abort();

        // 2. 流提前断开（声明 1024 实际仅 500 字节）必须失败且清理 .part
        let (port3, srv3) =
            spawn_mock_update_server("{}".into(), vec![1u8; 500], Some(1024)).await;
        let pending2 = PendingUpdate {
            version: "2.0.0".into(),
            notes: String::new(),
            filename: "truncated.exe".into(),
            url: format!("http://127.0.0.1:{port3}/setup.exe"),
            sha256: sha,
            size: 1024,
        };
        let err2 = download_and_verify(&http, &pending2, Some(dir.path()), |_, _| {})
            .await
            .unwrap_err();
        let msg2 = format!("{err2:#}");
        assert!(
            msg2.contains("下载更新安装包失败") || msg2.contains("不完整"),
            "unexpected err: {msg2}"
        );
        assert!(!dir.path().join("truncated.exe.part").exists());
        srv3.abort();
    }

    #[test]
    fn cleanup_stale_files_removes_parts_and_obsolete_installers() {
        let dir = tempfile::tempdir().unwrap();
        let part = dir.path().join("koala-teaching-teacher-1.0.2-setup.exe.part");
        let tmp = dir.path().join("old.tmp");
        let old_exe = dir.path().join("koala-teaching-teacher-1.0.0-setup.exe");
        let cur_exe = dir.path().join("koala-teaching-student-1.0.1-setup.exe");
        let next_exe = dir.path().join("koala-teaching-teacher-1.0.2-setup.exe");
        for p in [&part, &tmp, &old_exe, &cur_exe, &next_exe] {
            std::fs::write(p, b"data").unwrap();
        }
        cleanup_stale_files_in(dir.path(), "1.0.1");
        assert!(!part.exists());
        assert!(!tmp.exists());
        assert!(!old_exe.exists());
        assert!(!cur_exe.exists());
        assert!(next_exe.exists());
    }
}
