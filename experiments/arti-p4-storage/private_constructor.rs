#![cfg(all(windows, feature = "client"))]

use arti_client::{BootstrapBehavior, TorClient, config::TorClientConfigBuilder};
use tor_persist::{FsStateMgr, LockStatus, StateMgr};
use tor_rtmock::MockRuntime;

#[test]
fn offline_constructor_owns_state_and_keeps_cache_private() {
    let dir = tempfile::tempdir().unwrap();
    let state = dir.path().join("arti-state");
    let cache = dir.path().join("arti-cache");
    let config = TorClientConfigBuilder::from_directories(&state, &cache)
        .build().unwrap();
    let client = TorClient::with_runtime(MockRuntime::new())
        .config(config)
        .bootstrap_behavior(BootstrapBehavior::Manual)
        .create_unbootstrapped().unwrap();
    assert!(!cache.try_exists().unwrap());
    let observer = FsStateMgr::from_path_and_mistrust(&state, &fs_mistrust::Mistrust::new()).unwrap();
    assert!(matches!(observer.try_lock().unwrap(), LockStatus::NoLock));
    drop(client);
    assert!(matches!(observer.try_lock().unwrap(), LockStatus::NewlyAcquired));
}
