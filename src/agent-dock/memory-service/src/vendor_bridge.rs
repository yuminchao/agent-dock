use crate::protocol::MemoryError;
/// 在隔离连接上执行上游迁移，仅用于兼容验证。
///
/// Args: conn: 调用方提供的内存连接。
/// Returns: 迁移成功结果。
/// Raises: Unavailable 表示内部数据库操作失败，不暴露 SQL。
pub fn migrate(conn: &codync_mem::rusqlite::Connection) -> Result<(), MemoryError> {
    codync_mem::schema::migrate(conn).map_err(|_| MemoryError::Unavailable)
}
