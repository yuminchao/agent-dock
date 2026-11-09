use agent_dock_mcp::{client::Client, run};
fn main() {
    let args = std::env::args().skip(1).collect::<Vec<_>>();
    if args.len() != 4 || args[0] != "--pipe" || args[2] != "--host-pid" {
        eprintln!("Memory bridge unavailable");
        std::process::exit(2);
    }
    let Some(pid) = args[3].parse::<u32>().ok().filter(|p| *p != 0) else {
        eprintln!("Memory bridge unavailable");
        std::process::exit(2);
    };
    let mut backend = Client::new(args[1].clone(), pid);
    if run(
        std::io::stdin().lock(),
        std::io::stdout().lock(),
        &mut backend,
    )
    .is_err()
    {
        eprintln!("Memory bridge closed");
    }
}
