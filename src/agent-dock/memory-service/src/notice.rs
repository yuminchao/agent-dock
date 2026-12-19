use crate::{
    protocol::MemoryError,
    scope::{Context, Scope},
    store::Store,
};
use rusqlite::{Connection, OptionalExtension, params};
use serde::Deserialize;
use serde_json::{Value, json};
use std::{
    collections::{BTreeMap, HashMap},
    time::{Duration, Instant},
};

const LIFETIME: Duration = Duration::from_secs(120);
const LIMIT: usize = 256;

#[derive(Clone, Deserialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub(crate) struct Turn {
    pub user: String,
    pub agent: String,
    pub native_session: String,
    pub turn: String,
}

impl Turn {
    fn key(&self, context: &Context) -> Result<String, MemoryError> {
        for value in [&self.user, &self.agent, &self.native_session, &self.turn] {
            if value.is_empty() || value.len() > 256 || value.chars().any(char::is_control) {
                return Err(MemoryError::InvalidDocument);
            }
        }
        Ok(json!([
            self.user,
            context.workspace_id,
            self.agent,
            self.native_session
        ])
        .to_string())
    }
}

#[derive(Default)]
pub(crate) struct Notices {
    pending: HashMap<String, Batch>,
    completed: Vec<Completed>,
}

struct Batch {
    channel: String,
    key: String,
    turn: Turn,
    generation: u64,
    expires: Instant,
    force_snapshot: bool,
    scopes: Vec<Window>,
    instructions_digest: Option<String>,
    result: Value,
}

struct Completed {
    channel: String,
    turn: Turn,
    generation: u64,
    expires: Instant,
    force_snapshot: bool,
    from: [Option<i64>; 2],
    upper: [i64; 2],
}

struct Prepared {
    window: Window,
    changes: BTreeMap<String, (String, i64)>,
}

struct Window {
    scope: String,
    from: Option<i64>,
    upper: i64,
    epoch: Option<i64>,
    snapshot: bool,
}

/// 在数据库迁移事务中安装会话游标和历史清理触发器。
/// Args: db 为记忆数据库连接。Returns: 安装结果。Raises: SQLite 错误。
pub(crate) fn install(db: &Connection) -> rusqlite::Result<()> {
    db.execute_batch(
        "CREATE TABLE IF NOT EXISTS dock_memory_cursor(
             session_key TEXT NOT NULL, scope TEXT NOT NULL,
             last_announced_rev INTEGER NOT NULL, epoch INTEGER NOT NULL,
             generation INTEGER NOT NULL,
             isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN(0,1)),
             ctime INTEGER NOT NULL, mtime INTEGER NOT NULL,
             PRIMARY KEY(session_key,scope)
         );
         CREATE TABLE IF NOT EXISTS dock_memory_instructions_cursor(
             session_key TEXT PRIMARY KEY, digest TEXT NOT NULL,
             isvalid INTEGER NOT NULL DEFAULT 1 CHECK(isvalid IN(0,1)),
             ctime INTEGER NOT NULL, mtime INTEGER NOT NULL
         );
         CREATE TRIGGER IF NOT EXISTS dock_memory_history_floor BEFORE DELETE ON memory_file_versions
         WHEN OLD.rev > 0
         BEGIN
             UPDATE dock_memory_clock SET floor=MAX(floor,OLD.rev) WHERE scope=OLD.bot;
         END;",
    )
}

/// 在同一读快照内核对上界和连续历史，并按名称保留最后一次操作。
/// Args: db 为事务连接，scope 为存储层键，generation 为开关代数。
/// Returns: 作用域的通知计划。Raises: SQLite 查询错误。
fn prepare(db: &Connection, key: &str, scope: &str, generation: i64) -> rusqlite::Result<Prepared> {
    let (upper, floor) = clock(db, scope)?;
    let cursor: Option<(i64, i64, i64, bool)> = db
        .query_row(
            "SELECT last_announced_rev,epoch,generation,isvalid FROM dock_memory_cursor
         WHERE session_key=?1 AND scope=?2",
            params![key, scope],
            |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)),
        )
        .optional()?;
    let mut batch = Prepared {
        window: Window {
            scope: scope.to_owned(),
            from: cursor.filter(|c| c.3).map(|c| c.0),
            upper,
            epoch: cursor.map(|c| c.1),
            snapshot: true,
        },
        changes: BTreeMap::new(),
    };
    let Some((from, _, _, _)) =
        cursor.filter(|c| c.3 && c.2 == generation && c.0 >= floor && c.0 <= upper)
    else {
        return Ok(batch);
    };
    let mut stmt = db.prepare(
        "SELECT name,cause,rev FROM memory_file_versions
         WHERE bot=?1 AND rev>?2 AND rev<=?3 ORDER BY rev",
    )?;
    let rows = stmt.query_map(params![scope, from, upper], |r| {
        Ok((
            r.get::<_, String>(0)?,
            r.get::<_, String>(1)?,
            r.get::<_, i64>(2)?,
        ))
    })?;
    let mut last = from;
    for row in rows {
        let (name, cause, rev) = row?;
        if last.checked_add(1) != Some(rev) || !crate::store::valid_name(&name) {
            return Ok(batch);
        }
        last = rev;
        batch.changes.insert(name, (cause, rev));
    }
    batch.window.snapshot = last != upper;
    Ok(batch)
}

