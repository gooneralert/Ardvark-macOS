#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const ENTITLEMENTS: &str = r#"<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>com.apple.security.cs.debugger</key>
    <true/>
    <key>com.apple.security.get-task-allow</key>
    <true/>
    <key>com.apple.security.cs.disable-executable-page-protection</key>
    <true/>
</dict>
</plist>
"#;

#[derive(Serialize)]
struct Install {
    path: String,
    label: String,
    version: String,
    signed: bool,
    running: bool,
}

#[derive(Serialize)]
struct Status {
    installs: Vec<Install>,
}

#[derive(Serialize)]
struct SignOutcome {
    path: String,
    label: String,
    ok: bool,
    error: Option<String>,
}

#[derive(Serialize)]
struct SignResult {
    outcomes: Vec<SignOutcome>,
    reopened: Option<String>,
    errors: Vec<String>,
}

#[derive(Serialize)]
struct LaunchResult {
    path: String,
    already_running: bool,
}

#[derive(Serialize)]
struct PermissionEntry {
    id: String,
    label: String,
    detail: String,
    granted: bool,
}

#[derive(Serialize)]
struct PermissionsStatus {
    all_granted: bool,
    permissions: Vec<PermissionEntry>,
}

#[derive(Serialize)]
struct ArdvarkInfo {
    found: bool,
    path: Option<String>,
    running: bool,
}

#[derive(Serialize, Deserialize, Clone, Copy, Default)]
struct ArdvarkPermissions {
    #[serde(default)]
    accessibility: bool,
    #[serde(default, rename = "inputMonitoring")]
    input_monitoring: bool,
}

struct Candidate {
    path: String,
    label: String,
}

static PROBE_CACHE: Mutex<Option<(Instant, ArdvarkPermissions)>> = Mutex::new(None);

fn home_dir() -> PathBuf {
    std::env::var_os("HOME").map(PathBuf::from).unwrap_or_default()
}

fn normalize(path: &str) -> String {
    fs::canonicalize(path)
        .map(|p| p.to_string_lossy().into_owned())
        .unwrap_or_else(|_| path.trim_end_matches('/').to_string())
}

fn froststrap_installed() -> bool {
    Path::new("/Applications/Froststrap.app").is_dir()
        || home_dir().join("Applications/Froststrap.app").is_dir()
}

fn discover() -> Vec<Candidate> {
    let home = home_dir();
    let mut list: Vec<Candidate> = Vec::new();
    let mut seen: HashSet<String> = HashSet::new();

    let mut add = |app: PathBuf, label: &str| {
        if !app.is_dir() {
            return;
        }
        let path = normalize(&app.to_string_lossy());
        if seen.insert(path.clone()) {
            list.push(Candidate {
                path,
                label: label.to_string(),
            });
        }
    };

    add(PathBuf::from("/Applications/Roblox.app"), "Roblox");
    add(home.join("Applications/Roblox.app"), "Roblox (user)");

    // Only list Froststrap's Roblox copies when Froststrap itself is installed.
    if froststrap_installed() {
        let versions = home.join("Library/Application Support/Froststrap/Versions");
        let mut copies: Vec<(PathBuf, Option<SystemTime>, String)> = Vec::new();
        if let Ok(entries) = fs::read_dir(&versions) {
            for entry in entries.flatten() {
                let app = entry.path().join("RobloxPlayer.app");
                if app.is_dir() {
                    let modified = entry.metadata().and_then(|m| m.modified()).ok();
                    let name = entry.file_name().to_string_lossy().into_owned();
                    copies.push((app, modified, name));
                }
            }
        }
        copies.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| b.2.cmp(&a.2)));
        for (app, _, _) in copies {
            add(app, "Froststrap");
        }
    }

    list
}

