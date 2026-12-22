//! Unreal Engine projects: where their engine is, the commands that run them, and what an agent has to know, since
//! most of such a game is in binary files only the engine writes. The editor's own MCP server (5.8 and newer) is a
//! connector like any other; the board's agents go without it, because it changes the project open in the editor.

use std::path::{Path, PathBuf};

use crate::gates::SHOTS;
use crate::harness::Connector;

/// What the engine writes for itself, never part of a commit
pub const GENERATED: &[&str] = &["Binaries", "Intermediate", "Saved", "DerivedDataCache", ".vs"];

/// The .uproject of a folder
pub fn project(dir: &Path) -> Option<PathBuf> {
    let mut found: Vec<PathBuf> = std::fs::read_dir(dir).ok()?.flatten().map(|e| e.path()).filter(|p| p.extension().is_some_and(|x| x.eq_ignore_ascii_case("uproject")) && p.is_file()).collect();
    found.sort();
    found.into_iter().next()
}

/// The connector of an open editor, by whatever name the person gave it
pub fn is_editor(c: &Connector) -> bool {
    [&c.id, &c.name].iter().any(|n| n.to_lowercase().contains("unreal"))
}

/// The engine a project says it is for: a version, or the id of one built from its source
fn wanted(project: &Path) -> String {
    let text = std::fs::read_to_string(project).unwrap_or_default();
    let v: serde_json::Value = serde_json::from_str(text.trim_start_matches('\u{feff}')).unwrap_or_default();
    v["EngineAssociation"].as_str().unwrap_or_default().to_string()
}

/// The engine's name, for who does not have it
pub fn named(project: &Path) -> String {
    format!("Unreal Engine {}", wanted(project)).trim().to_string()
}

/// Where that engine is on this machine
pub fn engine(project: &Path) -> Option<PathBuf> {
    let id = wanted(project);
    if id.is_empty() {
        return None;
    }
    installed(&id).map(PathBuf::from).filter(|d| d.join("Engine").is_dir())
}