fn clock(db: &Connection, scope: &str) -> rusqlite::Result<(i64, i64)> {
    Ok(db
        .query_row(
            "SELECT rev,floor FROM dock_memory_clock WHERE scope=?1 AND isvalid=1",
            [scope],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )
        .optional()?
        .unwrap_or((0, 0)))
}

/// 在写事务中确认已验证的批次上界，允许同基线的乱序回执。
/// Args: batch 为服务端取回的作用域计划，t 为 UTC 毫秒。
/// Returns: 提交结果。Raises: 失效批次或 SQLite 错误。
fn ack(
    db: &Connection,
    key: &str,
    batch: &Window,
    t: i64,
    generation: i64,
) -> rusqlite::Result<()> {
    let (upper, floor) = clock(db, &batch.scope)?;
    if batch.upper > upper
        || batch.upper < floor
        || (!batch.snapshot && batch.from.is_some_and(|from| from < floor))
    {
        return Err(rusqlite::Error::QueryReturnedNoRows);
    }
    let updated = if batch.snapshot {
        match batch.epoch {
            None => db.execute(
                "INSERT OR IGNORE INTO dock_memory_cursor
                 (session_key,scope,last_announced_rev,epoch,generation,isvalid,ctime,mtime)
                 VALUES(?1,?2,?3,random(),?4,1,?5,?5)",
                params![key, batch.scope, batch.upper, generation, t],
            )?,
            Some(epoch) => db.execute(
                "UPDATE dock_memory_cursor SET last_announced_rev=
                    CASE WHEN isvalid=1 AND generation=?5 AND last_announced_rev<=?7
                         THEN MAX(last_announced_rev,?4) ELSE ?4 END,
                    epoch=random(),generation=?5,isvalid=1,mtime=?6
                 WHERE session_key=?1 AND scope=?2 AND epoch=?3",
                params![key, batch.scope, epoch, batch.upper, generation, t, upper],
            )?,
        }
    } else {
        db.execute(
            "UPDATE dock_memory_cursor SET last_announced_rev=MAX(last_announced_rev,?4),
                   isvalid=1,mtime=?5 WHERE session_key=?1 AND scope=?2 AND epoch=?3",
            params![key, batch.scope, batch.epoch, batch.upper, t],
        )?
    };
    if updated != 1 {
        return Err(rusqlite::Error::QueryReturnedNoRows);
    }
    Ok(())
}

