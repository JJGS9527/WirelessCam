//! Each authenticated stream has its own base image. A new connection or a
//! resize always starts with the complete canvas, then only changed rectangles
//! cross loopback. There is no queue of stale images waiting to be encoded.
use super::{FRESH, Input, Wake};
use std::io::{self, Write};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, mpsc};
use std::thread;
use std::time::{Duration, Instant};
use tiny_http::Request;

struct StreamSlot(Arc<AtomicUsize>);

impl Drop for StreamSlot {
    fn drop(&mut self) {
        self.0.fetch_sub(1, Ordering::Release);
    }
}

pub(super) fn start(
    req: Request,
    tx: mpsc::SyncSender<Input>,
    wake: Wake,
    stop: Arc<AtomicBool>,
    count: Arc<AtomicUsize>,
) {
    count.fetch_add(1, Ordering::Relaxed);
    let slot = StreamSlot(count);
    let _ = thread::Builder::new()
        .name("wcam-panel-frames".into())
        .spawn(move || {
            let _slot = slot;
            let _ = serve(req, tx, wake, &stop);
        });
}

fn serve(
    req: Request,
    tx: mpsc::SyncSender<Input>,
    wake: Wake,
    stop: &AtomicBool,
) -> io::Result<()> {
    let mut out = req.into_writer();
    out.write_all(
        b"HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n\
        Transfer-Encoding: chunked\r\nCache-Control: no-store\r\n\
        Cross-Origin-Resource-Policy: same-origin\r\nX-Content-Type-Options: nosniff\r\n\
        Referrer-Policy: no-referrer\r\nX-Frame-Options: DENY\r\n\r\n",
    )?;
    out.flush()?;
    let mut base = Vec::new();
    let mut spare = Vec::new();
    let mut packet = Vec::new();
    let mut shape = (0, 0);
    let mut rectangles = Vec::new();
    while !stop.load(Ordering::Acquire) {
        let start = Instant::now();
        let (reply, rx) = mpsc::sync_channel(1);
        let body = if base.is_empty() {
            br#"{"forceFrame":true}"#.to_vec()
        } else {
            b"{}".to_vec()
        };
        if tx
            .try_send(Input {
                body,
                when: start,
                buffer: Some(spare),
                captured: false,
                reply,
            })
            .is_err()
        {
            break;
        }
        (wake.0)(wake.1);
        let Ok(frame) = rx.recv_timeout(FRESH) else {
            break;
        };
        let Ok(meta) = serde_json::from_slice::<serde_json::Value>(&frame.packet[4..]) else {
            break;
        };
        // Framing is independent of HTTP chunks. All integers are little-endian.
        // u32 record bytes, u32 JSON bytes, JSON, then [4*u16 x/y/w/h, RGBA]*.
        packet.clear();
        packet.extend_from_slice(&[0; 4]);
        packet.extend_from_slice(&frame.packet);
        spare = frame.pixels;
        if !spare.is_empty() {
            let w = meta["pw"].as_u64().unwrap_or_default() as usize;
            let h = meta["ph"].as_u64().unwrap_or_default() as usize;
            if w > 2305 || h > 1921 || w * h * 4 != spare.len() {
                break;
            }
            if shape != (w, h) {
                base.clear();
                shape = (w, h);
            }
            changes(&mut rectangles, &base, &spare, w, h);
            append_pixels(&mut packet, &rectangles, &spare, w);
            std::mem::swap(&mut base, &mut spare);
        }
        let len = (packet.len() - 4) as u32;
        packet[..4].copy_from_slice(&len.to_le_bytes());
        write!(out, "{:x}\r\n", packet.len())?;
        out.write_all(&packet)?;
        out.write_all(b"\r\n")?;
        out.flush()?;
        if meta["desktop"] == true {
            break;
        }
        let interval = if meta["moving"] == true {
            Duration::from_micros(16_667)
        } else {
            Duration::from_millis(65)
        };
        if let Some(wait) = interval.checked_sub(start.elapsed()) {
            thread::sleep(wait);
        }
    }
    out.write_all(b"0\r\n\r\n")?;
    out.flush()
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Rect {
    x: usize,
    y: usize,
    w: usize,
    h: usize,
}

fn changes(rects: &mut Vec<Rect>, base: &[u8], pixels: &[u8], width: usize, height: usize) {
    const TW: usize = 48;
    const TH: usize = 24;
    rects.clear();
    let whole = Rect {
        x: 0,
        y: 0,
        w: width,
        h: height,
    };
    if base.len() != pixels.len() {
        rects.push(whole);
        return;
    }
    // Build runs left to right, extending matching runs in the row above.
    // A large video area therefore costs one canvas upload in the usual case.
    for y in (0..height).step_by(TH) {
        let h = TH.min(height - y);
        let mut left = None;
        for x in (0..width).step_by(TW).chain(std::iter::once(width)) {
            let bytes = TW.min(width - x) * 4;
            let dirty = bytes != 0
                && (y..y + h).any(|row| {
                    let i = (row * width + x) * 4;
                    pixels[i..i + bytes] != base[i..i + bytes]
                });
            if dirty {
                left.get_or_insert(x);
            } else if let Some(start) = left.take() {
                let w = x - start;
                if let Some(r) = rects
                    .iter_mut()
                    .rev()
                    .find(|r| r.x == start && r.w == w && r.y + r.h == y)
                {
                    r.h += h;
                } else {
                    rects.push(Rect { x: start, y, w, h });
                    if rects.len() > 128 {
                        rects.clear();
                        rects.push(whole);
                        return;
                    }
                }
            }
        }
    }
}

fn append_pixels(packet: &mut Vec<u8>, rects: &[Rect], pixels: &[u8], width: usize) {
    for r in rects {
        for v in [r.x, r.y, r.w, r.h] {
            packet.extend_from_slice(&(v as u16).to_le_bytes());
        }
        packet.reserve(r.w * r.h * 4);
        for row in r.y..r.y + r.h {
            let i = (row * width + r.x) * 4;
            let start = packet.len();
            packet.extend_from_slice(&pixels[i..i + r.w * 4]);
            for pixel in packet[start..].chunks_exact_mut(4) {
                pixel.swap(0, 2);
                pixel[3] = 255;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn full_frame_and_single_edge_tile() {
        let (w, h) = (97, 49);
        let a = vec![0; w * h * 4];
        let mut rects = Vec::new();
        changes(&mut rects, &[], &a, w, h);
        assert_eq!(rects, [Rect { x: 0, y: 0, w, h }]);
        changes(&mut rects, &a, &a, w, h);
        assert!(rects.is_empty());
        let mut b = a.clone();
        b[a.len() - 4..].copy_from_slice(&[3, 22, 7, 0]);
        changes(&mut rects, &a, &b, w, h);
        let mut record = Vec::new();
        append_pixels(&mut record, &rects, &b, w);
        assert_eq!(record, [96, 0, 48, 0, 1, 0, 1, 0, 7, 22, 3, 255]);
    }

    #[test]
    fn bands_join_but_do_not_overwrite_the_gap() {
        let (w, h) = (192, 72);
        let a = vec![0; w * h * 4];
        let mut b = a.clone();
        for y in [0, 24, 68] {
            for x in [0, 48, 144] {
                b[(y * w + x) * 4] = 1;
            }
        }
        let mut rects = Vec::new();
        changes(&mut rects, &a, &b, w, h);
        assert_eq!(
            rects,
            [
                Rect {
                    x: 0,
                    y: 0,
                    w: 96,
                    h
                },
                Rect {
                    x: 144,
                    y: 0,
                    w: 48,
                    h
                },
            ]
        );
    }
}
