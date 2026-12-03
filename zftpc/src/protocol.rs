//! FTP control and passive data setup. No platform-specific networking APIs.
use crate::{Error, Result};
use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{SocketAddr, TcpStream, ToSocketAddrs};
use std::time::Duration;

pub const MAX_STRIPE: usize = 1024 * 1024;
#[derive(Clone, Debug)]
pub struct Config {
    pub host: String,
    pub port: u16,
    pub user: String,
    pub password_env: String,
    pub connections: usize,
    pub stripe: usize,
    pub mode: String,
    pub require_mc: bool,
    pub timeout: Duration,
}
#[derive(Debug)]
pub struct Reply {
    pub code: u16,
    pub lines: Vec<String>,
}
impl Reply {
    pub fn text(&self) -> String {
        self.lines.join("\n")
    }
    pub fn expect(self, codes: &[u16]) -> Result<Self> {
        if codes.contains(&self.code) {
            Ok(self)
        } else {
            Err(Error::protocol(format!(
                "server rejected operation with status {}",
                self.code
            )))
        }
    }
}

pub fn validate_argument(arg: &str) -> Result<()> {
    if arg.bytes().any(|b| b == b'\r' || b == b'\n' || b == 0) {
        return Err(Error::input("arguments cannot contain CR, LF or NUL"));
    }
    Ok(())
}