fn bundle_version(app: &Path) -> String {
    let plist = app.join("Contents/Info.plist");
    let output = Command::new("/usr/libexec/PlistBuddy")
        .arg("-c")
        .arg("Print :CFBundleShortVersionString")
        .arg(&plist)
        .output();
    match output {
        Ok(out) if out.status.success() => String::from_utf8_lossy(&out.stdout).trim().to_string(),
        _ => String::new(),
    }
}

fn is_signed(app: &Path) -> bool {
    let verify = Command::new("/usr/bin/codesign")
        .args(["--verify", "--deep", "--strict"])
        .arg(app)
        .output();
    if !matches!(verify, Ok(out) if out.status.success()) {
        return false;
    }
    let output = Command::new("/usr/bin/codesign")
        .args(["-d", "--entitlements", ":-", "--xml"])
        .arg(app)
        .output();
    match output {
        Ok(out) => {
            let mut text = String::from_utf8_lossy(&out.stdout).into_owned();
            text.push_str(&String::from_utf8_lossy(&out.stderr));
            text.contains("com.apple.security.get-task-allow")
        }
        Err(_) => false,
    }
}

fn bundle_from_comm(comm: &str) -> Option<String> {
    let suffix = "/Contents/MacOS/RobloxPlayer";
    comm.strip_suffix(suffix).map(|bundle| bundle.to_string())
}

fn running_bundles() -> Vec<String> {
    let mut pids: Vec<String> = Vec::new();
    if let Ok(out) = Command::new("/usr/bin/pgrep").args(["-x", "RobloxPlayer"]).output() {
        for pid in String::from_utf8_lossy(&out.stdout).split_whitespace() {
            pids.push(pid.to_string());
        }
    }
    if pids.is_empty() {
        if let Ok(out) = Command::new("/usr/bin/pgrep")
            .args(["-f", "/Contents/MacOS/RobloxPlayer"])
            .output()
        {
            for pid in String::from_utf8_lossy(&out.stdout).split_whitespace() {
                pids.push(pid.to_string());
            }
        }
    }

    let mut bundles: Vec<String> = Vec::new();
    for pid in pids {
        if let Ok(out) = Command::new("/bin/ps").args(["-p", &pid, "-o", "comm="]).output() {
            let comm = String::from_utf8_lossy(&out.stdout).trim().to_string();
            if let Some(bundle) = bundle_from_comm(&comm) {
                let bundle = normalize(&bundle);
                if !bundles.contains(&bundle) && Path::new(&bundle).is_dir() {
                    bundles.push(bundle);
                }
            }
        }
    }
    bundles
}

fn status() -> Result<Status, String> {
    let candidates = discover();
    let running = running_bundles();
    let installs = candidates
        .iter()
        .map(|c| {
            let app = Path::new(&c.path);
            Install {
                path: c.path.clone(),
                label: c.label.clone(),
                version: bundle_version(app),
                signed: is_signed(app),
                running: running.iter().any(|r| r == &c.path),
            }
        })
        .collect();
    Ok(Status { installs })
}

