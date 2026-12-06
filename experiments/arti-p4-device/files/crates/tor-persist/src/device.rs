//! Path-free volatile state for the offline constructor laboratory.
#![forbid(unsafe_code)]

use crate::err::{Action, Resource};
use crate::{Error, ErrorSource, LockStatus, Result, StateMgr};
use serde::Serialize;
use serde::de::{DeserializeOwned, IgnoredAny};
use std::fmt;
use std::io::{self, Write};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, LazyLock, Mutex, MutexGuard, TryLockError, Weak};

/// Bounds on committed key and serialized value bytes, independent of allocator overhead.
const MAX_KEY: usize = 64;
const MAX_OBJECT: usize = 16 * 1024;
const MAX_TOTAL: usize = 64 * 1024;
const MAX_KEYS: usize = 64;

/// Arti adapter for a single volatile device namespace.
///
/// Independent opens share data and compete for ownership. A clone shares the
/// original owner's capability, including when retained by an Arti storage handle.
/// Ownership coordinates cooperating tasks in one firmware address space.
#[derive(Clone)]
pub struct DeviceStateMgr(RamSession);

impl fmt::Debug for DeviceStateMgr {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("DeviceStateMgr").finish_non_exhaustive()
    }
}

impl DeviceStateMgr {
    /// Open an independent owner of the lifetime-of-firmware RAM namespace.
    pub fn open() -> Self {
        static NAMESPACE: LazyLock<Arc<Mutex<Namespace>>> = LazyLock::new(Default::default);
        Self(RamSession::open(Arc::clone(&NAMESPACE)))
    }

    /// Require exclusive ownership for the device constructor.
    pub fn acquire(&self) -> Result<()> {
        if self.try_lock()?.held() {
            Ok(())
        } else {
            Err(Error::new(
                ErrorSource::AlreadyLocked,
                Action::Locking,
                Resource::Manager,
            ))
        }
    }
}

/// Committed bytes and the capability held by the current writer. The weak
/// reference expires when the last manager/handle for that owner is dropped.
#[derive(Default)]
struct Namespace {
    owner: Weak<AtomicBool>,
    entries: Vec<(String, Vec<u8>)>,
}

/// Byte-level backend session. It does not interpret JSON or call user code.
#[derive(Clone)]
struct RamSession {
    namespace: Arc<Mutex<Namespace>>,
    /// Also records this owner's status for nonblocking queries while the namespace
    /// mutex is busy. Only claim and release may change it, under that mutex.
    token: Arc<AtomicBool>,
}

impl RamSession {
    fn open(namespace: Arc<Mutex<Namespace>>) -> Self {
        Self {
            namespace,
            token: Arc::new(AtomicBool::new(false)),
        }
    }

