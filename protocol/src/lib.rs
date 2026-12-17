use prost::{Message, Oneof};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::io::{Error, ErrorKind, Result};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

pub const VERSION: u32 = 1;
pub const MAX_FRAME: usize = 64 * 1024 * 1024;

pub const INPUT_MOVE: u32 = 1;
pub const INPUT_BUTTON: u32 = 2;
pub const INPUT_WHEEL: u32 = 3;
pub const INPUT_KEY: u32 = 4;
pub const INPUT_TEXT: u32 = 5;
pub const INPUT_RELEASE_ALL: u32 = 6;

#[derive(Clone, PartialEq, Serialize, Deserialize, Message)]
pub struct ScreenInfo {
    #[prost(string, tag = "1")]
    pub name: String,
    #[prost(int32, tag = "2")]
    pub x: i32,
    #[prost(int32, tag = "3")]
    pub y: i32,
    #[prost(int32, tag = "4")]
    pub width: i32,
    #[prost(int32, tag = "5")]
    pub height: i32,
}

#[derive(Clone, PartialEq, Message)]
pub struct FrameHeader {
    #[prost(string, tag = "1")]
    pub course_id: String,
    #[prost(string, tag = "2")]
    pub source: String,
    #[prost(string, tag = "3")]
    pub stream_id: String,
    #[prost(uint64, tag = "4")]
    pub epoch: u64,
    #[prost(uint64, tag = "5")]
    pub sequence: u64,
    #[prost(bool, tag = "6")]
    pub full: bool,
    #[prost(message, repeated, tag = "7")]
    pub screens: Vec<ScreenInfo>,
    #[prost(string, repeated, tag = "8")]
    pub active_features: Vec<String>,
}

#[derive(Clone, PartialEq, Message)]
pub struct CursorHeader {
    #[prost(string, tag = "1")]
    pub course_id: String,
    #[prost(string, tag = "2")]
    pub source: String,
    #[prost(string, tag = "3")]
    pub stream_id: String,
    #[prost(bool, tag = "4")]
    pub visible: bool,
    #[prost(int32, tag = "5")]
    pub x: i32,
    #[prost(int32, tag = "6")]
    pub y: i32,
    #[prost(int32, tag = "7")]
    pub hot_x: i32,
    #[prost(int32, tag = "8")]
    pub hot_y: i32,
    #[prost(double, tag = "9")]
    pub scale: f64,
}

#[derive(Clone, PartialEq, Message)]
pub struct InputEvent {
    #[prost(string, tag = "1")]
    pub course_id: String,
    #[prost(string, tag = "2")]
    pub target: String,
    #[prost(string, tag = "3")]
    pub source: String,
    #[prost(string, tag = "4")]
    pub stream_id: String,
    #[prost(uint32, tag = "5")]
    pub kind: u32,
    #[prost(int32, tag = "6")]
    pub x: i32,
    #[prost(int32, tag = "7")]
    pub y: i32,
    #[prost(int32, tag = "8")]
    pub button: i32,
    #[prost(bool, tag = "9")]
    pub pressed: bool,
    #[prost(int32, tag = "10")]
    pub dx: i32,
    #[prost(int32, tag = "11")]
    pub dy: i32,
    #[prost(int32, tag = "12")]
    pub key: i32,
    #[prost(int32, tag = "13")]
    pub modifiers: i32,
    #[prost(uint32, tag = "14")]
    pub native_virtual: u32,
    #[prost(uint32, tag = "15")]
    pub native_scan: u32,
    #[prost(string, tag = "16")]
    pub text: String,
}

#[derive(Clone, PartialEq, Oneof)]
pub enum PacketPayload {
    #[prost(message, tag = "5")]
    Frame(FrameHeader),
    #[prost(message, tag = "6")]
    Cursor(CursorHeader),
    #[prost(message, tag = "7")]
    Input(InputEvent),
}

// 控制头和原始图像/文件均封装为 Protobuf；高频画面、光标与键鼠直接走强类型 payload。
#[derive(Clone, PartialEq, Message)]
pub struct Packet {
    #[prost(uint32, tag = "1")]
    pub version: u32,
    #[prost(string, tag = "2")]
    pub kind: String,
    #[prost(string, tag = "3")]
    pub metadata: String,
    #[prost(bytes = "vec", tag = "4")]
    pub data: Vec<u8>,
    #[prost(oneof = "PacketPayload", tags = "5, 6, 7")]
    pub payload: Option<PacketPayload>,
}

impl Packet {
    pub fn new(kind: &str, metadata: Value) -> Self {
        Self {
            version: VERSION,
            kind: kind.into(),
            metadata: metadata.to_string(),
            data: vec![],
            payload: None,
        }
    }

    pub fn binary(kind: &str, metadata: Value, data: Vec<u8>) -> Self {
        Self {
            data,
            ..Self::new(kind, metadata)
        }
    }

