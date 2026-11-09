#[cfg(windows)]
mod windows_transport;
fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args == ["--help"] {
        println!(
            "history-service --directory DIR --pipe NAME --host-pid PID\n凭据：继承的匿名标准输入管道，32字节；仅供可信宿主启动。"
        );
        return;
    }
    #[cfg(windows)]
    if windows_transport::run(&args).is_ok() {
        return;
    }
    eprintln!("历史服务启动或连接失败");
    std::process::exit(1);
}
