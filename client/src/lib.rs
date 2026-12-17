pub mod oidc;
pub mod relay;
pub mod room;
pub mod updater;

use anyhow::{Context, Result, bail};
use classbridge_relay_protocol::{
    CursorHeader, FrameHeader, InputEvent, Packet, PacketPayload, ScreenInfo,
};
use room::{Command, Outgoing, Shared, Snapshot, lock_state};
use serde::Deserialize;
use std::{
    ffi::{CStr, CString, c_char},
    path::PathBuf,
    sync::{Arc, Mutex},
    time::Duration,
};
use tokio::{
    runtime::Runtime,
    sync::{mpsc, watch},
    task::JoinHandle,
};

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Options {
    pub role: String,
    pub deployment_file: PathBuf,
}

#[repr(C)]
pub struct CInputEvent {
    pub kind: u32,
    pub x: i32,
    pub y: i32,
    pub button: i32,
    pub pressed: u8,
    pub dx: i32,
    pub dy: i32,
    pub key: i32,
    pub modifiers: i32,
    pub native_virtual: u32,
    pub native_scan: u32,
    pub source: *mut c_char,
    pub stream_id: *mut c_char,
    pub text: *mut c_char,
}

#[repr(C)]
pub struct CMediaEvent {
    pub kind: u8,
    pub full: u8,
    pub visible: u8,
    pub epoch: u64,
    pub sequence: u64,
    pub x: i32,
    pub y: i32,
    pub hot_x: i32,
    pub hot_y: i32,
    pub scale: f64,
    pub stream_id: *mut c_char,
    pub source: *mut c_char,
    pub screens_json: *mut c_char,
    pub active_features_json: *mut c_char,
    pub data: *mut u8,
    pub length: usize,
}

pub struct Client {
    pub state: Shared,
    commands: Option<mpsc::Sender<Outgoing>>,
    cancel: watch::Sender<bool>,
    task: JoinHandle<()>,
    runtime: Runtime,
    _directory: tempfile::TempDir,
}

impl Client {
    pub fn new(options: Options) -> Result<Self> {
        if !matches!(options.role.as_str(), "teacher" | "student") {
            bail!("客户端角色无效");
        }
        let mut deployment: relay::Deployment = serde_json::from_slice(
            &std::fs::read(&options.deployment_file).context("无法读取安装包的中继服务器配置")?,
        )?;
        deployment.role = options.role.clone();
        deployment.resolve_paths(options.deployment_file.parent().context("配置路径无效")?);
        deployment.validate()?;
        let directory = tempfile::Builder::new()
            .prefix("koala-teaching-")
            .tempdir()?;
        let root = directory.path().to_owned();
        let mut ports = Vec::new();
        while ports.len() < 3 {
            let port = relay::free_port()?;
            if !ports.contains(&port) {
                ports.push(port);
            }
        }
        let issuer = deployment.oidc_issuer().unwrap_or("").to_owned();
        let has_saved = !issuer.is_empty() && oidc::has_saved_session(&options.role);
        let legacy_login_enabled = deployment.legacy_login_enabled;
        let saved_legacy = if legacy_login_enabled {
            oidc::load_legacy_credentials(&options.role)
        } else {
            None
        };
        let has_saved_legacy_credentials = saved_legacy.is_some();
        let saved_legacy_login = saved_legacy.map(|c| c.login).unwrap_or_default();
        let app_version = deployment.app_version().to_owned();
        let update_url = deployment.update_url().unwrap_or("").to_owned();
        let state = Arc::new(Mutex::new(Snapshot {
            role: options.role.clone(),
            phase: "logged_out".into(),
            user: None,
            courses: vec![],
            course: None,
            media_packets: std::collections::VecDeque::new(),
            inputs: std::collections::VecDeque::new(),
            binary: std::collections::VecDeque::new(),
            binary_bytes: 0,
            file_queue_bytes: 0,
            file_queued: Arc::new(std::sync::atomic::AtomicUsize::new(0)),
            error: String::new(),
            members: vec![],
            session_dir: root,
            veyon_port: ports[0],
            vnc_port: ports[1],
            worker_port: ports[2],
            member_id: String::new(),
            events: Vec::new(),
            consent: false,
            sso_pending: false,
            sso_auth_url: String::new(),
            has_saved_session: has_saved,
            has_saved_legacy_credentials,
            saved_legacy_login,
            oidc_issuer: issuer,
            legacy_login_enabled,
            app_version: app_version.clone(),
            update_url,
            update: updater::UpdateState::idle(&app_version),
        }));
        let (tx, rx) = mpsc::channel(128);
        let (cancel, cancelled) = watch::channel(false);
        let runtime = tokio::runtime::Builder::new_multi_thread()
            .worker_threads(2)
            .enable_all()
            .build()?;
        let task = runtime.spawn(room::actor(deployment, state.clone(), rx, cancelled));
        Ok(Self {
            state,
            commands: Some(tx),
            cancel,
            task,
            runtime,
            _directory: directory,
        })
    }

