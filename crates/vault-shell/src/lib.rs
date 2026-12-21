//! # The private terminal's shell
//!
//! bash and its tools as WebAssembly (WASIX), run inside PrivateDrive's own
//! process with an opened drive as their file system. They never need the
//! drive mounted, can't reach the network, and can't run anything but the
//! bundled tools: the WebAssembly sandbox is the boundary, on every
//! platform. Packages: scripts/privatedrive/fetch-wasm-tools.sh.

pub mod fs;
pub mod session;

pub use fs::VaultFs;
pub use session::{Session, Toolbox, PACKAGES};