    pub fn frame(header: FrameHeader, data: Vec<u8>) -> Self {
        Self {
            version: VERSION,
            kind: "frame".into(),
            metadata: String::new(),
            data,
            payload: Some(PacketPayload::Frame(header)),
        }
    }

    pub fn cursor(header: CursorHeader, data: Vec<u8>) -> Self {
        Self {
            version: VERSION,
            kind: "cursor".into(),
            metadata: String::new(),
            data,
            payload: Some(PacketPayload::Cursor(header)),
        }
    }

    pub fn input(event: InputEvent) -> Self {
        Self {
            version: VERSION,
            kind: "input".into(),
            metadata: String::new(),
            data: vec![],
            payload: Some(PacketPayload::Input(event)),
        }
    }

    pub fn validate_header(&self) -> Result<()> {
        if self.version != VERSION || self.metadata.len() > 128 * 1024 || self.kind.len() > 64 {
            return Err(Error::new(
                ErrorKind::InvalidData,
                "教学协议版本或消息头无效",
            ));
        }
        if self.payload.is_some() && self.metadata.is_empty() {
            return Ok(());
        }
        serde_json::from_str::<Value>(&self.metadata)
            .map(|_| ())
            .map_err(Error::other)
    }

    pub fn meta(&self) -> Result<Value> {
        if self.version != VERSION || self.metadata.len() > 128 * 1024 || self.kind.len() > 64 {
            return Err(Error::new(
                ErrorKind::InvalidData,
                "教学协议版本或消息头无效",
            ));
        }
        if self.payload.is_some() && self.metadata.is_empty() {
            return Ok(Value::Object(Default::default()));
        }
        serde_json::from_str(&self.metadata).map_err(Error::other)
    }

    pub fn error(message: impl Into<String>) -> Self {
        Self::new("error", json!({"message":message.into()}))
    }
}

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq)]
pub struct Account {
    pub id: String,
    pub name: String,
    pub nickname: String,
    pub role: String,
    #[serde(default, rename = "teacherId")]
    pub teacher_id: Option<String>,
    #[serde(default, rename = "studentId")]
    pub student_id: Option<String>,
}
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq)]
pub struct Course {
    pub id: String,
    pub title: String,
    #[serde(rename = "teacherId")]
    pub teacher_id: String,
    #[serde(rename = "startsAt")]
    pub starts_at: i64,
    #[serde(rename = "endsAt")]
    pub ends_at: i64,
    pub state: String,
    #[serde(rename = "canClose")]
    pub can_close: bool,
    pub role: String,
}
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq)]
pub struct Member {
    pub id: String,
    pub account_id: String,
    pub name: String,
    pub nickname: String,
    pub role: String,
    pub online: bool,
}

pub async fn send<W: AsyncWrite + Unpin>(stream: &mut W, message: &Packet) -> Result<()> {
    let body = message.encode_to_vec();
    if body.is_empty() || body.len() > MAX_FRAME {
        return Err(Error::new(ErrorKind::InvalidData, "教学消息长度无效"));
    }
    stream.write_u32(body.len() as u32).await?;
    stream.write_all(&body).await?;
    stream.flush().await
}

// 进度属于连接，select! 取消 future 不丢失已读取的半包。
pub struct MessageReader<R> {
    stream: R,
    max_frame: usize,
    header: [u8; 4],
    header_read: usize,
    body: Vec<u8>,
    body_read: usize,
}
impl<R: AsyncRead + Unpin> MessageReader<R> {
    pub fn new(stream: R) -> Self {
        Self::with_limit(stream, MAX_FRAME)
    }
    pub fn with_limit(stream: R, max_frame: usize) -> Self {
        Self {
            stream,
            max_frame,
            header: [0; 4],
            header_read: 0,
            body: vec![],
            body_read: 0,
        }
    }
    pub async fn receive(&mut self) -> Result<Packet> {
        read_partial(&mut self.stream, &mut self.header, &mut self.header_read).await?;
        if self.body.is_empty() {
            let length = u32::from_be_bytes(self.header) as usize;
            if length == 0 || length > self.max_frame {
                return Err(Error::new(ErrorKind::InvalidData, "教学消息长度无效"));
            }
            self.body.resize(length, 0);
        }
        read_partial(&mut self.stream, &mut self.body, &mut self.body_read).await?;
        let result = Packet::decode(self.body.as_slice()).map_err(Error::other);
        self.header_read = 0;
        self.body_read = 0;
        self.body.clear();
        let packet = result?;
        packet.validate_header()?;
        Ok(packet)
    }
}
async fn read_partial<R: AsyncRead + Unpin>(
    stream: &mut R,
    buffer: &mut [u8],
    offset: &mut usize,
) -> Result<()> {
    while *offset < buffer.len() {
        let count = stream.read(&mut buffer[*offset..]).await?;
        if count == 0 {
            return Err(Error::new(
                ErrorKind::UnexpectedEof,
                "教学连接在消息完成前关闭",
            ));
        }
        *offset += count;
    }
    Ok(())
}
