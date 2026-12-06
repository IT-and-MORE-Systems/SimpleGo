//! Focused Windows integration check of the new owner/cache workload.
use arti_client::TorClient;
use std::sync::atomic::{AtomicUsize, Ordering};
use tor_persist::{DeviceStateMgr, LockStatus, StateMgr};
use tor_rtcompat::tokio::OfflineRuntime;

#[test]
fn active_owner_replaces_state_and_rolls_back_private_cache() {
    static PEAKS: AtomicUsize = AtomicUsize::new(0);
    let runtime = OfflineRuntime::create().unwrap();
    let client = TorClient::create_device_offline(runtime).unwrap();
    let observer = DeviceStateMgr::open();
    assert!(matches!(observer.try_lock().unwrap(), LockStatus::NoLock));
    client.lab_workload(|| { PEAKS.fetch_add(1, Ordering::Relaxed); }).unwrap();
    assert_eq!(PEAKS.load(Ordering::Relaxed), 1);
    assert_eq!(observer.load::<String>("lab-second").unwrap().unwrap(), "b".repeat(8192));
    drop(client);
    assert!(matches!(observer.try_lock().unwrap(), LockStatus::NewlyAcquired));
}
