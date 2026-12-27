//! H.264 bitstream helpers for the export (step 5).
//!
//! A cut that does not fall on a keyframe is made by re-encoding the frames from the cut to the
//! next keyframe on the PC; everything else is copied from the phone's file as it is. Both
//! encoders' parameter sets (SPS/PPS) then live in one MP4 track (its avcC record), so they must
//! not share ids: the PC encoder's SPS, PPS and slices are renumbered here. Its slices have to be
//! CAVLC (entropy_coding_mode_flag 0): then the slice data follows the header without byte
//! alignment and a longer id only shifts the bits after it.
//!
//! Everything works on single NAL units without start code or length prefix.

pub const NAL_SLICE: u8 = 1;
pub const NAL_IDR: u8 = 5;
pub const NAL_SPS: u8 = 7;
pub const NAL_PPS: u8 = 8;

pub fn nal_type(nal: &[u8]) -> u8 {
    nal.first().map_or(0, |b| b & 0x1f)
}

/// Removes emulation prevention bytes (00 00 03 -> 00 00).
pub fn to_rbsp(nal: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(nal.len());
    let mut zeros = 0;
    for &b in nal {
        if zeros >= 2 && b == 3 {
            zeros = 0;
            continue;
        }
        zeros = if b == 0 { zeros + 1 } else { 0 };
        out.push(b);
    }
    out
}

/// Adds emulation prevention bytes where the payload would look like a start code.
pub fn from_rbsp(rbsp: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(rbsp.len() + rbsp.len() / 64 + 4);
    let mut zeros = 0;
    for &b in rbsp {
        if zeros >= 2 && b <= 3 {
            out.push(3);
            zeros = 0;
        }
        zeros = if b == 0 { zeros + 1 } else { 0 };
        out.push(b);
    }
    out
}

struct BitReader<'a> {
    data: &'a [u8],
    pos: usize, // bits
    end: usize, // bits: where the RBSP stop bit is (exclusive)
}

impl<'a> BitReader<'a> {
    /// `data` is an RBSP; reading stops before its stop bit (the last 1 bit).
    fn new(data: &'a [u8]) -> Result<Self, String> {
        let last = data.iter().rposition(|&b| b != 0).ok_or("empty RBSP")?;
        let stop = last * 8 + 7 - data[last].trailing_zeros() as usize;
        Ok(BitReader { data, pos: 0, end: stop })
    }
    fn bit(&mut self) -> Result<u32, String> {
        if self.pos >= self.end {
            return Err("RBSP ended early".into());
        }
        let b = (self.data[self.pos / 8] >> (7 - self.pos % 8)) & 1;
        self.pos += 1;
        Ok(u32::from(b))
    }
    fn bits(&mut self, n: u32) -> Result<u32, String> {
        let mut v = 0;
        for _ in 0..n {
            v = (v << 1) | self.bit()?;
        }
        Ok(v)
    }
    fn ue(&mut self) -> Result<u32, String> {
        let mut zeros = 0;
        while self.bit()? == 0 {
            zeros += 1;
            if zeros > 31 {
                return Err("bad exp-Golomb code".into());
            }
        }
        Ok(((1u64 << zeros) - 1 + u64::from(self.bits(zeros)?)) as u32)
    }
}

#[derive(Default)]
struct BitWriter {
    out: Vec<u8>,
    cur: u8,
    n: u32,
}

impl BitWriter {
    fn bit(&mut self, b: u32) {
        self.cur = (self.cur << 1) | (b & 1) as u8;
        self.n += 1;
        if self.n == 8 {
            self.out.push(self.cur);
            self.cur = 0;
            self.n = 0;
        }
    }
    fn bits(&mut self, v: u32, n: u32) {
        for i in (0..n).rev() {
            self.bit((v >> i) & 1);
        }
    }
    fn ue(&mut self, v: u32) {
        let x = u64::from(v) + 1;
        let len = 64 - x.leading_zeros(); // bits in x
        for _ in 0..len - 1 {
            self.bit(0);
        }
        for i in (0..len).rev() {
            self.bit(((x >> i) & 1) as u32);
        }
    }
    /// The rest of `r` (up to its stop bit), then the stop bit and zero padding.
    fn finish(mut self, r: &mut BitReader) -> Result<Vec<u8>, String> {
        while r.pos < r.end {
            let b = r.bit()?;
            self.bit(b);
        }
        self.bit(1);
        while self.n != 0 {
            self.bit(0);
        }
        Ok(self.out)
    }
}

