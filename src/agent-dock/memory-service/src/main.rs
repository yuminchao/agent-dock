fn main() {
    #[cfg(windows)]
    agent_dock_local_transport::logging::init("memory-service");
    #[cfg(windows)]
    agent_dock_local_transport::logging::event(
        agent_dock_local_transport::logging::Level::Debug,
        "service_start",
        "ok",
    );
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args == ["--help"] {
        println!("memory-service --directory DIR --pipe NAME --host-pid PID");
        return;
    }
    #[cfg(windows)]
    if agent_dock_local_transport::run(&args, "memory-service.lock", |root| {
        agent_dock_memory::server::Service::new(root.to_path_buf())
            .map(agent_dock_memory::host::Host::new)
            .map_err(|_| std::io::Error::other("记忆初始化失败"))
    })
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
    eprintln!("记忆服务启动或连接失败");
    std::process::exit(1);
}
