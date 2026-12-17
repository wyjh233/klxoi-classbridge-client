use crate::{
    oidc,
    relay::{Deployment, Lane, Relay},
    updater,
};
use anyhow::{Context, Result, bail};
use classbridge_relay_protocol::{
    Account, Course, InputEvent, Member, Packet, PacketPayload,
};
use serde::Serialize;
use serde_json::{Value, json};
use std::{
    collections::{HashMap, HashSet, VecDeque},
    path::PathBuf,
    sync::{Arc, Mutex, MutexGuard},
    time::Duration,
};
use tokio::{
    sync::{mpsc, watch},
    time::sleep,
};

pub type Command = Value;
pub type Shared = Arc<Mutex<Snapshot>>;

#[derive(Serialize)]
pub struct Snapshot {
    pub role: String,
    pub phase: String,
    pub error: String,
    pub user: Option<Account>,
    pub courses: Vec<Course>,
    pub course: Option<Course>,
    pub members: Vec<Member>,
    pub member_id: String,
    pub session_dir: PathBuf,
    pub veyon_port: u16,
    pub vnc_port: u16,
    pub worker_port: u16,
    pub consent: bool,
    pub sso_pending: bool,
    pub sso_auth_url: String,
    pub has_saved_session: bool,
    pub has_saved_legacy_credentials: bool,
    pub saved_legacy_login: String,
    pub oidc_issuer: String,
    pub legacy_login_enabled: bool,
    pub app_version: String,
    pub update_url: String,
    pub update: updater::UpdateState,
    #[serde(skip)]
    pub events: Vec<Value>,
    #[serde(skip)]
    pub media_packets: VecDeque<Packet>,
    #[serde(skip)]
    pub inputs: VecDeque<InputEvent>,
    #[serde(skip)]
    pub binary: VecDeque<Packet>,
    #[serde(skip)]
    pub binary_bytes: usize,
    pub file_queue_bytes: usize,
    #[serde(skip)]
    pub file_queued: Arc<std::sync::atomic::AtomicUsize>,
}

impl Snapshot {
    // GUI 快照只复制可见状态，绝不复制待处理的图像或文件数据。
    pub fn view(&self) -> Self {
        Self {
            role: self.role.clone(),
            phase: self.phase.clone(),
            error: self.error.clone(),
            user: self.user.clone(),
            courses: self.courses.clone(),
            course: self.course.clone(),
            members: self.members.clone(),
            member_id: self.member_id.clone(),
            session_dir: self.session_dir.clone(),
            veyon_port: self.veyon_port,
            vnc_port: self.vnc_port,
            worker_port: self.worker_port,
            consent: self.consent,
            sso_pending: self.sso_pending,
            sso_auth_url: self.sso_auth_url.clone(),
            has_saved_session: self.has_saved_session,
            has_saved_legacy_credentials: self.has_saved_legacy_credentials,
            saved_legacy_login: self.saved_legacy_login.clone(),
            oidc_issuer: self.oidc_issuer.clone(),
            legacy_login_enabled: self.legacy_login_enabled,
            app_version: self.app_version.clone(),
            update_url: self.update_url.clone(),
            update: self.update.clone(),
            events: vec![],
            media_packets: VecDeque::new(),
            inputs: VecDeque::new(),
            binary: VecDeque::new(),
            binary_bytes: 0,
            file_queue_bytes: self.file_queued.load(std::sync::atomic::Ordering::Relaxed),
            file_queued: self.file_queued.clone(),
        }
    }
}

pub enum Outgoing {
    Command { command: Value, data: Vec<u8> },
    Typed(Packet),
}

pub(crate) fn lock_state(state: &Shared) -> MutexGuard<'_, Snapshot> {
    state.lock().unwrap_or_else(|e| e.into_inner())
}

fn event(state: &mut Snapshot, kind: &str, mut meta: Value) {
    meta["type"] = kind.into();
    if state.events.len() >= 256 {
        state.events.remove(0);
    }
    state.events.push(meta);
}

fn clear_course(state: &mut Snapshot) {
    state.events.clear();
    state.course = None;
    state.members.clear();
    state.media_packets.clear();
    state.inputs.clear();
    state.binary.clear();
    state.binary_bytes = 0;
    state.consent = false;
}

fn reset(state: &Shared, phase: &str) {
    let mut s = lock_state(state);
    clear_course(&mut s);
    s.user = None;
    s.courses.clear();
    s.member_id.clear();
    s.sso_pending = false;
    s.sso_auth_url.clear();
    s.phase = phase.into();
    event(&mut s, "session_ended", json!({}));
}

fn reset_after_error(s: &mut Snapshot) {
    s.user = None;
    s.courses.clear();
    s.sso_pending = false;
    s.sso_auth_url.clear();
    s.phase = "logged_out".into();
}

fn oidc_renewal_delay(expires_in: Option<u64>) -> Duration {
    let secs = ((expires_in.unwrap_or(3600).saturating_mul(3)) / 4).clamp(60, 3300);
    Duration::from_secs(secs)
}

fn schedule_oidc_renewal(expires_in: Option<u64>) -> tokio::time::Instant {
    tokio::time::Instant::now() + oidc_renewal_delay(expires_in)
}