/// What a parameter set or slice says about its ids.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Ids {
    pub sps_id: Option<u32>,
    pub pps_id: Option<u32>,
    /// PPS only: entropy_coding_mode_flag (CABAC).
    pub cabac: Option<bool>,
}

/// The ids in an SPS, PPS or slice NAL unit (other types: all None).
pub fn ids(nal: &[u8]) -> Result<Ids, String> {
    let mut out = Ids { sps_id: None, pps_id: None, cabac: None };
    if nal.len() < 2 {
        return Ok(out);
    }
    let rbsp = to_rbsp(&nal[1..]);
    match nal_type(nal) {
        NAL_SPS => {
            let mut r = BitReader::new(&rbsp)?;
            r.bits(24)?;
            out.sps_id = Some(r.ue()?);
        }
        NAL_PPS => {
            let mut r = BitReader::new(&rbsp)?;
            out.pps_id = Some(r.ue()?);
            out.sps_id = Some(r.ue()?);
            out.cabac = Some(r.bit()? == 1);
        }
        NAL_SLICE | NAL_IDR => {
            let mut r = BitReader::new(&rbsp)?;
            r.ue()?; // first_mb_in_slice
            r.ue()?; // slice_type
            out.pps_id = Some(r.ue()?);
        }
        _ => {}
    }
    Ok(out)
}

/// The NAL unit with new ids: an SPS gets `sps_id`; a PPS gets `pps_id` and refers to `sps_id`;
/// a slice refers to `pps_id` (CAVLC slices only, see the module comment). Other NAL types come
/// back unchanged.
pub fn renumber(nal: &[u8], sps_id: u32, pps_id: u32) -> Result<Vec<u8>, String> {
    let t = nal_type(nal);
    if !matches!(t, NAL_SPS | NAL_PPS | NAL_SLICE | NAL_IDR) || nal.len() < 2 {
        return Ok(nal.to_vec());
    }
    if sps_id > 31 || pps_id > 255 {
        return Err("id out of range".into());
    }
    let rbsp = to_rbsp(&nal[1..]);
    let mut r = BitReader::new(&rbsp)?;
    let mut w = BitWriter::default();
    match t {
        NAL_SPS => {
            let head = r.bits(24)?;
            w.bits(head, 24);
            r.ue()?;
            w.ue(sps_id);
        }
        NAL_PPS => {
            r.ue()?;
            r.ue()?;
            w.ue(pps_id);
            w.ue(sps_id);
        }
        _ => {
            let first_mb = r.ue()?;
            let slice_type = r.ue()?;
            r.ue()?;
            w.ue(first_mb);
            w.ue(slice_type);
            w.ue(pps_id);
        }
    }
    let body = w.finish(&mut r)?;
    let mut out = vec![nal[0]];
    out.extend_from_slice(&from_rbsp(&body));
    Ok(out)
}