    pub fn command(&self, command: Command) -> Result<()> {
        self.send_binary(command, Vec::new())
    }

    pub fn send_binary(&self, mut command: Command, data: Vec<u8>) -> Result<()> {
        let action = command["action"]
            .as_str()
            .context("缺少教学操作")?
            .to_owned();
        let pre_course_action = matches!(
            action.as_str(),
            "login"
                | "start_sso"
                | "cancel_sso"
                | "restore_sso"
                | "authenticate_ticket"
                | "logout"
                | "disconnect"
                | "select_course"
                | "reopen_course"
                | "check_update"
                | "download_update"
        );
        if !pre_course_action {
            let state = lock_state(&self.state);
            let course = state.course.as_ref().context("请先进入 KLXOI 课堂")?;
            command["course_id"] = course.id.clone().into();
        }
        if data.len() > classbridge_relay_protocol::MAX_FRAME - 131072 {
            bail!("教学数据过大");
        }
        if matches!(
            action.as_str(),
            "login" | "start_sso" | "restore_sso" | "authenticate_ticket"
        ) && lock_state(&self.state).phase == "authenticating"
            && action != "authenticate_ticket"
        {
            bail!("正在登录，请稍候");
        }
        self.commands
            .as_ref()
            .context("客户端已关闭")?
            .try_send(Outgoing::Command {
                command,
                data,
            })
            .context("教学操作队列已满")?;
        if matches!(
            action.as_str(),
            "login" | "start_sso" | "restore_sso" | "authenticate_ticket"
        ) {
            let mut state = lock_state(&self.state);
            state.phase = "authenticating".into();
            state.error.clear();
        }
        Ok(())
    }

    fn send_typed(&self, packet: Packet) -> Result<()> {
        if packet.data.len() > classbridge_relay_protocol::MAX_FRAME - 131072 {
            bail!("教学数据过大");
        }
        self.commands
            .as_ref()
            .context("客户端已关闭")?
            .try_send(Outgoing::Typed(packet))
            .context("教学发送队列已满")?;
        Ok(())
    }

    fn current_course_id(&self) -> Result<String> {
        let state = lock_state(&self.state);
        Ok(state.course.as_ref().context("请先进入 KLXOI 课堂")?.id.clone())
    }

    pub fn snapshot(&self) -> Snapshot {
        lock_state(&self.state).view()
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        if let Some(commands) = self.commands.as_ref() {
            let _ = commands.try_send(Outgoing::Command {
                command: serde_json::json!({"action":"disconnect"}),
                data: vec![],
            });
            self.runtime.block_on(async {
                tokio::time::sleep(Duration::from_millis(120)).await;
            });
        }
        self.cancel.send_replace(true);
        self.commands.take();
        self.runtime.block_on(async {
            if tokio::time::timeout(Duration::from_secs(3), &mut self.task)
                .await
                .is_err()
            {
                self.task.abort();
                let _ = (&mut self.task).await;
            }
        });
    }
}

fn into_c_string(s: &str) -> *mut c_char {
    CString::new(s).unwrap_or_default().into_raw()
}

fn cstr_opt(ptr: *const c_char) -> String {
    if ptr.is_null() {
        return String::new();
    }
    unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .unwrap_or("")
        .to_owned()
}

fn response(result: Result<serde_json::Value>) -> *mut c_char {
    let value = match result {
        Ok(value) => serde_json::json!({"ok":true, "value":value}),
        Err(error) => serde_json::json!({"ok":false, "error":format!("{error:#}")}),
    };
    CString::new(value.to_string()).unwrap().into_raw()
}

// C++ 持有不透明指针；字符串必须经 classroom_string_free 归还 Rust 分配器。
fn boundary(f: impl FnOnce() -> Result<serde_json::Value>) -> *mut c_char {
    response(
        std::panic::catch_unwind(std::panic::AssertUnwindSafe(f))
            .unwrap_or_else(|_| Err(anyhow::anyhow!("考拉熊教学模块发生内部错误"))),
    )
}

