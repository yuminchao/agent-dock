#[cfg(test)]
mod tests {
    use super::*;
    fn root() -> PathBuf {
        static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let p = std::env::temp_dir().join(format!(
            "dock-log-test-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        std::fs::create_dir_all(&p).unwrap();
        p
    }
    #[test]
    fn components_share_one_log_file() {
        let p = root();
        Logger::new(p.clone(), "memory-service").write(Level::Debug, "probe", "one");
        Logger::new(p.clone(), "history-service").write(Level::Debug, "probe", "two");
        let directory = p.join("logs");
        let text = std::fs::read_to_string(directory.join("agent-dock.log")).unwrap();
        assert!(text.contains("component=memory-service event=probe result=one"));
        assert!(text.contains("component=history-service event=probe result=two"));
        assert_eq!(std::fs::read_dir(directory).unwrap().count(), 1);
        std::fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn defaults_levels_and_invalid() {
        let p = root();
        let l = Logger::new(p.clone(), "test");
        assert_eq!(l.level, Level::Debug);
        assert!(
            std::fs::read_to_string(p.join("config.ini"))
                .unwrap()
                .contains("level=debug")
        );
        assert_eq!(
            parse_level("\u{feff} [LoGgInG] \n LeVeL = WARN \n"),
            Ok(Level::Warn)
        );
        assert_eq!(parse_level("[logging]\nlevel=error"), Ok(Level::Error));
        assert!(parse_level("[logging]\nlevel=secret").is_err());
        assert_eq!(parse_level("[other]\nlevel=error"), Ok(Level::Debug));
        std::fs::write(p.join("config.ini"), "[logging]\nlevel=oops").unwrap();
        assert_eq!(Logger::new(p.clone(), "test").level, Level::Debug);
        let file = std::fs::read_dir(p.join("logs"))
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        assert!(
            std::fs::read_to_string(file)
                .unwrap()
                .contains("[warn] pid=")
        );
        std::fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn ini_last_assignment_and_severity_format() {
        assert_eq!(
            parse_level("[ LoGgInG ]\nlevel=invalid\nLEVEL=warn"),
            Ok(Level::Warn)
        );
        assert!(parse_level("[ logging ]\nlevel=warn\nlevel=").is_err());
        assert!(parse_level("[logging]\nlevel=warn\nlevel=invalid").is_err());
        for (threshold, expected) in [
            ("debug", vec!["debug", "warn", "error"]),
            ("warn", vec!["warn", "error"]),
            ("error", vec!["error"]),
        ] {
            let p = root();
            std::fs::write(
                p.join("config.ini"),
                format!("[ logging ]\nlevel={threshold}"),
            )
            .unwrap();
            let logger = Logger::new(p.clone(), "test");
            for level in [Level::Debug, Level::Warn, Level::Error] {
                logger.write(level, "probe", "ok");
            }
            let file = std::fs::read_dir(p.join("logs"))
                .unwrap()
                .next()
                .unwrap()
                .unwrap()
                .path();
            let content = std::fs::read_to_string(file).unwrap();
            let lines: Vec<_> = content.lines().collect();
            assert_eq!(lines.len(), expected.len());
            for (line, severity) in lines.iter().zip(expected) {
                assert!(line.contains(&format!("Z [{severity}] pid=")));
                assert!(line.ends_with("component=test event=probe result=ok"));
            }
            std::fs::remove_dir_all(p).unwrap();
        }
    }
    #[test]
    fn concurrent_singleline_and_threshold() {
        let p = root();
        std::fs::write(p.join("config.ini"), "[logging]\nlevel=warn").unwrap();
        let l = std::sync::Arc::new(Logger::new(p.clone(), "test"));
        l.write(Level::Debug, "hidden", "ok");
        let threads: Vec<_> = (0..8)
            .map(|_| {
                let l = l.clone();
                std::thread::spawn(move || {
                    for _ in 0..20 {
                        l.write(Level::Warn, "event\nforge", &"界".repeat(9000));
                    }
                })
            })
            .collect();
        for t in threads {
            t.join().unwrap();
        }
        let file = std::fs::read_dir(p.join("logs"))
            .unwrap()
            .next()
            .unwrap()
            .unwrap()
            .path();
        let content = std::fs::read_to_string(file).unwrap();
        assert_eq!(content.lines().count(), 160);
        assert!(
            content
                .lines()
                .all(|line| line.len() < 8192 && !line.contains("hidden"))
        );
        std::fs::remove_dir_all(p).unwrap();
    }
    #[test]
    fn write_failure_is_nonfatal() {
        let p = root();
        std::fs::write(p.join("logs"), "blocked").unwrap();
        let l = Logger::new(p.clone(), "test");
        l.write(Level::Error, "failure", "ok");
        l.write(Level::Error, "failure", "ok");
        std::fs::remove_dir_all(p).unwrap();
    }
}
use std::{
    fs::{self, OpenOptions},
    io::Write,
    path::PathBuf,
    sync::{
        Mutex, OnceLock,
        atomic::{AtomicBool, Ordering},
    },
    time::{SystemTime, UNIX_EPOCH},
};
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Level {
    Debug,
    Warn,
    Error,
}
static LOGGER: OnceLock<Logger> = OnceLock::new();
static FALLBACK: AtomicBool = AtomicBool::new(false);
pub struct Logger {
    root: PathBuf,
    component: &'static str,
    level: Level,
    lock: Mutex<()>,
}
fn fallback() {
    if !FALLBACK.swap(true, Ordering::Relaxed) {
        let _ = writeln!(std::io::stderr(), "AgentDock logging unavailable");
    }
}
/// 读取 INI 日志阈值，缺省使用 debug；只接受固定级别。
/// Args: text: INI 文本。Returns: 阈值。Raises: 非法配置返回错误。
fn parse_level(text: &str) -> Result<Level, ()> {
    let mut section = false;
    let mut level = Ok(Level::Debug);
    for line in text.trim_start_matches('\u{feff}').lines() {
        let line = line.trim();
        if line.is_empty() || line.starts_with(';') || line.starts_with('#') {
            continue;
        }
        if line.starts_with('[') {
            section = line
                .strip_prefix('[')
                .and_then(|s| s.strip_suffix(']'))
                .is_some_and(|name| name.trim().eq_ignore_ascii_case("logging"));
            continue;
        }
        if section {
            if let Some((key, value)) = line.split_once('=') {
                if key.trim().eq_ignore_ascii_case("level") {
                    level = match value.trim().to_ascii_lowercase().as_str() {
                        "debug" => Ok(Level::Debug),
                        "warn" => Ok(Level::Warn),
                        "error" => Ok(Level::Error),
                        _ => Err(()),
                    };
                }
            } else {
                return Err(());
            }
        }
    }
    level
}
impl Logger {
    /// 在可执行文件根目录初始化配置，写入故障不会中断业务。
    /// Args: root: 明确的应用根；component: 固定组件名。Returns: 日志器。Raises: 无。
    fn new(root: PathBuf, component: &'static str) -> Self {
        let path = root.join("config.ini");
        match OpenOptions::new().write(true).create_new(true).open(&path) {
            Ok(mut file) => {
                if file.write_all(b"[logging]\nlevel=debug\n").is_err() {
                    fallback();
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(_) => fallback(),
        }
        let parsed = fs::read_to_string(path)
            .map_err(|_| ())
            .and_then(|text| parse_level(&text));
        let logger = Self {
            root,
            component,
            level: parsed.unwrap_or(Level::Debug),
            lock: Mutex::new(()),
        };
        if parsed.is_err() {
            logger.write(Level::Warn, "logging_config", "invalid_default_debug");
        }
        logger
    }
    /// 向统一日志同步追加有界单行。
    /// Args: level: 阈值；event/result: 非敏感固定代码。Returns: 无。Raises: 无。
    pub fn write(&self, level: Level, event: &str, result: &str) {
        if level < self.level {
            return;
        }
        let Ok(_guard) = self.lock.lock() else {
            fallback();
            return;
        };
        let stamp = utc_time();
        let clean = |text: &str| {
            text.chars()
                .map(|c| if c.is_control() { ' ' } else { c })
                .take(1000)
                .collect::<String>()
        };
        let severity = match level {
            Level::Debug => "debug",
            Level::Warn => "warn",
            Level::Error => "error",
        };
        let line = format!(
            "{} [{}] pid={} component={} event={} result={}\n",
            stamp,
            severity,
            std::process::id(),
            self.component,
            clean(event),
            clean(result)
        );
        let write =
            || -> std::io::Result<()> {
                fs::create_dir_all(self.root.join("logs"))?;
                let mut f = OpenOptions::new().create(true).append(true)
                    .open(self.root.join("logs").join("agent-dock.log"))?;
                f.write_all(line.as_bytes())
            };
        if write().is_err() {
            fallback();
        }
    }
}
/// 使用格里高利历整数换算得到 UTC 日期，不依赖本地时区或外部库。
/// Args: 无。Returns: ISO UTC 时间。Raises: 无。
fn utc_time() -> String {
    let seconds = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs();
    let days = (seconds / 86400) as i64;
    let z = days + 719468;
    let era = z / 146097;
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let mut year = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = mp + if mp < 10 { 3 } else { -9 };
    if month <= 2 {
        year += 1;
    }
    let date = format!("{year:04}-{month:02}-{day:02}");
    format!(
        "{date}T{:02}:{:02}:{:02}Z",
        seconds / 3600 % 24,
        seconds / 60 % 60,
        seconds % 60
    )
}
/// 启动时固定读取 exe 同级配置并安装保留原处理器的 panic hook。
/// Args: component: 固定组件名。Returns: 无。Raises: 无。
pub fn init(component: &'static str) {
    if LOGGER.get().is_some() {
        return;
    }
    let root = match std::env::current_exe()
        .ok()
        .and_then(|p| p.parent().map(|p| p.to_path_buf()))
    {
        Some(p) => p,
        None => {
            fallback();
            return;
        }
    };
    if LOGGER.set(Logger::new(root, component)).is_ok() {
        let original = std::panic::take_hook();
        std::panic::set_hook(Box::new(move |info| {
            if let Some(location) = info.location() {
                event(
                    Level::Error,
                    "panic",
                    &format!("line_{}_column_{}", location.line(), location.column()),
                );
            } else {
                event(Level::Error, "panic", "unknown_location");
            }
            original(info);
        }));
    }
}
pub fn event(level: Level, name: &str, result: &str) {
    if let Some(logger) = LOGGER.get() {
        logger.write(level, name, result);
    }
}
