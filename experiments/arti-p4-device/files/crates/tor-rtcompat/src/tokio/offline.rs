use super::Handle;
use crate::traits::{NetStreamProvider, StreamOps, TlsAcceptorSettings, TlsConnector, TlsProvider, UdpProvider};
use crate::{CompoundRuntime, RealCoarseTimeProvider, tls::UnimplementedTls};
use async_trait::async_trait;
use std::io::{self, ErrorKind};
use std::net::SocketAddr;
use std::sync::{Arc, atomic::{AtomicUsize, Ordering}};

/// Tokio scheduler and timers with no I/O driver or transport capability.
#[derive(Clone)]
pub struct OfflineRuntime {
    inner: Inner,
    denied: Denial,
}

type Inner = CompoundRuntime<Handle, Handle, RealCoarseTimeProvider, Denial, Denial, Denial, Denial>;

impl OfflineRuntime {
    /// Create a timer-only executor. No socket-backed Tokio reactor is enabled.
    pub fn create() -> io::Result<Self> {
        let executor = tokio_crate::runtime::Builder::new_multi_thread()
            .worker_threads(1)
            .enable_time()
            .build()?;
        let executor = async_executors::TokioTp::try_from(executor)
            .map_err(|_| io::Error::other("expected multi-thread Tokio scheduler"))?;
        let tasks = Handle::from(executor);
        let denied = Denial::default();
        Ok(Self {
            inner: CompoundRuntime::new(
                tasks.clone(), tasks, RealCoarseTimeProvider::new(),
                denied.clone(), denied.clone(), denied.clone(), denied.clone(),
            ),
            denied,
        })
    }

    /// Requests refused by the transport boundary of this runtime, including clones.
    pub fn denied_operations(&self) -> usize {
        self.denied.0.load(Ordering::Relaxed)
    }
}

crate::opaque::implement_opaque_runtime! { OfflineRuntime { inner: Inner } }

/// Concrete provider with no handle or delegate to the underlying operating system.
#[derive(Clone, Default)]
pub struct Denial(Arc<AtomicUsize>);

impl Denial {
    fn reject<T>(&self) -> io::Result<T> {
        self.0.fetch_add(1, Ordering::Relaxed);
        Err(io::Error::new(ErrorKind::PermissionDenied, "offline constructor laboratory"))
    }
}

macro_rules! deny_streams {
    ($addr:ty) => {
        #[async_trait]
        impl NetStreamProvider<$addr> for Denial
        {
            type ConnectOptions = <Handle as NetStreamProvider<$addr>>::ConnectOptions;
            type ListenOptions = <Handle as NetStreamProvider<$addr>>::ListenOptions;
            type Stream = <Handle as NetStreamProvider<$addr>>::Stream;
            type Listener = <Handle as NetStreamProvider<$addr>>::Listener;

            async fn connect(&self, _: &$addr, _: &Self::ConnectOptions) -> io::Result<Self::Stream> {
                self.reject()
            }

            async fn listen(&self, _: &$addr, _: &Self::ListenOptions) -> io::Result<Self::Listener> {
                self.reject()
            }
        }
    };
}
deny_streams!(SocketAddr);
deny_streams!(tor_general_addr::unix::SocketAddr);

#[async_trait]
impl UdpProvider for Denial {
    type UdpSocket = <Handle as UdpProvider>::UdpSocket;

    async fn bind(&self, _: &SocketAddr) -> io::Result<Self::UdpSocket> {
        self.reject()
    }
}

#[async_trait]
impl<S: Send + 'static> TlsConnector<S> for Denial {
    type Conn = UnimplementedTls;

    async fn negotiate_unvalidated(&self, _: S, _: &str) -> io::Result<Self::Conn> {
        self.reject()
    }
}

impl<S: StreamOps + Send + 'static> TlsProvider<S> for Denial {
    type TlsStream = UnimplementedTls;
    type TlsServerStream = UnimplementedTls;
    type Connector = Denial;
    type Acceptor = Denial;

    fn tls_connector(&self) -> Self::Connector {
        self.clone()
    }
    fn tls_acceptor(&self, _: TlsAcceptorSettings) -> io::Result<Self::Acceptor> {
        self.reject()
    }
    fn supports_keying_material_export(&self) -> bool {
        false
    }
}
