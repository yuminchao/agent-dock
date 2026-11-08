use codync_mem::{
    files::{self, Author, Cause, Change},
    rusqlite::Connection,
};
#[test]
fn upstream_metadata_gaps_are_explicit() {
    let c = Connection::open_in_memory().unwrap();
    agent_dock_memory::vendor_bridge::migrate(&c).unwrap();
    let mut s = c
        .prepare("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'")
        .unwrap();
    let names: Vec<String> = s
        .query_map([], |r| r.get(0))
        .unwrap()
        .map(Result::unwrap)
        .collect();
    let mut gaps = 0;
    for n in names {
        assert!(n.chars().all(|x| x.is_ascii_alphanumeric() || x == '_'));
        let mut p = c.prepare(&format!("PRAGMA table_info({n})")).unwrap();
        let cols: Vec<String> = p
            .query_map([], |r| r.get(1))
            .unwrap()
            .map(Result::unwrap)
            .collect();
        for f in ["isvalid", "ctime", "mtime"] {
            if !cols.iter().any(|x| x == f) {
                println!("MISSING {n}.{f}");
                gaps += 1;
            }
        }
    }
    assert!(gaps > 0);
}
#[test]
fn upstream_rejects_benign_project_words() {
    for text in ["system prompt 配置错误", "api_key 从环境读取"] {
        let result = codync_mem::check::content(text);
        println!("{text}: {result:?}");
        assert!(result.is_err());
    }
    assert!(codync_mem::check::content("编码规范：使用清晰的中文注释").is_ok());
}
#[test]
fn opening_uses_database_snapshot() {
    let c = Connection::open_in_memory().unwrap();
    codync_mem::schema::migrate(&c).unwrap();
    let change = Change {
        bot: Some("workspace:test"),
        name: files::MAIN,
        content: Some("数据库快照"),
        author: Author::Bot,
        author_bot: Some("workspace:test"),
        cause: Cause::Edit,
        message: None,
        mtime: 1,
        size: 1,
    };
    files::record(&c, &change, 1, 1).unwrap();
    assert_eq!(
        codync_mem::opening::load(&c, "workspace:test", false)
            .unwrap()
            .bot,
        "数据库快照"
    );
    println!("opening returns recorded database snapshot; no disk path is accepted");
}
