//! 独立模型配置；公开状态不包含密钥。
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{io::Write, path::PathBuf};
#[derive(Debug)]
pub struct SettingsError;
pub const CLOUD_DISCLOSURE: &str = "将向配置的云端发送开关开启期间授权的非引用用户片段、来源标识及当前作用域记忆上下文，用于生成候选记忆。";
#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ModelSettings {
    pub endpoint: String,
    pub model: String,
    pub allow_cloud: bool,
    pub credential_target: Option<String>,
}
pub struct SettingsState {
    pub settings: ModelSettings,
    pub has_key: bool,
    pub cleanup_pending: bool,
}
pub trait CredentialStore: Send + Sync {
    fn read(&self, target: &str) -> Result<Option<String>, SettingsError>;
    fn write(&self, target: &str, key: &str) -> Result<(), SettingsError>;
    fn delete(&self, target: &str) -> Result<(), SettingsError>;
}
/// 校验端点并拒绝嵌入凭据、隐式云上传及不安全传输。
/// Args: endpoint: API 根地址；allow_cloud: 已显式同意披露内容。
/// Returns: 合法 URL。Raises: SettingsError。
pub fn validate_endpoint(endpoint: &str, allow_cloud: bool) -> Result<reqwest::Url, SettingsError> {
    let u = reqwest::Url::parse(endpoint).map_err(|_| SettingsError)?;
    let local = u
        .host_str()
        .and_then(|h| h.trim_matches(['[', ']']).parse::<std::net::IpAddr>().ok())
        .is_some_and(|a| a.is_loopback());
    if !u.username().is_empty()
        || u.password().is_some()
        || u.query().is_some()
        || u.fragment().is_some()
        || (!local && (!allow_cloud || u.scheme() != "https"))
        || (local && !["http", "https"].contains(&u.scheme()))
    {
        return Err(SettingsError);
    }
    Ok(u)
}
pub struct SettingsRepository<S: CredentialStore> {
    path: PathBuf,
    prefix: String,
    store: S,
    cleanup_pending: bool,
}
impl<S: CredentialStore> SettingsRepository<S> {
    /// 创建根目录隔离的配置仓库，不访问任何既有用户配置。
    /// Args: path: 明确配置路径；store: 凭据提供者。Returns: 仓库。Raises: 路径错误。
    pub fn new(path: PathBuf, store: S) -> Result<Self, SettingsError> {
        let parent = path
            .parent()
            .ok_or(SettingsError)?
            .canonicalize()
            .map_err(|_| SettingsError)?;
        let prefix = format!(
            "AgentDock.Memory/{:x}/",
            Sha256::digest(parent.to_string_lossy().as_bytes())
        );
        Ok(Self {
            path,
            prefix,
            store,
            cleanup_pending: false,
        })
    }
    pub fn state(&self) -> Result<Option<SettingsState>, SettingsError> {
        if !self.path.exists() {
            return Ok(None);
        }
        let settings: ModelSettings =
            serde_json::from_slice(&std::fs::read(&self.path).map_err(|_| SettingsError)?)
                .map_err(|_| SettingsError)?;
        validate_endpoint(&settings.endpoint, settings.allow_cloud)?;
        let has_key = match &settings.credential_target {
            Some(t) if t.starts_with(&self.prefix) => self.store.read(t)?.is_some(),
            Some(_) => return Err(SettingsError),
            None => false,
        };
        Ok(Some(SettingsState {
            settings,
            has_key,
            cleanup_pending: self.cleanup_pending,
        }))
    }
    /// 从明确配置及其所属凭据创建模型客户端，密钥不进入公开状态。
    /// Args: 无。Returns: 已配置客户端；未配置为 None。Raises: 配置或凭据读取失败。
    pub fn client(&self) -> Result<Option<crate::http_model::HttpModelClient>, SettingsError> {
        let Some(state) = self.state()? else {
            return Ok(None);
        };
        let key = match &state.settings.credential_target {
            Some(target) => self.store.read(target)?,
            None => None,
        };
        if state.settings.credential_target.is_some() && key.is_none() {
            return Err(SettingsError);
        }
        crate::http_model::HttpModelClient::new(state.settings, key)
            .map(Some)
            .map_err(|_| SettingsError)
    }
    /// 先写随机新凭据，再原子替换配置；发布失败时保留旧配置与旧凭据。
    /// Args: settings: 新公开配置；key: 新密钥或无密钥。
    /// Returns: 已发布状态。Raises: 持久化失败；新凭据回收失败也返回错误。
    pub fn update(
        &mut self,
        mut settings: ModelSettings,
        key: Option<&str>,
    ) -> Result<SettingsState, SettingsError> {
        validate_endpoint(&settings.endpoint, settings.allow_cloud)?;
        if settings.model.trim().is_empty() {
            return Err(SettingsError);
        }
        let old = self.state()?;
        let mut temp = tempfile::NamedTempFile::new_in(self.path.parent().unwrap())
            .map_err(|_| SettingsError)?;
        let target = format!(
            "{}{}",
            self.prefix,
            temp.path().file_name().unwrap().to_string_lossy()
        );
        if let Some(k) = key {
            if self.store.write(&target, k).is_err() {
                self.store.delete(&target)?;
                return Err(SettingsError);
            }
            settings.credential_target = Some(target.clone());
        } else {
            settings.credential_target = None;
        }
        let publish = (|| {
            serde_json::to_writer(&mut temp, &settings).map_err(|_| SettingsError)?;
            temp.flush().map_err(|_| SettingsError)?;
            temp.as_file().sync_all().map_err(|_| SettingsError)?;
            temp.persist(&self.path).map_err(|_| SettingsError)?;
            Ok::<(), SettingsError>(())
        })();
        if publish.is_err() {
            if key.is_some() {
                self.store.delete(&target)?;
            }
            return Err(SettingsError);
        }
        let cleanup_failed = old
            .and_then(|s| s.settings.credential_target)
            .is_some_and(|t| self.store.delete(&t).is_err());
        self.cleanup_pending |= cleanup_failed;
        Ok(SettingsState {
            settings,
            has_key: key.is_some(),
            cleanup_pending: self.cleanup_pending,
        })
    }
}
#[cfg(windows)]
pub struct WindowsCredentials;
#[cfg(windows)]
impl CredentialStore for WindowsCredentials {
    fn read(&self, target: &str) -> Result<Option<String>, SettingsError> {
        use windows_sys::Win32::Security::Credentials::*;
        if target.contains('\0') {
            return Err(SettingsError);
        }
        let name: Vec<u16> = target.encode_utf16().chain(Some(0)).collect();
        let mut p = std::ptr::null_mut();
        unsafe {
            if CredReadW(name.as_ptr(), CRED_TYPE_GENERIC, 0, &mut p) == 0 {
                return if std::io::Error::last_os_error().raw_os_error() == Some(1168) {
                    Ok(None)
                } else {
                    Err(SettingsError)
                };
            }
            let bytes =
                std::slice::from_raw_parts((*p).CredentialBlob, (*p).CredentialBlobSize as usize)
                    .to_vec();
            CredFree(p.cast());
            String::from_utf8(bytes)
                .map(Some)
                .map_err(|_| SettingsError)
        }
    }
    fn write(&self, target: &str, key: &str) -> Result<(), SettingsError> {
        use windows_sys::Win32::Security::Credentials::*;
        if target.contains('\0') || key.len() > 2560 {
            return Err(SettingsError);
        }
        let mut name: Vec<u16> = target.encode_utf16().chain(Some(0)).collect();
        let mut bytes = key.as_bytes().to_vec();
        let mut credential: CREDENTIALW = unsafe { std::mem::zeroed() };
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = name.as_mut_ptr();
        credential.CredentialBlobSize = bytes.len() as u32;
        credential.CredentialBlob = bytes.as_mut_ptr();
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        let ok = unsafe { CredWriteW(&credential, 0) };
        bytes.fill(0);
        if ok == 0 { Err(SettingsError) } else { Ok(()) }
    }
    fn delete(&self, target: &str) -> Result<(), SettingsError> {
        use windows_sys::Win32::Security::Credentials::*;
        if target.contains('\0') {
            return Err(SettingsError);
        }
        let name: Vec<u16> = target.encode_utf16().chain(Some(0)).collect();
        if unsafe { CredDeleteW(name.as_ptr(), CRED_TYPE_GENERIC, 0) } != 0
            || std::io::Error::last_os_error().raw_os_error() == Some(1168)
        {
            Ok(())
        } else {
            Err(SettingsError)
        }
    }
}