/// An avcC record (ISO/IEC 14496-15) with more parameter sets added. The rest of `base` (header
/// fields, the High profile extension) stays as it is.
pub fn avcc_with(base: &[u8], extra_sps: &[Vec<u8>], extra_pps: &[Vec<u8>]) -> Result<Vec<u8>, String> {
    let short = || "avcC too short".to_string();
    if base.len() < 7 || base[0] != 1 {
        return Err("not an avcC record".into());
    }
    let mut p = 5;
    let read_sets = |p: &mut usize, count: usize| -> Result<Vec<Vec<u8>>, String> {
        let mut sets = Vec::new();
        for _ in 0..count {
            let len = usize::from(*base.get(*p).ok_or_else(short)?) << 8 | usize::from(*base.get(*p + 1).ok_or_else(short)?);
            let data = base.get(*p + 2..*p + 2 + len).ok_or_else(short)?;
            sets.push(data.to_vec());
            *p += 2 + len;
        }
        Ok(sets)
    };
    let num_sps = usize::from(base[p] & 0x1f);
    p += 1;
    let mut sps = read_sets(&mut p, num_sps)?;
    let num_pps = usize::from(*base.get(p).ok_or_else(short)?);
    p += 1;
    let mut pps = read_sets(&mut p, num_pps)?;
    let rest = &base[p..];
    sps.extend(extra_sps.iter().cloned());
    pps.extend(extra_pps.iter().cloned());
    if sps.len() > 31 || pps.len() > 255 {
        return Err("too many parameter sets".into());
    }
    let mut out = base[..5].to_vec();
    out.push(0xe0 | sps.len() as u8);
    for s in &sps {
        out.extend_from_slice(&(s.len() as u16).to_be_bytes());
        out.extend_from_slice(s);
    }
    out.push(pps.len() as u8);
    for s in &pps {
        out.extend_from_slice(&(s.len() as u16).to_be_bytes());
        out.extend_from_slice(s);
    }
    out.extend_from_slice(rest);
    Ok(out)
}

/// The parameter sets in an avcC record: (SPS list, PPS list).
pub fn avcc_sets(avcc: &[u8]) -> Result<(Vec<Vec<u8>>, Vec<Vec<u8>>), String> {
    let rebuilt = avcc_with(avcc, &[], &[])?; // validates
    let mut p = 5;
    let take = |count: usize, p: &mut usize| {
        let mut v = Vec::new();
        for _ in 0..count {
            let len = usize::from(rebuilt[*p]) << 8 | usize::from(rebuilt[*p + 1]);
            v.push(rebuilt[*p + 2..*p + 2 + len].to_vec());
            *p += 2 + len;
        }
        v
    };
    let ns = usize::from(rebuilt[p] & 0x1f);
    p += 1;
    let sps = take(ns, &mut p);
    let np = usize::from(rebuilt[p]);
    p += 1;
    let pps = take(np, &mut p);
    Ok((sps, pps))
}

