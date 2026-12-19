use crate::HistoryError;
use rusqlite::{Connection, OptionalExtension, params};
use serde::{Deserialize, Serialize};
use std::{path::Path, time::Duration};

const MAX_BUDGET: usize = 128 * 1024;

#[derive(Debug, Deserialize, Serialize, PartialEq)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub(crate) struct BotMessage {
    message_id: String,
    role: String,
    text: String,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct BotRecord {
    agent: String,
    native_id: String,
    messages: [BotMessage; 2],
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct BotSummary {
    from: i64,
    through: i64,
    text: String,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct BotContext {
    target_agent: String,
    target_native_id: String,
    after: i64,
    budget: usize,
    summary: Option<BotSummary>,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct BotRead {
    target_agent: String,
    target_native_id: String,
    after: i64,
    limit: usize,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
struct Turn {
    sequence: i64,
    agent: String,
    native_id: String,
    messages: [BotMessage; 2],
}

fn take(sequence: i64, after: i64, source: (&str, &str), target: (&str, &str)) -> bool {
    sequence > after && source != target
}

fn valid_id(id: &str) -> bool {
    !id.trim().is_empty() && id.len() <= 512 && !id.contains('\0')
}

pub(crate) struct BotHistory(Connection);

impl BotHistory {
    /// 打开默认 Bot 的独立数据库。
    /// Args: directory 为历史服务的数据目录。
    /// Returns: 可复用的 Bot 数据库连接。
    /// Raises: SQLite 打开、锁定或建表错误。
    pub(crate) fn open(directory: &Path) -> Result<Self, HistoryError> {
        let db = Connection::open(directory.join("bot-default.db"))?;
        db.busy_timeout(Duration::ZERO)?;
        db.execute_batch(
            "CREATE TABLE IF NOT EXISTS bot_turns(
                sequence INTEGER PRIMARY KEY,
                agent TEXT NOT NULL,
                native_id TEXT NOT NULL,
                user_id TEXT NOT NULL,
                assistant_id TEXT NOT NULL,
                messages TEXT NOT NULL,
                isvalid INTEGER NOT NULL DEFAULT 1,
                ctime INTEGER NOT NULL,
                mtime INTEGER NOT NULL,
                UNIQUE(agent,native_id,user_id),
                UNIQUE(agent,native_id,assistant_id)
            );",
        )?;
        Ok(Self(db))
    }

    /// 原子提交宿主已验证的完整轮次。重复提交复用原序号。
    /// Args: p 为宿主验证的来源身份与用户及助手消息。
    /// Returns: 已提交的轮次序号。
    /// Raises: 输入无效、重复身份内容冲突、消息过大或存储失败。
    pub(crate) fn record(&mut self, p: BotRecord) -> Result<serde_json::Value, HistoryError> {
        let [user, assistant] = &p.messages;
        if !valid_id(&p.agent)
            || !valid_id(&p.native_id)
            || user.role != "user"
            || assistant.role != "assistant"
            || user.message_id == assistant.message_id
            || p.messages
                .iter()
                .any(|m| !valid_id(&m.message_id) || m.text.trim().is_empty())
        {
            return Err(HistoryError::InvalidEvent);
        }
        let payload = serde_json::to_string(&p.messages).map_err(|_| HistoryError::InvalidEvent)?;
        if payload.len() > MAX_BUDGET {
            return Err(HistoryError::ResultTooLarge);
        }
        let tx = self
            .0
            .transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;
        let existing: Option<(i64, String)> = tx
            .query_row(
                "SELECT sequence,messages FROM bot_turns WHERE agent=?1 AND native_id=?2
             AND (user_id IN (?3,?4) OR assistant_id IN (?3,?4))",
                params![p.agent, p.native_id, user.message_id, assistant.message_id],
                |row| Ok((row.get(0)?, row.get(1)?)),
            )
            .optional()?;
        let sequence = match existing {
            Some((sequence, saved)) if saved == payload => sequence,
            Some(_) => return Err(HistoryError::InvalidEvent),
            None => {
                let now = crate::store::now();
                tx.execute("INSERT INTO bot_turns(agent,native_id,user_id,assistant_id,messages,ctime,mtime)
                            VALUES(?1,?2,?3,?4,?5,?6,?6)",
                    params![p.agent,p.native_id,user.message_id,assistant.message_id,payload,now])?;
                tx.last_insert_rowid()
            }
        };
        tx.commit()?;
        Ok(serde_json::json!({"through": sequence}))
    }

    /// 按提交倒序装入完整轮次，覆盖不足时保留原进度。
    /// Args: p 为目标绑定、确认游标、JSON 结果字节预算与可选摘要。
    /// Returns: 按提交顺序排列的消息、摘要与确认游标。
    /// Raises: 输入无效、最小结果超出预算或存储失败。
    pub(crate) fn context(&self, p: BotContext) -> Result<serde_json::Value, HistoryError> {
        if !(1..=MAX_BUDGET).contains(&p.budget) {
            return Err(HistoryError::InvalidEvent);
        }
        let mut through = p.after;
        let mut message_bytes = 0;
        let mut turns = Vec::new();
        let mut missing = false;
        let mut summary = None;
        self.visit(
            (&p.target_agent, &p.target_native_id),
            p.after,
            true,
            |turn| {
                through = through.max(turn.sequence);
                let size = turn_size(&turn)?;
                let wrapper = context_result(through, Vec::new(), false, None);
                let wrapper_bytes = serde_json::to_vec(&wrapper)
                    .map_err(|_| HistoryError::InvalidEvent)?
                    .len();
                // 非空数组的最后一条消息无需尾逗号。
                if wrapper_bytes + message_bytes + size - 1 > p.budget {
                    if let Some(candidate) = p.summary.as_ref().filter(|s| {
                        s.from > 0
                            && s.from <= p.after.saturating_add(1)
                            && s.through == turn.sequence
                            && !s.text.trim().is_empty()
                    }) {
                        let size = serde_json::to_vec(candidate)
                            .map_err(|_| HistoryError::InvalidEvent)?
                            .len();
                        // 摘要替换包装中占四字节的 null。
                        if wrapper_bytes + message_bytes.saturating_sub(1) + size - b"null".len()
                            <= p.budget
                        {
                            summary = Some(candidate);
                            return Ok(false);
                        }
                    }
                    missing = true;
                    return Ok(false);
                }
                message_bytes += size;
                turns.push(turn);
                Ok(true)
            },
        )?;
        turns.reverse();
        let mut result = context_result(
            if missing { p.after } else { through },
            flatten(turns),
            missing,
            summary,
        );
        // 未覆盖的记录不推进确认游标。另附本次快照上界供切换前复查。
        if missing && p.budget >= 128 {
            result["offeredThrough"] = through.into();
            while serde_json::to_vec(&result)
                .map_err(|_| HistoryError::InvalidEvent)?
                .len()
                > p.budget
            {
                let messages = result["messages"].as_array_mut().unwrap();
                if messages.is_empty() {
                    break;
                }
                messages.drain(..2);
            }
        }
        if serde_json::to_vec(&result)
            .map_err(|_| HistoryError::InvalidEvent)?
            .len()
            > p.budget
        {
            return Err(HistoryError::ResultTooLarge);
        }
        Ok(result)
    }

    /// 为宿主绑定的目标读取有界原文页。
    /// Args: p 为宿主目标绑定、起始游标及每页轮数。
    /// Returns: 原文消息、下一游标及后续页标志。
    /// Raises: 参数无效或数据库查询失败。
    pub(crate) fn read(&self, p: BotRead) -> Result<serde_json::Value, HistoryError> {
        if !(1..=100).contains(&p.limit) {
            return Err(HistoryError::InvalidEvent);
        }
        let mut remaining = 2 * MAX_BUDGET;
        let mut turns = Vec::new();
        let mut through = p.after;
        let mut more = false;
        self.visit(
            (&p.target_agent, &p.target_native_id),
            p.after,
            false,
            |turn| {
                let size = turn_size(&turn)?;
                if turns.len() == p.limit || size > remaining {
                    more = true;
                    return Ok(false);
                }
                remaining -= size;
                through = turn.sequence;
                turns.push(turn);
                Ok(true)
            },
        )?;
        Ok(serde_json::json!({"through":through,"messages":flatten(turns),"more":more}))
    }

    /// 在一次 SQLite 查询内读取一致的提交快照。
    /// Args: target 为目标绑定，after 为起始游标，descending 为倒序标志，visit 处理每轮。
    /// Returns: 扫描结束或回调请求停止。
    /// Raises: 绑定无效、数据库查询或回调失败。
    fn visit(
        &self,
        target: (&str, &str),
        after: i64,
        descending: bool,
        mut visit: impl FnMut(Turn) -> Result<bool, HistoryError>,
    ) -> Result<(), HistoryError> {
        if after < 0 || !valid_id(target.0) || !valid_id(target.1) {
            return Err(HistoryError::InvalidEvent);
        }
        let order = if descending { "DESC" } else { "ASC" };
        let mut statement = self.0.prepare(&format!(
            "SELECT sequence,agent,native_id,messages FROM bot_turns
             WHERE isvalid=1 AND sequence>?1 AND (agent<>?2 OR native_id<>?3)
             ORDER BY sequence {order}"
        ))?;
        let mut rows = statement.query(params![after, target.0, target.1])?;
        while let Some(row) = rows.next()? {
            let sequence = row.get(0)?;
            let agent: String = row.get(1)?;
            let native_id: String = row.get(2)?;
            if take(sequence, after, (&agent, &native_id), target) {
                let payload: String = row.get(3)?;
                let messages =
                    serde_json::from_str(&payload).map_err(|_| HistoryError::InvalidEvent)?;
                if !visit(Turn {
                    sequence,
                    agent,
                    native_id,
                    messages,
                })? {
                    break;
                }
            }
        }
        Ok(())
    }
}

fn context_result(
    through: i64,
    messages: Vec<serde_json::Value>,
    missing: bool,
    summary: Option<&BotSummary>,
) -> serde_json::Value {
    serde_json::json!({"through": through, "messages": messages, "missing": missing, "summary": summary})
}

fn turn_size(turn: &Turn) -> Result<usize, HistoryError> {
    flatten(std::iter::once(turn))
        .iter()
        .try_fold(0, |size, message| {
            serde_json::to_vec(message)
                .map(|bytes| size + bytes.len() + 1)
                .map_err(|_| HistoryError::InvalidEvent)
        })
}

fn flatten(
    turns: impl IntoIterator<Item = impl std::borrow::Borrow<Turn>>,
) -> Vec<serde_json::Value> {
    turns
        .into_iter()
        .flat_map(|turn| {
            let turn = turn.borrow();
            turn.messages.each_ref().map(|message| {
                serde_json::json!({
                    "sequence":turn.sequence, "agent":turn.agent, "nativeId":turn.native_id,
                    "messageId":message.message_id, "role":message.role, "text":message.text,
                })
            })
        })
        .collect()
}
#[cfg(test)]
mod tests {
    #[test]
    fn missed_only() {
        assert!(!super::take(7, 7, ("a", "n"), ("b", "n")));
        assert!(!super::take(8, 7, ("a", "n"), ("a", "n")));
        assert!(super::take(8, 7, ("a", "n"), ("b", "n")));
    }
}
