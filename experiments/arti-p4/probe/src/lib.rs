use tor_rtcompat::{CoarseTimeProvider, RealCoarseTimeProvider};

#[unsafe(no_mangle)]
pub extern "C" fn arti_runtime_probe() -> i32 {
    let clock = RealCoarseTimeProvider::new();
    let before = clock.now_coarse();
    #[cfg(feature = "runtime")]
    {
        use tor_rtcompat::{SleepProvider, ToplevelBlockOn, tokio::TokioRustlsRuntime};

        let Ok(runtime) = TokioRustlsRuntime::create() else {
            return 1;
        };
        #[cfg(feature = "client")]
        {
            use arti_client::{BootstrapBehavior, TorClient};
            let result = TorClient::with_runtime(runtime.clone())
                .bootstrap_behavior(BootstrapBehavior::Manual)
                .create_unbootstrapped();
            if result.is_err() {
                return 2;
            }
        }
        runtime.block_on(async { runtime.sleep(std::time::Duration::from_millis(1)).await });
    }
    i32::from(clock.now_coarse() < before)
}