fn send_request_snapshot(
    connections: &HashMap<String, Lane>,
    course_id: Option<&str>,
    stream_id: &str,
) {
    let Some(cid) = course_id else {
        return;
    };
    if stream_id.is_empty() {
        return;
    }
    if let Some(lane) = connections.get("control") {
        let _ = lane.tx.try_send(Packet::new(
            "request_snapshot",
            json!({"course_id": cid, "stream_id": stream_id}),
        ));
    }
}

async fn restore_oidc_session(
    http: &reqwest::Client,
    relay: &Relay,
    role: &str,
    saved: oidc::SavedSession,
    incoming: mpsc::Sender<(String, Result<Packet, String>)>,
    cancellation: watch::Receiver<bool>,
    generation: u64,
) -> Result<(String, HashMap<String, Lane>, Option<u64>)> {
    let tokens = oidc::refresh_tokens(http, &saved.issuer, &saved.client_id, &saved.refresh_token).await?;
    if let Some(ref rt) = tokens.refresh_token {
        let updated = oidc::SavedSession {
            issuer: saved.issuer,
            client_id: saved.client_id,
            refresh_token: rt.clone(),
        };
        let _ = oidc::save_session(role, &updated);
    }
    let (secret, control) = relay
        .authenticate(Some(&tokens.access_token), None, None)
        .await?;
    let ls = lanes(relay, &secret, Some(control), incoming, cancellation, generation).await?;
    Ok((secret, ls, tokens.expires_in))
}

async fn lanes(
    relay: &Relay,
    token: &str,
    control: Option<tokio_rustls::client::TlsStream<tokio::net::TcpStream>>,
    incoming: mpsc::Sender<(String, Result<Packet, String>)>,
    cancel: watch::Receiver<bool>,
    generation: u64,
) -> Result<HashMap<String, Lane>> {
    let control = match control {
        Some(s) => s,
        None => relay.attach(token, "control").await?,
    };
    let mut lanes = HashMap::new();
    lanes.insert(
        "control".into(),
        Relay::lane(
            control,
            &format!("{generation}:control"),
            incoming.clone(),
            cancel.clone(),
        ),
    );
    for channel in ["media", "file"] {
        let stream = relay.attach(token, channel).await?;
        lanes.insert(
            channel.into(),
            Relay::lane(
                stream,
                &format!("{generation}:{channel}"),
                incoming.clone(),
                cancel.clone(),
            ),
        );
    }
    Ok(lanes)
}

async fn disconnect_lanes(connections: &mut HashMap<String, Lane>) {
    if let Some(lane) = connections.get("control") {
        let _ = lane.tx.send(Packet::new("logout", json!({}))).await;
        sleep(Duration::from_millis(30)).await;
    }
    connections.clear();
}

#[derive(Default)]
struct UpdateRuntime {
    busy: bool,
    pending: Option<updater::PendingUpdate>,
}

type SharedUpdate = Arc<Mutex<UpdateRuntime>>;

fn trigger_check_update(
    silent: bool,
    http: &reqwest::Client,
    deployment: &Deployment,
    state: &Shared,
    update_ctx: &SharedUpdate,
) {
    let Some(manifest_url) = deployment.update_url().map(str::to_owned) else {
        if !silent {
            let mut s = lock_state(state);
            s.update.status = "error".into();
            s.update.error = "当前安装包未配置在线更新地址".into();
        }
        return;
    };
    {
        let mut ctx = update_ctx.lock().unwrap_or_else(|e| e.into_inner());
        if ctx.busy {
            return;
        }
        ctx.busy = true;
    }
    let current_version = deployment.app_version().to_owned();
    let role = deployment.role.clone();
    if !silent {
        let mut s = lock_state(state);
        s.update.status = "checking".into();
        s.update.latest_version.clear();
        s.update.release_notes.clear();
        s.update.downloaded_bytes = 0;
        s.update.total_bytes = 0;
        s.update.installer_path.clear();
        s.update.error.clear();
    }
    let http = http.clone();
    let state = state.clone();
    let update_ctx = update_ctx.clone();
    tokio::spawn(async move {
        let result = updater::check_for_update(&http, &manifest_url, &current_version, &role).await;
        let mut ctx = update_ctx.lock().unwrap_or_else(|e| e.into_inner());
        ctx.busy = false;
        let mut s = lock_state(&state);
        match result {
            Ok(Some(pending)) => {
                s.update.status = "available".into();
                s.update.latest_version = pending.version.clone();
                s.update.release_notes = pending.notes.clone();
                s.update.downloaded_bytes = 0;
                s.update.total_bytes = pending.size;
                s.update.installer_path.clear();
                s.update.error.clear();
                ctx.pending = Some(pending);
            }
            Ok(None) => {
                ctx.pending = None;
                if !silent {
                    s.update.status = "up_to_date".into();
                    s.update.latest_version = current_version;
                    s.update.release_notes.clear();
                    s.update.downloaded_bytes = 0;
                    s.update.total_bytes = 0;
                    s.update.installer_path.clear();
                    s.update.error.clear();
                }
            }
            Err(err) => {
                if !silent {
                    s.update.status = "error".into();
                    s.update.error = format!("{err:#}");
                }
            }
        }
    });
}

