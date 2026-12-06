#![no_std]
// Compiled as a library against the actual ESP-IDF device profile, expecting
// E0061 at the final line. No ID is installed and no file is opened.
use arti_client::{TorClient, config::TorClientConfigBuilder};
use tor_rtcompat::tokio::OfflineRuntime;

pub fn attempt_unix_policy(runtime: OfflineRuntime) {
    let mut hosted = TorClientConfigBuilder::default();
    hosted.storage().permissions().trust_user(123u32).trust_group(456u32);
    let _ = TorClient::create_device_offline(runtime, &hosted);
}
