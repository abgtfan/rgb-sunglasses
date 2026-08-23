use axum::Router;
use hyper::server::conn::http1;
use hyper_util::{
    rt::{TokioIo, TokioTimer},
    service::TowerToHyperService,
};
use rustls::{
    ServerConfig,
    pki_types::{CertificateDer, PrivateKeyDer, pem::PemObject},
};
use std::{future::Future, io, path::Path, sync::Arc, time::Duration};
use tokio::{net::TcpListener, sync::Semaphore, task::JoinSet, time::timeout};
use tokio_rustls::TlsAcceptor;

#[derive(Clone, Debug)]
pub struct TlsServerLimits {
    pub max_connections: usize,
    pub handshake_timeout: Duration,
    pub header_timeout: Duration,
    pub max_header_buffer_bytes: usize,
    pub max_headers: usize,
}

impl Default for TlsServerLimits {
    fn default() -> Self {
        Self {
            max_connections: 32,
            handshake_timeout: Duration::from_secs(5),
            header_timeout: Duration::from_secs(5),
            max_header_buffer_bytes: 16 * 1024,
            max_headers: 32,
        }
    }
}

pub fn load_tls_acceptor(
    certificate_path: &Path,
    private_key_path: &Path,
) -> Result<TlsAcceptor, Box<dyn std::error::Error + Send + Sync>> {
    let certificate_metadata = std::fs::symlink_metadata(certificate_path)?;
    let private_key_metadata = std::fs::symlink_metadata(private_key_path)?;
    if !certificate_metadata.is_file()
        || !private_key_metadata.is_file()
        || certificate_metadata.len() == 0
        || certificate_metadata.len() > 64 * 1024
        || private_key_metadata.len() == 0
        || private_key_metadata.len() > 16 * 1024
    {
        return Err(
            io::Error::new(io::ErrorKind::InvalidData, "invalid TLS identity files").into(),
        );
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if private_key_metadata.permissions().mode() & 0o077 != 0 {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "TLS private key must not be accessible by group or other",
            )
            .into());
        }
    }

    let certificates =
        CertificateDer::pem_file_iter(certificate_path)?.collect::<Result<Vec<_>, _>>()?;
    if certificates.is_empty() {
        return Err(
            io::Error::new(io::ErrorKind::InvalidData, "TLS certificate file is empty").into(),
        );
    }

    let private_key = PrivateKeyDer::from_pem_file(private_key_path)?;

    let mut config = ServerConfig::builder()
        .with_no_client_auth()
        .with_single_cert(certificates, private_key)?;
    config.alpn_protocols = vec![b"http/1.1".to_vec()];
    Ok(TlsAcceptor::from(Arc::new(config)))
}