fn output_text(out: &std::process::Output) -> String {
    let stderr = String::from_utf8_lossy(&out.stderr);
    let raw = if stderr.trim().is_empty() {
        String::from_utf8_lossy(&out.stdout).into_owned()
    } else {
        stderr.into_owned()
    };
    raw.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn open_target(path: &str, new_instance: bool, target: &str) -> Result<(), String> {
    let mut command = Command::new("/usr/bin/open");
    if new_instance {
        command.arg("-n");
    }
    let output = command
        .arg(path)
        .output()
        .map_err(|e| format!("Could not open {}: {}", target, e))?;
    if output.status.success() {
        Ok(())
    } else {
        let text = output_text(&output);
        if text.is_empty() {
            Err(format!(
                "Could not open {} (open exited with {}).",
                target,
                output.status.code().unwrap_or(-1)
            ))
        } else {
            Err(format!("Could not open {}: {}", target, text))
        }
    }
}

fn open_command(path: &str, new_instance: bool) -> Result<(), String> {
    open_target(path, new_instance, "Roblox")
}

fn sign_roblox_sync() -> Result<SignResult, String> {
    let candidates = discover();
    if candidates.is_empty() {
        return Err("No Roblox installation found.".to_string());
    }

    let running_before = running_bundles();

    for pattern in [
        "/Roblox.app/Contents/MacOS/",
        "/RobloxPlayer.app/Contents/MacOS/",
        "/RobloxMenuBar.app/Contents/",
    ] {
        let _ = Command::new("/usr/bin/pkill")
            .args(["-9", "-f", pattern])
            .status();
    }

    let deadline = Instant::now() + Duration::from_secs(3);
    while Instant::now() < deadline {
        if running_bundles().is_empty() {
            break;
        }
        thread::sleep(Duration::from_millis(100));
    }

    let _ = Command::new("/usr/bin/defaults")
        .args(["delete", "com.roblox.RobloxPlayerChannel", "www.roblox.com"])
        .status();

    let entitlements = std::env::temp_dir().join(format!(
        "ardvark-launcher-entitlements-{}.plist",
        std::process::id()
    ));
    fs::write(&entitlements, ENTITLEMENTS)
        .map_err(|e| format!("Could not write entitlements file: {}", e))?;

    let mut outcomes = Vec::new();
    let mut errors = Vec::new();
    let mut permission_blocked = false;

    for candidate in &candidates {
        let app = Path::new(&candidate.path);
        let mut ok = false;
        let mut error: Option<String> = None;

        match Command::new("/usr/bin/codesign")
            .args(["--force", "--deep", "--sign", "-", "--entitlements"])
            .arg(&entitlements)
            .arg(app)
            .output()
        {
            Err(e) => error = Some(format!("Could not run codesign: {}", e)),
            Ok(out) if !out.status.success() => {
                let text = output_text(&out);
                error = Some(if text.is_empty() {
                    "codesign failed.".to_string()
                } else {
                    text
                });
            }
            Ok(_) => match Command::new("/usr/bin/codesign")
                .args(["--verify", "--deep", "--strict"])
                .arg(app)
                .output()
            {
                Err(e) => error = Some(format!("Could not verify signature: {}", e)),
                Ok(check) if check.status.success() => ok = true,
                Ok(check) => {
                    let text = output_text(&check);
                    error = Some(if text.is_empty() {
                        "Signature verification failed.".to_string()
                    } else {
                        text
                    });
                }
            },
        }

        if let Some(ref message) = error {
            let lower = message.to_lowercase();
            if lower.contains("not permitted")
                || lower.contains("permission denied")
                || lower.contains("not authorized")
            {
                permission_blocked = true;
            }
        }

        outcomes.push(SignOutcome {
            path: candidate.path.clone(),
            label: candidate.label.clone(),
            ok,
            error,
        });
    }

    if permission_blocked {
        errors.push(
            "macOS blocked signing. Allow Ardvark Launcher in System Settings → Privacy & Security → App Management, then press Sign Roblox again."
                .to_string(),
        );
    }

    let _ = fs::remove_file(&entitlements);

    let mut reopened = None;
    let signed_ok = |path: &str| {
        outcomes
            .iter()
            .any(|outcome| outcome.ok && outcome.path == path)
    };
    let target = running_before
        .iter()
        .find(|path| Path::new(path).is_dir() && signed_ok(path))
        .cloned()
        .or_else(|| {
            candidates
                .first()
                .map(|c| c.path.clone())
                .filter(|path| signed_ok(path))
        });

    if let Some(target) = target {
        match open_command(&target, true) {
            Ok(()) => reopened = Some(target),
            Err(message) => errors.push(message),
        }
    } else if outcomes.iter().all(|outcome| !outcome.ok) {
        errors.push("Roblox was not reopened because no installation signed successfully.".to_string());
    }

    Ok(SignResult {
        outcomes,
        reopened,
        errors,
    })
}

// ---- Ardvark app discovery and launch ----

fn find_ardvark() -> Option<String> {
    if let Ok(exe) = std::env::current_exe() {
        let mut dir = exe.parent().map(Path::to_path_buf);
        for _ in 0..6 {
            let Some(current) = dir else { break };
            let candidate = current.join("Ardvark.app");
            if candidate.is_dir() {
                return Some(normalize(&candidate.to_string_lossy()));
            }
            dir = current.parent().map(Path::to_path_buf);
        }
    }
    let home = home_dir();
    for candidate in [
        PathBuf::from("/Applications/Ardvark.app"),
        home.join("Applications/Ardvark.app"),
    ] {
        if candidate.is_dir() {
            return Some(normalize(&candidate.to_string_lossy()));
        }
    }
    None
}

fn running_ardvark() -> Option<String> {
    let out = Command::new("/usr/bin/pgrep")
        .args(["-f", "/Ardvark.app/Contents/MacOS/ardvark"])
        .output()
        .ok()?;
    let pids = String::from_utf8_lossy(&out.stdout);
    for pid in pids.split_whitespace() {
        let Ok(ps) = Command::new("/bin/ps")
            .args(["-p", pid, "-o", "comm="])
            .output()
        else {
            continue;
        };
        let comm = String::from_utf8_lossy(&ps.stdout).trim().to_string();
        let Some(index) = comm.find("/Contents/MacOS/") else {
            continue;
        };
        // Only the main overlay binary counts, not the backend helper.
        if &comm[index..] != "/Contents/MacOS/ardvark" {
            continue;
        }
        let bundle = &comm[..index];
        if !bundle.ends_with("Ardvark.app") || !Path::new(bundle).is_dir() {
            continue;
        }
        // Ignore the short-lived `--check-permissions` probe instance.
        if let Ok(args) = Command::new("/bin/ps")
            .args(["-p", pid, "-o", "command="])
            .output()
        {
            if String::from_utf8_lossy(&args.stdout).contains("--check-permissions") {
                continue;
            }
        }
        return Some(normalize(bundle));
    }
    None
}

fn launch_ardvark_sync() -> Result<LaunchResult, String> {
    if let Some(bundle) = running_ardvark() {
        open_target(&bundle, false, "Ardvark")?;
        return Ok(LaunchResult {
            path: bundle,
            already_running: true,
        });
    }
    let bundle = find_ardvark().ok_or_else(|| {
        "Ardvark.app not found. Keep Ardvark.app next to Ardvark Launcher.app or in /Applications."
            .to_string()
    })?;
    open_target(&bundle, true, "Ardvark")?;
    Ok(LaunchResult {
        path: bundle,
        already_running: false,
    })
}

fn ardvark_info() -> ArdvarkInfo {
    let path = find_ardvark();
    let running = running_ardvark().is_some();
    ArdvarkInfo {
        found: path.is_some(),
        path,
        running,
    }
}

// ---- Permissions ----

fn probe_ardvark_permissions() -> ArdvarkPermissions {
    #[cfg(not(target_os = "macos"))]
    {
        return ArdvarkPermissions::default();
    }

    #[cfg(target_os = "macos")]
    {
        let Some(bundle) = find_ardvark() else {
            return ArdvarkPermissions::default();
        };
        let nonce = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0);
        let tmp = std::env::temp_dir().join(format!(
            "ardvark-launcher-perms-{}-{}.json",
            std::process::id(),
            nonce
        ));
        let _ = fs::remove_file(&tmp);

        let launched = Command::new("/usr/bin/open")
            .args(["-n", "-g"])
            .arg(&bundle)
            .arg("--args")
            .arg("--check-permissions")
            .arg(&tmp)
            .status();
        if !matches!(launched, Ok(status) if status.success()) {
            let _ = fs::remove_file(&tmp);
            return ArdvarkPermissions::default();
        }

        let deadline = Instant::now() + Duration::from_millis(2000);
        let mut parsed = ArdvarkPermissions::default();
        loop {
            if let Ok(text) = fs::read_to_string(&tmp) {
                let text = text.trim();
                if !text.is_empty() {
                    if let Ok(value) = serde_json::from_str::<ArdvarkPermissions>(text) {
                        parsed = value;
                        break;
                    }
                }
            }
            if Instant::now() >= deadline {
                break;
            }
            thread::sleep(Duration::from_millis(50));
        }
        let _ = fs::remove_file(&tmp);
        parsed
    }
}

