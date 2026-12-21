// the window only, no console on Windows
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

fn main() {
    nebula_app::run()
}
