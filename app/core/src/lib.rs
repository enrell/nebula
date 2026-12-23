//! nebula's core: the harness that drives opencode servers for the examiner's agents, the case catalog, playbooks,
//! and the local server the agents (MCP) and a browser UI reach. The desktop app (src-tauri) embeds it.

pub mod automations;
pub mod board;
pub mod catalog;
pub mod childguard;
pub mod antigravity;
pub mod claude;
pub mod engine;
pub mod term;
pub mod cli;
pub mod env;
pub mod fs;
pub mod gates;
pub mod git;
pub mod harness;
pub mod history;
pub mod mcp;
pub mod media;
pub mod opencode;
mod orphan;
pub mod playbooks;
pub mod state;
pub mod timeline;
pub mod unreal;
pub mod web;

pub use harness::Hub;