fn ardvark_permissions() -> ArdvarkPermissions {
    let mut guard = match PROBE_CACHE.lock() {
        Ok(guard) => guard,
        Err(poisoned) => poisoned.into_inner(),
    };
    if let Some((at, value)) = *guard {
        if at.elapsed() < Duration::from_millis(800) {
            return value;
        }
    }
    let fresh = probe_ardvark_permissions();
    *guard = Some((Instant::now(), fresh));
    fresh
}

fn permissions_status_sync() -> PermissionsStatus {
    let probe = ardvark_permissions();
    let permissions = vec![
        PermissionEntry {
            id: "accessibility".to_string(),
            label: "Accessibility".to_string(),
            detail: "Allow Ardvark to control the mouse and keyboard.".to_string(),
            granted: probe.accessibility,
        },
        PermissionEntry {
            id: "inputMonitoring".to_string(),
            label: "Input Monitoring".to_string(),
            detail: "Allow Ardvark to read keyboard input.".to_string(),
            granted: probe.input_monitoring,
        },
    ];
    let all_granted = permissions.iter().all(|entry| entry.granted);
    PermissionsStatus {
        all_granted,
        permissions,
    }
}

fn open_permission_settings_sync(which: &str) -> Result<(), String> {
    match which {
        "accessibility" => open_target(
            "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility",
            false,
            "System Settings",
        ),
        "inputMonitoring" => open_target(
            "x-apple.systempreferences:com.apple.preference.security?Privacy_ListenEvent",
            false,
            "System Settings",
        ),
        other => Err(format!("Unknown permission: {}", other)),
    }
}

