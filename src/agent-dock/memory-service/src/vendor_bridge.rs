use crate::protocol::MemoryError;

/// 原子升级内核全部表及元数据，失败时回滚本次所有修改。
///
/// Args: conn: 调用方提供的 SQLite 连接。
/// Returns: 迁移成功结果。
/// Raises: Unavailable 表示迁移失败；对外不包含 SQL 或内部数据库诊断。
pub fn migrate(conn: &codync_mem::rusqlite::Connection) -> Result<(), MemoryError> {
    codync_mem::schema::migrate(conn).map_err(|_| MemoryError::Unavailable)
}
