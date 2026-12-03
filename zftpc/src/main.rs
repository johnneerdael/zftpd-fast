mod protocol;
use protocol::{validate_argument, Config, Session};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::fs::{File, OpenOptions};
use std::io::{BufRead, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;

type Result<T> = std::result::Result<T, Error>;
#[derive(Debug)]
pub struct Error {
    pub code: i32,
    pub message: String,
    pub record: Option<u64>,
}
impl Error {
    fn input(s: impl Into<String>) -> Self {
        Self {
            code: 2,
            message: s.into(),
            record: None,
        }
    }
    fn network(s: impl Into<String>) -> Self {
        Self {
            code: 3,
            message: s.into(),
            record: None,
        }
    }
    fn protocol(s: impl Into<String>) -> Self {
        Self {
            code: 4,
            message: s.into(),
            record: None,
        }
    }
    fn verification(s: impl Into<String>) -> Self {
        Self {
            code: 5,
            message: s.into(),
            record: None,
        }
    }
    fn unsupported(s: impl Into<String>) -> Self {
        Self {
            code: 6,
            message: s.into(),
            record: None,
        }
    }
}
impl From<std::io::Error> for Error {
    fn from(e: std::io::Error) -> Self {
        Self::network(format!("I/O failure: {e}"))
    }
}
struct Args {
    config: Config,
    operation: String,
    operands: Vec<String>,
    resume: bool,
}
fn arguments() -> Result<Args> {
    let mut config = Config {
        host: String::new(),
        port: 2121,
        user: "anonymous".into(),
        password_env: "ZFTPC_PASSWORD".into(),
        connections: 4,
        stripe: 65536,
        mode: "auto".into(),
        require_mc: false,
        timeout: Duration::from_secs(30),
    };
    let mut operation = String::new();
    let mut operands = Vec::new();
    let mut resume = false;
    let mut args = std::env::args().skip(1);
    let mut literal = false;
    while let Some(arg) = args.next() {
        validate_argument(&arg)?;
        if !literal && arg == "--" {
            literal = true;
            continue;
        }
        if !literal && arg.starts_with('-') {
            match arg.as_str() {
                "--require-mc" => config.require_mc = true,
                "--resume" => resume = true,
                "--help" | "-h" => {
                    println!(
                        "{}",
                        json!({"ok":true,"operation":"help","usage":"zftpc --host HOST [--port 2121 --user anonymous --password-env ZFTPC_PASSWORD --connections 4 --stripe 65536 --mode auto|stream|block --require-mc --timeout 30] probe | put LOCAL REMOTE [--resume] | get REMOTE LOCAL [--resume] | hash REMOTE | stat REMOTE | list [REMOTE] | rename FROM TO | batch (JSONL stdin)","exit_codes":{"input":2,"io":3,"protocol":4,"verification":5,"unsupported":6}})
                    );
                    std::process::exit(0);
                }
                "--host" | "--port" | "--user" | "--password-env" | "--connections"
                | "--stripe" | "--mode" | "--timeout" => {
                    let value = args
                        .next()
                        .ok_or_else(|| Error::input(format!("missing value for {arg}")))?;
                    validate_argument(&value)?;
                    match arg.as_str() {
                        "--host" => config.host = value,
                        "--user" => config.user = value,
                        "--password-env" => config.password_env = value,
                        "--mode" => config.mode = value,
                        "--port" => {
                            config.port = value
                                .parse()
                                .ok()
                                .filter(|n| *n > 0)
                                .ok_or_else(|| Error::input("port must be 1..65535"))?
                        }
                        "--connections" => {
                            config.connections =
                                value
                                    .parse()
                                    .ok()
                                    .filter(|n| *n > 0 && *n <= 64)
                                    .ok_or_else(|| Error::input("connections must be 1..64"))?
                        }
                        "--stripe" => {
                            config.stripe = value
                                .parse()
                                .ok()
                                .filter(|n| *n > 0 && *n <= protocol::MAX_STRIPE)
                                .ok_or_else(|| Error::input("stripe must be 1..1048576 bytes"))?
                        }
                        "--timeout" => {
                            config.timeout = Duration::from_secs(
                                value
                                    .parse()
                                    .ok()
                                    .filter(|n| *n > 0 && *n <= 86400)
                                    .ok_or_else(|| {
                                        Error::input("timeout must be 1..86400 seconds")
                                    })?,
                            )
                        }
                        _ => unreachable!(),
                    }
                }
                _ => return Err(Error::input(format!("unknown option {arg}"))),
            }
        } else if operation.is_empty() {
            operation = arg;
        } else {
            operands.push(arg);
        }
    }
    if config.host.is_empty() {
        return Err(Error::input("--host is required"));
    }
    if !["auto", "stream", "block"].contains(&config.mode.as_str()) {
        return Err(Error::input("mode must be auto, stream or block"));
    }
    let count = operands.len();
    let valid = match operation.as_str() {
        "probe" | "batch" => count == 0,
        "hash" | "stat" => count == 1,
        "put" | "get" | "rename" => count == 2,
        "list" => count <= 1,
        _ => false,
    };
    if !valid {
        return Err(Error::input(
            "invalid operation or number of path arguments; use --help",
        ));
    }
    if resume && !["put", "get"].contains(&operation.as_str()) {
        return Err(Error::input("--resume only applies to put/get"));
    }
    Ok(Args {
        config,
        operation,
        operands,
        resume,
    })
}
fn digest_reader(reader: &mut impl Read) -> Result<String> {
    let mut hash = Sha256::new();
    let mut buf = [0u8; 65536];
    loop {
        let n = reader.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hash.update(&buf[..n]);
    }
    Ok(format!("{:x}", hash.finalize()))
}
fn digest_file(path: &Path) -> Result<String> {
    digest_reader(&mut File::open(path)?)
}
fn temporary_local(path: &Path) -> PathBuf {
    let mut name = path.as_os_str().to_owned();
    name.push(".zftpc-part");
    PathBuf::from(name)
}
fn upload(session: &mut Session, local: &str, remote: &str, resume: bool) -> Result<Value> {
    if remote.is_empty() || remote.ends_with('/') {
        return Err(Error::input("remote destination must name a file"));
    }
    let mut source = File::open(local)?;
    if !source.metadata()?.is_file() {
        return Err(Error::input("upload source must be a regular file"));
    }
    let size = source.metadata()?.len();
    let expected = digest_reader(&mut source)?;
    let temporary = format!("{remote}.zftpc-part");
    validate_argument(&temporary)?;
    let offset = if resume {
        session.size_optional(&temporary)?.unwrap_or(0)
    } else {
        0
    };
    if offset > size {
        return Err(Error::verification(
            "remote temporary file is longer than source",
        ));
    }
    if offset > 0 {
        source.seek(SeekFrom::Start(0))?;
        let prefix = digest_reader(&mut (&mut source).take(offset))?;
        if prefix != session.hash(&temporary)? {
            return Err(Error::verification(
                "remote resume prefix differs from source",
            ));
        }
    }
    source.seek(SeekFrom::Start(offset))?;
    let sent = session.transfer(
        &format!("STOR {temporary}"),
        offset,
        Some(&mut source),
        &mut std::io::sink(),
    )?;
    if offset.checked_add(sent) != Some(size) || session.size(&temporary)? != size {
        return Err(Error::verification(
            "uploaded file size mismatch; temporary file retained",
        ));
    }
    let actual = session.hash(&temporary)?;
    if actual != expected {
        return Err(Error::verification(
            "uploaded SHA-256 mismatch; destination was not renamed",
        ));
    }
    session.rename(&temporary, remote)?;
    Ok(
        json!({"path":remote,"bytes":size,"transferred":sent,"resumed_at":offset,"sha256":actual,"verified":true}),
    )
}
fn download(session: &mut Session, remote: &str, local: &str, resume: bool) -> Result<Value> {
    let size = session.size(remote)?;
    let expected = session.hash(remote)?;
    let target = Path::new(local);
    let temporary = temporary_local(target);
    let offset = if resume {
        match std::fs::metadata(&temporary) {
            Ok(m) => m.len(),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => 0,
            Err(e) => return Err(e.into()),
        }
    } else {
        0
    };
    if offset > size {
        return Err(Error::verification(
            "local temporary file is longer than remote file",
        ));
    }
    let mut output = OpenOptions::new()
        .create(true)
        .write(true)
        .truncate(!resume)
        .open(&temporary)?;
    output.set_len(offset)?;
    output.seek(SeekFrom::Start(offset))?;
    let received = session.transfer::<std::io::Empty, _>(
        &format!("RETR {remote}"),
        offset,
        None,
        &mut output,
    )?;
    output.flush()?;
    output.sync_all()?;
    drop(output);
    if offset.checked_add(received) != Some(size) {
        return Err(Error::verification(
            "downloaded file size mismatch; temporary file retained",
        ));
    }
    let actual = digest_file(&temporary)?;
    if actual != expected {
        return Err(Error::verification(
            "downloaded SHA-256 mismatch; destination was not renamed",
        ));
    }
    std::fs::rename(&temporary, target)?;
    Ok(
        json!({"path":local,"remote_path":remote,"bytes":size,"transferred":received,"resumed_at":offset,"sha256":actual,"verified":true}),
    )
}
// Directory listings are bounded separately from file transfer buffers.
struct Listing {
    bytes: Vec<u8>,
}
impl Write for Listing {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        if self.bytes.len() + buf.len() > 4 * 1024 * 1024 {
            return Err(std::io::Error::other("listing exceeds 4 MiB limit"));
        }
        self.bytes.extend_from_slice(buf);
        Ok(buf.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}
fn execute(session: &mut Session, args: &Args) -> Result<Value> {
    let mut result = match args.operation.as_str() {
        "probe" => session.probe(),
        "put" => upload(session, &args.operands[0], &args.operands[1], args.resume)?,
        "get" => download(session, &args.operands[0], &args.operands[1], args.resume)?,
        "hash" => {
            json!({"path":args.operands[0],"algorithm":"SHA-256","sha256":session.hash(&args.operands[0])?})
        }
        "stat" => json!({"path":args.operands[0],"bytes":session.size(&args.operands[0])?}),
        "rename" => {
            session.rename(&args.operands[0], &args.operands[1])?;
            json!({"from":args.operands[0],"to":args.operands[1]})
        }
        "list" => {
            let command = if args.operands.is_empty() {
                "LIST".into()
            } else {
                format!("LIST {}", args.operands[0])
            };
            let mut output = Listing { bytes: Vec::new() };
            session.transfer::<std::io::Empty, _>(&command, 0, None, &mut output)?;
            let text = String::from_utf8_lossy(&output.bytes);
            json!({"entries":text.lines().collect::<Vec<_>>(),"format":"ftp-list","bytes":output.bytes.len()})
        }
        _ => unreachable!(),
    };
    result["ok"] = json!(true);
    result["operation"] = json!(args.operation);
    Ok(result)
}
fn run(args: Args) -> Result<Value> {
    let mut session = Session::connect(args.config.clone())?;
    execute(&mut session, &args)
}
fn batch(args: Args) -> Result<()> {
    let mut session = Session::connect(args.config.clone())?;
    let input = std::io::stdin();
    let mut input = input.lock();
    let mut index = 0u64;
    loop {
        let mut line = Vec::new();
        let n = std::io::Read::by_ref(&mut input)
            .take(65537)
            .read_until(b'\n', &mut line)?;
        if n == 0 {
            break;
        }
        if n > 65536 {
            return Err(Error::input("batch record exceeds 64 KiB"));
        }
        index += 1;
        let result = (|| -> Result<Value> {
            let record: Value = serde_json::from_slice(&line)
                .map_err(|_| Error::input(format!("invalid JSON in batch record {index}")))?;
            let operation = record
                .get("operation")
                .and_then(Value::as_str)
                .ok_or_else(|| Error::input("batch record requires operation"))?;
            let field = |key: &str| -> Result<String> {
                let value = record
                    .get(key)
                    .and_then(Value::as_str)
                    .ok_or_else(|| Error::input(format!("batch record requires {key}")))?;
                validate_argument(value)?;
                Ok(value.to_owned())
            };
            let operands = match operation {
                "probe" => vec![],
                "put" => vec![field("local")?, field("remote")?],
                "get" => vec![field("remote")?, field("local")?],
                "hash" | "stat" => vec![field("remote")?],
                "list" => {
                    if record.get("remote").is_some() {
                        vec![field("remote")?]
                    } else {
                        vec![]
                    }
                }
                "rename" => vec![field("from")?, field("to")?],
                _ => return Err(Error::input("unsupported batch operation")),
            };
            let resume = match record.get("resume") {
                None => false,
                Some(Value::Bool(v)) => *v,
                _ => return Err(Error::input("batch resume must be boolean")),
            };
            if resume && !["put", "get"].contains(&operation) {
                return Err(Error::input("resume only applies to put/get"));
            }
            let request = Args {
                config: args.config.clone(),
                operation: operation.to_owned(),
                operands,
                resume,
            };
            let mut result = execute(&mut session, &request)?;
            result["record"] = json!(index);
            Ok(result)
        })()
        .map_err(|mut error| {
            error.record = Some(index);
            error
        })?;
        println!("{result}");
        std::io::stdout().flush()?;
    }
    Ok(())
}
fn main() {
    let parsed = arguments();
    if matches!(&parsed,Ok(a) if a.operation=="batch") {
        if let Err(error) = batch(parsed.unwrap()) {
            eprintln!("zftpc: {}", error.message);
            println!(
                "{}",
                json!({"ok":false,"operation":"batch","record":error.record,"error":error.message,"code":error.code})
            );
            std::process::exit(error.code);
        }
        return;
    }
    let operation = parsed
        .as_ref()
        .map(|a| a.operation.as_str())
        .unwrap_or("unknown")
        .to_owned();
    match parsed.and_then(run) {
        Ok(result) => println!("{result}"),
        Err(error) => {
            eprintln!("zftpc: {}", error.message);
            println!(
                "{}",
                json!({"ok":false,"operation":operation,"error":error.message,"code":error.code})
            );
            std::process::exit(error.code);
        }
    }
}
