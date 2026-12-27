//! Runs the Windows client against the actual Swift protocol core with a loopback
//! transport. No phone, saved credentials, external network or camera is involved.
use serde_json::{Value, json};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::process::{Command, Stdio};
use std::sync::atomic::AtomicBool;
use std::time::Duration;
use wcam_core::{http, net};

fn send(s: &mut TcpStream, message: Value) -> (u8, Vec<u8>) {
    net::write_frame(s, net::FRAME_JSON, message.to_string().as_bytes()).unwrap();
    net::read_frame(s).unwrap()
}

#[test]
#[ignore = "requires WCAM_SWIFT_CHECKS pointing to the compiled ios/Tests executable"]
fn swift_phone_to_windows() {
    let mut child = Command::new(std::env::var_os("WCAM_SWIFT_CHECKS").unwrap())
        .arg("--bridge")
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let mut input = child.stdin.take().unwrap();
    let mut output = BufReader::new(child.stdout.take().unwrap());
    let mut swift = move |request: &[u8]| -> Vec<u8> {
        serde_json::to_writer(&mut input, request).unwrap();
        input.write_all(b"\n").unwrap();
        input.flush().unwrap();
        let mut reply = String::new();
        assert!(
            output.read_line(&mut reply).unwrap() > 0,
            "Swift peer closed"
        );
        serde_json::from_str(&reply).unwrap()
    };
    let pin = String::from_utf8(swift(b"pin")).unwrap();
    let host = "127.0.0.1";
    let found = net::parse_reply(&swift(b"WCAM_DISCOVER"), host.parse().unwrap()).unwrap();
    assert_eq!(found.name, "iPhone-AABB22");
    assert_eq!(found.control_port, net::CONTROL_PORT);
    let control = TcpListener::bind((host, 0)).unwrap();
    let port = control.local_addr().unwrap().port();
    let files = TcpListener::bind((host, 0)).unwrap();
    let http_port = files.local_addr().unwrap().port();
    let server = std::thread::spawn(move || {
        // Preserve the wire bytes rather than reserializing the PC's commands.
        for count in [1, 4, 1] {
            let (mut s, _) = control.accept().unwrap();
            s.set_read_timeout(Some(Duration::from_secs(10))).unwrap();
            for _ in 0..count {
                let mut length = [0u8; 4];
                s.read_exact(&mut length).unwrap();
                let n = u32::from_be_bytes(length) as usize;
                assert!((2..=131072).contains(&n));
                let mut buf = length.to_vec();
                buf.resize(4 + n, 0);
                s.read_exact(&mut buf[4..]).unwrap();
                s.write_all(&swift(&buf)).unwrap();
            }
        }
        for _ in 0..6 {
            let (mut s, _) = files.accept().unwrap();
            s.set_read_timeout(Some(Duration::from_secs(10))).unwrap();
            let mut header = Vec::new();
            let mut reader = BufReader::new(&s);
            while !header.ends_with(b"\r\n\r\n") {
                assert!(reader.read_until(b'\n', &mut header).unwrap() > 0);
            }
            s.write_all(&swift(&header)).unwrap();
        }
    });
    assert!(matches!(net::connect(host, port, "", "", "test"),
        Err(net::ConnectError::Refused { code, .. }) if code == "pin_required"));
    let (mut s, welcome) = net::connect(host, port, "", &pin, "test").unwrap();
    assert_eq!(welcome["device"]["platform"], "iOS");
    assert_eq!(welcome["capabilities"]["focusUnit"], "position");
    assert_eq!(welcome["capabilities"]["canFaceShape"], true);
    assert_eq!(welcome["capabilities"]["canPhotoDuringRecording"], false);
    assert_eq!(welcome["capabilities"]["maxVideoPhotoFps"], 30);
    let token = welcome["token"].as_str().unwrap().to_owned();
    let (_, bytes) = send(&mut s, json!({"type":"ping","id":4,"t0":68000}));
    let pong: Value = serde_json::from_slice(&bytes).unwrap();
    assert_eq!(pong["t0"], 68000);
    assert_eq!(pong["t1"], 100000);
    let (_, bytes) = send(
        &mut s,
        json!({"type":"set","settings":{
        "beautyEnabled":true,"beautyNose":33,"beautyChin":-40,"focusDistance":0.6}}),
    );
    let settings: Value = serde_json::from_slice(&bytes).unwrap();
    assert_eq!(settings["settings"]["beautyNose"], 33);
    assert_eq!(settings["settings"]["beautyChin"], -40);
    let (kind, bytes) = send(&mut s, json!({"type":"keyframe"}));
    assert_eq!(kind, net::FRAME_VIDEO);
    let (flags, pts, nal) = net::parse_video(&bytes).unwrap();
    assert_eq!((flags, pts), (1, 50000));
    assert_eq!(
        nal,
        &[0, 0, 0, 1, 0x67, 0, 0, 0, 1, 0x68, 0, 0, 0, 1, 0x65, 0x11]
    );
    drop(s);
    let (_, restored) = net::connect(host, port, &token, "", "test").unwrap();
    assert_eq!(restored["sourceId"], welcome["sourceId"]);
    assert_eq!(restored["settings"]["beautyChin"], -40);
    let mut target = http::Target {
        ip: host.to_owned(),
        port: http_port,
        token: "bad".into(),
    };
    assert!(matches!(
        http::list(&target),
        Err(http::HttpError::Status(403))
    ));
    target.token = token;
    let list = http::list(&target).unwrap();
    assert_eq!(list.len(), 2);
    let video = list.iter().find(|f| f.name.ends_with(".mp4")).unwrap();
    assert_eq!(video.size, b"synthetic test fixture".len() as u64);
    let part = std::env::temp_dir().join(format!("wcam-ios-{}-{}.part", std::process::id(), port));
    let mut file = std::fs::File::create_new(&part).unwrap();
    file.write_all(b"synthetic ").unwrap();
    drop(file);
    let cancel = AtomicBool::new(false);
    for _ in 0..2 {
        let size = http::download(&target, &video.name, &part, &cancel, |_, _| {}).unwrap();
        assert_eq!(size, video.size);
        assert_eq!(std::fs::read(&part).unwrap(), b"synthetic test fixture");
    }
    std::fs::remove_file(&part).unwrap();
    http::delete(&target, &video.name).unwrap();
    assert_eq!(http::list(&target).unwrap().len(), 1);
    server.join().unwrap();
    assert!(child.wait().unwrap().success());
}