    fn state(&self) -> std::result::Result<MutexGuard<'_, Namespace>, ErrorSource> {
        self.namespace
            .lock()
            .map_err(|_| io::Error::other("poisoned device state").into())
    }

    fn owns(&self, state: &Namespace) -> bool {
        state.owner.ptr_eq(&Arc::downgrade(&self.token))
    }

    fn try_claim(&self) -> std::result::Result<LockStatus, ErrorSource> {
        let mut state = match self.namespace.try_lock() {
            Ok(state) => state,
            Err(TryLockError::WouldBlock) => {
                return Ok(if self.token.load(Ordering::Acquire) {
                    LockStatus::AlreadyHeld
                } else {
                    LockStatus::NoLock
                });
            }
            Err(TryLockError::Poisoned(_)) => {
                return Err(io::Error::other("poisoned device state").into());
            }
        };
        if self.owns(&state) {
            return Ok(LockStatus::AlreadyHeld);
        }
        if state.owner.strong_count() != 0 {
            return Ok(LockStatus::NoLock);
        }
        state.owner = Arc::downgrade(&self.token);
        self.token.store(true, Ordering::Release);
        Ok(LockStatus::NewlyAcquired)
    }

    fn release(&self) -> std::result::Result<(), ErrorSource> {
        let mut state = self.state()?;
        if self.owns(&state) {
            state.owner = Weak::new();
            self.token.store(false, Ordering::Release);
        }
        Ok(())
    }

    fn validate_key(key: &str) -> std::result::Result<(), ErrorSource> {
        if key.is_empty()
            || key.len() > MAX_KEY
            || !key
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-'))
        {
            return Err(
                io::Error::new(io::ErrorKind::InvalidInput, "invalid device state key").into(),
            );
        }
        Ok(())
    }

    /// Take a coherent snapshot. Deserialization runs outside the mutex.
    fn read(&self, key: &str) -> std::result::Result<Option<Vec<u8>>, ErrorSource> {
        Self::validate_key(key)?;
        let state = self.state()?;
        let Some((_, bytes)) = state.entries.iter().find(|(k, _)| k == key) else {
            return Ok(None);
        };
        if bytes.len() > MAX_OBJECT {
            return Err(
                io::Error::new(io::ErrorKind::InvalidData, "oversized device record").into(),
            );
        }
        let mut snapshot = Vec::new();
        snapshot
            .try_reserve_exact(bytes.len())
            .map_err(|_| io::Error::from(io::ErrorKind::OutOfMemory))?;
        snapshot.extend_from_slice(bytes);
        Ok(Some(snapshot))
    }

    /// Commit complete bytes. All fallible checks and allocations precede mutation.
    fn replace(&self, key: &str, bytes: Vec<u8>) -> std::result::Result<(), ErrorSource> {
        Self::validate_key(key)?;
        let mut state = self.state()?;
        if !self.owns(&state) {
            return Err(ErrorSource::NoLock);
        }
        let used_by_others: usize = state
            .entries
            .iter()
            .filter(|(k, _)| k != key)
            .map(|(k, v)| k.len() + v.len())
            .sum();
        if bytes.len() > MAX_OBJECT || used_by_others + key.len() + bytes.len() > MAX_TOTAL {
            return Err(
                io::Error::new(io::ErrorKind::StorageFull, "device state byte limit").into(),
            );
        }
        if let Some((_, old)) = state.entries.iter_mut().find(|(k, _)| k == key) {
            *old = bytes;
        } else {
            if state.entries.len() >= MAX_KEYS {
                return Err(
                    io::Error::new(io::ErrorKind::StorageFull, "device state key limit").into(),
                );
            }
            let mut owned_key = String::new();
            owned_key
                .try_reserve_exact(key.len())
                .map_err(|_| io::Error::from(io::ErrorKind::OutOfMemory))?;
            owned_key.push_str(key);
            state
                .entries
                .try_reserve(1)
                .map_err(|_| io::Error::from(io::ErrorKind::OutOfMemory))?;
            state.entries.push((owned_key, bytes));
        }
        Ok(())
    }
}

/// Bound staging memory even if a serializer supplies a single very large string.
#[derive(Default)]
struct Candidate {
    bytes: Vec<u8>,
    failed: Option<io::ErrorKind>,
}

