//! 应用内有界写队列。每个数据库仅允许一个共享 Service；其所有调用必须指向同一数据库。
use crate::{
    History, HistoryEvent, IngestResult,
    server::{CaptureTicket, Service, ServiceError},
};
use std::{
    path::Path,
    sync::{
        Arc,
        mpsc::{self, Receiver, SyncSender, TrySendError},
    },
    thread::{self, JoinHandle},
    time::Duration,
};

#[derive(Debug)]
pub enum QueueError {
    Busy,
    WorkerStopped,
    /// 等待超时，实际提交结果未知。
    Timeout,
    Service(ServiceError),
    History(crate::HistoryError),
    Io(std::io::Error),
}
impl std::fmt::Display for QueueError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{self:?}")
    }
}
impl std::error::Error for QueueError {}

/// 每次请求独立的实际提交结果；收据生成不表示已经保存。
pub struct Receipt(Receiver<Result<IngestResult, QueueError>>);
impl Receipt {
    /// 有界等待提交；超时不会取消写入。
    /// Args:
    ///     timeout: 最长等待时间。
    /// Returns:
    ///     实际提交结果。
    /// Raises:
    ///     QueueError: Timeout表示结果未知；断开返回WorkerStopped。
    pub fn wait_timeout(self, timeout: Duration) -> Result<IngestResult, QueueError> {
        match self.0.recv_timeout(timeout) {
            Ok(result) => result,
            Err(mpsc::RecvTimeoutError::Timeout) => Err(QueueError::Timeout),
            Err(mpsc::RecvTimeoutError::Disconnected) => Err(QueueError::WorkerStopped),
        }
    }
    /// 等待实际提交结束或写线程退出。
    /// Returns:
    ///     Service 提交结果。
    /// Raises:
    ///     QueueError: 存储失败、禁用或写线程终止。
    pub fn wait(self) -> Result<IngestResult, QueueError> {
        self.0.recv().unwrap_or(Err(QueueError::WorkerStopped))
    }
}
struct Request {
    ticket: CaptureTicket,
    reply: mpsc::Sender<Result<IngestResult, QueueError>>,
}

/// 同库的独立捕获连接和唯一写线程；丢弃时排空已接受请求并回收线程。
pub struct WriteQueue {
    service: Arc<Service>,
    capture: History,
    sender: Option<SyncSender<Request>>,
    worker: Option<JoinHandle<()>>,
}
impl WriteQueue {
    /// 打开同文件的捕获和写入连接。
    /// Args:
    ///     path: 唯一历史库路径；service: 该库唯一的 Service 实例。
    /// Returns:
    ///     容量 256 的队列，不包含写线程正在处理的一条请求。
    /// Raises:
    ///     QueueError: 连接或线程创建失败。
    pub fn open(path: &Path, service: Arc<Service>) -> Result<Self, QueueError> {
        Self::open_with_test_gate(path, service, || {})
    }
    /// 测试支持接口：每次取出请求后、进入 commit 锁前调用 gate。
    /// Args:
    ///     path: 历史库路径；service: 同库唯一实例；gate: 测试控制回调，必须最终返回。
    /// Returns:
    ///     与生产构造完全相同的提交队列。
    /// Raises:
    ///     QueueError: 连接或线程创建失败。回调 panic 使未完成收据返回 WorkerStopped。
    #[doc(hidden)]
    pub fn open_with_test_gate(
        path: &Path,
        service: Arc<Service>,
        mut gate: impl FnMut() + Send + 'static,
    ) -> Result<Self, QueueError> {
        let capture = History::open(path).map_err(QueueError::History)?;
        let mut history = History::open(path).map_err(QueueError::History)?;
        let (sender, receiver) = mpsc::sync_channel::<Request>(256);
        let writer_service = service.clone();
        let worker = thread::Builder::new()
            .name("history-writer".into())
            .spawn(move || {
                while let Ok(request) = receiver.recv() {
                    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                        gate();
                        writer_service
                            .commit(&mut history, request.ticket)
                            .map_err(QueueError::Service)
                    }));
                    match result {
                        Ok(result) => {
                            let _ = request.reply.send(result);
                        }
                        Err(_) => {
                            let _ = request.reply.send(Err(QueueError::WorkerStopped));
                            break;
                        }
                    }
                }
            })
            .map_err(QueueError::Io)?;
        Ok(Self {
            service,
            capture,
            sender: Some(sender),
            worker: Some(worker),
        })
    }
    /// 入队前捕获原始代数，并立即尝试提交到有界队列。
    /// Args:
    ///     event: 要记录的事件。
    /// Returns:
    ///     独立结果收据，尚不代表已经保存。
    /// Raises:
    ///     QueueError: 队列满、写线程退出、捕获失败或录制禁用。
    pub fn try_submit(&self, event: HistoryEvent) -> Result<Receipt, QueueError> {
        let ticket = self
            .service
            .capture(&self.capture, event)
            .map_err(QueueError::Service)?;
        self.try_submit_ticket(ticket)
    }
    /// 提交读取前冻结的原票据，队列和最终事务不会重新采集世代。
    /// Args: ticket: 本 Service 的原票据。Returns: 有界收据。Raises: Busy 或线程终止。
    pub fn try_submit_ticket(&self, ticket: CaptureTicket) -> Result<Receipt, QueueError> {
        let (reply, receipt) = mpsc::channel();
        match self
            .sender
            .as_ref()
            .ok_or(QueueError::WorkerStopped)?
            .try_send(Request { ticket, reply })
        {
            Ok(()) => Ok(Receipt(receipt)),
            Err(TrySendError::Full(_)) => Err(QueueError::Busy),
            Err(TrySendError::Disconnected(_)) => Err(QueueError::WorkerStopped),
        }
    }
}
impl Drop for WriteQueue {
    fn drop(&mut self) {
        self.sender.take();
        if let Some(worker) = self.worker.take() {
            // 测试回调可间接持有队列；写线程不能等待自身退出。
            if worker.thread().id() != thread::current().id() {
                let _ = worker.join();
            }
        }
    }
}
