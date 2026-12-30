// @limnixz
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::OnceLock;
use tauri::{
    AppHandle, Emitter, Manager, Wry,
    image::Image,
    menu::{CheckMenuItem, IsMenuItem, Menu, MenuEvent, MenuItem, MenuItemKind, PredefinedMenuItem},
    tray::{TrayIcon, TrayIconBuilder},
};


pub static overlayHidden: AtomicBool = AtomicBool::new(false);
static TRAY: OnceLock<TrayIcon<Wry>> = OnceLock::new();

const showDevtools: bool = true;

enum Entry {
    Action(&'static str, &'static str),
    Check(&'static str, &'static str, bool),
    Separator,
}

use Entry::{Action, Check, Separator};

const trayMenu: &[Entry] = &[
    Check("overlay", "Show Ardvark", true),
    Action("devtools", "Open DevTools"),
    Separator,
    Action("quit", "Quit Ardvark"),
];

fn handle(app: &AppHandle, menu: &Menu<Wry>, id: &str) {
    match id {
        "overlay" => {
            if let Some(MenuItemKind::Check(item)) = menu.get(id) {
                overlayHidden.store(!item.is_checked().unwrap_or(true), Ordering::Relaxed);
            }
        }
        "devtools" => {
            if let Some(window) = app.webview_windows().into_values().next() {
                window.open_devtools();
            }
        }
        "quit" => app.exit(0),
        other => {
            let _ = app.emit("noxium-tray", other);
        }
    }
}

pub fn setup(app: &tauri::App) -> tauri::Result<()> {
    let handle = app.handle();
    let menu = Menu::new(handle)?;

    for entry in trayMenu {
        if matches!(entry, Action("devtools", _)) && !showDevtools {
            continue;
        }
        let item: Box<dyn IsMenuItem<Wry>> = match entry {
            Action(id, label) => Box::new(MenuItem::with_id(handle, *id, *label, true, None::<&str>)?),
            Check(id, label, checked) => {
                Box::new(CheckMenuItem::with_id(handle, *id, *label, true, *checked, None::<&str>)?)
            }
            Separator => Box::new(PredefinedMenuItem::separator(handle)?),
        };
        menu.append(item.as_ref())?;
    }

    let events = menu.clone();
    let tray = TrayIconBuilder::with_id("ardvark")
        .tooltip("Ardvark")
        .title("Ardvark")
        .menu(&menu)
        .show_menu_on_left_click(true)
        .icon_templated(Image::from_bytes(include_bytes!("../../src/assets/media/tray-icon.png"))?)
        .on_menu_event(move |app: &AppHandle, event: MenuEvent| handle_event(app, &events, event));

    let icon = tray.build(handle)?;
    let _ = TRAY.set(icon);
    Ok(())
}

fn handle_event(app: &AppHandle, menu: &Menu<Wry>, event: MenuEvent) {
    handle(app, menu, event.id().as_ref());
}
