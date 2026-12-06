//! Full constructor exercise for the explicitly volatile offline profile.
use arti_client::{ErrorKind, HasKind, TorClient};
use std::ffi::CStr;
use std::io;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use tor_persist::{DeviceStateMgr, LockStatus, StateMgr};
use tor_rtcompat::{NetStreamProvider, ToplevelBlockOn, UdpProvider, tokio::OfflineRuntime};

fn check(result: bool, message: &'static str) -> io::Result<()> {
    if result { Ok(()) } else { Err(io::Error::other(message)) }
}

fn offline_rejection<T>(result: Result<T, arti_client::Error>) -> bool {
    result.err().is_some_and(|e| e.kind() == ErrorKind::BadApiUsage
        && e.to_string().contains("offline device"))
}

fn exercise() -> io::Result<()> {
    // SAFETY: sqlite3_vfs_find(NULL) initializes SQLite and returns its registered
    // default VFS. Our harness never unregisters it while this probe is running.
    let vfs = unsafe { libsqlite3_sys::sqlite3_vfs_find(std::ptr::null()) };
    let correct_vfs = !vfs.is_null() && unsafe { CStr::from_ptr((*vfs).zName) == c"lab-memory-only" };
    check(correct_vfs, "memory-only SQLite VFS missing")?;

    let runtime = OfflineRuntime::create()?;
    let observer = DeviceStateMgr::open();
    let client = TorClient::create_device_offline(runtime.clone()).map_err(io::Error::other)?;
    check(matches!(observer.try_lock().map_err(io::Error::other)?, LockStatus::NoLock),
          "constructed client did not keep namespace ownership")?;
    let contender = TorClient::create_device_offline(runtime.clone());
    check(contender.err().is_some_and(|error| error.kind() == ErrorKind::LocalResourceAlreadyInUse),
          "competing constructor did not report the active owner")?;
    const KEY: &str = "offline-probe";
    check(observer.store(KEY, &0_u32).is_err(), "observer wrote without ownership")?;
    #[cfg(all(windows, test))]
    {
        use arti_client::config::{Reconfigure, TorClientConfigBuilder};
        let root = tempfile::tempdir()?;
        let cache = root.path().join("unopened-cache");
        let state = root.path().join("outside").join("..").join("unopened-state");
        let hosted = TorClientConfigBuilder::from_directories(&state, &cache)
            .build().map_err(io::Error::other)?;
        let attempt = TorClient::with_runtime(runtime.clone())
            .config(hosted.clone())
            .create_unbootstrapped();
        check(offline_rejection(attempt), "device profile accepted hosted storage policy")?;
        check(offline_rejection(client.reconfigure(&hosted, Reconfigure::AllOrNothing)),
              "device profile accepted hosted reconfiguration")?;
        check(root.path().read_dir()?.next().is_none(), "device profile accessed a hosted path")?;
    }
    let loopback = IpAddr::V4(Ipv4Addr::LOCALHOST);
    runtime.block_on(async {
        check(offline_rejection(client.bootstrap().await), "bootstrap accepted")?;
        check(offline_rejection(client.connect(("example.invalid", 443)).await), "stream accepted")?;
        check(offline_rejection(client.resolve("example.invalid").await), "DNS accepted")?;
        check(offline_rejection(client.resolve_ptr(loopback).await), "reverse DNS accepted")?;
        check(runtime.denied_operations() == 0, "client called transport before rejection")?;

        // Independent positive control for the observation mechanism. Neither
        // provider owns an OS socket or has a delegate to the underlying driver.
        let addr = SocketAddr::new(loopback, 1);
        let tcp = NetStreamProvider::connect(&runtime, &addr, &Default::default()).await;
        check(tcp.err().is_some_and(|e| e.kind() == io::ErrorKind::PermissionDenied),
              "offline TCP boundary did not deny connect")?;
        let udp = UdpProvider::bind(&runtime, &addr).await;
        check(udp.err().is_some_and(|e| e.kind() == io::ErrorKind::PermissionDenied),
              "offline UDP boundary did not deny bind")?;
        check(runtime.denied_operations() == 2, "transport denial counter mismatch")
    })?;
    drop(client);
    check(matches!(observer.try_lock().map_err(io::Error::other)?, LockStatus::NewlyAcquired),
          "client did not release namespace")?;
    observer.store(KEY, &25_u32).map_err(io::Error::other)?;
    let reader = DeviceStateMgr::open();
    check(reader.load::<u32>(KEY).map_err(io::Error::other)? == Some(25),
          "independent reader did not see committed RAM state")?;
    observer.unlock().map_err(io::Error::other)
}

#[unsafe(no_mangle)]
pub extern "C" fn arti_runtime_probe() -> i32 {
    match exercise() {
        Ok(()) => 0,
        Err(error) => {
            eprintln!("offline device constructor failed: {error}");
            1
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn constructor_owns_state_uses_private_vfs_and_denies_network() {
        super::exercise().unwrap();
    }
}
