//! 手动规模验证；只创建临时数据库，不计入日常测试，不测摄入吞吐。
use agent_dock_history::{History, HistoryError, SearchRequest};
use rusqlite::{Connection, ffi, params};
use std::{
    collections::HashSet,
    sync::{
        Mutex,
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

static ARMED: AtomicBool = AtomicBool::new(false);
static SIGNALS: Mutex<Option<(mpsc::SyncSender<()>, mpsc::Receiver<()>)>> = Mutex::new(None);

/// 在 SQLite VM 执行中建立取消同步点，不以延时猜测查询是否运行。
/// Args:
///     _: SQLite 未使用的上下文。
/// Returns:
///     零，取消只由另一线程调用公开 interrupt_handle 触发。
/// Raises:
///     无；同步失败不越过 FFI 边界抛出异常。
unsafe extern "C" fn progress(_: *mut std::ffi::c_void) -> i32 {
    if ARMED.swap(false, Ordering::SeqCst)
        && let Ok(guard) = SIGNALS.lock()
        && let Some((entered, release)) = guard.as_ref()
    {
        let _ = entered.send(());
        let _ = release.recv_timeout(Duration::from_secs(15));
    }
    0
}

/// 为本测试进程新连接安装无副作用的默认进度回调。
/// Args:
///     db: SQLite 交给扩展的有效连接；其余参数不用。
/// Returns:
///     SQLITE_OK。
/// Raises:
///     无；连接生命周期由 SQLite 管理。
unsafe extern "C" fn install(
    db: *mut ffi::sqlite3,
    _: *mut *mut std::ffi::c_char,
    _: *const ffi::sqlite3_api_routines,
) -> i32 {
    // SAFETY: db 由 SQLite 在连接初始化时提供，回调无悬垂上下文。
    unsafe { ffi::sqlite3_progress_handler(db, 1000, Some(progress), std::ptr::null_mut()) };
    ffi::SQLITE_OK
}

fn request(query: &str) -> SearchRequest {
    SearchRequest {
        workspace_id: None,
        client_id: None,
        session_id: None,
        role: None,
        from_ms: None,
        to_ms: None,
        query: query.into(),
        offset: 0,
        limit: 100,
    }
}

/// 使用实际搜索接口遍历全部命中并与确定性 fixture 身份对照。
/// Args:
///     history: 临时历史库；q: 搜索条件；expected: 根据夹具生成的预期行号顺序。
/// Returns:
///     无；输出完整分页耗时。
/// Raises:
///     panic: 重复、漏项、顺序或作用域不符。
fn pages(history: &History, mut q: SearchRequest, expected: Vec<i64>) {
    let start = Instant::now();
    let mut ids = Vec::new();
    let mut unique = HashSet::new();
    let mut max_page = Duration::ZERO;
    let mut page_count = 0;
    loop {
        let page_start = Instant::now();
        let hits = history.search(&q).unwrap();
        max_page = max_page.max(page_start.elapsed());
        page_count += 1;
        for hit in &hits {
            assert!(unique.insert(hit.message_row_id), "重复分页行");
            if let Some(w) = &q.workspace_id {
                assert_eq!(&hit.workspace_id, w);
            }
            if let Some(c) = &q.client_id {
                assert_eq!(&hit.client_id, c);
            }
            if let Some(s) = &q.session_id {
                assert_eq!(&hit.session_id, s);
            }
            ids.push(hit.message_row_id);
        }
        q.offset += hits.len() as u32;
        if hits.len() < q.limit as usize {
            break;
        }
    }
    assert_eq!(ids, expected);
    println!(
        "PAGE_LATENCY pages={page_count} max_ms={:.3}",
        max_page.as_secs_f64() * 1000.0
    );
    println!(
        "PAGES query={:?} workspace={:?} client={:?} session={:?} hits={} elapsed_ms={:.3}",
        q.query,
        q.workspace_id,
        q.client_id,
        q.session_id,
        ids.len(),
        start.elapsed().as_secs_f64() * 1000.0
    );
}

/// 验证十万条合成消息的检索、独立范围、排序及执行中取消。
/// Args: 无，数据仅写入本次临时数据库。
/// Returns: 无，打印数据规模和实际耗时。
/// Raises: panic: 查询结果、身份约束或取消恢复不符合预期。
#[test]
#[ignore = "十万行规模验证，手动运行并保留 --nocapture 日志"]
fn hundred_thousand_bilingual_search_and_inflight_interrupt() {
    // SAFETY: 扩展只存在于这个独立集成测试可执行文件；函数指针具有静态生命周期。
    assert_eq!(
        unsafe { ffi::sqlite3_auto_extension(Some(install)) },
        ffi::SQLITE_OK
    );
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("scale.db");
    let mut history = History::open(&path).unwrap();
    for s in 0..20 {
        history
            .register(
                &format!("w{}", s % 4),
                "合成项目",
                &format!("c{}", s % 8),
                "codex",
                &format!("s{s}"),
                "合成会话",
                &format!("n{s}"),
            )
            .unwrap();
    }
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_millis() as i64;
    let mut seed = Connection::open(&path).unwrap();
    seed.pragma_update(None, "foreign_keys", true).unwrap();
    seed.pragma_update(None, "synchronous", "FULL").unwrap();
    let start = Instant::now();
    let tx = seed.transaction().unwrap();
    {
        let mut insert = tx.prepare("INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,content_blocks,revision,is_final,occurred_at_ms,isvalid,ctime,mtime) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,'[]',1,1,?9,1,?10,?10)").unwrap();
        for i in 0..100_000i64 {
            let s = i % 20;
            let language = if i % 2 == 0 {
                "中文连接超时"
            } else {
                "English Connection Timeout"
            };
            let marker = if i % 97 == 0 { " Needle" } else { "" };
            insert
                .execute(params![
                    format!("w{}", s % 4),
                    format!("c{}", s % 8),
                    format!("s{s}"),
                    format!("p{}", (i / 20) % 2),
                    format!("n{s}"),
                    format!("m{i}"),
                    ["user", "assistant", "tool", "system"][(i / 20 % 4) as usize],
                    format!("{language} message={i}{marker}"),
                    now + i / 5,
                    now
                ])
                .unwrap();
        }
    }
    tx.commit().unwrap();
    println!(
        "CONFIG rows=100000 workspaces=4 clients=8 sessions=20 panes_per_session=2 timestamp_ties=5 profile=debug sqlite={} journal={} synchronous={} utc_ms={now}",
        rusqlite::version(),
        seed.pragma_query_value::<String, _>(None, "journal_mode", |r| r.get(0))
            .unwrap(),
        seed.pragma_query_value::<i64, _>(None, "synchronous", |r| r.get(0))
            .unwrap()
    );
    println!(
        "SEED transaction_ms={:.3} db_bytes={}",
        start.elapsed().as_secs_f64() * 1000.0,
        std::fs::metadata(&path).unwrap().len()
    );
    let violations: i64 = seed
        .query_row("SELECT count(*) FROM pragma_foreign_key_check", [], |r| {
            r.get(0)
        })
        .unwrap();
    assert_eq!(violations, 0);
    let expected = |pred: &dyn Fn(i64) -> bool| {
        (0..100_000i64)
            .rev()
            .filter(|i| pred(*i))
            .map(|i| i + 1)
            .collect::<Vec<_>>()
    };
    pages(&history, request("nEeDlE"), expected(&|i| i % 97 == 0));
    let mut q = request("连接超时");
    q.workspace_id = Some("w0".into());
    pages(&history, q, expected(&|i| i % 4 == 0));
    let mut q = request("");
    q.workspace_id = Some("w1".into());
    q.client_id = Some("c1".into());
    q.session_id = Some("s1".into());
    pages(&history, q, expected(&|i| i % 20 == 1));
    let mut q = request("");
    q.client_id = Some("c1".into());
    // c1 包含 s1/s9/s17；w1 还包含另一个 client，全范围则含四个项目。
    pages(&history, q, expected(&|i| [1, 9, 17].contains(&(i % 20))));
    let mut q = request("connection timeout");
    q.role = Some("assistant".into());
    q.from_ms = Some(now + 1000);
    q.to_ms = Some(now + 2000);
    pages(
        &history,
        q,
        expected(&|i| i % 2 == 1 && i / 20 % 4 == 1 && (1000..=2000).contains(&(i / 5))),
    );
    let start = Instant::now();
    let context = history.context(50_001, 3, 3).unwrap();
    assert_eq!(context.len(), 7);
    assert_eq!(
        context.iter().map(|m| m.id).collect::<Vec<_>>(),
        vec![49_881, 49_921, 49_961, 50_001, 50_041, 50_081, 50_121]
    );
    assert!(
        context
            .iter()
            .all(|m| m.session_id == "s0" && m.pane_id == "p0" && m.native_session_id == "n0")
    );
    println!(
        "CONTEXT hits=7 elapsed_ms={:.3}",
        start.elapsed().as_secs_f64() * 1000.0
    );
    let (entered_tx, entered_rx) = mpsc::sync_channel(0);
    let (release_tx, release_rx) = mpsc::sync_channel(0);
    *SIGNALS.lock().unwrap() = Some((entered_tx, release_rx));
    let handle = history.interrupt_handle();
    let worker = std::thread::spawn(move || {
        entered_rx
            .recv_timeout(Duration::from_secs(15))
            .expect("查询没有进入VM同步点");
        handle.interrupt();
        release_tx.send(()).unwrap();
    });
    ARMED.store(true, Ordering::SeqCst);
    let start = Instant::now();
    assert!(matches!(
        history.search(&request("not-present-anywhere")),
        Err(HistoryError::Cancelled)
    ));
    worker.join().unwrap();
    *SIGNALS.lock().unwrap() = None;
    println!(
        "CANCEL entered_vm=true public_interrupt=true result=Cancelled elapsed_ms={:.3}",
        start.elapsed().as_secs_f64() * 1000.0
    );
    assert_eq!(history.search(&request("Needle")).unwrap().len(), 100);
    println!("RECOVERY subsequent_search_hits=100 PASS");

    // 原十万条基准结束后追加专用样本，避免改变原有规模计时的样本定义。
    let tx = seed.transaction().unwrap();
    let mut chronological = Vec::new();
    {
        let mut insert = tx.prepare("INSERT INTO history_messages(workspace_id,client_id,session_id,pane_id,native_session_id,message_id,role,text,content_blocks,revision,is_final,occurred_at_ms,isvalid,ctime,mtime) VALUES('w0','c0','s0','sorting-pane','n0',?1,'user','排序专用fixture','[]',1,1,?2,1,?3,?3)").unwrap();
        for i in 0..300i64 {
            // 73 与 300 互素：打乱时间与写入 ID 的关联，每个时间组恰有五行。
            let time = now + (i * 73 % 300) / 5;
            insert
                .execute(params![format!("sorting-{i}"), time, now])
                .unwrap();
            chronological.push((time, tx.last_insert_rowid()));
        }
    }
    tx.commit().unwrap();
    // 预期只依据内存中的 fixture 时间和插入所得身份构造，不复用生产 SQL。
    chronological.sort_unstable_by(|a, b| b.cmp(a));
    assert!(chronological.windows(2).any(|pair| pair[0].1 < pair[1].1));
    assert_eq!(
        chronological[96].0, chronological[97].0,
        "97条分页必须拆开同时间组"
    );
    assert!(chronological[96].1 > chronological[97].1);
    let mut q = request("排序专用fixture");
    q.limit = 97;
    pages(
        &history,
        q,
        chronological.into_iter().map(|(_, id)| id).collect(),
    );
    println!(
        "ORDER_FIXTURE appended=300 timestamp_groups=60 rows_per_tie=5 page_size=97 boundary_splits_tie=true time_id_nonmonotonic=true PASS"
    );
    // SAFETY: 仅移除此测试注册的扩展；已有连接的无状态回调仍有效至连接关闭。
    unsafe { ffi::sqlite3_cancel_auto_extension(Some(install)) };
}
