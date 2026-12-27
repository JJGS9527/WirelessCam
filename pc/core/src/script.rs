//! Teleprompter scripts: read the text of a .txt or .docx file.
//!
//! TXT files may be UTF-8 (with or without BOM), UTF-16 with BOM, or GBK/GB18030 (common for
//! files saved by older Chinese Windows tools). DOCX files are ZIP archives; the text comes from
//! `word/document.xml`, one line per paragraph. The old binary .doc format is not supported.

use std::path::Path;

/// Largest file we accept, in bytes. Scripts are a few hundred KB at most.
const MAX_FILE_BYTES: u64 = 32 * 1024 * 1024;
/// Largest uncompressed document.xml we inflate (guards against ZIP bombs).
const MAX_XML_BYTES: usize = 64 * 1024 * 1024;

/// Reads a script file and returns its text with `\n` line endings.
/// Errors are short Chinese messages meant for the user.
pub fn read_script(path: &Path) -> Result<String, String> {
    let ext = path
        .extension()
        .and_then(|e| e.to_str())
        .map(|e| e.to_ascii_lowercase())
        .unwrap_or_default();
    if ext == "doc" {
        return Err("不支持老的 .doc 格式，请在 Word 里另存为 .docx 后再打开。".into());
    }
    let meta = std::fs::metadata(path).map_err(|e| format!("打不开文件：{e}"))?;
    if meta.len() > MAX_FILE_BYTES {
        return Err("文件太大，提词器文稿不能超过 32 MB。".into());
    }
    let bytes = std::fs::read(path).map_err(|e| format!("打不开文件：{e}"))?;
    let text = if ext == "docx" || bytes.starts_with(b"PK\x03\x04") {
        docx_text(&bytes)?
    } else {
        decode_text(&bytes)
    };
    Ok(normalize(&text))
}

/// Decodes the bytes of a plain-text file.
pub fn decode_text(bytes: &[u8]) -> String {
    if let Some((enc, bom_len)) = encoding_rs::Encoding::for_bom(bytes) {
        let (text, _had_errors) = enc.decode_without_bom_handling(&bytes[bom_len..]);
        return text.into_owned();
    }
    if let Ok(s) = std::str::from_utf8(bytes) {
        return s.to_owned();
    }
    let (text, _encoding, _had_errors) = encoding_rs::GB18030.decode(bytes);
    text.into_owned()
}

/// Line endings to `\n`, tabs to spaces, no trailing spaces, at most one blank line in a row,
/// no blank lines at the start or end.
pub fn normalize(text: &str) -> String {
    let text = text.trim_start_matches('\u{feff}').replace("\r\n", "\n").replace('\r', "\n");
    let mut out = String::with_capacity(text.len());
    let mut blank_run = 0;
    for line in text.split('\n') {
        let line = line.replace('\t', "    ");
        let line = line.trim_end();
        if line.trim().is_empty() {
            blank_run += 1;
            continue;
        }
        if !out.is_empty() {
            out.push('\n');
            if blank_run > 0 {
                out.push('\n');
            }
        }
        blank_run = 0;
        out.push_str(line);
    }
    out
}

/// Extracts the paragraph text of a .docx file.
pub fn docx_text(bytes: &[u8]) -> Result<String, String> {
    let xml = zip_entry(bytes, "word/document.xml")?;
    let xml = String::from_utf8(xml).map_err(|_| "Word 文件内容有误，无法读取。".to_string())?;
    Ok(document_xml_text(&xml))
}

fn u16_at(b: &[u8], at: usize) -> Option<usize> {
    b.get(at..at + 2).map(|s| u16::from_le_bytes([s[0], s[1]]) as usize)
}

fn u32_at(b: &[u8], at: usize) -> Option<usize> {
    b.get(at..at + 4).map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]) as usize)
}