fn trigger_download_update(
    http: &reqwest::Client,
    state: &Shared,
    update_ctx: &SharedUpdate,
) {
    let pending = {
        let mut ctx = update_ctx.lock().unwrap_or_else(|e| e.into_inner());
        if ctx.busy {
            return;
        }
        let Some(pending) = ctx.pending.clone() else {
            let mut s = lock_state(state);
            if s.update.status != "ready" {
                s.update.status = "error".into();
                s.update.error = "请先点击检查更新获取最新版本信息".into();
            }
            return;
        };
        ctx.busy = true;
        pending
    };
    {
        let mut s = lock_state(state);
        s.update.status = "downloading".into();
        s.update.latest_version = pending.version.clone();
        s.update.release_notes = pending.notes.clone();
        s.update.downloaded_bytes = 0;
        s.update.total_bytes = pending.size;
        s.update.installer_path.clear();
        s.update.error.clear();
    }
    let http = http.clone();
    let state = state.clone();
    let update_ctx = update_ctx.clone();
    tokio::spawn(async move {
        let expected_size = pending.size;
        let state_for_progress = state.clone();
        let result = updater::download_and_verify(&http, &pending, None, move |done, total| {
            let mut s = lock_state(&state_for_progress);
            s.update.downloaded_bytes = done;
            s.update.total_bytes = total;
        })
        .await;
        let mut ctx = update_ctx.lock().unwrap_or_else(|e| e.into_inner());
        ctx.busy = false;
        let mut s = lock_state(&state);
        match result {
            Ok(path) => {
                s.update.status = "ready".into();
                s.update.downloaded_bytes = expected_size;
                s.update.total_bytes = expected_size;
                s.update.installer_path = path.to_string_lossy().into_owned();
                s.update.error.clear();
            }
            Err(err) => {
                s.update.status = "error".into();
                s.update.downloaded_bytes = 0;
                s.update.installer_path.clear();
                s.update.error = format!("{err:#}");
            }
        }
    });
}

fn handle_update_action(
    action: &str,
    http: &reqwest::Client,
    deployment: &Deployment,
    state: &Shared,
    update_ctx: &SharedUpdate,
) -> bool {
    match action {
        "check_update" => {
            trigger_check_update(false, http, deployment, state, update_ctx);
            true
        }
        "download_update" => {
            trigger_download_update(http, state, update_ctx);
            true
        }
        _ => false,
    }
}