pub struct Session {
    control: BufReader<TcpStream>,
    pub config: Config,
    pub features: Vec<String>,
    pub connections: usize,
    pub stripe: usize,
    pub mc: bool,
    pub block: bool,
    channels: Vec<Data>,
}
impl Session {
    pub fn connect(config: Config) -> Result<Self> {
        let addresses: Vec<_> = (config.host.as_str(), config.port)
            .to_socket_addrs()?
            .collect();
        let mut connection = None;
        for addr in addresses {
            match TcpStream::connect_timeout(&addr, config.timeout) {
                Ok(s) => {
                    connection = Some(s);
                    break;
                }
                Err(_) => continue,
            }
        }
        let stream = connection.ok_or_else(|| Error::network("could not connect to server"))?;
        stream.set_read_timeout(Some(config.timeout))?;
        stream.set_write_timeout(Some(config.timeout))?;
        let mut this = Self {
            control: BufReader::new(stream),
            config,
            features: Vec::new(),
            connections: 1,
            stripe: 65536,
            mc: false,
            block: false,
            channels: Vec::new(),
        };
        this.reply()?.expect(&[220])?;
        let user = this.config.user.clone();
        let login = this.command(&format!("USER {user}"))?;
        if login.code == 331 {
            let password = std::env::var(&this.config.password_env).unwrap_or_else(|_| {
                if user == "anonymous" {
                    "zftpc@".into()
                } else {
                    String::new()
                }
            });
            validate_argument(&password)?;
            this.command(&format!("PASS {password}"))?.expect(&[230])?;
        } else {
            login.expect(&[230])?;
        }
        this.command("TYPE I")?.expect(&[200])?;
        let feat = this.command("FEAT")?;
        if feat.code == 211 {
            this.features = feat
                .lines
                .iter()
                .filter(|l| l.starts_with(' '))
                .map(|l| l.trim().to_owned())
                .collect();
        } else if ![500, 502].contains(&feat.code) {
            feat.expect(&[211])?;
        }
        let advertised = this
            .features
            .iter()
            .find(|s| s.as_str() == "MC" || s.starts_with("MC "))
            .map(|s| {
                s.strip_prefix("MC ")
                    .and_then(|n| n.parse::<usize>().ok())
                    .ok_or_else(|| Error::protocol("malformed advertised MC limit"))
            })
            .transpose()?;
        if let Some(max) = advertised {
            if max == 0 {
                return Err(Error::protocol("invalid MC feature limit"));
            }
            let n = this.config.connections.min(max);
            let r = this
                .command(&format!("OPTS MC {n} {}", this.config.stripe))?
                .expect(&[200])?;
            let fields: Vec<_> = r.lines[0].split_whitespace().collect();
            if fields.len() != 4 || fields[1] != "MC" {
                return Err(Error::protocol("invalid MC negotiation reply"));
            }
            this.connections = fields[2]
                .parse()
                .map_err(|_| Error::protocol("invalid MC connection count"))?;
            this.stripe = fields[3]
                .parse()
                .map_err(|_| Error::protocol("invalid MC stripe size"))?;
            if this.connections == 0
                || this.connections > n
                || this.stripe == 0
                || this.stripe > this.config.stripe
                || this.stripe > MAX_STRIPE
            {
                return Err(Error::protocol("unsafe negotiated MC limits"));
            }
            this.mc = true;
        } else if this.config.require_mc {
            return Err(Error::unsupported("server does not advertise MC"));
        }
        // Auto asks for block mode, then accepts an explicit unsupported response.
        if this.config.mode != "stream" {
            let reply = this.command("MODE B")?;
            if reply.code == 200 {
                this.block = true;
            } else if this.config.mode == "block" {
                return Err(Error::unsupported("server does not support MODE B"));
            } else if ![500, 501, 502, 504].contains(&reply.code) {
                reply.expect(&[200])?;
            }
        }
        Ok(this)
    }
    pub fn command(&mut self, command: &str) -> Result<Reply> {
        validate_argument(command)?;
        if command.len() > 4096 {
            return Err(Error::input("FTP command is too long"));
        }
        self.control.get_mut().write_all(command.as_bytes())?;
        self.control.get_mut().write_all(b"\r\n")?;
        self.control.get_mut().flush()?;
        self.reply()
    }
    pub fn reply(&mut self) -> Result<Reply> {
        let first = self.line()?;
        if first.len() < 4
            || !first.as_bytes()[..3].iter().all(u8::is_ascii_digit)
            || !matches!(first.as_bytes()[3], b' ' | b'-')
        {
            return Err(Error::protocol("malformed FTP status"));
        }
        let code: u16 = first[..3]
            .parse()
            .map_err(|_| Error::protocol("malformed FTP status"))?;
        let multi = first.as_bytes()[3] == b'-';
        let end = format!("{code:03} ");
        let mut lines = vec![first];
        if multi {
            loop {
                if lines.len() >= 256 {
                    return Err(Error::protocol("too many multiline status lines"));
                }
                let line = self.line()?;
                let finished = line.starts_with(&end);
                lines.push(line);
                if finished {
                    break;
                }
            }
        }
        Ok(Reply { code, lines })
    }
    fn line(&mut self) -> Result<String> {
        let mut buf = Vec::new();
        self.control
            .by_ref()
            .take(8193)
            .read_until(b'\n', &mut buf)?;
        if buf.len() > 8192 || !buf.ends_with(b"\r\n") {
            return Err(Error::protocol("truncated or excessive FTP status line"));
        }
        buf.truncate(buf.len() - 2);
        String::from_utf8(buf).map_err(|_| Error::protocol("FTP status is not UTF-8"))
    }
    pub fn probe(&self) -> Value {
        json!({"features":self.features,"mc":self.mc,"connections":self.connections,"stripe":self.stripe,"mode":if self.block {"block"} else {"stream"}})
    }
    pub fn size_optional(&mut self, path: &str) -> Result<Option<u64>> {
        let r = self.command(&format!("SIZE {path}"))?;
        if r.code == 550 {
            return Ok(None);
        }
        let r = r.expect(&[213])?;
        let value = r.lines[0]
            .get(4..)
            .and_then(|s| s.trim().parse().ok())
            .ok_or_else(|| Error::protocol("invalid SIZE reply"))?;
        Ok(Some(value))
    }
    pub fn size(&mut self, path: &str) -> Result<u64> {
        self.size_optional(path)?
            .ok_or_else(|| Error::protocol("remote path does not exist or is inaccessible"))
    }
    pub fn hash(&mut self, path: &str) -> Result<String> {
        let selection = self.command("OPTS HASH SHA-256")?;
        if ![200, 500, 501, 502, 504].contains(&selection.code) {
            selection.expect(&[200])?;
        }
        let mut r = self.command(&format!("HASH {path}"))?;
        let legacy = [500, 501, 502, 504].contains(&r.code);
        if legacy {
            r = self.command(&format!("XSHA256 {path}"))?;
        }
        if [500, 501, 502, 504].contains(&r.code) {
            return Err(Error::unsupported(
                "server has no SHA-256 HASH/XSHA256 command",
            ));
        }
        let r = r.expect(if legacy { &[213, 250] } else { &[213] })?;
        let fields: Vec<_> = r.lines[0].split_whitespace().collect();
        let digest = if legacy {
            fields.get(1).copied()
        } else {
            if fields.get(1).copied() != Some("SHA-256") {
                return Err(Error::protocol("HASH reply does not identify SHA-256"));
            }
            let range = fields
                .get(2)
                .and_then(|r| r.split_once('-'))
                .and_then(|(start, end)| {
                    Some((start.parse::<u64>().ok()?, end.parse::<u64>().ok()?))
                });
            if !matches!(range, Some((0, _))) {
                return Err(Error::protocol(
                    "HASH reply must cover a whole file from offset zero",
                ));
            }
            fields.get(3).copied()
        };
        let digest = digest
            .filter(|s| s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit()))
            .ok_or_else(|| Error::protocol("missing SHA-256 digest in expected position"))?;
        Ok(digest.to_ascii_lowercase())
    }
    pub fn rename(&mut self, from: &str, to: &str) -> Result<()> {
        self.command(&format!("RNFR {from}"))?.expect(&[350])?;
        self.command(&format!("RNTO {to}"))?.expect(&[250])?;
        Ok(())
    }
    fn prepare(&mut self) -> Result<()> {
        if !self.channels.is_empty() {
            for c in &mut self.channels {
                c.reset();
            }
            return Ok(());
        }
        let peer = self.control.get_ref().peer_addr()?;
        let ports = if self.mc {
            let r = self.command("MPSV")?.expect(&[224])?;
            parse_passive(&r.text(), self.connections)?
        } else {
            let r = self.command("EPSV")?;
            if r.code == 229 {
                parse_passive(&r.text(), 1)?
            } else if peer.is_ipv4() && [500, 501, 502, 504, 522].contains(&r.code) {
                let r = self.command("PASV")?.expect(&[227])?;
                vec![parse_pasv(&r.text())?]
            } else {
                r.expect(&[229])?;
                unreachable!()
            }
        };
        for port in ports {
            let stream =
                TcpStream::connect_timeout(&SocketAddr::new(peer.ip(), port), self.config.timeout)?;
            stream.set_read_timeout(Some(self.config.timeout))?;
            stream.set_write_timeout(Some(self.config.timeout))?;
            self.channels.push(Data {
                stream,
                block: self.block,
                mc: self.mc,
                left: 0,
                eof: false,
                desc: 0,
            });
        }
        Ok(())
    }
    pub fn transfer<R: Read, W: Write>(
        &mut self,
        command: &str,
        offset: u64,
        upload: Option<&mut R>,
        output: &mut W,
    ) -> Result<u64> {
        self.prepare()?;
        if offset > 0 {
            self.command(&format!("REST {offset}"))?.expect(&[350])?;
        }
        self.command(command)?.expect(&[125, 150])?;
        let mut buffer = vec![0u8; self.stripe];
        let mut total = 0u64;
        let mut index = 0;
        match upload {
            Some(source) => {
                loop {
                    let mut used = 0;
                    while used < buffer.len() {
                        let n = source.read(&mut buffer[used..])?;
                        if n == 0 {
                            break;
                        }
                        used += n;
                    }
                    if used == 0 {
                        break;
                    }
                    self.channels[index].write(&buffer[..used])?;
                    total = total
                        .checked_add(used as u64)
                        .ok_or_else(|| Error::protocol("transfer size overflow"))?;
                    index = (index + 1) % self.channels.len();
                    if used < buffer.len() {
                        break;
                    }
                }
                for channel in &mut self.channels {
                    channel.finish_write()?;
                }
            }
            None => {
                loop {
                    let mut used = 0;
                    while used < buffer.len() {
                        let n = self.channels[index].read(&mut buffer[used..])?;
                        if n == 0 {
                            break;
                        }
                        used += n;
                    }
                    output.write_all(&buffer[..used])?;
                    total = total
                        .checked_add(used as u64)
                        .ok_or_else(|| Error::protocol("transfer size overflow"))?;
                    index = (index + 1) % self.channels.len();
                    if used < buffer.len() {
                        break;
                    }
                }
                // No later socket may carry payload after the final partial stripe.
                for channel in &mut self.channels {
                    if channel.read(&mut buffer[..1])? != 0 {
                        return Err(Error::protocol(
                            "MC data arrived after end of striped stream",
                        ));
                    }
                }
            }
        }
        let complete = self.reply()?.expect(&[226, 250])?;
        if !self.block || complete.code != 250 {
            self.channels.clear();
        }
        Ok(total)
    }
}
impl Drop for Session {
    fn drop(&mut self) {
        // No blocking QUIT reply during error unwinding.
        let _ = self.control.get_mut().write_all(b"QUIT\r\n");
    }
}

