//! 本地定时任务单源存储与 5 段本地时区 Cron 调度引擎（由 memory-service 独占写入）。
use crate::{protocol::MemoryError, review};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::{
    fs,
    io::Write,
    path::{Path, PathBuf},
    sync::atomic::{AtomicU64, Ordering},
    time::{SystemTime, UNIX_EPOCH},
};

const MAX_TASKS: usize = 128;
const MAX_PROMPT_BYTES: usize = 32_000;
const MAX_TITLE_BYTES: usize = 512;
const MAX_CRON_BYTES: usize = 256;
const MAX_RECENT_RUNS: usize = 10;
const MAX_SUMMARY_CHARS: usize = 500;
const DEFAULT_GRACE_MINUTES: u64 = 30;
const MAX_GRACE_MINUTES: u64 = 1440;
const MAX_SEARCH_DAYS: i64 = 2922; // 8 年，覆盖闰年 2 月 29 日
static MANUAL_SEQ: AtomicU64 = AtomicU64::new(1);

fn default_schema_version() -> u32 {
    1
}

fn default_grace_minutes() -> u64 {
    DEFAULT_GRACE_MINUTES
}

fn default_last_status() -> String {
    "idle".to_string()
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ScheduleRunRecord {
    pub request_id: String,
    pub trigger: String,
    pub scheduled_for_ms: u64,
    pub started_at_ms: u64,
    #[serde(default)]
    pub completed_at_ms: Option<u64>,
    pub status: String,
    #[serde(default)]
    pub summary: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ScheduledTask {
    pub id: String,
    #[serde(default)]
    pub creation_key: Option<String>,
    pub title: String,
    pub prompt: String,
    pub schedule_type: String, // "once" | "cron"
    #[serde(default)]
    pub preset: Option<String>, // "hourly" | "daily" | "weekdays" | "weekly"
    #[serde(default)]
    pub cron_expr: String,
    #[serde(default)]
    pub run_at_ms: Option<u64>,
    #[serde(default = "default_grace_minutes")]
    pub missed_run_grace_minutes: u64,
    pub enabled: bool,
    pub created_at_ms: u64,
    pub updated_at_ms: u64,
    #[serde(default)]
    pub next_run_at_ms: Option<u64>,
    #[serde(default)]
    pub last_scheduled_slot_ms: Option<u64>,
    #[serde(default)]
    pub last_run_at_ms: Option<u64>,
    #[serde(default)]
    pub last_request_id: String,
    #[serde(default = "default_last_status")]
    pub last_status: String,
    #[serde(default)]
    pub last_summary: String,
    #[serde(default)]
    pub recent_runs: Vec<ScheduleRunRecord>,
    #[serde(default)]
    pub source_workspace_id: String,
    #[serde(default)]
    pub source_session_id: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ScheduleFile {
    #[serde(default = "default_schema_version")]
    pub schema_version: u32,
    #[serde(default)]
    pub revision: u64,
    #[serde(default)]
    pub tasks: Vec<ScheduledTask>,
}

impl Default for ScheduleFile {
    fn default() -> Self {
        Self {
            schema_version: 1,
            revision: 0,
            tasks: Vec::new(),
        }
    }
}

#[derive(Debug, Default)]
pub struct CreateArgs<'a> {
    pub title: Option<&'a str>,
    pub prompt: &'a str,
    pub schedule_type: &'a str,
    pub preset: Option<&'a str>,
    pub time: Option<&'a str>,
    pub weekday: Option<u64>,
    pub cron_expr: Option<&'a str>,
    pub run_at: Option<&'a Value>,
    pub missed_run_grace_minutes: Option<u64>,
    pub creation_key: Option<&'a str>,
    pub enabled: Option<bool>,
}

#[derive(Debug, Default)]
pub struct UpdateArgs<'a> {
    pub task_id: &'a str,
    pub title: Option<&'a str>,
    pub prompt: Option<&'a str>,
    pub schedule_type: Option<&'a str>,
    pub preset: Option<&'a str>,
    pub time: Option<&'a str>,
    pub weekday: Option<u64>,
    pub cron_expr: Option<&'a str>,
    pub run_at: Option<&'a Value>,
    pub missed_run_grace_minutes: Option<u64>,
    pub enabled: Option<bool>,
}

fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// 获取系统当前本地时区相对 UTC 的偏移分钟数（例如东八区为 +480）。
/// Args: 无。Returns: 相对 UTC 的分钟偏移。Raises: 无。
pub fn local_tz_offset_minutes() -> i32 {
    #[cfg(windows)]
    {
        #[repr(C)]
        struct SystemTimeWin {
            year: u16,
            month: u16,
            day_of_week: u16,
            day: u16,
            hour: u16,
            minute: u16,
            second: u16,
            milliseconds: u16,
        }
        #[repr(C)]
        struct TimeZoneInfo {
            bias: i32,
            standard_name: [u16; 32],
            standard_date: SystemTimeWin,
            standard_bias: i32,
            daylight_name: [u16; 32],
            daylight_date: SystemTimeWin,
            daylight_bias: i32,
        }
        unsafe extern "system" {
            fn GetTimeZoneInformation(lp_time_zone_information: *mut TimeZoneInfo) -> u32;
        }
        let mut tzi = unsafe { std::mem::zeroed::<TimeZoneInfo>() };
        let id = unsafe { GetTimeZoneInformation(&mut tzi) };
        let total_bias = match id {
            2 => tzi.bias + tzi.daylight_bias, // TIME_ZONE_ID_DAYLIGHT
            1 => tzi.bias + tzi.standard_bias, // TIME_ZONE_ID_STANDARD
            _ => tzi.bias,
        };
        -total_bias
    }
    #[cfg(not(windows))]
    {
        0
    }
}

/// Howard Hinnant 算法：公历年月日转 Unix 纪元天数（1970-01-01 为 0）。
fn days_from_civil(y: i64, m: u32, d: u32) -> i64 {
    let y = y - if m <= 2 { 1 } else { 0 };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = (y - era * 400) as u64;
    let m = m as u64;
    let d = d as u64;
    let doy = (153 * (if m > 2 { m - 3 } else { m + 9 }) + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe as i64 - 719468
}

/// Howard Hinnant 算法：Unix 纪元天数转公历 (year, month 1..12, day 1..31, weekday 0=Sun..6=Sat)。
fn civil_from_days(z: i64) -> (i64, u32, u32, u32) {
    let dow = (z + 4).rem_euclid(7) as u32; // 1970-01-01 是周四 (4)
    let z = z + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = (z - era * 146097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = (if mp < 10 { mp + 3 } else { mp - 9 }) as u32;
    let year = y + if m <= 2 { 1 } else { 0 };
    (year, m, d, dow)
}

fn is_leap_year(y: i64) -> bool {
    (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)
}

fn days_in_month(y: i64, m: u32) -> u32 {
    match m {
        1 | 3 | 5 | 7 | 8 | 10 | 12 => 31,
        4 | 6 | 9 | 11 => 30,
        2 => {
            if is_leap_year(y) {
                29
            } else {
                28
            }
        }
        _ => 30,
    }
}

/// 将毫秒时间戳格式化为本地可读时间字符串（YYYY-MM-DD HH:MM:SS）。
pub fn format_local_time(ms: u64, tz_offset_min: i32) -> String {
    let local_sec = (ms / 1000) as i64 + (tz_offset_min as i64) * 60;
    let days = local_sec.div_euclid(86400);
    let sec_of_day = local_sec.rem_euclid(86400);
    let (y, m, d, _) = civil_from_days(days);
    let h = sec_of_day / 3600;
    let min = (sec_of_day % 3600) / 60;
    let s = sec_of_day % 60;
    format!("{y:04}-{m:02}-{d:02} {h:02}:{min:02}:{s:02}")
}

/// 解析一次性时间参数：支持整数毫秒时间戳、纯数字字符串或 ISO-8601 字符串（含可选时区偏移）。
pub fn parse_run_at(value: &Value, tz_offset_min: i32) -> Result<u64, MemoryError> {
    if let Some(n) = value.as_u64() {
        if n < 1_000_000_000_000 {
            return Err(MemoryError::InvalidDocument);
        }
        return Ok(n);
    }
    let raw = value
        .as_str()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .ok_or(MemoryError::InvalidDocument)?;
    if let Ok(n) = raw.parse::<u64>() {
        if n < 1_000_000_000_000 {
            return Err(MemoryError::InvalidDocument);
        }
        return Ok(n);
    }
    // 支持 YYYY-MM-DD[T ]HH:MM[:SS][.fff][Z|+HH:MM|-HH:MM]
    let bytes = raw.as_bytes();
    if bytes.len() < 16 {
        return Err(MemoryError::InvalidDocument);
    }
    let year: i64 = raw[0..4].parse().map_err(|_| MemoryError::InvalidDocument)?;
    if bytes[4] != b'-' || bytes[7] != b'-' || (bytes[10] != b'T' && bytes[10] != b' ') {
        return Err(MemoryError::InvalidDocument);
    }
    let month: u32 = raw[5..7].parse().map_err(|_| MemoryError::InvalidDocument)?;
    let day: u32 = raw[8..10].parse().map_err(|_| MemoryError::InvalidDocument)?;
    if !(1..=12).contains(&month) || day == 0 || day > days_in_month(year, month) {
        return Err(MemoryError::InvalidDocument);
    }
    let hour: u32 = raw[11..13].parse().map_err(|_| MemoryError::InvalidDocument)?;
    if bytes[13] != b':' {
        return Err(MemoryError::InvalidDocument);
    }
    let minute: u32 = raw[14..16].parse().map_err(|_| MemoryError::InvalidDocument)?;
    if hour > 23 || minute > 59 {
        return Err(MemoryError::InvalidDocument);
    }
    let mut idx = 16usize;
    let mut second: u32 = 0;
    if idx < bytes.len() && bytes[idx] == b':' {
        if idx + 3 > bytes.len() {
            return Err(MemoryError::InvalidDocument);
        }
        second = raw[idx + 1..idx + 3]
            .parse()
            .map_err(|_| MemoryError::InvalidDocument)?;
        if second > 59 {
            return Err(MemoryError::InvalidDocument);
        }
        idx += 3;
    }
    if idx < bytes.len() && bytes[idx] == b'.' {
        idx += 1;
        while idx < bytes.len() && bytes[idx].is_ascii_digit() {
            idx += 1;
        }
    }
    let offset_min = if idx == bytes.len() {
        tz_offset_min
    } else if bytes[idx] == b'Z' || bytes[idx] == b'z' {
        if idx + 1 != bytes.len() {
            return Err(MemoryError::InvalidDocument);
        }
        0
    } else if bytes[idx] == b'+' || bytes[idx] == b'-' {
        let sign = if bytes[idx] == b'+' { 1 } else { -1 };
        let tz_part = &raw[idx + 1..];
        let (th, tm) = if tz_part.len() == 5 && tz_part.as_bytes()[2] == b':' {
            (
                tz_part[0..2]
                    .parse::<i32>()
                    .map_err(|_| MemoryError::InvalidDocument)?,
                tz_part[3..5]
                    .parse::<i32>()
                    .map_err(|_| MemoryError::InvalidDocument)?,
            )
        } else if tz_part.len() == 4 {
            (
                tz_part[0..2]
                    .parse::<i32>()
                    .map_err(|_| MemoryError::InvalidDocument)?,
                tz_part[2..4]
                    .parse::<i32>()
                    .map_err(|_| MemoryError::InvalidDocument)?,
            )
        } else {
            return Err(MemoryError::InvalidDocument);
        };
        if th > 23 || tm > 59 {
            return Err(MemoryError::InvalidDocument);
        }
        sign * (th * 60 + tm)
    } else {
        return Err(MemoryError::InvalidDocument);
    };
    let days = days_from_civil(year, month, day);
    let local_sec = days * 86400 + (hour as i64) * 3600 + (minute as i64) * 60 + second as i64;
    let utc_sec = local_sec - (offset_min as i64) * 60;
    if utc_sec < 0 {
        return Err(MemoryError::InvalidDocument);
    }
    Ok((utc_sec as u64) * 1000)
}

#[derive(Debug, Clone)]
pub struct CronSchedule {
    minutes: [bool; 60],
    hours: [bool; 24],
    dom: [bool; 32],
    months: [bool; 13],
    dow: [bool; 7],
    dom_restricted: bool,
    dow_restricted: bool,
}

fn parse_cron_field(
    field: &str,
    min_val: u32,
    max_val: u32,
    is_dow: bool,
    out: &mut [bool],
) -> Result<bool, MemoryError> {
    let trimmed = field.trim();
    if trimmed.is_empty() {
        return Err(MemoryError::InvalidDocument);
    }
    let restricted = trimmed != "*";
    for part in trimmed.split(',') {
        let part = part.trim();
        if part.is_empty() {
            return Err(MemoryError::InvalidDocument);
        }
        let (range_part, step) = if let Some((l, r)) = part.split_once('/') {
            let s: u32 = r.parse().map_err(|_| MemoryError::InvalidDocument)?;
            if s == 0 {
                return Err(MemoryError::InvalidDocument);
            }
            (l, s)
        } else {
            (part, 1u32)
        };
        let (start, end) = if range_part == "*" {
            (min_val, max_val)
        } else if let Some((a, b)) = range_part.split_once('-') {
            let s: u32 = a.parse().map_err(|_| MemoryError::InvalidDocument)?;
            let e: u32 = b.parse().map_err(|_| MemoryError::InvalidDocument)?;
            if s < min_val || e > max_val || s > e {
                return Err(MemoryError::InvalidDocument);
            }
            (s, e)
        } else {
            let v: u32 = range_part
                .parse()
                .map_err(|_| MemoryError::InvalidDocument)?;
            if v < min_val || v > max_val {
                return Err(MemoryError::InvalidDocument);
            }
            if part.contains('/') {
                (v, max_val)
            } else {
                (v, v)
            }
        };
        let mut cur = start;
        while cur <= end {
            let mapped = if is_dow && cur == 7 { 0 } else { cur };
            out[mapped as usize] = true;
            match cur.checked_add(step) {
                Some(next) => cur = next,
                None => break,
            }
        }
    }
    if !out.iter().any(|&v| v) {
        return Err(MemoryError::InvalidDocument);
    }
    Ok(restricted)
}

/// 解析标准 5 段 Cron 表达式（分 时 日 月 周）。
pub fn parse_cron(expr: &str) -> Result<CronSchedule, MemoryError> {
    let clean = expr.trim();
    if clean.is_empty() || clean.len() > MAX_CRON_BYTES || clean.contains('\0') {
        return Err(MemoryError::InvalidDocument);
    }
    let parts: Vec<&str> = clean.split_whitespace().collect();
    if parts.len() != 5 {
        return Err(MemoryError::InvalidDocument);
    }
    let mut sched = CronSchedule {
        minutes: [false; 60],
        hours: [false; 24],
        dom: [false; 32],
        months: [false; 13],
        dow: [false; 7],
        dom_restricted: false,
        dow_restricted: false,
    };
    parse_cron_field(parts[0], 0, 59, false, &mut sched.minutes)?;
    parse_cron_field(parts[1], 0, 23, false, &mut sched.hours)?;
    sched.dom_restricted = parse_cron_field(parts[2], 1, 31, false, &mut sched.dom)?;
    parse_cron_field(parts[3], 1, 12, false, &mut sched.months)?;
    sched.dow_restricted = parse_cron_field(parts[4], 0, 7, true, &mut sched.dow)?;
    Ok(sched)
}

impl CronSchedule {
    fn day_matches(&self, day: u32, dow: u32) -> bool {
        let dom_ok = self.dom[day as usize];
        let dow_ok = self.dow[dow as usize];
        if self.dom_restricted && self.dow_restricted {
            // POSIX / Vixie Cron 标准语义：日与周均受限时取并集（OR）
            dom_ok || dow_ok
        } else if self.dom_restricted {
            dom_ok
        } else if self.dow_restricted {
            dow_ok
        } else {
            true
        }
    }

    /// 计算严格晚于 `after_ms` 的下一次触发毫秒时间戳（向前最多搜索 8 年）。
    pub fn next_after(&self, after_ms: u64, tz_offset_min: i32) -> Option<u64> {
        let offset_sec = (tz_offset_min as i64) * 60;
        let after_local_sec = (after_ms / 1000) as i64 + offset_sec;
        // 严格晚于 after_ms 的下一整分钟
        let start_local_min = after_local_sec.div_euclid(60) + 1;
        let start_day = start_local_min.div_euclid(1440);
        let start_min_of_day = start_local_min.rem_euclid(1440) as u32;

        for day_offset in 0..=MAX_SEARCH_DAYS {
            let day_num = start_day + day_offset;
            let (year, month, day, dow) = civil_from_days(day_num);
            if !self.months[month as usize] {
                continue;
            }
            if day > days_in_month(year, month) {
                continue;
            }
            if !self.day_matches(day, dow) {
                continue;
            }
            let min_start = if day_offset == 0 { start_min_of_day } else { 0 };
            let start_h = min_start / 60;
            for h in start_h..24 {
                if !self.hours[h as usize] {
                    continue;
                }
                let m_begin = if day_offset == 0 && h == start_h {
                    min_start % 60
                } else {
                    0
                };
                for m in m_begin..60 {
                    if !self.minutes[m as usize] {
                        continue;
                    }
                    let local_sec = day_num * 86400 + (h as i64) * 3600 + (m as i64) * 60;
                    let utc_sec = local_sec - offset_sec;
                    if utc_sec >= 0 {
                        return Some((utc_sec as u64) * 1000);
                    }
                }
            }
        }
        None
    }

    /// 计算 `[from_ms, now_ms]` 闭区间内最近一次（latest）计划触发槽位。
    pub fn latest_in_range(&self, from_ms: u64, now_ms: u64, tz_offset_min: i32) -> Option<u64> {
        if from_ms > now_ms {
            return None;
        }
        let offset_sec = (tz_offset_min as i64) * 60;
        let now_local_min = ((now_ms / 1000) as i64 + offset_sec).div_euclid(60);
        let from_local_min = ((from_ms / 1000) as i64 + offset_sec).div_euclid(60);
        let now_day = now_local_min.div_euclid(1440);
        let from_day = from_local_min.div_euclid(1440);
        let max_back_days = (now_day - from_day).min(MAX_SEARCH_DAYS);

        for back in 0..=max_back_days {
            let day_num = now_day - back;
            let (year, month, day, dow) = civil_from_days(day_num);
            if !self.months[month as usize] || day > days_in_month(year, month) {
                continue;
            }
            if !self.day_matches(day, dow) {
                continue;
            }
            let max_min = if back == 0 {
                now_local_min.rem_euclid(1440) as u32
            } else {
                1439
            };
            let max_h = max_min / 60;
            for h in (0..=max_h).rev() {
                if !self.hours[h as usize] {
                    continue;
                }
                let m_end = if back == 0 && h == max_h {
                    max_min % 60
                } else {
                    59
                };
                for m in (0..=m_end).rev() {
                    if !self.minutes[m as usize] {
                        continue;
                    }
                    let local_sec = day_num * 86400 + (h as i64) * 3600 + (m as i64) * 60;
                    let utc_sec = local_sec - offset_sec;
                    if utc_sec >= 0 {
                        let slot_ms = (utc_sec as u64) * 1000;
                        if slot_ms >= from_ms && slot_ms <= now_ms {
                            return Some(slot_ms);
                        }
                    }
                }
            }
        }
        None
    }
}

/// 将预设周期（hourly/daily/weekdays/weekly）转换为规范 5 段 Cron 表达式。
pub fn preset_to_cron(
    preset: &str,
    time: Option<&str>,
    weekday: Option<u64>,
) -> Result<String, MemoryError> {
    let (h, m) = if let Some(t) = time.map(str::trim).filter(|s| !s.is_empty()) {
        let (hs, ms) = t.split_once(':').ok_or(MemoryError::InvalidDocument)?;
        let h: u32 = hs.parse().map_err(|_| MemoryError::InvalidDocument)?;
        let m: u32 = ms.parse().map_err(|_| MemoryError::InvalidDocument)?;
        if h > 23 || m > 59 {
            return Err(MemoryError::InvalidDocument);
        }
        (h, m)
    } else {
        (9, 0)
    };
    match preset.trim() {
        "hourly" => Ok(format!("{m} * * * *")),
        "daily" => Ok(format!("{m} {h} * * *")),
        "weekdays" => Ok(format!("{m} {h} * * 1-5")),
        "weekly" => {
            let wd = weekday.unwrap_or(1);
            if wd > 7 {
                return Err(MemoryError::InvalidDocument);
            }
            let normalized = if wd == 7 { 0 } else { wd };
            Ok(format!("{m} {h} * * {normalized}"))
        }
        _ => Err(MemoryError::InvalidDocument),
    }
}

fn schedules_path(root: &Path) -> PathBuf {
    root.join("schedules.json")
}

fn load_file(root: &Path) -> Result<ScheduleFile, MemoryError> {
    let path = schedules_path(root);
    if !path.exists() {
        return Ok(ScheduleFile::default());
    }
    let data = fs::read(&path).map_err(|_| MemoryError::Unavailable)?;
    serde_json::from_slice(&data).map_err(|_| MemoryError::InvalidDocument)
}

fn save_file_atomic(root: &Path, file: &mut ScheduleFile) -> Result<(), MemoryError> {
    fs::create_dir_all(root).map_err(|_| MemoryError::Unavailable)?;
    file.revision = file.revision.saturating_add(1);
    let target = schedules_path(root);
    let bytes = serde_json::to_vec_pretty(file).map_err(|_| MemoryError::Unavailable)?;
    let mut tmp = tempfile::NamedTempFile::new_in(root).map_err(|_| MemoryError::Unavailable)?;
    tmp.write_all(&bytes)
        .and_then(|_| tmp.as_file().sync_all())
        .map_err(|_| MemoryError::Unavailable)?;
    tmp.persist(&target).map_err(|_| MemoryError::Unavailable)?;
    Ok(())
}

fn task_to_view(task: &ScheduledTask, tz_offset_min: i32) -> Value {
    let mut v = serde_json::to_value(task).unwrap_or_else(|_| json!({}));
    if let Some(obj) = v.as_object_mut() {
        if let Some(next_ms) = task.next_run_at_ms {
            obj.insert(
                "nextRunAtLocal".to_string(),
                Value::String(format_local_time(next_ms, tz_offset_min)),
            );
        }
        if let Some(last_ms) = task.last_run_at_ms {
            obj.insert(
                "lastRunAtLocal".to_string(),
                Value::String(format_local_time(last_ms, tz_offset_min)),
            );
        }
    }
    v
}

fn push_recent_run(task: &mut ScheduledTask, record: ScheduleRunRecord) {
    if let Some(existing) = task
        .recent_runs
        .iter_mut()
        .find(|r| r.request_id == record.request_id)
    {
        *existing = record;
    } else {
        task.recent_runs.insert(0, record);
        task.recent_runs.truncate(MAX_RECENT_RUNS);
    }
}

fn truncate_summary(text: &str) -> String {
    text.trim().chars().take(MAX_SUMMARY_CHARS).collect()
}

fn resolve_cron_spec(
    preset: Option<&str>,
    time: Option<&str>,
    weekday: Option<u64>,
    cron_expr: Option<&str>,
    now: u64,
    tz_offset_min: i32,
) -> Result<(Option<String>, String, u64), MemoryError> {
    let preset_clean = preset.map(str::trim).filter(|s| !s.is_empty());
    let cron_clean = cron_expr.map(str::trim).filter(|s| !s.is_empty());
    let final_cron = match (preset_clean, cron_clean) {
        (Some(p), Some(c)) => {
            let derived = preset_to_cron(p, time, weekday)?;
            let norm_c = c.split_whitespace().collect::<Vec<_>>().join(" ");
            if derived != norm_c {
                return Err(MemoryError::InvalidDocument);
            }
            derived
        }
        (Some(p), None) => preset_to_cron(p, time, weekday)?,
        (None, Some(c)) => c.split_whitespace().collect::<Vec<_>>().join(" "),
        (None, None) => return Err(MemoryError::InvalidDocument),
    };
    let parsed = parse_cron(&final_cron)?;
    let next_ms = parsed
        .next_after(now, tz_offset_min)
        .ok_or(MemoryError::InvalidDocument)?;
    Ok((preset_clean.map(ToString::to_string), final_cron, next_ms))
}

fn fallback_title(prompt: &str) -> String {
    let first = prompt
        .lines()
        .find(|l| !l.trim().is_empty())
        .unwrap_or("定时任务")
        .trim();
    first.chars().take(32).collect()
}

/// 列出定时任务（按启用优先 + 下次执行时间升序）。
pub fn list(root: &Path, enabled_only: bool) -> Result<Value, MemoryError> {
    let tz = local_tz_offset_minutes();
    let mut file = load_file(root)?;
    if enabled_only {
        file.tasks.retain(|t| t.enabled);
    }
    file.tasks.sort_by(|a, b| {
        b.enabled
            .cmp(&a.enabled)
            .then_with(|| {
                a.next_run_at_ms
                    .unwrap_or(u64::MAX)
                    .cmp(&b.next_run_at_ms.unwrap_or(u64::MAX))
            })
            .then_with(|| b.created_at_ms.cmp(&a.created_at_ms))
    });
    let tasks: Vec<Value> = file.tasks.iter().map(|t| task_to_view(t, tz)).collect();
    Ok(json!({ "tasks": tasks, "revision": file.revision }))
}

/// 创建定时任务（支持 creationKey 幂等、128 配额上限、预设或 5 段 Cron）。
pub fn create(
    root: &Path,
    workspace_id: &str,
    source_session_id: Option<&str>,
    args: CreateArgs<'_>,
) -> Result<Value, MemoryError> {
    create_at(
        root,
        workspace_id,
        source_session_id,
        args,
        now_ms(),
        local_tz_offset_minutes(),
    )
}

pub fn create_at(
    root: &Path,
    workspace_id: &str,
    source_session_id: Option<&str>,
    args: CreateArgs<'_>,
    now: u64,
    tz_offset_min: i32,
) -> Result<Value, MemoryError> {
    let prompt = args.prompt.trim();
    if prompt.is_empty() || prompt.contains('\0') {
        return Err(MemoryError::InvalidDocument);
    }
    if prompt.len() > MAX_PROMPT_BYTES {
        return Err(MemoryError::OverBudget);
    }
    let title = args
        .title
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(ToString::to_string)
        .unwrap_or_else(|| fallback_title(prompt));
    if title.len() > MAX_TITLE_BYTES || title.contains('\0') {
        return Err(MemoryError::OverBudget);
    }
    let grace = args
        .missed_run_grace_minutes
        .unwrap_or(DEFAULT_GRACE_MINUTES);
    if !(1..=MAX_GRACE_MINUTES).contains(&grace) {
        return Err(MemoryError::InvalidDocument);
    }
    let key = args
        .creation_key
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(ToString::to_string);
    if let Some(ref k) = key
        && (k.len() > 128 || k.contains('\0'))
    {
        return Err(MemoryError::InvalidDocument);
    }

    let mut file = load_file(root)?;
    if let Some(ref k) = key
        && let Some(existing) = file
            .tasks
            .iter()
            .find(|t| t.creation_key.as_deref() == Some(k.as_str()))
    {
        let mut view = task_to_view(existing, tz_offset_min);
        if let Some(obj) = view.as_object_mut() {
            obj.insert("idempotent".to_string(), Value::Bool(true));
        }
        return Ok(view);
    }
    if file.tasks.len() >= MAX_TASKS {
        return Err(MemoryError::Busy);
    }

    let enabled = args.enabled.unwrap_or(true);
    let schedule_type = args.schedule_type.trim();
    let (preset_opt, cron_expr, run_at_ms, next_run_at_ms) = match schedule_type {
        "cron" => {
            let (p, c, next) = resolve_cron_spec(
                args.preset,
                args.time,
                args.weekday,
                args.cron_expr,
                now,
                tz_offset_min,
            )?;
            (p, c, None, if enabled { Some(next) } else { None })
        }
        "once" => {
            let raw_run_at = args.run_at.ok_or(MemoryError::InvalidDocument)?;
            let run_ms = parse_run_at(raw_run_at, tz_offset_min)?;
            if run_ms + 5_000 < now {
                return Err(MemoryError::InvalidDocument);
            }
            (None, String::new(), Some(run_ms), if enabled { Some(run_ms) } else { None })
        }
        _ => return Err(MemoryError::InvalidDocument),
    };

    let seq = MANUAL_SEQ.fetch_add(1, Ordering::Relaxed);
    let task = ScheduledTask {
        id: format!("sch_{now}_{seq:04x}"),
        creation_key: key,
        title,
        prompt: prompt.to_string(),
        schedule_type: schedule_type.to_string(),
        preset: preset_opt,
        cron_expr,
        run_at_ms,
        missed_run_grace_minutes: grace,
        enabled,
        created_at_ms: now,
        updated_at_ms: now,
        next_run_at_ms,
        last_scheduled_slot_ms: None,
        last_run_at_ms: None,
        last_request_id: String::new(),
        last_status: "idle".to_string(),
        last_summary: String::new(),
        recent_runs: Vec::new(),
        source_workspace_id: workspace_id.to_string(),
        source_session_id: source_session_id.unwrap_or("").trim().to_string(),
    };
    let view = task_to_view(&task, tz_offset_min);
    file.tasks.push(task);
    save_file_atomic(root, &mut file)?;
    Ok(view)
}

/// 按字段更新定时任务配置（绝不覆盖运行态 recentRuns / lastStatus）。
pub fn update(root: &Path, args: UpdateArgs<'_>) -> Result<Value, MemoryError> {
    update_at(root, args, now_ms(), local_tz_offset_minutes())
}

pub fn update_at(
    root: &Path,
    args: UpdateArgs<'_>,
    now: u64,
    tz_offset_min: i32,
) -> Result<Value, MemoryError> {
    let mut file = load_file(root)?;
    let task = file
        .tasks
        .iter_mut()
        .find(|t| t.id == args.task_id)
        .ok_or(MemoryError::InvalidPath)?;

    if let Some(t) = args.title {
        let clean = t.trim();
        if clean.is_empty() || clean.len() > MAX_TITLE_BYTES || clean.contains('\0') {
            return Err(MemoryError::InvalidDocument);
        }
        task.title = clean.to_string();
    }
    if let Some(p) = args.prompt {
        let clean = p.trim();
        if clean.is_empty() || clean.contains('\0') {
            return Err(MemoryError::InvalidDocument);
        }
        if clean.len() > MAX_PROMPT_BYTES {
            return Err(MemoryError::OverBudget);
        }
        task.prompt = clean.to_string();
    }
    if let Some(g) = args.missed_run_grace_minutes {
        if !(1..=MAX_GRACE_MINUTES).contains(&g) {
            return Err(MemoryError::InvalidDocument);
        }
        task.missed_run_grace_minutes = g;
    }

    let next_type = args
        .schedule_type
        .map(str::trim)
        .unwrap_or(task.schedule_type.as_str())
        .to_string();
    let schedule_changed = args.schedule_type.is_some()
        || args.preset.is_some()
        || args.time.is_some()
        || args.weekday.is_some()
        || args.cron_expr.is_some()
        || args.run_at.is_some();
    let enabled_changed = args.enabled.is_some();
    let next_enabled = args.enabled.unwrap_or(task.enabled);

    if schedule_changed || (enabled_changed && next_enabled) {
        match next_type.as_str() {
            "cron" => {
                let eff_preset = if args.cron_expr.is_some() && args.preset.is_none() {
                    None
                } else {
                    args.preset.or(task.preset.as_deref())
                };
                let eff_cron = if args.preset.is_some() && args.cron_expr.is_none() {
                    None
                } else {
                    args.cron_expr
                        .or_else(|| (!task.cron_expr.is_empty()).then_some(task.cron_expr.as_str()))
                };
                let (p, c, next) = resolve_cron_spec(
                    eff_preset,
                    args.time,
                    args.weekday,
                    eff_cron,
                    now,
                    tz_offset_min,
                )?;
                task.schedule_type = "cron".to_string();
                task.preset = p;
                task.cron_expr = c;
                task.run_at_ms = None;
                task.next_run_at_ms = if next_enabled { Some(next) } else { None };
            }
            "once" => {
                let run_ms = if let Some(raw) = args.run_at {
                    parse_run_at(raw, tz_offset_min)?
                } else if let Some(existing) = task.run_at_ms {
                    existing
                } else {
                    return Err(MemoryError::InvalidDocument);
                };
                if next_enabled && run_ms + 5_000 < now {
                    return Err(MemoryError::InvalidDocument);
                }
                task.schedule_type = "once".to_string();
                task.preset = None;
                task.cron_expr.clear();
                task.run_at_ms = Some(run_ms);
                task.next_run_at_ms = if next_enabled { Some(run_ms) } else { None };
            }
            _ => return Err(MemoryError::InvalidDocument),
        }
    } else if enabled_changed && !next_enabled {
        task.next_run_at_ms = None;
    }

    task.enabled = next_enabled;
    task.updated_at_ms = now;
    let view = task_to_view(task, tz_offset_min);
    save_file_atomic(root, &mut file)?;
    Ok(view)
}

/// 删除指定定时任务。
pub fn delete(root: &Path, task_id: &str) -> Result<Value, MemoryError> {
    let mut file = load_file(root)?;
    let before = file.tasks.len();
    file.tasks.retain(|t| t.id != task_id);
    if file.tasks.len() == before {
        return Err(MemoryError::InvalidPath);
    }
    save_file_atomic(root, &mut file)?;
    Ok(json!({ "deleted": true, "taskId": task_id }))
}

/// 手动立即触发一次指定定时任务（不影响其既定周期计划表）。
pub fn run_now(root: &Path, task_id: &str) -> Result<Value, MemoryError> {
    run_now_at(root, task_id, now_ms())
}

pub fn run_now_at(root: &Path, task_id: &str, now: u64) -> Result<Value, MemoryError> {
    let mut file = load_file(root)?;
    let task = file
        .tasks
        .iter_mut()
        .find(|t| t.id == task_id)
        .ok_or(MemoryError::InvalidPath)?;
    if review::has_inflight_for_schedule(root, &task.id) {
        return Err(MemoryError::Busy);
    }
    let seq = MANUAL_SEQ.fetch_add(1, Ordering::Relaxed);
    let request_id = format!("schedm_{}_{now}_{seq:04x}", task.id);
    review::enqueue_scheduled_task(
        root,
        &request_id,
        &task.id,
        now,
        "manual",
        &task.title,
        &task.prompt,
        &task.source_workspace_id,
        &task.source_session_id,
        now,
    )?;
    task.last_run_at_ms = Some(now);
    task.last_request_id = request_id.clone();
    task.last_status = "queued".to_string();
    task.updated_at_ms = now;
    push_recent_run(
        task,
        ScheduleRunRecord {
            request_id: request_id.clone(),
            trigger: "manual".to_string(),
            scheduled_for_ms: now,
            started_at_ms: now,
            completed_at_ms: None,
            status: "queued".to_string(),
            summary: String::new(),
        },
    );
    save_file_atomic(root, &mut file)?;
    Ok(json!({ "requestId": request_id, "taskId": task_id, "status": "queued" }))
}

/// 评估全部到期定时任务，按确定性执行 ID 幂等入队并推进下一次计划时间。
pub fn tick(root: &Path) -> Result<Value, MemoryError> {
    tick_at(root, now_ms(), local_tz_offset_minutes())
}

pub fn tick_at(root: &Path, now: u64, tz_offset_min: i32) -> Result<Value, MemoryError> {
    let mut file = load_file(root)?;
    let mut dirty = false;
    let mut enqueued = Vec::<String>::new();
    let mut missed = Vec::<String>::new();
    let mut skipped_inflight = Vec::<String>::new();

    for task in &mut file.tasks {
        if !task.enabled {
            continue;
        }
        let Some(due_ms) = task.next_run_at_ms else {
            continue;
        };
        if due_ms > now {
            continue;
        }
        let grace_ms = task.missed_run_grace_minutes.saturating_mul(60_000);
        if task.schedule_type == "once" {
            let slot_ms = task.run_at_ms.unwrap_or(due_ms);
            let request_id = format!("sched_{}_{}", task.id, slot_ms);
            if now.saturating_sub(slot_ms) > grace_ms {
                task.enabled = false;
                task.next_run_at_ms = None;
                task.last_scheduled_slot_ms = Some(slot_ms);
                task.last_status = "skipped_missed".to_string();
                task.last_summary = "超过宽限期未执行，已跳过".to_string();
                task.updated_at_ms = now;
                push_recent_run(
                    task,
                    ScheduleRunRecord {
                        request_id,
                        trigger: "scheduled".to_string(),
                        scheduled_for_ms: slot_ms,
                        started_at_ms: now,
                        completed_at_ms: Some(now),
                        status: "skipped_missed".to_string(),
                        summary: "超过宽限期未执行，已跳过".to_string(),
                    },
                );
                missed.push(task.id.clone());
                dirty = true;
                continue;
            }
            // 崩溃恢复幂等：若该槽位队列单已存在，直接完成状态推进
            if !review::queue_item_exists(root, &request_id) {
                if review::has_inflight_for_schedule(root, &task.id) {
                    skipped_inflight.push(task.id.clone());
                    continue;
                }
                review::enqueue_scheduled_task(
                    root,
                    &request_id,
                    &task.id,
                    slot_ms,
                    "scheduled",
                    &task.title,
                    &task.prompt,
                    &task.source_workspace_id,
                    &task.source_session_id,
                    now,
                )?;
                enqueued.push(request_id.clone());
            }
            task.enabled = false;
            task.next_run_at_ms = None;
            task.last_scheduled_slot_ms = Some(slot_ms);
            task.last_run_at_ms = Some(now);
            task.last_request_id = request_id.clone();
            task.last_status = "queued".to_string();
            task.updated_at_ms = now;
            push_recent_run(
                task,
                ScheduleRunRecord {
                    request_id,
                    trigger: "scheduled".to_string(),
                    scheduled_for_ms: slot_ms,
                    started_at_ms: now,
                    completed_at_ms: None,
                    status: "queued".to_string(),
                    summary: String::new(),
                },
            );
            dirty = true;
            continue;
        }

        // 周期 Cron 任务：取 [due_ms, now] 内最近一个合法槽位
        let Ok(parsed) = parse_cron(&task.cron_expr) else {
            task.enabled = false;
            task.next_run_at_ms = None;
            task.last_status = "failed".to_string();
            task.last_summary = "Cron 表达式无效，已自动禁用".to_string();
            dirty = true;
            continue;
        };
        let slot_ms = parsed
            .latest_in_range(due_ms, now, tz_offset_min)
            .unwrap_or(due_ms);
        let next_after_now = parsed.next_after(now, tz_offset_min);
        let request_id = format!("sched_{}_{}", task.id, slot_ms);

        if now.saturating_sub(slot_ms) > grace_ms {
            task.next_run_at_ms = next_after_now;
            task.last_scheduled_slot_ms = Some(slot_ms);
            task.last_status = "skipped_missed".to_string();
            task.last_summary = "超过宽限期未执行，已跳过并推进至下次计划".to_string();
            task.updated_at_ms = now;
            push_recent_run(
                task,
                ScheduleRunRecord {
                    request_id,
                    trigger: "scheduled".to_string(),
                    scheduled_for_ms: slot_ms,
                    started_at_ms: now,
                    completed_at_ms: Some(now),
                    status: "skipped_missed".to_string(),
                    summary: "超过宽限期未执行，已跳过".to_string(),
                },
            );
            missed.push(task.id.clone());
            dirty = true;
            continue;
        }

        let already_exists = review::queue_item_exists(root, &request_id);
        if !already_exists && review::has_inflight_for_schedule(root, &task.id) {
            task.next_run_at_ms = next_after_now;
            task.last_scheduled_slot_ms = Some(slot_ms);
            task.updated_at_ms = now;
            skipped_inflight.push(task.id.clone());
            dirty = true;
            continue;
        }

        if !already_exists {
            review::enqueue_scheduled_task(
                root,
                &request_id,
                &task.id,
                slot_ms,
                "scheduled",
                &task.title,
                &task.prompt,
                &task.source_workspace_id,
                &task.source_session_id,
                now,
            )?;
            enqueued.push(request_id.clone());
        }
        task.next_run_at_ms = next_after_now;
        task.last_scheduled_slot_ms = Some(slot_ms);
        task.last_run_at_ms = Some(now);
        task.last_request_id = request_id.clone();
        task.last_status = "queued".to_string();
        task.updated_at_ms = now;
        push_recent_run(
            task,
            ScheduleRunRecord {
                request_id,
                trigger: "scheduled".to_string(),
                scheduled_for_ms: slot_ms,
                started_at_ms: now,
                completed_at_ms: None,
                status: "queued".to_string(),
                summary: String::new(),
            },
        );
        dirty = true;
    }

    if dirty {
        save_file_atomic(root, &mut file)?;
    }
    let enabled_count = file.tasks.iter().filter(|t| t.enabled).count();
    Ok(json!({
        "enqueued": enqueued,
        "missed": missed,
        "skippedInflight": skipped_inflight,
        "enabledCount": enabled_count,
        "totalCount": file.tasks.len()
    }))
}

/// 幂等回写定时任务执行结果（按 requestId 合并 recentRuns；旧结果绝不覆盖较新执行状态）。
pub fn record_result(
    root: &Path,
    schedule_id: &str,
    request_id: &str,
    verdict: Option<&str>,
    summary: Option<&str>,
    completed_at_ms: Option<u64>,
) -> Result<Value, MemoryError> {
    let mut file = load_file(root)?;
    let Some(task) = file.tasks.iter_mut().find(|t| t.id == schedule_id) else {
        // 任务已被删除时视为幂等成功，允许调用方清理队列项
        return Ok(json!({ "recorded": false, "reason": "task_not_found" }));
    };
    let done_ms = completed_at_ms.unwrap_or_else(now_ms);
    let final_status = match verdict.unwrap_or("completed").trim() {
        "failed" => "failed",
        _ => "completed",
    };
    let clean_summary = truncate_summary(summary.unwrap_or(""));

    let mut run_started_ms = done_ms;
    if let Some(rec) = task
        .recent_runs
        .iter_mut()
        .find(|r| r.request_id == request_id)
    {
        rec.status = final_status.to_string();
        rec.completed_at_ms = Some(done_ms);
        rec.summary = clean_summary.clone();
        run_started_ms = rec.started_at_ms;
    } else {
        push_recent_run(
            task,
            ScheduleRunRecord {
                request_id: request_id.to_string(),
                trigger: "scheduled".to_string(),
                scheduled_for_ms: done_ms,
                started_at_ms: done_ms,
                completed_at_ms: Some(done_ms),
                status: final_status.to_string(),
                summary: clean_summary.clone(),
            },
        );
    }

    let is_latest = task.last_request_id == request_id
        || task
            .last_run_at_ms
            .is_none_or(|last| run_started_ms >= last);
    if is_latest {
        task.last_status = final_status.to_string();
        task.last_summary = clean_summary;
        task.updated_at_ms = done_ms;
    }
    save_file_atomic(root, &mut file)?;
    Ok(json!({
        "recorded": true,
        "scheduleId": schedule_id,
        "requestId": request_id,
        "status": final_status,
        "updatedTopLevel": is_latest
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn cron_boundary_cases() {
        // 非法步长
        assert!(parse_cron("*/0 * * * *").is_err());
        assert!(parse_cron("0 9 * *").is_err());
        assert!(parse_cron("60 9 * * *").is_err());

        // 无解日期 2 月 31 日：8 年内无解
        let tz = 480; // UTC+8
        let base = parse_run_at(&json!("2026-12-28T08:00:00+08:00"), tz).unwrap();
        let feb31 = parse_cron("0 9 31 2 *").unwrap();
        assert_eq!(feb31.next_after(base, tz), None);

        // 闰日 2 月 29 日：从 2026-12-28 应命中 2028-02-29 09:00+08:00
        let feb29 = parse_cron("0 9 29 2 *").unwrap();
        let next_leap = feb29.next_after(base, tz).unwrap();
        assert_eq!(format_local_time(next_leap, tz), "2028-02-29 09:00:00");

        // DOM 与 DOW 同时受限取并集：2026-12-28 为周一，09:00 命中当天周一
        let dom_or_dow = parse_cron("0 9 1 * 1").unwrap();
        let next_mon = dom_or_dow.next_after(base, tz).unwrap();
        assert_eq!(format_local_time(next_mon, tz), "2026-12-28 09:00:00");
        // 再往后应命中 2027-01-01（周五但为 1 号）而非跳过到 2027-01-04
        let next_first = dom_or_dow.next_after(next_mon, tz).unwrap();
        assert_eq!(format_local_time(next_first, tz), "2027-01-01 09:00:00");

        // 周日 0 与 7 归一化（5-7 表示周五、周六、周日）
        let weekend = parse_cron("30 10 * * 5-7").unwrap();
        let thu = parse_run_at(&json!("2026-12-24T12:00:00+08:00"), tz).unwrap();
        let fri = weekend.next_after(thu, tz).unwrap();
        let sat = weekend.next_after(fri, tz).unwrap();
        let sun = weekend.next_after(sat, tz).unwrap();
        assert_eq!(format_local_time(fri, tz), "2026-12-25 10:30:00");
        assert_eq!(format_local_time(sat, tz), "2026-12-26 10:30:00");
        assert_eq!(format_local_time(sun, tz), "2026-12-27 10:30:00");
    }

    #[test]
    fn creation_key_idempotent_and_update_preserves_history() {
        let dir = tempfile::tempdir().unwrap();
        let tz = 480;
        let now = parse_run_at(&json!("2026-12-28T08:00:00+08:00"), tz).unwrap();

        let first = create_at(
            dir.path(),
            "ws-1",
            Some("sess-1"),
            CreateArgs {
                title: Some("早间巡检"),
                prompt: "检查日志",
                schedule_type: "cron",
                preset: Some("weekdays"),
                time: Some("09:00"),
                creation_key: Some("morning-check"),
                ..Default::default()
            },
            now,
            tz,
        )
        .unwrap();
        let id = first["id"].as_str().unwrap().to_string();

        let second = create_at(
            dir.path(),
            "ws-1",
            Some("sess-1"),
            CreateArgs {
                title: Some("重复创建"),
                prompt: "不同内容",
                schedule_type: "cron",
                preset: Some("daily"),
                time: Some("10:00"),
                creation_key: Some("morning-check"),
                ..Default::default()
            },
            now + 1000,
            tz,
        )
        .unwrap();
        assert_eq!(second["id"].as_str().unwrap(), id);
        assert_eq!(second["idempotent"], json!(true));
        assert_eq!(second["title"], json!("早间巡检"));

        // 预设与 cron_expr 冲突应被拒绝
        assert!(create_at(
            dir.path(),
            "ws-1",
            None,
            CreateArgs {
                prompt: "冲突测试",
                schedule_type: "cron",
                preset: Some("daily"),
                time: Some("09:00"),
                cron_expr: Some("0 10 * * *"),
                ..Default::default()
            },
            now,
            tz,
        )
        .is_err());

        // 触发并记录一次结果，随后编辑标题不得覆盖 recentRuns
        let trigger_time = parse_run_at(&json!("2026-12-28T09:01:00+08:00"), tz).unwrap();
        let tick_res = tick_at(dir.path(), trigger_time, tz).unwrap();
        assert_eq!(tick_res["enqueued"].as_array().unwrap().len(), 1);
        let req_id = tick_res["enqueued"][0].as_str().unwrap().to_string();
        record_result(
            dir.path(),
            &id,
            &req_id,
            Some("completed"),
            Some("一切正常"),
            Some(trigger_time + 5000),
        )
        .unwrap();

        let updated = update_at(
            dir.path(),
            UpdateArgs {
                task_id: &id,
                title: Some("早间巡检V2"),
                ..Default::default()
            },
            trigger_time + 10_000,
            tz,
        )
        .unwrap();
        assert_eq!(updated["title"], json!("早间巡检V2"));
        assert_eq!(updated["lastStatus"], json!("completed"));
        assert_eq!(updated["recentRuns"].as_array().unwrap().len(), 1);
    }

    #[test]
    fn grace_boundary_crash_idempotency_and_stale_result_protection() {
        let dir = tempfile::tempdir().unwrap();
        let tz = 480;
        let t0 = parse_run_at(&json!("2026-12-28T08:00:00+08:00"), tz).unwrap();
        let run_at = parse_run_at(&json!("2026-12-28T09:00:00+08:00"), tz).unwrap();

        // 一次性任务：宽限边界 +1ms 超期跳过
        let missed_task = create_at(
            dir.path(),
            "ws-1",
            None,
            CreateArgs {
                title: Some("超时一次性"),
                prompt: "test",
                schedule_type: "once",
                run_at: Some(&json!(run_at)),
                missed_run_grace_minutes: Some(30),
                ..Default::default()
            },
            t0,
            tz,
        )
        .unwrap();
        let missed_id = missed_task["id"].as_str().unwrap().to_string();
        let res = tick_at(dir.path(), run_at + 30 * 60_000 + 1, tz).unwrap();
        assert_eq!(res["missed"], json!([missed_id]));
        let listed = list(dir.path(), false).unwrap();
        assert_eq!(listed["tasks"][0]["enabled"], json!(false));
        assert_eq!(listed["tasks"][0]["lastStatus"], json!("skipped_missed"));

        // 周期任务：崩溃前队列已写入同名文件，重启后 tick 不重复入队且正常推进
        let cron_task = create_at(
            dir.path(),
            "ws-1",
            None,
            CreateArgs {
                title: Some("每5分钟"),
                prompt: "ping",
                schedule_type: "cron",
                cron_expr: Some("*/5 * * * *"),
                missed_run_grace_minutes: Some(30),
                ..Default::default()
            },
            t0,
            tz,
        )
        .unwrap();
        let cron_id = cron_task["id"].as_str().unwrap().to_string();
        let slot_ms = parse_run_at(&json!("2026-12-28T08:05:00+08:00"), tz).unwrap();
        let det_req_id = format!("sched_{cron_id}_{slot_ms}");
        review::enqueue_scheduled_task(
            dir.path(),
            &det_req_id,
            &cron_id,
            slot_ms,
            "scheduled",
            "每5分钟",
            "ping",
            "ws-1",
            "",
            slot_ms,
        )
        .unwrap();
        let res2 = tick_at(dir.path(), slot_ms + 1000, tz).unwrap();
        assert!(res2["enqueued"].as_array().unwrap().is_empty());

        // 旧结果不得覆盖较新的手动执行状态
        // 先让旧单完成以解除在途防重
        review::reply_message(dir.path(), &det_req_id, "旧回复", Some("completed")).unwrap();
        let manual = run_now_at(dir.path(), &cron_id, slot_ms + 20_000).unwrap();
        let manual_req = manual["requestId"].as_str().unwrap().to_string();
        record_result(
            dir.path(),
            &cron_id,
            &manual_req,
            Some("completed"),
            Some("新结果"),
            Some(slot_ms + 25_000),
        )
        .unwrap();
        let stale = record_result(
            dir.path(),
            &cron_id,
            &det_req_id,
            Some("failed"),
            Some("旧失败"),
            Some(slot_ms + 30_000),
        )
        .unwrap();
        assert_eq!(stale["updatedTopLevel"], json!(false));
    }
}