/// Reads one file out of a ZIP archive held in memory (stored or deflated entries, no ZIP64).
fn zip_entry(zip: &[u8], wanted: &str) -> Result<Vec<u8>, String> {
    const BAD: &str = "这不是有效的 Word（.docx）文件。";
    // End of central directory: 22 bytes plus a comment of up to 64 KB, at the end of the file.
    let min_start = zip.len().saturating_sub(22 + 65535);
    let eocd = (min_start..=zip.len().saturating_sub(22))
        .rev()
        .find(|&i| zip[i..].starts_with(b"PK\x05\x06"))
        .ok_or(BAD)?;
    let count = u16_at(zip, eocd + 10).ok_or(BAD)?;
    let mut at = u32_at(zip, eocd + 16).ok_or(BAD)?;
    for _ in 0..count {
        if !zip.get(at..).is_some_and(|s| s.starts_with(b"PK\x01\x02")) {
            return Err(BAD.into());
        }
        let method = u16_at(zip, at + 10).ok_or(BAD)?;
        let comp_size = u32_at(zip, at + 20).ok_or(BAD)?;
        let name_len = u16_at(zip, at + 28).ok_or(BAD)?;
        let extra_len = u16_at(zip, at + 30).ok_or(BAD)?;
        let comment_len = u16_at(zip, at + 32).ok_or(BAD)?;
        let local = u32_at(zip, at + 42).ok_or(BAD)?;
        let name = zip.get(at + 46..at + 46 + name_len).ok_or(BAD)?;
        at += 46 + name_len + extra_len + comment_len;
        if name != wanted.as_bytes() {
            continue;
        }
        if !zip.get(local..).is_some_and(|s| s.starts_with(b"PK\x03\x04")) {
            return Err(BAD.into());
        }
        let data_start = local + 30 + u16_at(zip, local + 26).ok_or(BAD)? + u16_at(zip, local + 28).ok_or(BAD)?;
        let data = zip.get(data_start..data_start + comp_size).ok_or(BAD)?;
        return match method {
            0 => Ok(data.to_vec()),
            8 => miniz_oxide::inflate::decompress_to_vec_with_limit(data, MAX_XML_BYTES)
                .map_err(|_| "Word 文件内容有误，无法解压。".to_string()),
            _ => Err("这个 Word 文件用了不支持的压缩方式。".into()),
        };
    }
    Err(BAD.into())
}

/// Collects the text of `<w:t>` runs; a paragraph end (`</w:p>`), `<w:br/>` and `<w:cr/>` become
/// line breaks and `<w:tab/>` a tab. Tab-stop definitions inside `<w:tabs>` are skipped.
fn document_xml_text(xml: &str) -> String {
    let mut out = String::new();
    let mut in_text = false;
    let mut in_tabs = false;
    let mut rest = xml;
    while !rest.is_empty() {
        if let Some(after) = rest.strip_prefix('<') {
            let Some(end) = after.find('>') else { break };
            let tag = &after[..end];
            rest = &after[end + 1..];
            if tag.starts_with('!') || tag.starts_with('?') {
                continue;
            }
            let closing = tag.starts_with('/');
            let self_closing = tag.ends_with('/');
            let name = tag
                .trim_start_matches('/')
                .split(|c: char| c.is_whitespace() || c == '/')
                .next()
                .unwrap_or("");
            match name {
                "w:t" => in_text = !closing && !self_closing,
                "w:tabs" => in_tabs = !closing && !self_closing,
                "w:tab" if !closing && !in_tabs => out.push('\t'),
                "w:br" | "w:cr" if !closing => out.push('\n'),
                "w:p" if closing || self_closing => out.push('\n'),
                _ => {}
            }
        } else {
            let next = rest.find('<').unwrap_or(rest.len());
            if in_text {
                unescape_into(&rest[..next], &mut out);
            }
            rest = &rest[next..];
        }
    }
    out
}