impl Notices {
    /// 读取绑定会话的记忆进度，必要时重新准备开场上下文。
    /// Args: channel/context 为已验证绑定，turn 为宿主提供的轮次身份。
    /// Returns: 待确认批次与模型上下文。Raises: 存储或身份校验错误。
    pub(crate) fn prepare(
        &mut self,
        store: &mut Store,
        channel: &str,
        context: &Context,
        turn: Turn,
        generation: u64,
        force_snapshot: bool,
        root: &std::path::Path,
    ) -> Result<Value, MemoryError> {
        let key = turn.key(context)?;
        let time = Instant::now();
        let db_generation = i64::try_from(generation).map_err(|_| MemoryError::Unavailable)?;
        self.pending
            .retain(|_, b| b.expires > time && b.generation == generation);
        self.completed
            .retain(|b| b.expires > time && b.generation == generation);
        if let Some(batch) = self
            .completed
            .iter()
            .find(|b| b.channel == channel && b.turn == turn && b.force_snapshot == force_snapshot)
        {
            return Ok(empty(
                &json!({"personal":batch.from[0],"project":batch.from[1]}),
                &json!({"personal":batch.upper[0],"project":batch.upper[1]}),
            ));
        }
        let contract = crate::instructions::load(root).map(crate::contract::contract);
        let instructions_digest = contract.as_ref().ok().map(|contract| {
            contract["instructions_digest"]
                .as_str()
                .expect("contract always includes the instructions digest")
        });
        if let Some((id, batch)) = self.pending.iter().find(|(_, b)| {
            b.channel == channel && b.turn == turn && b.force_snapshot == force_snapshot
        }) {
            let db = store.notice_db();
            let mut reusable = match instructions_digest {
                Some(digest) => batch.instructions_digest.as_deref() == Some(digest),
                None => batch.result["mode"] == "delta",
            };
            for scope in &batch.scopes {
                let current =
                    prepare(db, &key, &scope.scope, db_generation).map_err(unavailable)?;
                let (_, floor) = clock(db, &scope.scope).map_err(unavailable)?;
                reusable &= current.window.epoch == scope.epoch
                    && scope.upper <= current.window.upper
                    && scope.upper >= floor
                    && (scope.snapshot || !current.window.snapshot);
            }
            if reusable {
                return Ok(batch.result.clone());
            }
            let id = id.clone();
            self.pending.remove(&id);
        }
        let (project, _) = Scope::Project(context.workspace_id.clone()).resolve(context)?;
        let scopes = [String::new(), project.ok_or(MemoryError::InvalidPath)?];
        let _guard = store.notice_guard()?;
        let db = store.notice_db();
        let tx = db.unchecked_transaction().map_err(unavailable)?;
        let mut prepared = scopes
            .iter()
            .map(|scope| prepare(&tx, &key, scope, db_generation))
            .collect::<rusqlite::Result<Vec<_>>>()
            .map_err(unavailable)?;
        let previous_digest: Option<String> = tx
            .query_row(
                "SELECT digest FROM dock_memory_instructions_cursor WHERE session_key=?1 AND isvalid=1",
                [&key],
                |row| row.get(0),
            )
            .optional()
            .map_err(unavailable)?;
        tx.commit().map_err(unavailable)?;
        let snapshot = force_snapshot
            || instructions_digest.is_some_and(|digest| previous_digest.as_deref() != Some(digest))
            || prepared.iter().any(|p| p.window.snapshot);
        let from = json!({"personal":prepared[0].window.from,"project":prepared[1].window.from});
        if !snapshot && prepared.iter().all(|p| p.changes.is_empty()) {
            return Ok(empty(
                &from,
                &json!({"personal":prepared[0].window.upper,"project":prepared[1].window.upper}),
            ));
        }
        if self.pending.len() >= LIMIT && !(snapshot && self.pending.values().any(|b| b.key == key))
        {
            return Err(MemoryError::Busy);
        }
        let batch_digest = instructions_digest.map(str::to_owned);
        let opening = if snapshot {
            let contract = contract?;
            let opening = store.opening_locked(context)?;
            let notes: Vec<_> = opening
                .notes
                .into_iter()
                .map(|n| {
                    json!({
                        "scope": if n.scope == Scope::Personal { "personal" } else { "project" },
                        "name": n.name, "description": n.description,
                    })
                })
                .collect();
            let opening = json!({"personal_summary":opening.personal_summary,
                "project_summary":opening.project_summary,"notes":notes,
                "problems":opening.problems,"contract":contract});
            let tx = db.unchecked_transaction().map_err(unavailable)?;
            for p in &mut prepared {
                p.window.snapshot = true;
                p.changes.clear();
                p.window.upper = clock(&tx, &p.window.scope).map_err(unavailable)?.0;
            }
            tx.commit().map_err(unavailable)?;
            Some(opening)
        } else {
            None
        };
        let (changes, remaining, notice) = render(&prepared);
        let mode = if snapshot { "snapshot" } else { "delta" };
        let id: String = store
            .notice_db()
            .query_row("SELECT lower(hex(randomblob(16)))", [], |r| r.get(0))
            .map_err(unavailable)?;
        let upper = json!({"personal":prepared[0].window.upper,"project":prepared[1].window.upper});
        if snapshot {
            self.pending.retain(|_, batch| batch.key != key);
        }
        let result = json!({"mode":mode,"rules_version":crate::contract::VERSION,"batch_id":id,"from":from,"upper":upper,
            "changes":changes,"remaining":remaining,"notice":notice,"opening":opening});
        self.pending.insert(
            id,
            Batch {
                channel: channel.to_owned(),
                key,
                turn,
                generation,
                expires: time + LIFETIME,
                force_snapshot,
                scopes: prepared.into_iter().map(|p| p.window).collect(),
                instructions_digest: batch_digest,
                result: result.clone(),
            },
        );
        Ok(result)
    }

