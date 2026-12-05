#[cfg(windows)]
mod windows_transport;
fn main() {
    #[cfg(windows)]
    agent_dock_local_transport::logging::init("history-service");
    #[cfg(windows)]
    agent_dock_local_transport::logging::event(
        agent_dock_local_transport::logging::Level::Debug,
        "service_start",
        "ok",
    );
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args == ["--help"] {
        println!(
            "history-service --directory DIR --pipe NAME --host-pid PID\n凭据：继承的匿名标准输入管道，32字节；仅供可信宿主启动。"
        );
        return;
    }
    #[cfg(windows)]
    if windows_transport::run(&args)
        .map_err(|error| {
            agent_dock_local_transport::logging::event(
                agent_dock_local_transport::logging::Level::Error,
                "service_exit",
                &format!("io_{:?}", error.kind()),
            )
        })
        .is_ok()
    {
        agent_dock_local_transport::logging::event(
            agent_dock_local_transport::logging::Level::Debug,
            "service_exit",
            "ok",
        );
        return;
    }
    eprintln!("历史服务启动或连接失败");
    std::process::exit(1);
}