#[unsafe(no_mangle)]
/// # Safety
/// `options` 必须指向有效的零结尾 UTF-8 字符串，`output` 必须指向可写指针。
pub unsafe extern "C" fn classroom_new(
    options: *const c_char,
    output: *mut *mut Client,
) -> *mut c_char {
    boundary(|| {
        if options.is_null() || output.is_null() {
            bail!("插件初始化参数为空");
        }
        unsafe {
            *output = std::ptr::null_mut();
        }
        let options = serde_json::from_str(unsafe { CStr::from_ptr(options) }.to_str()?)?;
        let client = Client::new(options)?;
        let snapshot = serde_json::to_value(client.snapshot())?;
        unsafe {
            *output = Box::into_raw(Box::new(client));
        }
        Ok(snapshot)
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// `client` 必须是本库创建且未释放的对象，`command` 必须是有效的零结尾字符串。
pub unsafe extern "C" fn classroom_command(
    client: *mut Client,
    command: *const c_char,
) -> *mut c_char {
    boundary(|| {
        if client.is_null() || command.is_null() {
            bail!("课堂对象或命令为空");
        }
        unsafe { &*client }.command(serde_json::from_str(
            unsafe { CStr::from_ptr(command) }.to_str()?,
        )?)?;
        Ok(serde_json::Value::Null)
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// `client` 必须是本库创建且未释放的对象，调用期间不能并发释放。
pub unsafe extern "C" fn classroom_snapshot(client: *mut Client) -> *mut c_char {
    boundary(|| {
        if client.is_null() {
            bail!("课堂对象为空");
        }
        Ok(serde_json::to_value(unsafe { &*client }.snapshot())?)
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// `client` 必须是本库创建且未释放的对象，调用期间不能并发释放。
pub unsafe extern "C" fn classroom_events(client: *mut Client) -> *mut c_char {
    boundary(|| {
        if client.is_null() {
            bail!("课堂对象为空");
        }
        let mut state = lock_state(&unsafe { &*client }.state);
        Ok(serde_json::to_value(std::mem::take(&mut state.events))?)
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// 非空指针必须由 `classroom_new` 返回，且只能释放一次；期间不能有并发调用。
pub unsafe extern "C" fn classroom_free(client: *mut Client) {
    if !client.is_null() {
        let _ = std::panic::catch_unwind(|| drop(unsafe { Box::from_raw(client) }));
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// 非空指针必须由本库的字符串返回接口分配，且只能释放一次。
pub unsafe extern "C" fn classroom_string_free(string: *mut c_char) {
    if !string.is_null() {
        drop(unsafe { CString::from_raw(string) });
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// 指针须有效，data 在长度为零时可为空，输入数据在调用期间可读。
pub unsafe extern "C" fn classroom_send_binary(
    client: *mut Client,
    command: *const c_char,
    data: *const u8,
    length: usize,
) -> *mut c_char {
    boundary(|| {
        if client.is_null()
            || command.is_null()
            || (data.is_null() && length != 0)
            || length > classbridge_relay_protocol::MAX_FRAME
        {
            bail!("教学数据参数无效");
        }
        let command = serde_json::from_str(unsafe { CStr::from_ptr(command) }.to_str()?)?;
        let bytes = if length == 0 {
            vec![]
        } else {
            unsafe { std::slice::from_raw_parts(data, length) }.to_vec()
        };
        unsafe { &*client }.send_binary(command, bytes)?;
        Ok(serde_json::Value::Null)
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// output/length须可写，返回的字节缓冲需通过classroom_bytes_free归还。
pub unsafe extern "C" fn classroom_binary_next(
    client: *mut Client,
    output: *mut *mut u8,
    length: *mut usize,
) -> *mut c_char {
    boundary(|| {
        if client.is_null() || output.is_null() || length.is_null() {
            bail!("教学数据输出参数无效");
        }
        unsafe {
            *output = std::ptr::null_mut();
            *length = 0;
        }
        let mut state = lock_state(&unsafe { &*client }.state);
        let Some(packet) = state.binary.pop_front() else {
            return Ok(serde_json::Value::Null);
        };
        state.binary_bytes = state.binary_bytes.saturating_sub(packet.data.len());
        let metadata = packet.meta()?;
        let buffer = packet.data.into_boxed_slice();
        let size = buffer.len();
        let raw = Box::into_raw(buffer) as *mut u8;
        unsafe {
            *output = raw;
            *length = size;
        }
        Ok(metadata)
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// data和length必须来自classroom_binary_next，且只释放一次。
pub unsafe extern "C" fn classroom_bytes_free(data: *mut u8, length: usize) {
    if !data.is_null() {
        drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(data, length)) });
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `client` 与传入 C 字符串指针须在调用期间有效。零 JSON 发送远程输入事件。
pub unsafe extern "C" fn classroom_send_input(
    client: *mut Client,
    target: *const c_char,
    stream_id: *const c_char,
    kind: u32,
    x: i32,
    y: i32,
    button: i32,
    pressed: u8,
    dx: i32,
    dy: i32,
    key: i32,
    modifiers: i32,
    native_virtual: u32,
    native_scan: u32,
    text: *const c_char,
) -> i32 {
    if client.is_null() || target.is_null() || stream_id.is_null() {
        return 0;
    }
    let client_ref = unsafe { &*client };
    let Ok(course_id) = client_ref.current_course_id() else {
        return 0;
    };
    let ev = InputEvent {
        course_id,
        target: cstr_opt(target),
        source: String::new(),
        stream_id: cstr_opt(stream_id),
        kind,
        x,
        y,
        button,
        pressed: pressed != 0,
        dx,
        dy,
        key,
        modifiers,
        native_virtual,
        native_scan,
        text: cstr_opt(text),
    };
    i32::from(client_ref.send_typed(Packet::input(ev)).is_ok())
}

#[unsafe(no_mangle)]
/// # Safety
/// `out` 必须可写；若返回 1 须调用 `classroom_input_free(out)`。
pub unsafe extern "C" fn classroom_next_input(client: *mut Client, out: *mut CInputEvent) -> i32 {
    if client.is_null() || out.is_null() {
        return 0;
    }
    let mut state = lock_state(&unsafe { &*client }.state);
    let Some(ev) = state.inputs.pop_front() else {
        return 0;
    };
    unsafe {
        *out = CInputEvent {
            kind: ev.kind,
            x: ev.x,
            y: ev.y,
            button: ev.button,
            pressed: u8::from(ev.pressed),
            dx: ev.dx,
            dy: ev.dy,
            key: ev.key,
            modifiers: ev.modifiers,
            native_virtual: ev.native_virtual,
            native_scan: ev.native_scan,
            source: into_c_string(&ev.source),
            stream_id: into_c_string(&ev.stream_id),
            text: into_c_string(&ev.text),
        };
    }
    1
}

#[unsafe(no_mangle)]
/// # Safety
/// `ev` 必须由 `classroom_next_input` 填充，且仅释放一次。
pub unsafe extern "C" fn classroom_input_free(ev: *mut CInputEvent) {
    if ev.is_null() {
        return;
    }
    unsafe {
        classroom_string_free((*ev).source);
        classroom_string_free((*ev).stream_id);
        classroom_string_free((*ev).text);
        (*ev).source = std::ptr::null_mut();
        (*ev).stream_id = std::ptr::null_mut();
        (*ev).text = std::ptr::null_mut();
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `client` 与 `stream_id` 须有效，零 JSON 发送光标更新。
pub unsafe extern "C" fn classroom_send_cursor(
    client: *mut Client,
    stream_id: *const c_char,
    visible: u8,
    x: i32,
    y: i32,
    hot_x: i32,
    hot_y: i32,
    scale: f64,
    data: *const u8,
    length: usize,
) -> i32 {
    if client.is_null()
        || stream_id.is_null()
        || (data.is_null() && length != 0)
        || length > classbridge_relay_protocol::MAX_FRAME
    {
        return 0;
    }
    let client_ref = unsafe { &*client };
    let Ok(course_id) = client_ref.current_course_id() else {
        return 0;
    };
    let bytes = if length == 0 {
        vec![]
    } else {
        unsafe { std::slice::from_raw_parts(data, length) }.to_vec()
    };
    let hdr = CursorHeader {
        course_id,
        source: String::new(),
        stream_id: cstr_opt(stream_id),
        visible: visible != 0,
        x,
        y,
        hot_x,
        hot_y,
        scale,
    };
    i32::from(client_ref.send_typed(Packet::cursor(hdr, bytes)).is_ok())
}

#[unsafe(no_mangle)]
/// # Safety
/// `client`、`stream_id`、`data` 须有效，发送强类型画面包。
pub unsafe extern "C" fn classroom_send_frame(
    client: *mut Client,
    stream_id: *const c_char,
    epoch: u64,
    sequence: u64,
    full: u8,
    screens_json: *const c_char,
    data: *const u8,
    length: usize,
) -> i32 {
    if client.is_null()
        || stream_id.is_null()
        || (data.is_null() && length != 0)
        || length > classbridge_relay_protocol::MAX_FRAME
    {
        return 0;
    }
    let client_ref = unsafe { &*client };
    let Ok(course_id) = client_ref.current_course_id() else {
        return 0;
    };
    let screens: Vec<ScreenInfo> = if screens_json.is_null() {
        vec![]
    } else {
        let raw = cstr_opt(screens_json);
        if raw.is_empty() {
            vec![]
        } else {
            serde_json::from_str(&raw).unwrap_or_default()
        }
    };
    let bytes = if length == 0 {
        vec![]
    } else {
        unsafe { std::slice::from_raw_parts(data, length) }.to_vec()
    };
    let hdr = FrameHeader {
        course_id,
        source: String::new(),
        stream_id: cstr_opt(stream_id),
        epoch,
        sequence,
        full: full != 0,
        screens,
        active_features: vec![],
    };
    i32::from(client_ref.send_typed(Packet::frame(hdr, bytes)).is_ok())
}

#[unsafe(no_mangle)]
/// # Safety
/// `out` 必须可写；若返回 1 须调用 `classroom_media_free(out)`。
pub unsafe extern "C" fn classroom_next_media(client: *mut Client, out: *mut CMediaEvent) -> i32 {
    if client.is_null() || out.is_null() {
        return 0;
    }
    let mut state = lock_state(&unsafe { &*client }.state);
    let Some(packet) = state.media_packets.pop_front() else {
        return 0;
    };
    state.binary_bytes = state.binary_bytes.saturating_sub(packet.data.len());
    let buffer = packet.data.into_boxed_slice();
    let size = buffer.len();
    let raw = if size == 0 {
        std::ptr::null_mut()
    } else {
        Box::into_raw(buffer) as *mut u8
    };
    match packet.payload {
        Some(PacketPayload::Frame(fh)) => {
            let screens_str = if fh.screens.is_empty() {
                String::new()
            } else {
                serde_json::to_string(&fh.screens).unwrap_or_default()
            };
            let features_str = if fh.active_features.is_empty() {
                String::new()
            } else {
                serde_json::to_string(&fh.active_features).unwrap_or_default()
            };
            unsafe {
                *out = CMediaEvent {
                    kind: 1,
                    full: u8::from(fh.full),
                    visible: 0,
                    epoch: fh.epoch,
                    sequence: fh.sequence,
                    x: 0,
                    y: 0,
                    hot_x: 0,
                    hot_y: 0,
                    scale: 1.0,
                    stream_id: into_c_string(&fh.stream_id),
                    source: into_c_string(&fh.source),
                    screens_json: into_c_string(&screens_str),
                    active_features_json: into_c_string(&features_str),
                    data: raw,
                    length: size,
                };
            }
            1
        }
        Some(PacketPayload::Cursor(ch)) => {
            unsafe {
                *out = CMediaEvent {
                    kind: 2,
                    full: 0,
                    visible: u8::from(ch.visible),
                    epoch: 0,
                    sequence: 0,
                    x: ch.x,
                    y: ch.y,
                    hot_x: ch.hot_x,
                    hot_y: ch.hot_y,
                    scale: ch.scale,
                    stream_id: into_c_string(&ch.stream_id),
                    source: into_c_string(&ch.source),
                    screens_json: std::ptr::null_mut(),
                    active_features_json: std::ptr::null_mut(),
                    data: raw,
                    length: size,
                };
            }
            1
        }
        _ => {
            if !raw.is_null() {
                drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(raw, size)) });
            }
            0
        }
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `ev` 必须由 `classroom_next_media` 填充，且仅释放一次。
pub unsafe extern "C" fn classroom_media_free(ev: *mut CMediaEvent) {
    if ev.is_null() {
        return;
    }
    unsafe {
        classroom_string_free((*ev).stream_id);
        classroom_string_free((*ev).source);
        classroom_string_free((*ev).screens_json);
        classroom_string_free((*ev).active_features_json);
        classroom_bytes_free((*ev).data, (*ev).length);
        (*ev).stream_id = std::ptr::null_mut();
        (*ev).source = std::ptr::null_mut();
        (*ev).screens_json = std::ptr::null_mut();
        (*ev).active_features_json = std::ptr::null_mut();
        (*ev).data = std::ptr::null_mut();
        (*ev).length = 0;
    }
}