fn parse_passive(reply: &str, n: usize) -> Result<Vec<u16>> {
    let body = reply
        .split_once('(')
        .and_then(|(_, s)| s.split_once(')'))
        .map(|(s, _)| s)
        .ok_or_else(|| Error::protocol("malformed passive reply"))?;
    let bytes = body.as_bytes();
    if bytes.len() < 5
        || bytes[0] != bytes[1]
        || bytes[0] != bytes[2]
        || bytes[0] != bytes[bytes.len() - 1]
    {
        return Err(Error::protocol("malformed passive delimiters"));
    }
    let ports: Vec<u16> = body[3..body.len() - 1]
        .split(',')
        .map(|s| {
            s.parse::<u16>()
                .ok()
                .filter(|p| *p > 0)
                .ok_or_else(|| Error::protocol("invalid passive port"))
        })
        .collect::<Result<_>>()?;
    if ports.len() != n {
        return Err(Error::protocol("wrong passive port count"));
    }
    Ok(ports)
}
fn parse_pasv(reply: &str) -> Result<u16> {
    let body = reply
        .split_once('(')
        .and_then(|(_, s)| s.split_once(')'))
        .map(|(s, _)| s)
        .ok_or_else(|| Error::protocol("malformed PASV reply"))?;
    let bytes: Vec<u8> = body
        .split(',')
        .map(|s| {
            s.trim()
                .parse::<u8>()
                .map_err(|_| Error::protocol("invalid PASV reply"))
        })
        .collect::<Result<_>>()?;
    if bytes.len() != 6 {
        return Err(Error::protocol("malformed PASV reply"));
    }
    // Always use control peer address, avoiding bounce/NAT-advertised IPs.
    let port = u16::from_be_bytes([bytes[4], bytes[5]]);
    if port == 0 {
        return Err(Error::protocol("invalid passive port"));
    }
    Ok(port)
}
struct Data {
    stream: TcpStream,
    block: bool,
    mc: bool,
    left: usize,
    eof: bool,
    desc: u8,
}
impl Data {
    fn reset(&mut self) {
        self.left = 0;
        self.eof = false;
        self.desc = 0;
    }
    fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        if !self.block {
            return Ok(self.stream.read(buf)?);
        }
        loop {
            if self.left > 0 {
                let count = buf.len().min(self.left);
                let n = self.stream.read(&mut buf[..count])?;
                if n == 0 {
                    return Err(Error::protocol("truncated MODE B payload"));
                }
                self.left -= n;
                if self.left == 0 && self.desc & 0x40 != 0 {
                    self.eof = true;
                }
                if self.desc & 0x10 != 0 {
                    continue;
                }
                return Ok(n);
            }
            if self.eof {
                return Ok(0);
            }
            let mut header = [0; 3];
            self.stream
                .read_exact(&mut header)
                .map_err(|_| Error::protocol("MODE B connection closed before EOF"))?;
            self.desc = header[0];
            if self.desc & 0x0f != 0 || (self.mc && self.desc & !0x40 != 0) {
                return Err(Error::protocol("invalid MODE B descriptor"));
            }
            self.left = u16::from_be_bytes([header[1], header[2]]) as usize;
            if self.left == 0 && self.desc & 0x40 != 0 {
                self.eof = true;
            }
        }
    }
    fn write(&mut self, bytes: &[u8]) -> Result<()> {
        if self.block {
            for block in bytes.chunks(65535) {
                let len = (block.len() as u16).to_be_bytes();
                self.stream.write_all(&[0, len[0], len[1]])?;
                self.stream.write_all(block)?;
            }
        } else {
            self.stream.write_all(bytes)?;
        }
        Ok(())
    }
    fn finish_write(&mut self) -> Result<()> {
        if self.block {
            self.stream.write_all(&[0x40, 0, 0])?;
        } else {
            self.stream.shutdown(std::net::Shutdown::Write)?;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn passive_ports_and_network_order() {
        assert_eq!(
            parse_passive("224 Multi (|||1000,65535|)", 2).unwrap(),
            vec![1000, 65535]
        );
        assert_eq!(parse_pasv("227 Passive (127,0,0,1,195,80)").unwrap(), 50000);
        assert!(parse_passive("224 Multi (|||1,2|)", 3).is_err());
        assert!(parse_passive("224 Multi (|||0|)", 1).is_err());
    }
    #[test]
    fn arguments_preserve_spaces_but_reject_command_injection() {
        assert!(validate_argument("folder/file with spaces ").is_ok());
        for invalid in ["x\r\nDELE y", "x\0y", "x\ny"] {
            assert!(validate_argument(invalid).is_err());
        }
    }
}

#[cfg(test)]
mod independent_interop {
    use super::*;
    use std::io::Cursor;
    /// Against an independently implemented FTP server, never the paired zftpd.
    /// Set ZFTPC_TEST_SERVER=127.0.0.1:PORT and ZFTPC_TEST_REMOTE=/tmp/path.
    #[test]
    #[ignore = "requires explicitly selected independent FTPMC server"]
    fn legacy_transport() {
        let address: SocketAddr = std::env::var("ZFTPC_TEST_SERVER")
            .expect("ZFTPC_TEST_SERVER required")
            .parse()
            .unwrap();
        let path = std::env::var("ZFTPC_TEST_REMOTE").expect("ZFTPC_TEST_REMOTE required");
        for mode in ["stream", "block"] {
            let config = Config {
                host: address.ip().to_string(),
                port: address.port(),
                user: "anonymous".into(),
                password_env: "ZFTPC_TEST_PASSWORD".into(),
                connections: 4,
                stripe: 65536,
                mode: mode.into(),
                require_mc: true,
                timeout: Duration::from_secs(8),
            };
            let mut session = Session::connect(config).unwrap();
            assert!(session.mc);
            for size in [0, 1, 65535, 65536, 65537, 262144, 262145, 1048593] {
                let content: Vec<u8> = (0..size).map(|i| ((i * 37 + 11) % 251) as u8).collect();
                let mut input = Cursor::new(content.clone());
                let n = session
                    .transfer(
                        &format!("STOR {path}"),
                        0,
                        Some(&mut input),
                        &mut std::io::sink(),
                    )
                    .unwrap();
                assert_eq!(n, size as u64);
                assert_eq!(session.size(&path).unwrap(), size as u64);
                let mut output = Vec::new();
                session
                    .transfer::<std::io::Empty, _>(&format!("RETR {path}"), 0, None, &mut output)
                    .unwrap();
                assert_eq!(output, content, "{mode}, {size}");
                if size > 65537 {
                    output.clear();
                    session
                        .transfer::<std::io::Empty, _>(
                            &format!("RETR {path}"),
                            139,
                            None,
                            &mut output,
                        )
                        .unwrap();
                    assert_eq!(output, content[139..], "resumed {mode}, {size}");
                }
            }
            session
                .command(&format!("DELE {path}"))
                .unwrap()
                .expect(&[250])
                .unwrap();
        }
    }
}
