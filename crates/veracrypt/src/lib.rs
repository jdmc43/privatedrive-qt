//! # VeraCrypt volumes, in-process
//!
//! Opens VeraCrypt containers with a password and reads and writes their
//! decrypted contents by offset, without VeraCrypt, FUSE or a mount: the
//! decrypted bytes exist only in the calling process's memory. A
//! filesystem library reads the volume through [`Volume::io`].
//!
//! Implemented from VeraCrypt's published volume format, with RustCrypto's
//! ciphers and hashes (every one VeraCrypt 1.26 offers) and its own XTS,
//! checked against NIST's XTS vectors and against containers VeraCrypt
//! made. Pure Rust, the same on every platform.

pub mod algorithms;
mod create;
mod header;
mod volume;
mod xts;

pub use algorithms::{encryption, Cipher, Encryption, KeyHash, ENCRYPTIONS, KEY_HASHES};
pub use create::{create, CreateOptions, Filesystem, MIN_SIZE};
pub use header::{Header, MAX_PASSWORD};
pub use volume::{BlockSource, Error, OpenOptions, Volume, VolumeIo};

/// VeraCrypt's XTS data unit: a 512-byte sector.
pub const SECTOR: usize = 512;