/// NAL units of an Annex-B byte stream (start codes 00 00 01 / 00 00 00 01).
pub fn split_annexb(data: &[u8]) -> Vec<&[u8]> {
    let mut starts = Vec::new();
    let mut i = 0;
    while i + 3 <= data.len() {
        if data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 {
            starts.push(i + 3);
            i += 3;
        } else {
            i += 1;
        }
    }
    let mut out = Vec::new();
    for (k, &s) in starts.iter().enumerate() {
        let mut e = if k + 1 < starts.len() { starts[k + 1] - 3 } else { data.len() };
        // A 4-byte start code (or trailing zeros) belongs to neither NAL unit.
        while e > s && data[e - 1] == 0 {
            e -= 1;
        }
        if e > s {
            out.push(&data[s..e]);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    // From a phone recording (HONOR V30, 4K H.264 High 5.1): its avcC record.
    const PHONE_AVCC: &str = "01640033ffe1001367640033acc6a80f0010f26a1202120f08042a01000468ee3cb0";

    fn hex(s: &str) -> Vec<u8> {
        (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
    }

    #[test]
    fn emulation_prevention_round_trips() {
        let rbsp = [0u8, 0, 1, 0, 0, 0, 5, 0, 0, 3, 0, 0];
        let nal = from_rbsp(&rbsp);
        assert_eq!(nal, [0, 0, 3, 1, 0, 0, 3, 0, 5, 0, 0, 3, 3, 0, 0]);
        assert_eq!(to_rbsp(&nal), rbsp);
    }

    #[test]
    fn exp_golomb_round_trips() {
        let mut w = BitWriter::default();
        for v in [0u32, 1, 2, 3, 7, 254, 255, 70_000] {
            w.ue(v);
        }
        let mut r_data = w.finish(&mut BitReader { data: &[], pos: 0, end: 0 }).unwrap();
        r_data.push(0);
        let mut r = BitReader::new(&r_data).unwrap();
        for v in [0u32, 1, 2, 3, 7, 254, 255, 70_000] {
            assert_eq!(r.ue().unwrap(), v);
        }
    }

    #[test]
    fn reads_the_phone_parameter_sets() {
        let (sps, pps) = avcc_sets(&hex(PHONE_AVCC)).unwrap();
        assert_eq!((sps.len(), pps.len()), (1, 1));
        assert_eq!(ids(&sps[0]).unwrap().sps_id, Some(0));
        let p = ids(&pps[0]).unwrap();
        assert_eq!((p.pps_id, p.sps_id, p.cabac), (Some(0), Some(0), Some(true)));
    }

    #[test]
    fn renumbers_parameter_sets_and_keeps_the_rest() {
        let (sps, pps) = avcc_sets(&hex(PHONE_AVCC)).unwrap();
        let s1 = renumber(&sps[0], 1, 1).unwrap();
        let p1 = renumber(&pps[0], 1, 1).unwrap();
        assert_eq!(ids(&s1).unwrap().sps_id, Some(1));
        let p = ids(&p1).unwrap();
        assert_eq!((p.pps_id, p.sps_id, p.cabac), (Some(1), Some(1), Some(true)));
        // Back to 0 gives the original bytes: nothing else changed.
        assert_eq!(renumber(&s1, 0, 0).unwrap(), sps[0]);
        assert_eq!(renumber(&p1, 0, 0).unwrap(), pps[0]);
    }

    #[test]
    fn renumbers_a_cavlc_slice_bit_exactly() {
        // A made-up slice: first_mb 0, slice_type 7 (I), pps 0, then 37 payload bits with a long
        // zero run (two zero bytes: emulation prevention is needed before and after shifting).
        let mut w = BitWriter::default();
        w.ue(0);
        w.ue(7);
        w.ue(0);
        let payload: Vec<u32> = (0..37).map(|i| u32::from(i == 0 || i >= 25 || i % 7 == 3 && i > 20)).collect();
        for &b in &payload {
            w.bit(b);
        }
        let rbsp = w.finish(&mut BitReader { data: &[], pos: 0, end: 0 }).unwrap();
        let mut nal = vec![0x65];
        nal.extend_from_slice(&from_rbsp(&rbsp));
        let out = renumber(&nal, 1, 3).unwrap();
        assert_eq!(out[0], 0x65);
        assert_eq!(ids(&out).unwrap().pps_id, Some(3));
        // The payload bits after the header are the same.
        let r2 = to_rbsp(&out[1..]);
        let mut r = BitReader::new(&r2).unwrap();
        assert_eq!((r.ue().unwrap(), r.ue().unwrap(), r.ue().unwrap()), (0, 7, 3));
        let got: Vec<u32> = (0..37).map(|_| r.bit().unwrap()).collect();
        assert_eq!(got, payload);
        assert_eq!(r.pos, r.end);
    }

    #[test]
    fn other_nal_units_pass_through() {
        let sei = [0x06u8, 0x05, 0x10, 0xaa, 0x80];
        assert_eq!(renumber(&sei, 1, 1).unwrap(), sei);
    }

    #[test]
    fn avcc_gets_the_extra_sets() {
        let base = hex(PHONE_AVCC);
        let (sps, pps) = avcc_sets(&base).unwrap();
        let s1 = renumber(&sps[0], 1, 1).unwrap();
        let p1 = renumber(&pps[0], 1, 1).unwrap();
        let avcc = avcc_with(&base, &[s1.clone()], &[p1.clone()]).unwrap();
        let (s, p) = avcc_sets(&avcc).unwrap();
        assert_eq!(s, vec![sps[0].clone(), s1]);
        assert_eq!(p, vec![pps[0].clone(), p1]);
        assert_eq!(avcc[..5], base[..5]);
        assert_eq!(avcc_with(&base, &[], &[]).unwrap(), base);
    }

    #[test]
    fn splits_annexb() {
        let data = [0u8, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 4, 5, 0];
        let nals = split_annexb(&data);
        assert_eq!(nals, vec![&[0x67u8, 1, 2][..], &[0x68, 3][..], &[0x65, 4, 5][..]]);
    }
}