#[cfg(windows)]
fn installed(id: &str) -> Option<String> {
    use windows_sys::Win32::System::Registry::{HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    registry(HKEY_CURRENT_USER, r"SOFTWARE\Epic Games\Unreal Engine\Builds", id).or_else(|| registry(HKEY_LOCAL_MACHINE, &format!(r"SOFTWARE\EpicGames\Unreal Engine\{id}"), "InstalledDirectory"))
}

/// Epic's launcher writes where engines are only in Windows' registry
#[cfg(not(windows))]
fn installed(_id: &str) -> Option<String> {
    None
}

#[cfg(windows)]
fn registry(root: windows_sys::Win32::System::Registry::HKEY, key: &str, name: &str) -> Option<String> {
    use windows_sys::Win32::System::Registry::{RegGetValueW, RRF_RT_REG_SZ};
    let wide = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
    let (key, name) = (wide(key), wide(name));
    let mut text = vec![0u16; 1024];
    let mut size = (text.len() * 2) as u32;
    // SAFETY: both names end in a zero, and `size` is that of `text` in bytes
    let r = unsafe { RegGetValueW(root, key.as_ptr(), name.as_ptr(), RRF_RT_REG_SZ, std::ptr::null_mut(), text.as_mut_ptr().cast(), &mut size) };
    (r == 0).then(|| String::from_utf16_lossy(&text[..(size as usize / 2).saturating_sub(1)])).filter(|s| !s.is_empty())
}

/// How a project is built, played by itself for ten seconds, and opened for the person, on Windows (cmd)
pub struct Commands {
    /// only of one with C++ of its own
    pub build: Option<String>,
    pub playtest: String,
    pub play: String,
}

pub fn commands(root: &Path, project: &Path) -> Commands {
    let file = project.file_name().unwrap_or_default().to_string_lossy();
    let bin = |p: &str| format!("\"{}\\Engine\\{p}\"", root.to_string_lossy().trim_end_matches(['\\', '/']));
    let target = std::fs::read_dir(project.with_file_name("Source")).ok().and_then(|d| {
        let mut names: Vec<String> = d.flatten().filter_map(|e| e.file_name().to_string_lossy().strip_suffix("Editor.Target.cs").map(|n| format!("{n}Editor"))).collect();
        names.sort();
        names.into_iter().next()
    });
    Commands {
        build: target.map(|t| format!("{} {t} Win64 Development \"-Project=%CD%\\{file}\" -WaitMutex", bin(r"Build\BatchFiles\Build.bat"))),
        // drawn off the screen, a hundred frames; the engine only writes them in the project's own folder
        playtest: format!(
            "(if exist Saved\\Screenshots rd /s /q Saved\\Screenshots) & {} \"%CD%\\{file}\" -game -RenderOffscreen -windowed -ResX=1280 -ResY=720 -benchmark -fps=10 -seconds=10 -dumpmovie -unattended -nosplash -nosound -stdout && move /y Saved\\Screenshots\\WindowsEditor\\*.png \"{SHOTS}\" >nul",
            bin(r"Binaries\Win64\UnrealEditor-Cmd.exe")
        ),
        play: format!("{} \"%CD%\\{file}\" -game -windowed -ResX=1600 -ResY=900", bin(r"Binaries\Win64\UnrealEditor.exe")),
    }
}

/// Whether Visual Studio's C++ tools are here, which a project with C++ needs
pub fn has_compiler() -> bool {
    let sub = |d: PathBuf| std::fs::read_dir(d).into_iter().flatten().flatten().map(|e| e.path()).collect::<Vec<_>>();
    ["ProgramFiles", "ProgramFiles(x86)"]
        .iter()
        .filter_map(std::env::var_os)
        .flat_map(|p| sub(PathBuf::from(p).join("Microsoft Visual Studio")))
        .flat_map(sub)
        .any(|edition| edition.join(r"VC\Tools\MSVC").is_dir())
}

const EDITOR: &str = " This game is an Unreal Engine project. Its levels, Blueprints, materials and other assets (.uasset, .umap) are binary: never write or patch those files yourself. Change them through the open editor, with the tools of the Unreal connector: list_toolsets says what there is, describe_toolsets and describe_tools how each is used, call_tool uses it. When you do not have those tools or they do not answer, tell the user to open the project in the Unreal editor, run ModelContextProtocol.StartServer in its console, and turn the connector on in Settings > Connectors. Check first that the project open in the editor is the one in this folder. Work in small steps: after each one compile the Blueprints you touched, save what you changed, and look at it (capture the viewport, or play it in the editor and read Saved/Logs). Do not delete or rename an asset before you know what refers to it. Files of Config and Source are text and yours to edit; C++ needs Visual Studio's tools and the editor to load the new code. Never open a second editor on this project.";

const COPY: &str = " This game is an Unreal Engine project, and your folder is a copy of it: the editor the user may have open has the original, so you have no tools for the editor and must not look for a way into it. Files of Config and Source are text and yours to edit. Assets (.uasset, .umap) are binary: never write or patch them yourself, make and change them with a Python script the engine runs without a window on your copy, and delete the script when it is done:";

/// What an agent is told of a project like this: one of the board works on a copy, without the editor
pub fn instructions(dir: &Path, board: bool) -> String {
    let Some(p) = project(dir) else { return String::new() };
    if !board {
        return EDITOR.to_string();
    }
    let root = engine(&p).map_or("<the engine's folder>".to_string(), |r| r.display().to_string());
    let file = p.file_name().unwrap_or_default().to_string_lossy().to_string();
    format!("{COPY} \"{root}\\Engine\\Binaries\\Win64\\UnrealEditor-Cmd.exe\" \"<your folder>\\{file}\" -run=pythonscript -script=\"<your folder>\\<script>.py\" -EnablePlugins=PythonScriptPlugin -unattended -nullrhi -nosplash -stdout (whole paths, not relative ones). It ends with \"Success\" or lists its errors.")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_project_and_its_commands() {
        let d = tempfile::tempdir().unwrap();
        assert!(project(d.path()).is_none() && instructions(d.path(), false).is_empty());
        let file = d.path().join("My Game.uproject");
        std::fs::write(&file, "\u{feff}{\"EngineAssociation\": \"5.9\"}").unwrap();
        assert_eq!(project(d.path()), Some(file.clone()));
        assert_eq!(wanted(&file), "5.9");
        let c = commands(Path::new(r"C:\Epic Games\UE_5.9"), &file);
        assert!(c.build.is_none(), "only Blueprints: nothing to build");
        assert!(c.playtest.contains(r#""C:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "%CD%\My Game.uproject" -game"#), "{}", c.playtest);
        assert!(c.playtest.ends_with("\"{shots}\" >nul"));
        std::fs::create_dir(d.path().join("Source")).unwrap();
        for f in ["MyGame.Target.cs", "MyGameEditor.Target.cs"] {
            std::fs::write(d.path().join("Source").join(f), "").unwrap();
        }
        assert!(commands(Path::new("C:\\UE\\"), &file).build.unwrap().starts_with(r#""C:\UE\Engine\Build\BatchFiles\Build.bat" MyGameEditor Win64 Development"#));
        // who works in the open editor is told of its tools, who has a copy is told to leave it alone
        assert!(instructions(d.path(), false).contains("list_toolsets") && !instructions(d.path(), true).contains("list_toolsets"));
        assert!(instructions(d.path(), true).contains("-run=pythonscript"));
    }

    #[test]
    fn the_editors_connector() {
        let c = |id: &str, name: &str| Connector { id: id.into(), name: name.into(), ..Default::default() };
        assert!(is_editor(&c("unreal", "Unreal")) && is_editor(&c("epic", "My Unreal editor")) && !is_editor(&c("tripo", "Tripo")));
    }
}
