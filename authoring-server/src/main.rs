use rgbscript_authoring_server::{
    AppState, ConfigError, Limits, OpenAiGenerator, parse_sha256_hex, router,
    tls_server::{TlsServerLimits, load_tls_acceptor, serve_tls},
};
use std::{env, net::SocketAddr, path::Path, sync::Arc};

const MAX_SECRET_FILE_BYTES: u64 = 1024;

#[tokio::main]
async fn main() -> Result<(), Box<dyn std::error::Error + Send + Sync>> {
    let api_key = read_secret("OPENAI_API_KEY", "OPENAI_API_KEY_FILE")
        .map_err(|_| ConfigError::InvalidOpenAiKey)?;
    let token_digest = read_secret(
        "RGBSCRIPT_AUTHORING_TOKEN_SHA256",
        "RGBSCRIPT_AUTHORING_TOKEN_SHA256_FILE",
    )
    .map_err(|_| ConfigError::InvalidTokenDigest)
    .and_then(|value| parse_sha256_hex(&value))?;
    let bind_address: SocketAddr = env::var("RGBSCRIPT_BIND_ADDR")
        .unwrap_or_else(|_| "127.0.0.1:8787".to_owned())
        .parse()
        .map_err(|_| ConfigError::InvalidBindAddress)?;
    if !bind_address.ip().is_loopback()
        && env::var("RGBSCRIPT_ALLOW_NON_LOOPBACK").as_deref() != Ok("true")
    {
        return Err(ConfigError::NonLoopbackBindDenied.into());
    }

    let generator = Arc::new(OpenAiGenerator::new(&api_key)?);
    drop(api_key);
    let state = AppState::new(token_digest, generator, Limits::default())?;
    let listener = tokio::net::TcpListener::bind(bind_address).await?;
    let tls_certificate = env::var("RGBSCRIPT_TLS_CERT_FILE").ok();
    let tls_private_key = env::var("RGBSCRIPT_TLS_KEY_FILE").ok();
    match select_tls_identity(bind_address, tls_certificate, tls_private_key)? {
        Some((certificate, private_key)) => {
            let acceptor = load_tls_acceptor(Path::new(&certificate), Path::new(&private_key))?;
            serve_tls(
                listener,
                router(state),
                acceptor,
                TlsServerLimits::default(),
                shutdown_signal(),
            )
            .await?;
        }
        None => {
            axum::serve(listener, router(state))
                .with_graceful_shutdown(shutdown_signal())
                .await?;
        }
    }
    Ok(())
}

fn select_tls_identity(
    bind_address: SocketAddr,
    certificate: Option<String>,
    private_key: Option<String>,
) -> Result<Option<(String, String)>, ConfigError> {
    match (certificate, private_key) {
        (Some(certificate), Some(private_key)) => Ok(Some((certificate, private_key))),
        (None, None) if bind_address.ip().is_loopback() => Ok(None),
        _ => Err(ConfigError::TlsRequiredForNonLoopback),
    }
}

fn read_secret(value_name: &str, file_name: &str) -> Result<String, ()> {
    read_secret_sources(env::var(value_name).ok(), env::var(file_name).ok())
}

fn read_secret_sources(value: Option<String>, file: Option<String>) -> Result<String, ()> {
    match (value, file) {
        (Some(_), Some(_)) | (None, None) => Err(()),
        (Some(value), None) => Ok(value),
        (None, Some(path)) => {
            let metadata = std::fs::metadata(&path).map_err(|_| ())?;
            if !metadata.is_file() || metadata.len() > MAX_SECRET_FILE_BYTES {
                return Err(());
            }
            let value = std::fs::read_to_string(path).map_err(|_| ())?;
            Ok(value.trim_end_matches(['\r', '\n']).to_owned())
        }
    }
}

async fn shutdown_signal() {
    let control_c = async {
        tokio::signal::ctrl_c()
            .await
            .expect("install Ctrl-C handler");
    };

    #[cfg(unix)]
    let terminate = async {
        tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())
            .expect("install SIGTERM handler")
            .recv()
            .await;
    };

    #[cfg(not(unix))]
    let terminate = std::future::pending::<()>();

    tokio::select! {
        () = control_c => {},
        () = terminate => {},
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_one_bounded_secret_source_and_trims_only_line_endings() {
        assert_eq!(
            read_secret_sources(Some("direct-secret".to_owned()), None),
            Ok("direct-secret".to_owned())
        );
        assert!(read_secret_sources(None, None).is_err());
        assert!(read_secret_sources(Some("one".to_owned()), Some("two".to_owned())).is_err());

        let path =
            std::env::temp_dir().join(format!("rgbscript-authoring-secret-{}", std::process::id()));
        std::fs::write(&path, b"file-secret\r\n").unwrap();
        assert_eq!(
            read_secret_sources(None, Some(path.to_string_lossy().into_owned())),
            Ok("file-secret".to_owned())
        );
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn requires_a_complete_tls_identity_for_non_loopback() {
        let loopback: SocketAddr = "127.0.0.1:8787".parse().unwrap();
        let public: SocketAddr = "0.0.0.0:8443".parse().unwrap();
        assert_eq!(select_tls_identity(loopback, None, None).unwrap(), None);
        assert_eq!(
            select_tls_identity(
                public,
                Some("cert.pem".to_owned()),
                Some("key.pem".to_owned())
            )
            .unwrap(),
            Some(("cert.pem".to_owned(), "key.pem".to_owned()))
        );
        assert_eq!(
            select_tls_identity(public, None, None),
            Err(ConfigError::TlsRequiredForNonLoopback)
        );
        assert_eq!(
            select_tls_identity(loopback, Some("cert.pem".to_owned()), None),
            Err(ConfigError::TlsRequiredForNonLoopback)
        );
    }
}
