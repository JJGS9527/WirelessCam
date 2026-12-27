//! WAV files of 32-bit float samples: the PC microphone recording (written while recording,
//! read when the video is put together).

use std::fs::File;
use std::io::{self, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::Path;

const WAVE_FORMAT_PCM: u16 = 1;
const WAVE_FORMAT_IEEE_FLOAT: u16 = 3;
const HEADER_LEN: u64 = 44;

fn header(rate: u32, channels: u16, frames: u64) -> [u8; 44] {
    let block = u32::from(channels) * 4;
    // Files over 4 GB cannot say their size; readers then use the file length.
    let data_len = u32::try_from(frames * u64::from(block)).unwrap_or(u32::MAX - 36).min(u32::MAX - 36);
    let mut h = [0u8; 44];
    h[0..4].copy_from_slice(b"RIFF");
    h[4..8].copy_from_slice(&(36 + data_len).to_le_bytes());
    h[8..12].copy_from_slice(b"WAVE");
    h[12..16].copy_from_slice(b"fmt ");
    h[16..20].copy_from_slice(&16u32.to_le_bytes());
    h[20..22].copy_from_slice(&WAVE_FORMAT_IEEE_FLOAT.to_le_bytes());
    h[22..24].copy_from_slice(&channels.to_le_bytes());
    h[24..28].copy_from_slice(&rate.to_le_bytes());
    h[28..32].copy_from_slice(&(rate * block).to_le_bytes());
    h[32..34].copy_from_slice(&(block as u16).to_le_bytes());
    h[34..36].copy_from_slice(&32u16.to_le_bytes());
    h[36..40].copy_from_slice(b"data");
    h[40..44].copy_from_slice(&data_len.to_le_bytes());
    h
}

pub struct WavWriter {
    out: BufWriter<File>,
    rate: u32,
    channels: u16,
    frames: u64,
}

impl WavWriter {
    pub fn create(path: &Path, rate: u32, channels: u16) -> io::Result<WavWriter> {
        let mut out = BufWriter::with_capacity(256 * 1024, File::create(path)?);
        out.write_all(&header(rate, channels, 0))?;
        Ok(WavWriter { out, rate, channels, frames: 0 })
    }

    pub fn rate(&self) -> u32 {
        self.rate
    }

    pub fn channels(&self) -> u16 {
        self.channels
    }

    pub fn frames(&self) -> u64 {
        self.frames
    }

    /// One frame: `channels` samples.
    pub fn write_frame(&mut self, samples: &[f32]) -> io::Result<()> {
        for &s in &samples[..usize::from(self.channels)] {
            self.out.write_all(&s.to_le_bytes())?;
        }
        self.frames += 1;
        Ok(())
    }

    pub fn write_silence(&mut self, frames: u64) -> io::Result<()> {
        let zero = [0u8; 4];
        for _ in 0..frames * u64::from(self.channels) {
            self.out.write_all(&zero)?;
        }
        self.frames += frames;
        Ok(())
    }

    /// Writes the final sizes into the header. Returns the number of frames.
    pub fn finish(self) -> io::Result<u64> {
        let frames = self.frames;
        let (rate, channels) = (self.rate, self.channels);
        let mut f = self.out.into_inner().map_err(|e| e.into_error())?;
        f.seek(SeekFrom::Start(0))?;
        f.write_all(&header(rate, channels, frames))?;
        f.sync_all()?;
        Ok(frames)
    }
}

/// Reads float (or 16-bit PCM) WAV files with random access by frame.
pub struct WavReader {
    file: File,
    data_offset: u64,
    frames: u64,
    channels: u16,
    rate: u32,
    float: bool,
}

impl WavReader {
    pub fn open(path: &Path) -> io::Result<WavReader> {
        let mut file = File::open(path)?;
        let file_len = file.metadata()?.len();
        let bad = |m: &str| io::Error::new(io::ErrorKind::InvalidData, m.to_string());
        let mut riff = [0u8; 12];
        file.read_exact(&mut riff)?;
        if &riff[0..4] != b"RIFF" || &riff[8..12] != b"WAVE" {
            return Err(bad("not a WAV file"));
        }
        let mut pos = 12u64;
        let mut format: Option<(u16, u16, u32, u16)> = None;
        loop {
            let mut ch = [0u8; 8];
            if file.read_exact(&mut ch).is_err() {
                return Err(bad("no data chunk"));
            }
            let size = u64::from(u32::from_le_bytes([ch[4], ch[5], ch[6], ch[7]]));
            pos += 8;
            match &ch[0..4] {
                b"fmt " => {
                    let mut f = vec![0u8; size.min(64) as usize];
                    file.read_exact(&mut f)?;
                    if f.len() < 16 {
                        return Err(bad("short fmt chunk"));
                    }
                    let mut tag = u16::from_le_bytes([f[0], f[1]]);
                    let channels = u16::from_le_bytes([f[2], f[3]]);
                    let rate = u32::from_le_bytes([f[4], f[5], f[6], f[7]]);
                    let bits = u16::from_le_bytes([f[14], f[15]]);
                    if tag == 0xFFFE && f.len() >= 26 {
                        tag = u16::from_le_bytes([f[24], f[25]]); // WAVE_FORMAT_EXTENSIBLE sub-format
                    }
                    format = Some((tag, channels, rate, bits));
                    pos += size;
                    file.seek(SeekFrom::Start(pos + (size & 1)))?;
                    pos += size & 1;
                }
                b"data" => {
                    let (tag, channels, rate, bits) = format.ok_or_else(|| bad("data before fmt"))?;
                    let float = match (tag, bits) {
                        (WAVE_FORMAT_IEEE_FLOAT, 32) => true,
                        (WAVE_FORMAT_PCM, 16) => false,
                        _ => return Err(bad("unsupported sample format")),
                    };
                    if channels == 0 || rate == 0 {
                        return Err(bad("bad format"));
                    }
                    let block = u64::from(channels) * if float { 4 } else { 2 };
                    // A file that was not finished (the app stopped) still says 0 here.
                    let available = file_len.saturating_sub(pos);
                    let len = if size == 0 || size > available || size >= u64::from(u32::MAX - 36) { available } else { size };
                    return Ok(WavReader { file, data_offset: pos, frames: len / block, channels, rate, float });
                }
                _ => {
                    pos += size + (size & 1);
                    file.seek(SeekFrom::Start(pos))?;
                }
            }
        }
    }

    pub fn frames(&self) -> u64 {
        self.frames
    }

    pub fn channels(&self) -> u16 {
        self.channels
    }

    pub fn rate(&self) -> u32 {
        self.rate
    }

    /// Reads frames starting at `first` into `out` (interleaved). Frames past the end are zeros.
    pub fn read(&mut self, first: u64, out: &mut [f32]) -> io::Result<()> {
        let ch = u64::from(self.channels);
        let want = out.len() as u64 / ch;
        let have = self.frames.saturating_sub(first).min(want);
        out.fill(0.0);
        if have == 0 {
            return Ok(());
        }
        let bytes_per = if self.float { 4 } else { 2 };
        self.file.seek(SeekFrom::Start(self.data_offset + first * ch * bytes_per))?;
        let mut raw = vec![0u8; (have * ch * bytes_per) as usize];
        self.file.read_exact(&mut raw)?;
        if self.float {
            for (o, b) in out.iter_mut().zip(raw.chunks_exact(4)) {
                *o = f32::from_le_bytes([b[0], b[1], b[2], b[3]]);
            }
        } else {
            for (o, b) in out.iter_mut().zip(raw.chunks_exact(2)) {
                *o = f32::from(i16::from_le_bytes([b[0], b[1]])) / 32768.0;
            }
        }
        Ok(())
    }
}

pub fn header_len() -> u64 {
    HEADER_LEN
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp(name: &str) -> std::path::PathBuf {
        std::env::temp_dir().join(format!("wcam-wav-{}-{name}", std::process::id()))
    }

    #[test]
    fn round_trip() {
        let p = temp("rt.wav");
        let mut w = WavWriter::create(&p, 48_000, 2).unwrap();
        for i in 0..1000 {
            w.write_frame(&[i as f32 / 1000.0, -(i as f32) / 1000.0]).unwrap();
        }
        w.write_silence(10).unwrap();
        assert_eq!(w.finish().unwrap(), 1010);
        let mut r = WavReader::open(&p).unwrap();
        assert_eq!((r.frames(), r.channels(), r.rate()), (1010, 2, 48_000));
        let mut buf = vec![0f32; 8];
        r.read(500, &mut buf).unwrap();
        assert_eq!(buf[0], 0.5);
        assert_eq!(buf[1], -0.5);
        // Past the end: zeros.
        r.read(1008, &mut buf).unwrap();
        assert_eq!(buf, vec![0.0; 8]);
        std::fs::remove_file(&p).unwrap();
    }

    #[test]
    fn unfinished_file_uses_its_length() {
        let p = temp("open.wav");
        let mut w = WavWriter::create(&p, 44_100, 1).unwrap();
        for _ in 0..300 {
            w.write_frame(&[0.25]).unwrap();
        }
        // Not finished: the header still says 0 frames.
        drop(w);
        let r = WavReader::open(&p).unwrap();
        assert_eq!(r.frames(), 300);
        std::fs::remove_file(&p).unwrap();
        assert_eq!(header_len(), 44);
    }
}
