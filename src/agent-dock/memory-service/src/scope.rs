use crate::protocol::MemoryError;
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Scope {
    Personal,
    Project(String),
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Actor {
    User,
    Agent,
    Organizer,
}
#[derive(Clone, Debug)]
pub struct Context {
    pub workspace_id: String,
    pub actor: Actor,
}
impl Scope {
    /// 校验可信连接绑定的作用域。
    /// Args: ctx: 宿主绑定身份。
    /// Returns: 数据库键与相对目录。
    /// Raises: 非法路径或跨项目访问。
    pub(crate) fn resolve(&self, ctx: &Context) -> Result<(Option<String>, String), MemoryError> {
        match self {
            Self::Personal => Ok((None, "shared-memory".into())),
            Self::Project(id) => {
                if id != &ctx.workspace_id {
                    return Err(MemoryError::Forbidden);
                }
                if id.is_empty()
                    || crate::store::windows_device_name(id)
                    || id.len() > 128
                    || !id
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b"{}-_".contains(&b))
                {
                    return Err(MemoryError::InvalidPath);
                }
                Ok((
                    Some(format!("workspace:{id}")),
                    format!("workspaces/{id}/memory"),
                ))
            }
        }
    }
}
/// 从元数据层键与完整文件名导出唯一目标目录。
/// Args: bot: 内部层键；name: 完整 Markdown 相对名称。
/// Returns: 根目录内唯一相对父目录。
/// Raises: 非法层键、设备名或路径返回 InvalidPath。
pub(crate) fn document_directory(bot: Option<&str>, name: &str) -> Result<String, MemoryError> {
    if !crate::store::valid_name(name) {
        return Err(MemoryError::InvalidPath);
    }
    let mut directory = match bot {
        None => "shared-memory".to_owned(),
        Some(key) => {
            let id = key
                .strip_prefix("workspace:")
                .ok_or(MemoryError::InvalidPath)?;
            let ctx = Context {
                workspace_id: id.into(),
                actor: Actor::User,
            };
            Scope::Project(id.into()).resolve(&ctx)?.1
        }
    };
    if let Some((parent, _)) = name.rsplit_once('/') {
        directory.push('/');
        directory.push_str(parent);
    }
    Ok(directory)
}
