use classbridge_relay_protocol::{MessageReader, Packet, send};
use std::{io::ErrorKind, time::Duration};
use tokio::{io::AsyncWriteExt, sync::mpsc, time::timeout};

async fn interrupted_at(split: usize) {
    let message = Packet::binary(
        "frame",
        serde_json::json!({"demo_id":"演示会话"}),
        "屏幕画面".repeat(1024).into_bytes(),
    );
    let mut encoded = Vec::new();
    send(&mut encoded, &message).await.unwrap();
    let (mut output, input) = tokio::io::duplex(encoded.len() * 2);
    let mut input = MessageReader::new(input);
    output.write_all(&encoded[..split]).await.unwrap();
    assert!(
        timeout(Duration::from_millis(5), input.receive())
            .await
            .is_err(),
        "半包读取应该等待剩余字节"
    );
    output.write_all(&encoded[split..]).await.unwrap();
    let received = timeout(Duration::from_secs(1), input.receive())
        .await
        .expect("读取半包恢复后超时")
        .expect("被其他事件打断后，消息不应错位");
    assert_eq!(received.data, "屏幕画面".repeat(1024).as_bytes());
    assert_eq!(received.meta().unwrap()["demo_id"], "演示会话");
}

#[tokio::test]
async fn interrupted_header_preserves_bytes() {
    interrupted_at(2).await;
}

#[tokio::test]
async fn interrupted_body_preserves_bytes() {
    interrupted_at(23).await;
}

#[tokio::test]
async fn fragmented_frames_and_heartbeats_keep_the_connection_synchronized() {
    timeout(Duration::from_secs(5), async {
        let (mut output, input) = tokio::io::duplex(4096);
        let (interrupt, mut interrupted) = mpsc::channel(1);
        let (resume, mut resumed) = mpsc::channel(1);
        let writer = tokio::spawn(async move {
            for sequence in 0..96 {
                let message = if sequence % 8 == 0 {
                    Packet::new("pong", serde_json::json!({}))
                } else {
                    Packet::binary(
                        "frame",
                        serde_json::json!({"sequence":sequence}),
                        "屏幕画面".repeat(1024).into_bytes(),
                    )
                };
                let mut bytes = Vec::new();
                send(&mut bytes, &message).await.unwrap();
                for fragment in bytes.chunks(1021) {
                    output.write_all(fragment).await.unwrap();
                    interrupt.send(()).await.unwrap();
                    resumed.recv().await.unwrap();
                }
            }
        });
        let mut reader = MessageReader::new(input);
        let mut sequence = 0;
        let mut interrupts_open = true;
        loop {
            tokio::select! {
                // 先消费已经到达的半包，再处理其他事件，稳定复现接收 future 被取消。
                biased;
                message = reader.receive() => match message {
                    Ok(packet) => {
                        if sequence % 8 == 0 { assert_eq!(packet.kind, "pong"); }
                        else {
                            assert_eq!(packet.meta().unwrap()["sequence"], sequence);
                            assert_eq!(packet.data, "屏幕画面".repeat(1024).as_bytes());
                        }
                        sequence += 1;
                    }
                    Err(error) if error.kind() == ErrorKind::UnexpectedEof => break,
                    other => panic!("连续演示数据与心跳读取失败：{other:?}"),
                },
                event = interrupted.recv(), if interrupts_open => {
                    if event.is_some() {
                        resume.send(()).await.unwrap();
                    } else {
                        interrupts_open = false;
                    }
                }
            }
        }
        writer.await.unwrap();
        assert_eq!(sequence, 96);
    })
    .await
    .expect("持续分片与心跳测试超时");
}

#[tokio::test]
async fn invalid_lengths_are_rejected_before_reading_the_body() {
    for length in [0, 1025] {
        let (mut output, input) = tokio::io::duplex(4);
        output.write_u32(length).await.unwrap();
        let error = MessageReader::with_limit(input, 1024)
            .receive()
            .await
            .unwrap_err();
        assert_eq!(error.kind(), ErrorKind::InvalidData);
    }
}

#[tokio::test]
async fn typed_payload_packets_roundtrip_without_json_metadata() {
    use classbridge_relay_protocol::{
        CursorHeader, FrameHeader, INPUT_MOVE, InputEvent, PacketPayload, ScreenInfo,
    };

    let packets = vec![
        Packet::frame(
            FrameHeader {
                course_id: "c-1".into(),
                source: "m-1".into(),
                stream_id: "s-1".into(),
                epoch: 2,
                sequence: 42,
                full: true,
                screens: vec![ScreenInfo {
                    name: "DP-1".into(),
                    x: 0,
                    y: 0,
                    width: 1920,
                    height: 1080,
                }],
                active_features: vec![],
            },
            vec![1, 2, 3, 4],
        ),
        Packet::cursor(
            CursorHeader {
                course_id: "c-1".into(),
                source: "m-1".into(),
                stream_id: "s-1".into(),
                visible: true,
                x: 120,
                y: 240,
                hot_x: 2,
                hot_y: 3,
                scale: 1.5,
            },
            vec![9, 8],
        ),
        Packet::input(InputEvent {
            course_id: "c-1".into(),
            target: "m-2".into(),
            source: "m-1".into(),
            stream_id: "s-1".into(),
            kind: INPUT_MOVE,
            x: 500,
            y: 300,
            ..Default::default()
        }),
    ];

    let mut wire = Vec::new();
    for p in &packets {
        assert!(p.metadata.is_empty());
        send(&mut wire, p).await.unwrap();
    }
    let mut reader = MessageReader::new(wire.as_slice());
    let f = reader.receive().await.unwrap();
    assert!(matches!(f.payload, Some(PacketPayload::Frame(ref h)) if h.sequence == 42 && h.full));
    assert_eq!(f.data, vec![1, 2, 3, 4]);
    let c = reader.receive().await.unwrap();
    assert!(matches!(c.payload, Some(PacketPayload::Cursor(ref h)) if h.x == 120 && h.visible));
    let i = reader.receive().await.unwrap();
    assert!(matches!(i.payload, Some(PacketPayload::Input(ref ev)) if ev.kind == INPUT_MOVE && ev.x == 500));
}