/// Appends XML text with the five predefined entities and numeric character references resolved.
fn unescape_into(s: &str, out: &mut String) {
    let mut rest = s;
    while let Some(amp) = rest.find('&') {
        out.push_str(&rest[..amp]);
        let after = &rest[amp + 1..];
        let Some(semi) = after.find(';') else {
            out.push_str(&rest[amp..]);
            return;
        };
        let entity = &after[..semi];
        let ch = match entity {
            "lt" => Some('<'),
            "gt" => Some('>'),
            "amp" => Some('&'),
            "quot" => Some('"'),
            "apos" => Some('\''),
            _ => entity
                .strip_prefix("#x")
                .or_else(|| entity.strip_prefix("#X"))
                .and_then(|h| u32::from_str_radix(h, 16).ok())
                .or_else(|| entity.strip_prefix('#').and_then(|d| d.parse::<u32>().ok()))
                .and_then(char::from_u32),
        };
        match ch {
            Some(c) => out.push(c),
            None => out.push_str(&rest[amp..amp + 1 + semi + 1]),
        }
        rest = &after[semi + 1..];
    }
    out.push_str(rest);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decodes_utf8_with_and_without_bom() {
        assert_eq!(decode_text("你好 abc".as_bytes()), "你好 abc");
        let mut bom = vec![0xEF, 0xBB, 0xBF];
        bom.extend_from_slice("提词器".as_bytes());
        assert_eq!(decode_text(&bom), "提词器");
    }

    #[test]
    fn decodes_utf16_with_bom() {
        let mut le = vec![0xFF, 0xFE];
        for u in "口播稿".encode_utf16() {
            le.extend_from_slice(&u.to_le_bytes());
        }
        assert_eq!(decode_text(&le), "口播稿");
        let mut be = vec![0xFE, 0xFF];
        for u in "口播稿".encode_utf16() {
            be.extend_from_slice(&u.to_be_bytes());
        }
        assert_eq!(decode_text(&be), "口播稿");
    }

    #[test]
    fn decodes_gbk() {
        // "你好，世界" in GBK
        let gbk = [0xC4, 0xE3, 0xBA, 0xC3, 0xA3, 0xAC, 0xCA, 0xC0, 0xBD, 0xE7];
        assert_eq!(decode_text(&gbk), "你好，世界");
    }

    #[test]
    fn normalizes_lines() {
        let text = "\u{feff}\r\n\r\n第一段  \r\n第二段\t结尾\r\n\r\n\r\n\r\n第三段\n\n";
        assert_eq!(normalize(text), "第一段\n第二段    结尾\n\n第三段");
        assert_eq!(normalize("   \n  "), "");
    }

    #[test]
    fn unescapes_entities() {
        let mut s = String::new();
        unescape_into("a &lt;b&gt; &amp; &quot;c&quot; &#20320;&#x597D; &bogus; & end", &mut s);
        assert_eq!(s, "a <b> & \"c\" 你好 &bogus; & end");
    }

    const DOCUMENT_XML: &str = concat!(
        r#"<?xml version="1.0" encoding="UTF-8" standalone="yes"?>"#,
        r#"<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body>"#,
        r#"<w:p><w:pPr><w:tabs><w:tab w:val="left" w:pos="720"/></w:tabs></w:pPr>"#,
        r#"<w:r><w:t>大家好，</w:t></w:r><w:r><w:t xml:space="preserve">欢迎 &amp; 关注</w:t></w:r></w:p>"#,
        r#"<w:p/>"#,
        r#"<w:p><w:r><w:t>第二段</w:t><w:tab/><w:t>A</w:t><w:br/><w:t>换行</w:t></w:r>"#,
        r#"<w:r><w:delText>删掉的字</w:delText></w:r></w:p>"#,
        r#"</w:body></w:document>"#
    );

    /// Builds a ZIP archive with one entry (method 0 = stored, 8 = deflate).
    fn make_zip(name: &str, data: &[u8], method: u16) -> Vec<u8> {
        let payload = if method == 8 { miniz_oxide::deflate::compress_to_vec(data, 6) } else { data.to_vec() };
        let mut z = Vec::new();
        let mut local = Vec::new();
        local.extend_from_slice(b"PK\x03\x04");
        local.extend_from_slice(&20u16.to_le_bytes()); // version needed
        local.extend_from_slice(&0u16.to_le_bytes()); // flags
        local.extend_from_slice(&method.to_le_bytes());
        local.extend_from_slice(&[0; 8]); // time, date, crc (not checked by the reader)
        local.extend_from_slice(&(payload.len() as u32).to_le_bytes());
        local.extend_from_slice(&(data.len() as u32).to_le_bytes());
        local.extend_from_slice(&(name.len() as u16).to_le_bytes());
        local.extend_from_slice(&0u16.to_le_bytes()); // extra length
        local.extend_from_slice(name.as_bytes());
        z.extend_from_slice(b"PK\x03\x04junk-before-the-real-entry");
        let local_offset = z.len() as u32;
        z.extend_from_slice(&local);
        z.extend_from_slice(&payload);
        let cd_offset = z.len() as u32;
        let mut cd = Vec::new();
        cd.extend_from_slice(b"PK\x01\x02");
        cd.extend_from_slice(&20u16.to_le_bytes()); // version made by
        cd.extend_from_slice(&20u16.to_le_bytes()); // version needed
        cd.extend_from_slice(&0u16.to_le_bytes()); // flags
        cd.extend_from_slice(&method.to_le_bytes());
        cd.extend_from_slice(&[0; 8]); // time, date, crc
        cd.extend_from_slice(&(payload.len() as u32).to_le_bytes());
        cd.extend_from_slice(&(data.len() as u32).to_le_bytes());
        cd.extend_from_slice(&(name.len() as u16).to_le_bytes());
        cd.extend_from_slice(&[0; 8]); // extra length, comment length, disk number, internal attributes
        cd.extend_from_slice(&[0; 4]); // external attributes
        cd.extend_from_slice(&local_offset.to_le_bytes());
        cd.extend_from_slice(name.as_bytes());
        z.extend_from_slice(&cd);
        z.extend_from_slice(b"PK\x05\x06");
        z.extend_from_slice(&[0; 4]); // disk numbers
        z.extend_from_slice(&1u16.to_le_bytes());
        z.extend_from_slice(&1u16.to_le_bytes());
        z.extend_from_slice(&(cd.len() as u32).to_le_bytes());
        z.extend_from_slice(&cd_offset.to_le_bytes());
        z.extend_from_slice(&0u16.to_le_bytes()); // comment length
        z
    }

    #[test]
    fn reads_docx_paragraphs() {
        let expected = "大家好，欢迎 & 关注\n\n第二段    A\n换行";
        for method in [0u16, 8] {
            let zip = make_zip("word/document.xml", DOCUMENT_XML.as_bytes(), method);
            let text = normalize(&docx_text(&zip).unwrap());
            assert_eq!(text, expected, "method {method}");
        }
    }

    #[test]
    fn rejects_bad_files() {
        assert!(docx_text(b"not a zip").is_err());
        let zip = make_zip("word/other.xml", b"<x/>", 0);
        assert!(docx_text(&zip).is_err());
        let err = read_script(Path::new("missing-fixtures/稿子.doc")).unwrap_err();
        assert!(err.contains(".docx"));
    }

    #[test]
    fn reads_files_from_disk() {
        let dir = std::env::temp_dir().join(format!("wcam-script-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let txt = dir.join("稿子.txt");
        std::fs::write(&txt, "第一行\r\n第二行\r\n").unwrap();
        assert_eq!(read_script(&txt).unwrap(), "第一行\n第二行");
        let docx = dir.join("稿子.docx");
        std::fs::write(&docx, make_zip("word/document.xml", DOCUMENT_XML.as_bytes(), 8)).unwrap();
        assert!(read_script(&docx).unwrap().starts_with("大家好"));
        assert!(read_script(&dir.join("没有这个文件.txt")).unwrap_err().starts_with("打不开文件"));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