// ---- Tauri commands ----

#[tauri::command]
async fn roblox_status() -> Result<Status, String> {
    status()
}

#[tauri::command]
async fn sign_roblox() -> Result<SignResult, String> {
    sign_roblox_sync()
}

#[tauri::command]
async fn launch_ardvark() -> Result<LaunchResult, String> {
    launch_ardvark_sync()
}

#[tauri::command]
async fn permissions_status() -> Result<PermissionsStatus, String> {
    Ok(permissions_status_sync())
}

#[tauri::command]
async fn open_permission_settings(which: String) -> Result<(), String> {
    open_permission_settings_sync(&which)
}

fn print_json<T: Serialize>(value: &T) {
    println!(
        "{}",
        serde_json::to_string(value).unwrap_or_else(|_| "{}".to_string())
    );
}

fn main() {
    let args: Vec<String> = std::env::args().collect();

    if args.iter().any(|arg| arg == "--print-status") {
        match status() {
            Ok(value) => print_json(&value),
            Err(error) => {
                eprintln!("{}", error);
                std::process::exit(1);
            }
        }
        return;
    }

    if args.iter().any(|arg| arg == "--print-permissions") {
        print_json(&permissions_status_sync());
        return;
    }

    if args.iter().any(|arg| arg == "--print-ardvark") {
        print_json(&ardvark_info());
        return;
    }

    tauri::Builder::default()
        .invoke_handler(tauri::generate_handler![
            roblox_status,
            sign_roblox,
            launch_ardvark,
            permissions_status,
            open_permission_settings
        ])
        .run(tauri::generate_context!())
        .expect("error while running Ardvark Launcher");
}
