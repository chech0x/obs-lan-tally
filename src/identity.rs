//! Per-user listener identity. The public DNS label and private key are independent.
use crate::random_key;
use serde::{Deserialize, Serialize};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read},
    path::{Path, PathBuf},
};

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Identity {
    pub(crate) key: String,
    pub(crate) label: String,
}
impl Identity {
    pub(crate) fn fresh() -> io::Result<Self> {
        Ok(Self { key: random_key()?, label: random_key()?[..16].to_owned() })
    }
    fn valid(&self) -> bool {
        fn hex(s: &str, len: usize) -> bool {
            s.len() == len && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        }
        hex(&self.key, 32) && hex(&self.label, 16)
    }
}

#[derive(Clone)]
pub(crate) struct Store(PathBuf);

impl Store {
    pub(crate) fn for_user() -> io::Result<Option<Self>> {
        let base = if cfg!(target_os = "windows") {
            std::env::var_os("LOCALAPPDATA").map(PathBuf::from)
        } else if cfg!(target_os = "macos") {
            std::env::var_os("HOME").map(|home| PathBuf::from(home).join("Library/Application Support"))
        } else {
            return Ok(None);
        };
        let base = base.filter(|p| p.is_absolute())
            .ok_or_else(|| io::Error::other("Tally user configuration folder unavailable"))?;
        Ok(Some(Self(base.join("OBS LAN Tally"))))
    }

    pub(crate) fn initialize(&self) -> io::Result<Identity> {
        let _lock = self.lock(true)?;
        match self.read() {
            Err(error) if error.kind() == io::ErrorKind::NotFound => {
                let identity = Identity::fresh()?;
                self.write(&identity)?;
                Ok(identity)
            }
            identity => identity,
        }
    }

    // Run publication under the same lock as the atomic update, so another
    // observer cannot read an older value and publish it after a local rotation.
    pub(crate) fn rotate(&self, publish: impl FnOnce(Identity)) -> io::Result<()> {
        let _lock = self.lock(true)?;
        let mut identity = self.read()?;
        identity.key = random_key()?;
        self.write(&identity)?;
        publish(identity);
        Ok(())
    }

    pub(crate) fn poll(&self, publish: impl FnOnce(Identity)) {
        if let Ok(_lock) = self.lock(false) {
            if let Ok(identity) = self.read() {
                publish(identity);
            }
        }
    }

    fn path(&self) -> PathBuf { self.0.join("listener-identity-v1.json") }

    fn lock(&self, blocking: bool) -> io::Result<File> {
        if blocking {
            let mut dir = fs::DirBuilder::new();
            #[cfg(unix)]
            {
                use std::os::unix::fs::DirBuilderExt;
                dir.mode(0o700);
            }
            match dir.create(&self.0) {
                Ok(()) => (),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => (),
                Err(e) => return Err(e),
            }
        }
        private_metadata(&self.0, true)?;
        let path = self.0.join("identity.lock");
        match private_metadata(&path, false) {
            Ok(()) => (),
            Err(e) if e.kind() == io::ErrorKind::NotFound && blocking => (),
            Err(e) => return Err(e),
        }
        let lock = private_file().read(true).write(true).create(blocking).open(&path)?;
        private_metadata(&path, false)?;
        if blocking {
            lock.lock()?;
        } else {
            lock.try_lock().map_err(|_| io::Error::other("Tally identity busy"))?;
        }
        Ok(lock)
    }

    fn read(&self) -> io::Result<Identity> {
        let path = self.path();
        private_metadata(&path, false)?;
        let mut bytes = Vec::new();
        File::open(path)?.take(257).read_to_end(&mut bytes)?;
        let identity: Identity = serde_json::from_slice(&bytes)
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "Invalid Tally identity"))?;
        if bytes.len() > 256 || !identity.valid() {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "Invalid Tally identity"));
        }
        Ok(identity)
    }

    fn write(&self, identity: &Identity) -> io::Result<()> {
        let path = self.0.join(format!(".identity-{}.tmp", random_key()?));
        let mut file = private_file().write(true).create_new(true).open(&path)?;
        let result = (|| {
            serde_json::to_writer(&mut file, identity).map_err(io::Error::other)?;
            file.sync_all()?;
            drop(file);
            fs::rename(&path, self.path())
        })();
        if result.is_err() {
            let _ = fs::remove_file(&path);
        }
        result
    }

    #[cfg(test)]
    pub(crate) fn fixture(path: PathBuf) -> Self { Self(path) }
}

fn private_file() -> OpenOptions {
    #[allow(unused_mut)]
    let mut opts = OpenOptions::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
    }
    opts
}

fn private_metadata(path: &Path, directory: bool) -> io::Result<()> {
    let meta = fs::symlink_metadata(path)?;
    let correct_type = if directory { meta.is_dir() } else { meta.is_file() };
    if !correct_type || meta.file_type().is_symlink() {
        return Err(io::Error::new(io::ErrorKind::PermissionDenied, "Tally identity path is not private"));
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        unsafe extern "C" { fn geteuid() -> u32; }
        if meta.uid() != unsafe { geteuid() } || meta.mode() & 0o077 != 0 ||
            (!directory && meta.nlink() != 1)
        {
            return Err(io::Error::new(io::ErrorKind::PermissionDenied, "Tally identity path is not private"));
        }
    }
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        // Use the per-user LocalAppData ACL; never traverse a reparse point at
        // the identity directory or file (junctions included).
        if meta.file_attributes() & 0x400 != 0 {
            return Err(io::Error::new(io::ErrorKind::PermissionDenied, "Tally identity path is not private"));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn concurrent_initialization_and_process_reopen_keep_the_same_identity() {
        const CHILD: &str = "OBS_TALLY_IDENTITY_TEST_SUBPROCESS";
        if let Some(path) = std::env::var_os(CHILD) {
            let store = Store::fixture(path.into());
            let identity = store.initialize().unwrap();
            // Lock file and identity are opened afresh, in a separate process.
            fs::write(store.0.join("subprocess-copy"), [identity.key, identity.label].join(":")).unwrap();
            return;
        }
        let path = std::env::temp_dir().join(format!("tally-test-{}", random_key().unwrap()));
        let store = Store::fixture(path.clone());
        let first = store.clone();
        let a = std::thread::spawn(move || first.initialize().unwrap());
        let b = store.initialize().unwrap();
        let a = a.join().unwrap();
        assert_eq!(a.key, b.key);
        assert_eq!(a.label, b.label);
        assert!(std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "identity::tests::concurrent_initialization_and_process_reopen_keep_the_same_identity"])
            .env(CHILD, &path).status().unwrap().success());
        assert_eq!(fs::read_to_string(path.join("subprocess-copy")).unwrap(), format!("{}:{}", b.key, b.label));
        let mut rotated = None;
        store.rotate(|id| rotated = Some(id)).unwrap();
        let rotated = rotated.unwrap();
        assert_ne!(rotated.key, b.key);
        assert_eq!(rotated.label, b.label);
        assert_eq!(store.initialize().unwrap().key, rotated.key);
        fs::remove_dir_all(path).unwrap();
    }
}