pub async fn serve_tls(
    listener: TcpListener,
    app: Router,
    acceptor: TlsAcceptor,
    limits: TlsServerLimits,
    shutdown: impl Future<Output = ()>,
) -> Result<(), Box<dyn std::error::Error + Send + Sync>> {
    if limits.max_connections == 0
        || limits.handshake_timeout.is_zero()
        || limits.header_timeout.is_zero()
        || limits.max_header_buffer_bytes < 8192
        || limits.max_headers == 0
    {
        return Err(
            io::Error::new(io::ErrorKind::InvalidInput, "invalid TLS server limits").into(),
        );
    }

    let connection_slots = Arc::new(Semaphore::new(limits.max_connections));
    let mut connections = JoinSet::new();
    tokio::pin!(shutdown);

    loop {
        tokio::select! {
            _ = &mut shutdown => break,
            accepted = listener.accept() => {
                let (socket, _) = accepted?;
                let Ok(slot) = Arc::clone(&connection_slots).try_acquire_owned() else {
                    drop(socket);
                    continue;
                };
                let _ = socket.set_nodelay(true);
                let tls_acceptor = acceptor.clone();
                let service = app.clone();
                let connection_limits = limits.clone();
                connections.spawn(async move {
                    let _slot = slot;
                    let Ok(Ok(tls_stream)) = timeout(
                        connection_limits.handshake_timeout,
                        tls_acceptor.accept(socket),
                    ).await else {
                        return;
                    };

                    let mut http = http1::Builder::new();
                    http.keep_alive(false)
                        .timer(TokioTimer::new())
                        .header_read_timeout(connection_limits.header_timeout)
                        .max_buf_size(connection_limits.max_header_buffer_bytes)
                        .max_headers(connection_limits.max_headers);
                    let io = TokioIo::new(tls_stream);
                    let service = TowerToHyperService::new(service);
                    let _ = http.serve_connection(io, service).await;
                });
            }
        }

        while connections.try_join_next().is_some() {}
    }

    drop(listener);
    connections.abort_all();
    while connections.join_next().await.is_some() {}
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{
        AppState, GeneratedDraft, GenerationInput, Generator, GeneratorError, Limits, router,
    };
    use async_trait::async_trait;
    #[cfg(unix)]
    use std::os::unix::fs::PermissionsExt;
    use std::{
        fs,
        process::{self, Command, Stdio},
    };
    use tokio::{
        io::{AsyncReadExt, AsyncWriteExt},
        sync::oneshot,
    };

    struct UnusedGenerator;

    #[async_trait]
    impl Generator for UnusedGenerator {
        async fn generate(
            &self,
            _input: &GenerationInput,
        ) -> Result<GeneratedDraft, GeneratorError> {
            Err(GeneratorError::Unavailable)
        }
    }

    #[tokio::test]
    async fn serves_https_and_rejects_plain_http_before_routing() {
        let directory = std::env::temp_dir().join(format!("rgbscript-tls-{}", process::id()));
        let _ = fs::remove_dir_all(&directory);
        fs::create_dir(&directory).unwrap();
        let cert_path = directory.join("cert.pem");
        let key_path = directory.join("key.pem");
        let generated = Command::new("openssl")
            .args([
                "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            ])
            .arg("-subj")
            .arg("/CN=localhost")
            .arg("-addext")
            .arg("subjectAltName=DNS:localhost,IP:127.0.0.1")
            .arg("-keyout")
            .arg(&key_path)
            .arg("-out")
            .arg(&cert_path)
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status()
            .expect("openssl must be available for the TLS integration test");
        assert!(
            generated.success(),
            "openssl failed to create a test identity"
        );
        #[cfg(unix)]
        fs::set_permissions(&key_path, fs::Permissions::from_mode(0o600)).unwrap();

        let acceptor = load_tls_acceptor(&cert_path, &key_path).unwrap();
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        let state = AppState::new([0; 32], Arc::new(UnusedGenerator), Limits::default()).unwrap();
        let (shutdown_tx, shutdown_rx) = oneshot::channel();
        let server = tokio::spawn(serve_tls(
            listener,
            router(state),
            acceptor,
            TlsServerLimits {
                handshake_timeout: Duration::from_millis(100),
                ..TlsServerLimits::default()
            },
            async move {
                let _ = shutdown_rx.await;
            },
        ));

        let client = reqwest::Client::builder()
            .danger_accept_invalid_certs(true)
            .https_only(true)
            .build()
            .unwrap();
        let response = client
            .get(format!("https://{address}/readyz"))
            .send()
            .await
            .unwrap();
        assert_eq!(response.status(), reqwest::StatusCode::OK);
        assert!(response.text().await.unwrap().contains("\"ready\":true"));

        let mut plain = tokio::net::TcpStream::connect(address).await.unwrap();
        plain
            .write_all(b"GET /readyz HTTP/1.1\r\nHost: localhost\r\n\r\n")
            .await
            .unwrap();
        let mut bytes = [0_u8; 16];
        let received = timeout(Duration::from_secs(1), plain.read(&mut bytes))
            .await
            .expect("plain HTTP connection did not close after TLS timeout")
            .unwrap_or(0);
        assert!(!bytes[..received].starts_with(b"HTTP/"));

        shutdown_tx.send(()).unwrap();
        server.await.unwrap().unwrap();
        fs::remove_dir_all(directory).unwrap();
    }
}
