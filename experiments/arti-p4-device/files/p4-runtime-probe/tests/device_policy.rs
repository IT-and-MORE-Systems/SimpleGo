#![cfg(all(windows, feature = "device-offline"))]

use arti_client::{ErrorKind, HasKind, TorClient, config::{CfgPath, TorClientConfigBuilder}};
use tor_rtcompat::tokio::OfflineRuntime;

#[test]
fn rejects_hosted_paths_permissions_and_inert_keystore() {
    let runtime = OfflineRuntime::create().unwrap();
    let mut hosted = TorClientConfigBuilder::default();
    hosted.storage()
        .state_dir(CfgPath::new("${HOME}/state".to_owned()))
        .cache_dir(CfgPath::new_literal("../external-cache"));
    hosted.storage().permissions().ignore_environment();
    let builder = TorClient::with_runtime(runtime).config(hosted.build().unwrap());
    let err = builder.create_unbootstrapped().err().expect("hosted configuration accepted");
    assert_eq!(err.kind(), ErrorKind::BadApiUsage);
    assert!(err.to_string().contains("offline device"));
    let err = builder.create_inert().err().expect("hosted keystore construction accepted");
    assert_eq!(err.kind(), ErrorKind::BadApiUsage);
    assert!(err.to_string().contains("hosted keystore"));
}