pub async fn actor(
    deployment: Deployment,
    state: Shared,
    mut commands: mpsc::Receiver<Outgoing>,
    mut canceled: watch::Receiver<bool>,
) {
    let relay = match Relay::new(&deployment) {
        Ok(r) => r,
        Err(error) => {
            let mut s = lock_state(&state);
            s.phase = "error".into();
            s.error = format!("{error:#}");
            return;
        }
    };
    let http = match oidc::build_http_client(deployment.trusted_ca_file.as_deref()) {
        Ok(c) => c,
        Err(error) => {
            let mut s = lock_state(&state);
            s.phase = "error".into();
            s.error = format!("{error:#}");
            return;
        }
    };
    let updater_http = match updater::build_http_client(deployment.trusted_ca_file.as_deref()) {
        Ok(c) => c,
        Err(error) => {
            let mut s = lock_state(&state);
            s.phase = "error".into();
            s.error = format!("{error:#}");
            return;
        }
    };
    let update_ctx: SharedUpdate = Arc::new(Mutex::new(UpdateRuntime::default()));
    updater::cleanup_stale_files(deployment.app_version());
    if deployment.update_url().is_some() {
        trigger_check_update(true, &updater_http, &deployment, &state, &update_ctx);
    }

    let client_id = deployment.effective_client_id().to_owned();
    let cancellation = canceled.clone();
    let (incoming, mut received) = mpsc::channel(128);
    let (sso_tx, mut sso_rx) = mpsc::channel::<(u64, Result<oidc::TokenResponse>)>(4);
    let (renew_tx, mut renew_rx) = mpsc::channel::<(u64, Result<oidc::TokenResponse>)>(4);
    let mut connections: HashMap<String, Lane> = HashMap::new();
    let mut token: Option<String> = None;
    let mut pending_sync: HashSet<String> = HashSet::new();
    let mut generation = 0u64;
    let mut sso_gen = 0u64;
    let mut sso_cancel: Option<watch::Sender<bool>> = None;
    let mut active_oidc = false;
    let mut auto_recover_attempted = false;
    let mut oidc_renew_at: Option<tokio::time::Instant> = None;
    let mut pending_outgoing: Option<Outgoing> = None;

    loop {
        if *canceled.borrow() {
            break;
        }
        let next_pending = pending_outgoing.take();
        enum Event {
            SsoDone(Option<(u64, Result<oidc::TokenResponse>)>),
            RenewDue,
            RenewDone(Option<(u64, Result<oidc::TokenResponse>)>),
            Outgoing(Option<Outgoing>),
            Incoming(Option<(String, Result<Packet, String>)>),
        }
        let loop_event = if let Some(outgoing) = next_pending {
            Event::Outgoing(Some(outgoing))
        } else {
            tokio::select! {
                biased;
                _ = async { canceled.wait_for(|stop| *stop).await.ok(); } => break,
                sso_done = sso_rx.recv() => Event::SsoDone(sso_done),
                _ = async {
                    match oidc_renew_at {
                        Some(deadline) => tokio::time::sleep_until(deadline).await,
                        None => std::future::pending::<()>().await,
                    }
                }, if oidc_renew_at.is_some() => Event::RenewDue,
                renew_done = renew_rx.recv() => Event::RenewDone(renew_done),
                outgoing = commands.recv() => Event::Outgoing(outgoing),
                incoming_event = received.recv() => Event::Incoming(incoming_event),
            }
        };

        match loop_event {
            Event::SsoDone(sso_done) => {
                let Some((gen_id, res)) = sso_done else { continue; };
                if gen_id != sso_gen {
                    continue;
                }
                sso_cancel = None;
                match res {
                    Ok(tokens) => {
                        let issuer = deployment.oidc_issuer().unwrap_or("").to_owned();
                        if let Some(ref rt) = tokens.refresh_token
                            && !issuer.is_empty()
                        {
                            let saved = oidc::SavedSession {
                                issuer,
                                client_id: client_id.clone(),
                                refresh_token: rt.clone(),
                            };
                            if oidc::save_session(&deployment.role, &saved).is_ok() {
                                lock_state(&state).has_saved_session = true;
                            }
                        }
                        generation += 1;
                        let result = async {
                            let (secret, control) = relay
                                .authenticate(Some(&tokens.access_token), None, None)
                                .await?;
                            let ls = lanes(
                                &relay,
                                &secret,
                                Some(control),
                                incoming.clone(),
                                cancellation.clone(),
                                generation,
                            )
                            .await?;
                            Ok::<_, anyhow::Error>((secret, ls))
                        }
                        .await;
                        match result {
                            Ok((secret, ls)) => {
                                let mut s = lock_state(&state);
                                s.sso_pending = false;
                                s.sso_auth_url.clear();
                                s.file_queued = ls["file"].queued.clone();
                                token = Some(secret);
                                connections = ls;
                                active_oidc = true;
                                auto_recover_attempted = false;
                                oidc_renew_at = oidc::has_saved_session(&deployment.role)
                                    .then(|| schedule_oidc_renewal(tokens.expires_in));
                            }
                            Err(error) => {
                                token = None;
                                active_oidc = false;
                                oidc_renew_at = None;
                                let mut s = lock_state(&state);
                                s.sso_pending = false;
                                s.sso_auth_url.clear();
                                s.phase = "logged_out".into();
                                s.error = format!("{error:#}");
                            }
                        }
                    }
                    Err(error) => {
                        active_oidc = false;
                        oidc_renew_at = None;
                        let mut s = lock_state(&state);
                        s.sso_pending = false;
                        s.sso_auth_url.clear();
                        s.phase = "logged_out".into();
                        s.error = format!("{error:#}");
                    }
                }
            }
            Event::RenewDue => {
                oidc_renew_at = None;
                if active_oidc
                    && token.is_some()
                    && deployment.oidc_issuer().is_some()
                    && let Some(saved) = oidc::load_session(&deployment.role)
                {
                    let http = http.clone();
                    let renew_tx = renew_tx.clone();
                    let current_gen = generation;
                    tokio::spawn(async move {
                        let res = oidc::refresh_tokens(
                            &http,
                            &saved.issuer,
                            &saved.client_id,
                            &saved.refresh_token,
                        )
                        .await;
                        let _ = renew_tx.send((current_gen, res)).await;
                    });
                }
            }
            Event::RenewDone(renew_done) => {
                let Some((gen_id, res)) = renew_done else { continue; };
                if gen_id != generation || !active_oidc || token.is_none() {
                    continue;
                }
                match res {
                    Ok(tokens) => {
                        if let Some(ref rt) = tokens.refresh_token
                            && let Some(prev) = oidc::load_session(&deployment.role)
                        {
                            let updated = oidc::SavedSession {
                                issuer: prev.issuer,
                                client_id: prev.client_id,
                                refresh_token: rt.clone(),
                            };
                            let _ = oidc::save_session(&deployment.role, &updated);
                        }
                        if let Some(lane) = connections.get("control") {
                            let _ = lane.tx.try_send(Packet::new(
                                "renew_auth",
                                json!({"access_token": tokens.access_token}),
                            ));
                        }
                        auto_recover_attempted = false;
                        oidc_renew_at = oidc::has_saved_session(&deployment.role)
                            .then(|| schedule_oidc_renewal(tokens.expires_in));
                    }
                    Err(_) => {
                        oidc_renew_at =
                            Some(tokio::time::Instant::now() + Duration::from_secs(60));
                    }
                }
            }
            Event::Outgoing(outgoing) => {
                let Some(outgoing) = outgoing else { break; };
                match outgoing {
                    Outgoing::Typed(packet) => {
                        let result = async {
                            if token.is_none() {
                                bail!("请先登录 OJ 账号");
                            }
                            let channel = if matches!(packet.kind.as_str(), "frame" | "cursor") {
                                "media"
                            } else {
                                "control"
                            };
                            let lane = connections.get(channel).context("教学通道正在重连")?;
                            let size = packet.data.len();
                            lane.queued.fetch_add(size, std::sync::atomic::Ordering::Relaxed);
                            if lane.tx.try_send(packet).is_err() {
                                let _ = lane.queued.try_update(
                                    std::sync::atomic::Ordering::Relaxed,
                                    std::sync::atomic::Ordering::Relaxed,
                                    |v| Some(v.saturating_sub(size)),
                                );
                                bail!("教学发送队列繁忙");
                            }
                            Ok::<_, anyhow::Error>(())
                        }
                        .await;
                        if let Err(error) = result {
                            lock_state(&state).error = format!("{error:#}");
                        }
                    }
                    Outgoing::Command { command, data } => {
                        let action = command["action"].as_str().unwrap_or("");
                        if handle_update_action(action, &updater_http, &deployment, &state, &update_ctx) {
                            continue;
                        }
                        if action == "login" {
                            if !deployment.legacy_login_enabled {
                                let mut s = lock_state(&state);
                                s.phase = "logged_out".into();
                                s.error = "当前部署已关闭旧版 OJ 账号登录，请使用 KLXOI 统一登录".into();
                                continue;
                            }
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            sso_gen += 1;
                            active_oidc = false;
                            auto_recover_attempted = false;
                            oidc_renew_at = None;
                            disconnect_lanes(&mut connections).await;
                            generation += 1;
                            reset(&state, "authenticating");
                            let login_id = command["login"].as_str().unwrap_or("").trim().to_owned();
                            let remember = command["remember"].as_bool().unwrap_or(false);
                            let use_saved = command["use_saved_password"].as_bool().unwrap_or(false);
                            let effective_password = if use_saved {
                                match oidc::load_legacy_credentials(&deployment.role) {
                                    Some(saved)
                                        if saved.login == login_id && !saved.password.is_empty() =>
                                    {
                                        saved.password
                                    }
                                    loaded => {
                                        let mut s = lock_state(&state);
                                        if loaded.is_none() {
                                            s.has_saved_legacy_credentials = false;
                                            s.saved_legacy_login.clear();
                                        }
                                        s.phase = "logged_out".into();
                                        s.error = "已保存的密码不可用，请重新输入密码".into();
                                        continue;
                                    }
                                }
                            } else {
                                command["password"].as_str().unwrap_or("").to_owned()
                            };
                            let result = async {
                                let (secret, control) =
                                    relay.login(&login_id, &effective_password).await?;
                                let ls = lanes(
                                    &relay,
                                    &secret,
                                    Some(control),
                                    incoming.clone(),
                                    cancellation.clone(),
                                    generation,
                                )
                                .await?;
                                Ok::<_, anyhow::Error>((secret, ls))
                            }
                            .await;
                            match result {
                                Ok((secret, ls)) => {
                                    let mut s = lock_state(&state);
                                    s.file_queued = ls["file"].queued.clone();
                                    if remember {
                                        let cred = oidc::SavedLegacyCredentials {
                                            login: login_id.clone(),
                                            password: effective_password,
                                        };
                                        if oidc::save_legacy_credentials(&deployment.role, &cred)
                                            .is_ok()
                                        {
                                            s.has_saved_legacy_credentials = true;
                                            s.saved_legacy_login = login_id;
                                        }
                                    } else {
                                        oidc::clear_legacy_credentials(&deployment.role);
                                        s.has_saved_legacy_credentials = false;
                                        s.saved_legacy_login.clear();
                                    }
                                    token = Some(secret);
                                    connections = ls;
                                }
                                Err(error) => {
                                    token = None;
                                    let mut s = lock_state(&state);
                                    s.phase = "logged_out".into();
                                    s.error = format!("{error:#}");
                                }
                            }
                            continue;
                        }
                        if action == "start_sso" {
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            sso_gen += 1;
                            active_oidc = false;
                            auto_recover_attempted = false;
                            oidc_renew_at = None;
                            let current_sso_gen = sso_gen;
                            disconnect_lanes(&mut connections).await;
                            generation += 1;
                            token = None;
                            reset(&state, "authenticating");

                            let Some(issuer) = deployment.oidc_issuer() else {
                                let mut s = lock_state(&state);
                                s.sso_pending = false;
                                s.phase = "logged_out".into();
                                s.error = "当前部署未启用 OIDC 浏览器登录，请使用 OJ 账号密码登录".into();
                                continue;
                            };

                            match oidc::prepare_loopback_login(issuer, &client_id).await {
                                Ok(pending) => {
                                    let auth_url = pending.auth_url.clone();
                                    {
                                        let mut s = lock_state(&state);
                                        s.sso_pending = true;
                                        s.sso_auth_url = auth_url.clone();
                                        s.phase = "authenticating".into();
                                        s.error.clear();
                                        event(&mut s, "open_browser", json!({"url": auth_url}));
                                    }
                                    let (ctx, crx) = watch::channel(false);
                                    sso_cancel = Some(ctx);
                                    let http = http.clone();
                                    let tx = sso_tx.clone();
                                    tokio::spawn(async move {
                                        let res = oidc::finish_loopback_login(&http, pending, crx).await;
                                        let _ = tx.send((current_sso_gen, res)).await;
                                    });
                                }
                                Err(error) => {
                                    let mut s = lock_state(&state);
                                    s.sso_pending = false;
                                    s.phase = "logged_out".into();
                                    s.error = format!("{error:#}");
                                }
                            }
                            continue;
                        }
                        if action == "cancel_sso" {
                            sso_gen += 1;
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            let mut s = lock_state(&state);
                            s.sso_pending = false;
                            s.sso_auth_url.clear();
                            if s.user.is_none() {
                                s.phase = "logged_out".into();
                            }
                            s.error.clear();
                            continue;
                        }
                        if action == "restore_sso" {
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            sso_gen += 1;
                            active_oidc = false;
                            auto_recover_attempted = false;
                            oidc_renew_at = None;
                            disconnect_lanes(&mut connections).await;
                            generation += 1;
                            token = None;
                            reset(&state, "authenticating");
                            if deployment.oidc_issuer().is_none() {
                                let mut s = lock_state(&state);
                                s.has_saved_session = false;
                                s.phase = "logged_out".into();
                                s.error = "当前部署未启用 OIDC 登录，请使用 OJ 账号密码登录".into();
                                continue;
                            }
                            let saved = oidc::load_session(&deployment.role);
                            let Some(saved) = saved else {
                                let mut s = lock_state(&state);
                                s.has_saved_session = false;
                                s.phase = "logged_out".into();
                                s.error = "没有已保存的登录信息，请点击使用 KLXOI 账号登录".into();
                                continue;
                            };
                            match restore_oidc_session(
                                &http,
                                &relay,
                                &deployment.role,
                                saved,
                                incoming.clone(),
                                cancellation.clone(),
                                generation,
                            )
                            .await
                            {
                                Ok((secret, ls, expires_in)) => {
                                    lock_state(&state).file_queued = ls["file"].queued.clone();
                                    token = Some(secret);
                                    connections = ls;
                                    active_oidc = true;
                                    oidc_renew_at = oidc::has_saved_session(&deployment.role)
                                        .then(|| schedule_oidc_renewal(expires_in));
                                }
                                Err(error) => {
                                    token = None;
                                    oidc::clear_saved_session(&deployment.role);
                                    let mut s = lock_state(&state);
                                    s.has_saved_session = false;
                                    s.phase = "logged_out".into();
                                    s.error = format!("登录已过期，请重新完成 SSO 登录：{error:#}");
                                }
                            }
                            continue;
                        }
                        if action == "authenticate_ticket" {
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            sso_gen += 1;
                            active_oidc = false;
                            auto_recover_attempted = false;
                            oidc_renew_at = None;
                            disconnect_lanes(&mut connections).await;
                            generation += 1;
                            reset(&state, "authenticating");
                            let ticket = command["ticket"].as_str().unwrap_or("");
                            let course_id = command["course_id"].as_str();
                            let result = async {
                                let (secret, control) = relay
                                    .authenticate(None, Some(ticket), course_id)
                                    .await?;
                                let ls = lanes(
                                    &relay,
                                    &secret,
                                    Some(control),
                                    incoming.clone(),
                                    cancellation.clone(),
                                    generation,
                                )
                                .await?;
                                Ok::<_, anyhow::Error>((secret, ls))
                            }
                            .await;
                            match result {
                                Ok((secret, ls)) => {
                                    lock_state(&state).file_queued = ls["file"].queued.clone();
                                    token = Some(secret);
                                    connections = ls;
                                }
                                Err(error) => {
                                    token = None;
                                    let mut s = lock_state(&state);
                                    s.phase = "logged_out".into();
                                    s.error = format!("{error:#}");
                                }
                            }
                            continue;
                        }
                        if action == "disconnect" {
                            sso_gen += 1;
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            active_oidc = false;
                            auto_recover_attempted = false;
                            oidc_renew_at = None;
                            generation += 1;
                            disconnect_lanes(&mut connections).await;
                            token = None;
                            pending_sync.clear();
                            reset(&state, "logged_out");
                            continue;
                        }
                        if action == "logout" {
                            sso_gen += 1;
                            if let Some(tx) = sso_cancel.take() {
                                let _ = tx.send_replace(true);
                            }
                            active_oidc = false;
                            auto_recover_attempted = false;
                            oidc_renew_at = None;
                            generation += 1;
                            disconnect_lanes(&mut connections).await;
                            token = None;
                            pending_sync.clear();
                            if let Some(saved) = oidc::load_session(&deployment.role) {
                                let http = http.clone();
                                tokio::spawn(async move {
                                    let _ = oidc::revoke_token(
                                        &http,
                                        &saved.issuer,
                                        &saved.client_id,
                                        &saved.refresh_token,
                                    )
                                    .await;
                                });
                            }
                            oidc::clear_saved_session(&deployment.role);
                            oidc::clear_legacy_credentials(&deployment.role);
                            {
                                let mut s = lock_state(&state);
                                s.has_saved_session = false;
                                s.has_saved_legacy_credentials = false;
                                s.saved_legacy_login.clear();
                            }
                            reset(&state, "logged_out");
                            continue;
                        }

                        let result = async {
                            if token.is_none() {
                                bail!("请先登录 OJ 账号");
                            }
                            let channel = if matches!(action, "frame" | "cursor") {
                                "media"
                            } else if data.len() > 16 * 1024 {
                                "file"
                            } else {
                                "control"
                            };
                            let mut meta = command.clone();
                            meta.as_object_mut().context("教学指令无效")?.remove("action");
                            let lane = connections.get(channel).context("教学通道正在重连")?;
                            let size = data.len();
                            lane.queued.fetch_add(size, std::sync::atomic::Ordering::Relaxed);
                            if lane.tx.try_send(Packet::binary(action, meta, data)).is_err() {
                                let _ = lane.queued.try_update(
                                    std::sync::atomic::Ordering::Relaxed,
                                    std::sync::atomic::Ordering::Relaxed,
                                    |v| Some(v.saturating_sub(size)),
                                );
                                bail!("教学发送队列繁忙");
                            }
                            Ok::<_, anyhow::Error>(())
                        }
                        .await;
                        if let Err(error) = result {
                            lock_state(&state).error = format!("{error:#}");
                        }
                    }
                }
            }
            Event::Incoming(incoming_event) => {
                let Some((channel, result)) = incoming_event else { break; };
                if !channel.starts_with(&format!("{generation}:")) {
                    continue;
                }
                let packet = match result {
                    Ok(packet) => packet,
                    Err(error) => {
                        generation += 1;
                        connections.clear();
                        {
                            let mut s = lock_state(&state);
                            clear_course(&mut s);
                            event(&mut s, "session_ended", json!({}));
                            s.phase = "waiting".into();
                            s.error = error;
                        }
                        if let Some(secret) = token.as_ref() {
                            loop {
                                let mut reconnect_cancel = cancellation.clone();
                                tokio::select! {
                                    _ = async { reconnect_cancel.wait_for(|stop| *stop).await.ok(); } => return,
                                    command = commands.recv() => {
                                        let Some(command) = command else { return; };
                                        if let Outgoing::Command { ref command, .. } = command
                                            && handle_update_action(
                                                command["action"].as_str().unwrap_or(""),
                                                &updater_http,
                                                &deployment,
                                                &state,
                                                &update_ctx,
                                            )
                                        {
                                            continue;
                                        }
                                        let interrupt = matches!(
                                            &command,
                                            Outgoing::Command { command, .. }
                                                if matches!(
                                                    command["action"].as_str(),
                                                    Some("logout" | "disconnect" | "login" | "start_sso" | "restore_sso" | "authenticate_ticket")
                                                )
                                        );
                                        if interrupt {
                                            pending_outgoing = Some(command);
                                            token = None;
                                            active_oidc = false;
                                            auto_recover_attempted = false;
                                            oidc_renew_at = None;
                                            break;
                                        }
                                        lock_state(&state).error = "连接恢复后再执行此操作，或退出登录".into();
                                        continue;
                                    },
                                    _ = sleep(Duration::from_secs(2)) => {},
                                }
                                match lanes(&relay, secret, None, incoming.clone(), cancellation.clone(), generation).await {
                                    Ok(new) => {
                                        lock_state(&state).file_queued = new["file"].queued.clone();
                                        connections = new;
                                        break;
                                    }
                                    Err(error) => {
                                        let mut s = lock_state(&state);
                                        s.error = format!("重新连接失败：{error:#}");
                                        s.phase = "error".into();
                                        if error.downcast_ref::<crate::relay::SessionExpired>().is_some() {
                                            token = None;
                                            active_oidc = false;
                                            oidc_renew_at = None;
                                            reset_after_error(&mut s);
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                        continue;
                    }
                };

                if let Some(payload) = packet.payload.clone() {
                    match payload {
                        PacketPayload::Input(ev) => {
                            let mut s = lock_state(&state);
                            if s.inputs.len() >= 1024 {
                                s.inputs.pop_front();
                            }
                            s.inputs.push_back(ev);
                            continue;
                        }
                        PacketPayload::Frame(ref fh) => {
                            let mut s = lock_state(&state);
                            let id = &fh.stream_id;
                            let full = fh.full;
                            let course_id = s.course.as_ref().map(|c| c.id.clone());
                            if pending_sync.contains(id) && !full {
                                continue;
                            }
                            if s.binary_bytes + packet.data.len() > 64 * 1024 * 1024 {
                                let drop_bytes: usize = s.media_packets.iter().map(|p| p.data.len()).sum();
                                let mut dropped_streams: HashSet<String> = s
                                    .media_packets
                                    .iter()
                                    .filter_map(|p| match &p.payload {
                                        Some(PacketPayload::Frame(f)) => Some(f.stream_id.clone()),
                                        _ => None,
                                    })
                                    .collect();
                                dropped_streams.insert(id.clone());
                                s.media_packets.clear();
                                s.binary_bytes = s.binary_bytes.saturating_sub(drop_bytes);
                                for sid in dropped_streams {
                                    pending_sync.insert(sid.clone());
                                    send_request_snapshot(&connections, course_id.as_deref(), &sid);
                                }
                                continue;
                            }
                            if full {
                                pending_sync.remove(id);
                            }
                            if s.media_packets.len() >= 512 {
                                s.error = "教学画面队列繁忙".into();
                                pending_sync.insert(id.clone());
                                send_request_snapshot(&connections, course_id.as_deref(), id);
                                continue;
                            }
                            s.binary_bytes += packet.data.len();
                            s.media_packets.push_back(packet);
                            continue;
                        }
                        PacketPayload::Cursor(_) => {
                            let mut s = lock_state(&state);
                            if s.media_packets.len() >= 512 {
                                continue;
                            }
                            s.binary_bytes += packet.data.len();
                            s.media_packets.push_back(packet);
                            continue;
                        }
                    }
                }

                let mut meta = match packet.meta() {
                    Ok(meta) => meta,
                    Err(error) => {
                        lock_state(&state).error = error.to_string();
                        continue;
                    }
                };
                meta["type"] = packet.kind.clone().into();
                match packet.kind.as_str() {
                    "pong" | "ready" | "auth_renewed" => {}
                    "state" => {
                        let mut s = lock_state(&state);
                        let old = s.course.as_ref().map(|c| c.id.clone());
                        s.user = serde_json::from_value(meta["user"].clone()).ok();
                        s.course = serde_json::from_value(meta["course"].clone()).ok();
                        s.courses = serde_json::from_value(meta["courses"].clone()).unwrap_or_default();
                        s.members = serde_json::from_value(meta["members"].clone()).unwrap_or_default();
                        s.member_id = meta["member_id"].as_str().unwrap_or("").into();
                        s.phase = meta["phase"].as_str().unwrap_or("waiting").into();
                        s.sso_pending = false;
                        s.error.clear();
                        s.consent = s.course.is_some();
                        if old != s.course.as_ref().map(|c| c.id.clone()) {
                            s.media_packets.clear();
                            s.inputs.clear();
                            s.binary.clear();
                            s.binary_bytes = 0;
                            pending_sync.clear();
                            event(&mut s, "course_changed", json!({}));
                        }
                    }
                    "session_expired" => {
                        let expired_msg = meta["message"]
                            .as_str()
                            .unwrap_or("教学登录已失效，请重新登录")
                            .to_owned();
                        generation += 1;
                        connections.clear();
                        token = None;
                        oidc_renew_at = None;
                        if active_oidc
                            && !auto_recover_attempted
                            && deployment.oidc_issuer().is_some()
                            && let Some(saved) = oidc::load_session(&deployment.role)
                        {
                            auto_recover_attempted = true;
                            match restore_oidc_session(
                                &http,
                                &relay,
                                &deployment.role,
                                saved,
                                incoming.clone(),
                                cancellation.clone(),
                                generation,
                            )
                            .await
                            {
                                Ok((secret, ls, expires_in)) => {
                                    lock_state(&state).file_queued = ls["file"].queued.clone();
                                    token = Some(secret);
                                    connections = ls;
                                    oidc_renew_at = oidc::has_saved_session(&deployment.role)
                                        .then(|| schedule_oidc_renewal(expires_in));
                                    continue;
                                }
                                Err(_) => {
                                    oidc::clear_saved_session(&deployment.role);
                                    lock_state(&state).has_saved_session = false;
                                }
                            }
                        }
                        active_oidc = false;
                        reset(&state, "logged_out");
                        lock_state(&state).error = expired_msg;
                    }
                    "error" => {
                        let mut s = lock_state(&state);
                        s.sso_pending = false;
                        s.error = meta["message"].as_str().unwrap_or("教学操作失败").into();
                    }
                    _ => {
                        if !packet.data.is_empty() {
                            let mut s = lock_state(&state);
                            if packet.kind == "frame" {
                                let id = meta["stream_id"].as_str().unwrap_or("").to_owned();
                                let full = meta["full"].as_bool().unwrap_or(false);
                                let course_id = s.course.as_ref().map(|c| c.id.clone());
                                if pending_sync.contains(&id) && !full {
                                    continue;
                                }
                                if s.binary_bytes + packet.data.len() > 64 * 1024 * 1024 {
                                    let mut dropped_streams: HashSet<String> = s
                                        .binary
                                        .iter()
                                        .filter(|p| p.kind == "frame")
                                        .filter_map(|p| {
                                            p.meta()
                                                .ok()
                                                .and_then(|m| m["stream_id"].as_str().map(str::to_owned))
                                        })
                                        .collect();
                                    if !id.is_empty() {
                                        dropped_streams.insert(id.clone());
                                    }
                                    s.binary.retain(|p| p.kind != "frame");
                                    s.binary_bytes = s
                                        .media_packets
                                        .iter()
                                        .map(|p| p.data.len())
                                        .sum::<usize>()
                                        + s.binary.iter().map(|p| p.data.len()).sum::<usize>();
                                    for sid in dropped_streams {
                                        pending_sync.insert(sid.clone());
                                        send_request_snapshot(
                                            &connections,
                                            course_id.as_deref(),
                                            &sid,
                                        );
                                    }
                                    continue;
                                }
                                if full {
                                    pending_sync.remove(&id);
                                }
                            }
                            if s.binary.len() >= 512 {
                                s.error = "教学功能队列繁忙".into();
                                continue;
                            }
                            let mut packet = packet;
                            packet.metadata = meta.to_string();
                            s.binary_bytes += packet.data.len();
                            s.binary.push_back(packet);
                        } else {
                            let mut s = lock_state(&state);
                            event(&mut s, &packet.kind, meta);
                        }
                    }
                }
                let _ = channel;
            }
        }
    }
    if let Some(tx) = sso_cancel {
        let _ = tx.send_replace(true);
    }
    connections.clear();
    reset(&state, "logged_out");
}

#[cfg(test)]
mod tests {
    use super::{Duration, oidc_renewal_delay};

    #[test]
    fn oidc_renewal_delay_clamps_expected_bounds() {
        assert_eq!(oidc_renewal_delay(None), Duration::from_secs(2700));
        assert_eq!(oidc_renewal_delay(Some(3600)), Duration::from_secs(2700));
        assert_eq!(oidc_renewal_delay(Some(30)), Duration::from_secs(60));
        assert_eq!(oidc_renewal_delay(Some(10000)), Duration::from_secs(3300));
    }
}
