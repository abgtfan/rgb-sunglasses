use rgbscript_authoring_server::{
    AppState, ConfigError, Limits, OpenAiGenerator, parse_sha256_hex, router,
};
use std::{env, net::SocketAddr, sync::Arc};

const MAX_SECRET_FILE_BYTES: u64 = 1024;

#[tokio::main]
async fn main() -> Result<(), Box<dyn std::error::Error>> {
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
    axum::serve(listener, router(state))
        .with_graceful_shutdown(shutdown_signal())
        .await?;
    Ok(())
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
}