impl Write for Candidate {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        if buf.len() > MAX_OBJECT - self.bytes.len() {
            self.failed = Some(io::ErrorKind::StorageFull);
        }
        if self.failed.is_none() && self.bytes.try_reserve(buf.len()).is_err() {
            self.failed = Some(io::ErrorKind::OutOfMemory);
        }
        if let Some(kind) = self.failed {
            return Err(kind.into());
        }
        self.bytes.extend_from_slice(buf);
        Ok(buf.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

impl StateMgr for DeviceStateMgr {
    fn load<D: DeserializeOwned>(&self, key: &str) -> Result<Option<D>> {
        let error = |e| Error::new(e, Action::Loading, Resource::Manager);
        let snapshot = self.0.read(key).map_err(error)?;
        snapshot
            .map(|bytes| serde_json::from_slice(&bytes))
            .transpose()
            .map_err(|e| error(e.into()))
    }

    fn store<S: Serialize>(&self, key: &str, val: &S) -> Result<()> {
        let error = |e| Error::new(e, Action::Storing, Resource::Manager);
        RamSession::validate_key(key).map_err(error)?;
        if !self.0.owns(&*self.0.state().map_err(error)?) {
            return Err(error(ErrorSource::NoLock));
        }
        let mut candidate = Candidate::default();
        let serialized = serde_json::to_writer(&mut candidate, val);
        if let Some(failure) = candidate.failed {
            return Err(error(io::Error::from(failure).into()));
        }
        serialized.map_err(|e| error(e.into()))?;
        serde_json::from_slice::<IgnoredAny>(&candidate.bytes).map_err(|e| error(e.into()))?;
        // A serializer may have released the lock. Recheck ownership under the publication mutex.
        self.0.replace(key, candidate.bytes).map_err(error)
    }

    fn can_store(&self) -> bool {
        self.0.state().is_ok_and(|state| self.0.owns(&state))
    }

    fn try_lock(&self) -> Result<LockStatus> {
        self.0
            .try_claim()
            .map_err(|e| Error::new(e, Action::Locking, Resource::Manager))
    }

    fn unlock(&self) -> Result<()> {
        self.0
            .release()
            .map_err(|e| Error::new(e, Action::Locking, Resource::Manager))
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    use serde::Serializer;
    use std::sync::Barrier;
    use std::thread;

    fn owners() -> (DeviceStateMgr, DeviceStateMgr) {
        let ns = Arc::default();
        (
            DeviceStateMgr(RamSession::open(Arc::clone(&ns))),
            DeviceStateMgr(RamSession::open(ns)),
        )
    }

    #[test]
    fn device_state_owner_handle_and_unlock() {
        let (first, second) = owners();
        assert!(!first.can_store());
        assert!(matches!(
            first.store("a", &1).unwrap_err().source(),
            ErrorSource::NoLock
        ));
        assert_eq!(first.try_lock().unwrap(), LockStatus::NewlyAcquired);
        assert_eq!(first.clone().try_lock().unwrap(), LockStatus::AlreadyHeld);
        let handle = first.clone().create_handle::<u32>("a");
        second.unlock().unwrap();
        assert!(first.can_store());
        assert_eq!(second.try_lock().unwrap(), LockStatus::NoLock);
        assert!(matches!(
            second.acquire().unwrap_err().source(),
            ErrorSource::AlreadyLocked
        ));
        handle.store(&23).unwrap();
        assert_eq!(second.load::<u32>("a").unwrap(), Some(23));

        first.clone().unlock().unwrap();
        assert!(!handle.can_store());
        assert!(handle.store(&42).is_err());
        second.acquire().unwrap();
        first.unlock().unwrap();
        assert!(second.can_store());
        second.unlock().unwrap();
        first.acquire().unwrap();
        drop(first);
        assert!(handle.can_store());
        assert_eq!(second.try_lock().unwrap(), LockStatus::NoLock);
        drop(handle);
        assert_eq!(second.try_lock().unwrap(), LockStatus::NewlyAcquired);
    }

    #[test]
    fn device_state_busy_namespace_reports_existing_ownership() {
        let (owner, observer) = owners();
        owner.acquire().unwrap();
        let clone = owner.clone();
        {
            let _guard = owner.0.state().unwrap();
            assert_eq!(clone.try_lock().unwrap(), LockStatus::AlreadyHeld);
            assert_eq!(observer.try_lock().unwrap(), LockStatus::NoLock);
        }
        clone.unlock().unwrap();
        {
            let _guard = observer.0.state().unwrap();
            assert_eq!(owner.try_lock().unwrap(), LockStatus::NoLock);
            assert_eq!(observer.try_lock().unwrap(), LockStatus::NoLock);
        }
        assert_eq!(observer.try_lock().unwrap(), LockStatus::NewlyAcquired);
        let _guard = observer.0.state().unwrap();
        assert_eq!(owner.try_lock().unwrap(), LockStatus::NoLock);
        assert_eq!(observer.try_lock().unwrap(), LockStatus::AlreadyHeld);
    }

    #[test]
    fn device_state_concurrent_claim() {
        let (a, b) = owners();
        let barrier = Barrier::new(2);
        thread::scope(|s| {
            let claim = |m: &DeviceStateMgr| {
                barrier.wait();
                let result = m.try_lock().unwrap();
                // Both owners remain live until both claims have completed.
                barrier.wait();
                result
            };
            let other = s.spawn(move || claim(&b));
            let one = claim(&a);
            let two = other.join().unwrap();
            assert!(matches!(
                (one, two),
                (LockStatus::NewlyAcquired, LockStatus::NoLock)
                    | (LockStatus::NoLock, LockStatus::NewlyAcquired)
            ));
        });
    }

    #[test]
    fn device_state_bounds_and_corruption() {
        let (m, _) = owners();
        m.acquire().unwrap();
        assert_eq!(m.load::<u32>("absent").unwrap(), None);
        m.store("original", &17).unwrap();
        for bad in [
            "",
            "../state",
            "/root",
            "a\\b",
            "$HOME",
            "~",
            "key.with.dot",
            &"x".repeat(MAX_KEY + 1),
        ] {
            assert!(m.store(bad, &1).is_err());
            assert!(m.load::<u32>(bad).is_err());
        }
        let huge = "z".repeat(MAX_OBJECT);
        let error = m.store("original", &huge).unwrap_err();
        assert!(
            matches!(error.source(),ErrorSource::IoError(e) if e.kind()==io::ErrorKind::StorageFull)
        );
        assert_eq!(m.load::<u32>("original").unwrap(), Some(17));

        // Include key bytes in the aggregate. Three maximum-size objects fit.
        let full = "x".repeat(MAX_OBJECT - 2);
        for key in ["a", "b", "c"] {
            m.store(key, &full).unwrap();
        }
        assert!(m.store("original", &full).is_err());
        assert_eq!(m.load::<u32>("original").unwrap(), Some(17));
        for n in 4..MAX_KEYS {
            m.store(&format!("k{n}"), &0).unwrap();
        }
        assert!(m.store("extra", &0).is_err());
        m.store("original", &18).unwrap();

        // Simulate malformed committed bytes at the byte-backend boundary.
        m.0.replace("original", b"{bad".to_vec()).unwrap();
        assert!(matches!(
            m.load::<u32>("original").unwrap_err().source(),
            ErrorSource::Serde(_)
        ));
        assert!(m.load::<u32>("extra").unwrap().is_none());
    }

    #[test]
    fn device_state_failed_serialization_is_atomic() {
        struct Fail;
        impl Serialize for Fail {
            fn serialize<S: Serializer>(&self, _: S) -> std::result::Result<S::Ok, S::Error> {
                Err(serde::ser::Error::custom("injected failure"))
            }
        }
        let (a, b) = owners();
        a.acquire().unwrap();
        a.store("record", &123).unwrap();
        assert!(matches!(
            a.store("record", &Fail).unwrap_err().source(),
            ErrorSource::Serde(_)
        ));

        // A transfer during user-defined serialization must not publish stale writes.
        struct Transfer<'a>(&'a DeviceStateMgr, &'a DeviceStateMgr);
        impl Serialize for Transfer<'_> {
            fn serialize<S: Serializer>(&self, s: S) -> std::result::Result<S::Ok, S::Error> {
                self.0.unlock().unwrap();
                self.1.acquire().unwrap();
                s.serialize_u32(88)
            }
        }
        assert!(matches!(
            a.store("record", &Transfer(&a, &b)).unwrap_err().source(),
            ErrorSource::NoLock
        ));
        assert_eq!(b.load::<u32>("record").unwrap(), Some(123));
    }
}
