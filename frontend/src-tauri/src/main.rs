// @limnixz
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

fn main() {
    let args: Vec<String> = std::env::args().collect();

    // Non-prompting permission probe used by Ardvark Launcher. Writes
    // {"accessibility":bool,"inputMonitoring":bool} to the given path (or stdout)
    // and exits without starting the overlay.
    if let Some(index) = args.iter().position(|arg| arg == "--check-permissions") {
        let json = ardvark_lib::check_permissions_json();
        if let Some(path) = args.get(index + 1) {
            if !path.starts_with("--") {
                if let Err(error) = std::fs::write(path, &json) {
                    eprintln!("could not write permission status: {error}");
                    std::process::exit(1);
                }
                return;
            }
        }
        println!("{json}");
        return;
    }

    ardvark_lib::run()
}