    /// 校验宿主回执，并在同一事务内推进两个可见作用域。
    /// Args: id 为准备时签发的批次，turn 为原轮次身份。
    /// Returns: 确认结果。Raises: 权限、过期或存储错误。
    pub(crate) fn ack(
        &mut self,
        store: &Store,
        channel: &str,
        context: &Context,
        turn: Turn,
        generation: u64,
        id: &str,
        upper: &Value,
    ) -> Result<(), MemoryError> {
        let key = turn.key(context)?;
        let batch = self
            .pending
            .get(id)
            .filter(|b| {
                b.channel == channel
                    && b.key == key
                    && b.turn == turn
                    && b.generation == generation
                    && b.expires > Instant::now()
                    && &b.result["upper"] == upper
            })
            .ok_or(MemoryError::Forbidden)?;
        let tx = rusqlite::Transaction::new_unchecked(
            store.notice_db(),
            rusqlite::TransactionBehavior::Immediate,
        )
        .map_err(unavailable)?;
        let t = crate::runtime::now() as i64;
        let db_generation = i64::try_from(generation).map_err(|_| MemoryError::Unavailable)?;
        for scope in &batch.scopes {
            ack(&tx, &key, scope, t, db_generation).map_err(|e| match e {
                rusqlite::Error::QueryReturnedNoRows => MemoryError::Forbidden,
                _ => MemoryError::Unavailable,
            })?;
        }
        if batch.result["mode"] == "snapshot"
            && let Some(digest) = &batch.instructions_digest
        {
            tx.execute(
                "INSERT INTO dock_memory_instructions_cursor(session_key,digest,ctime,mtime)
                 VALUES (?1,?2,?3,?3)
                 ON CONFLICT(session_key) DO UPDATE SET
                 digest=excluded.digest,isvalid=1,mtime=excluded.mtime",
                params![key, digest, t],
            )
            .map_err(unavailable)?;
        }
        tx.commit().map_err(unavailable)?;
        let batch = self.pending.remove(id).expect("validated pending batch");
        let time = Instant::now();
        self.completed
            .retain(|b| b.expires > time && b.generation == generation);
        self.completed.push(Completed {
            channel: batch.channel,
            turn: batch.turn,
            generation,
            expires: batch.expires,
            force_snapshot: batch.force_snapshot,
            from: [batch.scopes[0].from, batch.scopes[1].from],
            upper: [batch.scopes[0].upper, batch.scopes[1].upper],
        });
        Ok(())
    }

    pub(crate) fn release(&mut self, channel: &str) {
        self.pending.retain(|_, batch| batch.channel != channel);
        self.completed.retain(|batch| batch.channel != channel);
    }
}

fn empty(from: &Value, upper: &Value) -> Value {
    json!({"mode":"none","rules_version":crate::contract::VERSION,"batch_id":null,"from":from,"upper":upper,
        "changes":[],"remaining":0,"notice":"","opening":null})
}

fn unavailable(_: rusqlite::Error) -> MemoryError {
    MemoryError::Unavailable
}

fn render(prepared: &[Prepared]) -> (Vec<Value>, usize, String) {
    let mut changes = Vec::new();
    let mut lines = Vec::new();
    let mut remaining = 0;
    for (p, (scope, label)) in prepared
        .iter()
        .zip([("personal", "个人"), ("project", "项目")])
    {
        for (name, (cause, rev)) in &p.changes {
            if changes.len() == 5 {
                remaining += 1;
                continue;
            }
            let invalid = matches!(cause.as_str(), "delete" | "undo");
            let status = if invalid {
                "已失效"
            } else if name == "MEMORY.md" {
                "已更新，请先刷新对应摘要"
            } else {
                "已更新，相关时重新读取"
            };
            let escaped = name
                .replace('&', "&amp;")
                .replace('<', "&lt;")
                .replace('>', "&gt;")
                .replace('"', "&quot;")
                .replace('\'', "&apos;");
            lines.push(format!("{label}记忆 {escaped} {status}"));
            changes
                .push(json!({"scope":scope,"name":name,"cause":cause,"rev":rev,"invalid":invalid}));
        }
    }
    if remaining > 0 {
        lines.push(format!("另有 {remaining} 项变更，请刷新索引。"));
    }
    let notice = if lines.is_empty() {
        String::new()
    } else {
        format!("<memory_update>\n{}\n</memory_update>", lines.join("\n"))
    };
    (changes, remaining, notice)
}

#[cfg(test)]
fn advance(old: i64, upper: i64, got: i64, delivered: bool) -> i64 {
    if delivered && got == upper {
        old.max(upper)
    } else {
        old
    }
}

#[cfg(test)]
#[test]
fn ack_window() {
    assert_eq!(advance(42, 45, 45, false), 42);
    assert_eq!(advance(42, 45, 46, true), 42);
    assert_eq!(advance(42, 45, 45, true), 45);
    assert_eq!(advance(46, 45, 45, true), 46);
}
