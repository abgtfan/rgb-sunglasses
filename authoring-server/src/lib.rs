mod prompt;
mod rgbscript;
pub mod tls_server;

use async_trait::async_trait;
use axum::{
    Router,
    body::Bytes,
    extract::{DefaultBodyLimit, Request, State, rejection::BytesRejection},
    http::{HeaderMap, HeaderValue, StatusCode, header},
    middleware::{self, Next},
    response::{IntoResponse, Response},
    routing::{get, post},
};
use prompt::{RGBSCRIPT_LANGUAGE_VERSION, RGBSCRIPT_MAX_SOURCE_BYTES, rgbscript_instructions};
use reqwest::redirect::Policy;
use rgbscript::compile as compile_rgbscript;
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::{
    collections::VecDeque,
    sync::Arc,
    time::{Duration, Instant},
};
use subtle::ConstantTimeEq;
use thiserror::Error;
use tokio::sync::{Mutex, Semaphore};
use tower_http::timeout::{RequestBodyTimeoutLayer, TimeoutLayer};

pub const OPENAI_MODEL: &str = "gpt-5.6-luna";
pub const API_CONTRACT_VERSION: &str = "1";
pub const MAX_PROMPT_BYTES: usize = 2048;
pub const MAX_REQUEST_ID_BYTES: usize = 64;
pub const MAX_SUMMARY_BYTES: usize = 512;
pub const MAX_HTTP_BODY_BYTES: usize = 8192;
const OPENAI_RESPONSES_URL: &str = "https://api.openai.com/v1/responses";

#[derive(Clone, Debug)]
pub struct Limits {
    pub max_requests_per_window: usize,
    pub rate_window: Duration,
    pub max_concurrent_requests: usize,
}

impl Default for Limits {
    fn default() -> Self {
        Self {
            max_requests_per_window: 10,
            rate_window: Duration::from_secs(60),
            max_concurrent_requests: 2,
        }
    }
}

#[derive(Clone)]
pub struct AppState {
    inner: Arc<AppStateInner>,
}

struct AppStateInner {
    authoring_token_sha256: [u8; 32],
    generator: Arc<dyn Generator>,
    rate_limiter: Mutex<RateWindow>,
    concurrency: Arc<Semaphore>,
}

impl AppState {
    pub fn new(
        authoring_token_sha256: [u8; 32],
        generator: Arc<dyn Generator>,
        limits: Limits,
    ) -> Result<Self, ConfigError> {
        if limits.max_requests_per_window == 0
            || limits.rate_window.is_zero()
            || limits.max_concurrent_requests == 0
        {
            return Err(ConfigError::InvalidLimit);
        }
        Ok(Self {
            inner: Arc::new(AppStateInner {
                authoring_token_sha256,
                generator,
                rate_limiter: Mutex::new(RateWindow::new(
                    limits.max_requests_per_window,
                    limits.rate_window,
                )),
                concurrency: Arc::new(Semaphore::new(limits.max_concurrent_requests)),
            }),
        })
    }
}

struct RateWindow {
    accepted: VecDeque<Instant>,
    max_requests: usize,
    window: Duration,
}

impl RateWindow {
    fn new(max_requests: usize, window: Duration) -> Self {
        Self {
            accepted: VecDeque::with_capacity(max_requests),
            max_requests,
            window,
        }
    }

    fn admit(&mut self, now: Instant) -> bool {
        while self
            .accepted
            .front()
            .is_some_and(|accepted| now.saturating_duration_since(*accepted) >= self.window)
        {
            self.accepted.pop_front();
        }
        if self.accepted.len() >= self.max_requests {
            return false;
        }
        self.accepted.push_back(now);
        true
    }
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct GenerateRequest {
    prompt: String,
    current_source: Option<String>,
    request_id: String,
}

#[derive(Debug, Clone)]
pub struct GenerationInput {
    pub prompt: String,
    pub current_source: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct GeneratedDraft {
    pub language: String,
    pub source: String,
    pub summary: String,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
struct GenerateResponse {
    language: String,
    source: String,
    summary: String,
    model: &'static str,
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
struct ReadinessResponse {
    ready: bool,
    contract_version: &'static str,
}

#[async_trait]
pub trait Generator: Send + Sync {
    async fn generate(&self, input: &GenerationInput) -> Result<GeneratedDraft, GeneratorError>;
}

#[derive(Debug, Error, Clone, PartialEq, Eq)]
pub enum GeneratorError {
    #[error("upstream request timed out")]
    Timeout,
    #[error("upstream service unavailable")]
    Unavailable,
    #[error("upstream returned invalid output")]
    InvalidOutput,
}

#[derive(Debug, Error, PartialEq, Eq)]
pub enum ConfigError {
    #[error("RGBSCRIPT_AUTHORING_TOKEN_SHA256 must be exactly 64 hexadecimal characters")]
    InvalidTokenDigest,
    #[error("rate and concurrency limits must be positive")]
    InvalidLimit,
    #[error("OPENAI_API_KEY is missing or invalid")]
    InvalidOpenAiKey,
    #[error("RGBSCRIPT_BIND_ADDR is invalid")]
    InvalidBindAddress,
    #[error("non-loopback bind requires RGBSCRIPT_ALLOW_NON_LOOPBACK=true")]
    NonLoopbackBindDenied,
    #[error("non-loopback bind requires RGBSCRIPT_TLS_CERT_FILE and RGBSCRIPT_TLS_KEY_FILE")]
    TlsRequiredForNonLoopback,
}

#[derive(Clone)]
pub struct OpenAiGenerator {
    client: reqwest::Client,
    instructions: Arc<str>,
}

impl OpenAiGenerator {
    pub fn new(api_key: &str) -> Result<Self, ConfigError> {
        if api_key.is_empty() || api_key.bytes().any(|byte| byte.is_ascii_whitespace()) {
            return Err(ConfigError::InvalidOpenAiKey);
        }

        let mut authorization = HeaderValue::from_str(&format!("Bearer {api_key}"))
            .map_err(|_| ConfigError::InvalidOpenAiKey)?;
        authorization.set_sensitive(true);
        let mut default_headers = HeaderMap::new();
        default_headers.insert(header::AUTHORIZATION, authorization);

        let client = reqwest::Client::builder()
            .default_headers(default_headers)
            .redirect(Policy::none())
            .connect_timeout(Duration::from_secs(5))
            .timeout(Duration::from_secs(30))
            .user_agent("rgbscript-authoring-server/0.1")
            .build()
            .map_err(|_| ConfigError::InvalidOpenAiKey)?;
        Ok(Self {
            client,
            instructions: Arc::from(rgbscript_instructions()),
        })
    }

    fn request_body(&self, input: &GenerationInput) -> Value {
        let user_input = json!({
            "prompt": input.prompt,
            "currentSource": input.current_source,
        });
        json!({
            "model": OPENAI_MODEL,
            "store": false,
            "instructions": &*self.instructions,
            "input": user_input.to_string(),
            "reasoning": { "effort": "low" },
            "max_output_tokens": 3000,
            "tools": [],
            "text": {
                "verbosity": "low",
                "format": {
                    "type": "json_schema",
                    "name": "rgbscript_generation",
                    "strict": true,
                    "schema": {
                        "type": "object",
                        "properties": {
                            "language": { "type": "string", "const": RGBSCRIPT_LANGUAGE_VERSION },
                            "source": { "type": "string" },
                            "summary": { "type": "string" }
                        },
                        "required": ["language", "source", "summary"],
                        "additionalProperties": false
                    }
                }
            }
        })
    }

    fn parse_response(value: Value) -> Result<GeneratedDraft, GeneratorError> {
        if value.get("status").and_then(Value::as_str) != Some("completed")
            || value.get("error").is_some_and(|error| !error.is_null())
        {
            return Err(GeneratorError::InvalidOutput);
        }

        let text = value
            .get("output")
            .and_then(Value::as_array)
            .into_iter()
            .flatten()
            .filter(|item| item.get("type").and_then(Value::as_str) == Some("message"))
            .filter_map(|item| item.get("content").and_then(Value::as_array))
            .flatten()
            .find(|content| content.get("type").and_then(Value::as_str) == Some("output_text"))
            .and_then(|content| content.get("text").and_then(Value::as_str))
            .ok_or(GeneratorError::InvalidOutput)?;

        let draft: GeneratedDraft =
            serde_json::from_str(text).map_err(|_| GeneratorError::InvalidOutput)?;
        validate_generated_draft(&draft)?;
        Ok(draft)
    }
}

#[async_trait]
impl Generator for OpenAiGenerator {
    async fn generate(&self, input: &GenerationInput) -> Result<GeneratedDraft, GeneratorError> {
        let response = self
            .client
            .post(OPENAI_RESPONSES_URL)
            .json(&self.request_body(input))
            .send()
            .await
            .map_err(|error| {
                if error.is_timeout() {
                    GeneratorError::Timeout
                } else {
                    GeneratorError::Unavailable
                }
            })?;
        if !response.status().is_success() {
            return Err(GeneratorError::Unavailable);
        }
        let value: Value = response
            .json()
            .await
            .map_err(|_| GeneratorError::InvalidOutput)?;
        Self::parse_response(value)
    }
}

pub fn router(state: AppState) -> Router {
    let authentication_state = state.clone();
    Router::new()
        .route("/readyz", get(ready))
        .route(
            "/v1/rgbscript/generate",
            post(generate).route_layer(middleware::from_fn_with_state(
                authentication_state,
                require_authentication,
            )),
        )
        .fallback(not_found)
        .method_not_allowed_fallback(method_not_allowed)
        .layer(DefaultBodyLimit::max(MAX_HTTP_BODY_BYTES))
        .layer(RequestBodyTimeoutLayer::new(Duration::from_secs(5)))
        .layer(TimeoutLayer::with_status_code(
            StatusCode::GATEWAY_TIMEOUT,
            Duration::from_secs(35),
        ))
        .with_state(state)
}

async fn ready() -> Response {
    json_response(
        StatusCode::OK,
        &ReadinessResponse {
            ready: true,
            contract_version: API_CONTRACT_VERSION,
        },
    )
}

async fn not_found() -> Response {
    ApiError::not_found().into_response()
}

async fn method_not_allowed() -> Response {
    ApiError::method_not_allowed().into_response()
}

async fn require_authentication(
    State(state): State<AppState>,
    request: Request,
    next: Next,
) -> Response {
    match authenticate(request.headers(), &state.inner.authoring_token_sha256) {
        Ok(()) => next.run(request).await,
        Err(error) => error.into_response(),
    }
}

async fn generate(
    State(state): State<AppState>,
    headers: HeaderMap,
    body: Result<Bytes, BytesRejection>,
) -> Response {
    if headers
        .get(header::CONTENT_ENCODING)
        .is_some_and(|value| value.as_bytes() != b"identity")
    {
        return ApiError::invalid_request("compressed request bodies are not accepted")
            .into_response();
    }
    if !is_json_content_type(&headers) {
        return ApiError::unsupported_media_type().into_response();
    }
    let body = match body {
        Ok(body) => body,
        Err(_) => return ApiError::payload_too_large().into_response(),
    };
    if !state.inner.rate_limiter.lock().await.admit(Instant::now()) {
        return ApiError::rate_limited().into_response();
    }
    let request: GenerateRequest = match serde_json::from_slice(&body) {
        Ok(request) => request,
        Err(_) => {
            return ApiError::invalid_request("request body must match the generation contract")
                .into_response();
        }
    };
    let input = match validate_request(request) {
        Ok(input) => input,
        Err(error) => return error.into_response(),
    };
    let permit = match state.inner.concurrency.clone().try_acquire_owned() {
        Ok(permit) => permit,
        Err(_) => return ApiError::rate_limited().into_response(),
    };
    let generated = state.inner.generator.generate(&input).await;
    drop(permit);
    match generated {
        Ok(draft) => {
            if validate_generated_draft(&draft).is_err()
                || compile_rgbscript(&draft.source).is_err()
            {
                return ApiError::invalid_model_output().into_response();
            }
            json_response(
                StatusCode::OK,
                &GenerateResponse {
                    language: draft.language,
                    source: draft.source,
                    summary: draft.summary,
                    model: OPENAI_MODEL,
                },
            )
        }
        Err(GeneratorError::Timeout) => ApiError::upstream_timeout().into_response(),
        Err(GeneratorError::Unavailable) => ApiError::upstream_unavailable().into_response(),
        Err(GeneratorError::InvalidOutput) => ApiError::invalid_model_output().into_response(),
    }
}

fn validate_request(request: GenerateRequest) -> Result<GenerationInput, ApiError> {
    if request.prompt.trim().is_empty() || request.prompt.len() > MAX_PROMPT_BYTES {
        return Err(ApiError::invalid_request(
            "prompt must be between 1 and 2048 UTF-8 bytes",
        ));
    }
    if request
        .current_source
        .as_ref()
        .is_some_and(|source| source.len() > RGBSCRIPT_MAX_SOURCE_BYTES)
    {
        return Err(ApiError::invalid_request(
            "currentSource exceeds the RGBScript source limit",
        ));
    }
    if request.request_id.is_empty()
        || request.request_id.len() > MAX_REQUEST_ID_BYTES
        || !request
            .request_id
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || b"-_.:".contains(&byte))
    {
        return Err(ApiError::invalid_request(
            "requestId must be bounded opaque ASCII",
        ));
    }
    Ok(GenerationInput {
        prompt: request.prompt,
        current_source: request.current_source,
    })
}

fn validate_generated_draft(draft: &GeneratedDraft) -> Result<(), GeneratorError> {
    if draft.language != RGBSCRIPT_LANGUAGE_VERSION
        || draft.source.trim().is_empty()
        || draft.source.len() > RGBSCRIPT_MAX_SOURCE_BYTES
        || draft.summary.trim().is_empty()
        || draft.summary.len() > MAX_SUMMARY_BYTES
    {
        return Err(GeneratorError::InvalidOutput);
    }
    Ok(())
}

fn authenticate(headers: &HeaderMap, expected_digest: &[u8; 32]) -> Result<(), ApiError> {
    let Some(token) = headers
        .get(header::AUTHORIZATION)
        .and_then(|value| value.to_str().ok())
        .and_then(|value| value.strip_prefix("Bearer "))
    else {
        return Err(ApiError::unauthorized());
    };
    if token.len() < 32 || token.len() > 512 || token.bytes().any(|byte| byte.is_ascii_whitespace())
    {
        return Err(ApiError::unauthorized());
    }
    let actual: [u8; 32] = Sha256::digest(token.as_bytes()).into();
    if actual.ct_eq(expected_digest).unwrap_u8() != 1 {
        return Err(ApiError::unauthorized());
    }
    Ok(())
}

fn is_json_content_type(headers: &HeaderMap) -> bool {
    headers
        .get(header::CONTENT_TYPE)
        .and_then(|value| value.to_str().ok())
        .and_then(|value| value.split(';').next())
        .is_some_and(|media_type| media_type.trim().eq_ignore_ascii_case("application/json"))
}

#[derive(Debug, Serialize)]
struct ErrorEnvelope<'a> {
    error: ErrorBody<'a>,
}

#[derive(Debug, Serialize)]
struct ErrorBody<'a> {
    code: &'a str,
    message: &'a str,
}

#[derive(Debug)]
struct ApiError {
    status: StatusCode,
    code: &'static str,
    message: &'static str,
    authenticate: bool,
}

impl ApiError {
    fn unauthorized() -> Self {
        Self::new(
            StatusCode::UNAUTHORIZED,
            "unauthorized",
            "authoring authentication failed",
        )
        .with_authenticate()
    }
    fn invalid_request(message: &'static str) -> Self {
        Self::new(StatusCode::BAD_REQUEST, "invalid_request", message)
    }
    fn unsupported_media_type() -> Self {
        Self::new(
            StatusCode::UNSUPPORTED_MEDIA_TYPE,
            "unsupported_media_type",
            "Content-Type must be application/json",
        )
    }
    fn payload_too_large() -> Self {
        Self::new(
            StatusCode::PAYLOAD_TOO_LARGE,
            "payload_too_large",
            "request body exceeds the service limit",
        )
    }
    fn rate_limited() -> Self {
        Self::new(
            StatusCode::TOO_MANY_REQUESTS,
            "rate_limited",
            "authoring request limit reached",
        )
    }
    fn upstream_timeout() -> Self {
        Self::new(
            StatusCode::GATEWAY_TIMEOUT,
            "upstream_timeout",
            "generation timed out",
        )
    }
    fn upstream_unavailable() -> Self {
        Self::new(
            StatusCode::SERVICE_UNAVAILABLE,
            "upstream_unavailable",
            "generation service is unavailable",
        )
    }
    fn invalid_model_output() -> Self {
        Self::new(
            StatusCode::BAD_GATEWAY,
            "invalid_model_output",
            "generation returned an invalid draft",
        )
    }
    fn not_found() -> Self {
        Self::new(StatusCode::NOT_FOUND, "not_found", "route not found")
    }
    fn method_not_allowed() -> Self {
        Self::new(
            StatusCode::METHOD_NOT_ALLOWED,
            "method_not_allowed",
            "method not allowed",
        )
    }
    fn new(status: StatusCode, code: &'static str, message: &'static str) -> Self {
        Self {
            status,
            code,
            message,
            authenticate: false,
        }
    }
    fn with_authenticate(mut self) -> Self {
        self.authenticate = true;
        self
    }
}

impl IntoResponse for ApiError {
    fn into_response(self) -> Response {
        let mut response = json_response(
            self.status,
            &ErrorEnvelope {
                error: ErrorBody {
                    code: self.code,
                    message: self.message,
                },
            },
        );
        if self.authenticate {
            response
                .headers_mut()
                .insert(header::WWW_AUTHENTICATE, HeaderValue::from_static("Bearer"));
        }
        response
    }
}

fn json_response(status: StatusCode, value: &impl Serialize) -> Response {
    let body = serde_json::to_vec(value).expect("serializing a fixed API response cannot fail");
    let mut response = (status, body).into_response();
    let headers = response.headers_mut();
    headers.insert(
        header::CONTENT_TYPE,
        HeaderValue::from_static("application/json"),
    );
    headers.insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    headers.insert(
        "x-content-type-options",
        HeaderValue::from_static("nosniff"),
    );
    response
}

pub fn parse_sha256_hex(value: &str) -> Result<[u8; 32], ConfigError> {
    if value.len() != 64 || !value.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        return Err(ConfigError::InvalidTokenDigest);
    }
    let mut output = [0u8; 32];
    for (index, slot) in output.iter_mut().enumerate() {
        let offset = index * 2;
        *slot = u8::from_str_radix(&value[offset..offset + 2], 16)
            .map_err(|_| ConfigError::InvalidTokenDigest)?;
    }
    Ok(output)
}

#[cfg(test)]
mod tests {
    use super::*;
    use axum::{body::Body, http::Request};
    use http_body_util::BodyExt;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use tokio::sync::Notify;
    use tower::ServiceExt;

    const TOKEN: &str = "0123456789abcdef0123456789abcdef";

    struct FakeGenerator {
        calls: AtomicUsize,
        result: Result<GeneratedDraft, GeneratorError>,
    }

    struct BlockingGenerator {
        calls: AtomicUsize,
        started: Notify,
        release: Notify,
    }

    #[async_trait]
    impl Generator for BlockingGenerator {
        async fn generate(
            &self,
            _input: &GenerationInput,
        ) -> Result<GeneratedDraft, GeneratorError> {
            self.calls.fetch_add(1, Ordering::SeqCst);
            self.started.notify_one();
            self.release.notified().await;
            Ok(fake_success())
        }
    }

    #[async_trait]
    impl Generator for FakeGenerator {
        async fn generate(
            &self,
            _input: &GenerationInput,
        ) -> Result<GeneratedDraft, GeneratorError> {
            self.calls.fetch_add(1, Ordering::SeqCst);
            self.result.clone()
        }
    }

    fn token_digest() -> [u8; 32] {
        Sha256::digest(TOKEN.as_bytes()).into()
    }

    fn fake_success() -> GeneratedDraft {
        GeneratedDraft {
            language: RGBSCRIPT_LANGUAGE_VERSION.to_owned(),
            source: "red = x; green = y; blue = time & 255;".to_owned(),
            summary: "A moving coordinate gradient.".to_owned(),
        }
    }

    fn test_router(
        result: Result<GeneratedDraft, GeneratorError>,
        limits: Limits,
    ) -> (Router, Arc<FakeGenerator>) {
        let generator = Arc::new(FakeGenerator {
            calls: AtomicUsize::new(0),
            result,
        });
        let state = AppState::new(token_digest(), generator.clone(), limits).unwrap();
        (router(state), generator)
    }

    fn request(token: Option<&str>, body: Value) -> Request<Body> {
        let mut builder = Request::post("/v1/rgbscript/generate")
            .header(header::CONTENT_TYPE, "application/json");
        if let Some(token) = token {
            builder = builder.header(header::AUTHORIZATION, format!("Bearer {token}"));
        }
        builder.body(Body::from(body.to_string())).unwrap()
    }

    fn valid_body() -> Value {
        json!({
            "prompt": "slow blue waves",
            "requestId": "request-1"
        })
    }

    async fn json_body(response: Response) -> Value {
        serde_json::from_slice(&response.into_body().collect().await.unwrap().to_bytes()).unwrap()
    }

    #[tokio::test]
    async fn readiness_discloses_only_the_contract() {
        let (app, _) = test_router(Ok(fake_success()), Limits::default());
        let response = app
            .oneshot(Request::get("/readyz").body(Body::empty()).unwrap())
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        assert_eq!(response.headers()[header::CACHE_CONTROL], "no-store");
        assert_eq!(
            json_body(response).await,
            json!({"ready": true, "contractVersion": API_CONTRACT_VERSION})
        );
    }

    #[tokio::test]
    async fn rejects_missing_and_wrong_tokens_before_upstream() {
        let (app, generator) = test_router(Ok(fake_success()), Limits::default());
        for token in [None, Some("wrong-wrong-wrong-wrong-wrong-wrong")] {
            let response = app
                .clone()
                .oneshot(request(token, valid_body()))
                .await
                .unwrap();
            assert_eq!(response.status(), StatusCode::UNAUTHORIZED);
            assert_eq!(response.headers()[header::WWW_AUTHENTICATE], "Bearer");
            assert_eq!(response.headers()[header::CACHE_CONTROL], "no-store");
        }
        let oversized_unauthenticated = Request::post("/v1/rgbscript/generate")
            .header(header::CONTENT_TYPE, "application/json")
            .body(Body::from("x".repeat(MAX_HTTP_BODY_BYTES + 1)))
            .unwrap();
        assert_eq!(
            app.oneshot(oversized_unauthenticated)
                .await
                .unwrap()
                .status(),
            StatusCode::UNAUTHORIZED
        );
        assert_eq!(generator.calls.load(Ordering::SeqCst), 0);
    }

    #[tokio::test]
    async fn validates_input_before_upstream() {
        let (app, generator) = test_router(Ok(fake_success()), Limits::default());
        let response = app
            .oneshot(request(
                Some(TOKEN),
                json!({"prompt": "", "requestId": "request-1"}),
            ))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::BAD_REQUEST);
        assert_eq!(generator.calls.load(Ordering::SeqCst), 0);
    }

    #[tokio::test]
    async fn rejects_compression_oversize_and_unknown_fields_before_upstream() {
        let (app, generator) = test_router(Ok(fake_success()), Limits::default());

        let compressed = Request::post("/v1/rgbscript/generate")
            .header(header::AUTHORIZATION, format!("Bearer {TOKEN}"))
            .header(header::CONTENT_TYPE, "application/json")
            .header(header::CONTENT_ENCODING, "gzip")
            .body(Body::from(valid_body().to_string()))
            .unwrap();
        assert_eq!(
            app.clone().oneshot(compressed).await.unwrap().status(),
            StatusCode::BAD_REQUEST
        );

        let unknown = request(
            Some(TOKEN),
            json!({"prompt": "waves", "requestId": "request-1", "extra": true}),
        );
        assert_eq!(
            app.clone().oneshot(unknown).await.unwrap().status(),
            StatusCode::BAD_REQUEST
        );

        let oversized = Request::post("/v1/rgbscript/generate")
            .header(header::AUTHORIZATION, format!("Bearer {TOKEN}"))
            .header(header::CONTENT_TYPE, "application/json")
            .body(Body::from("x".repeat(MAX_HTTP_BODY_BYTES + 1)))
            .unwrap();
        assert_eq!(
            app.oneshot(oversized).await.unwrap().status(),
            StatusCode::PAYLOAD_TOO_LARGE
        );
        assert_eq!(generator.calls.load(Ordering::SeqCst), 0);
    }

    #[tokio::test]
    async fn returns_a_bounded_generated_draft() {
        let (app, generator) = test_router(Ok(fake_success()), Limits::default());
        let response = app
            .oneshot(request(Some(TOKEN), valid_body()))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        assert_eq!(response.headers()[header::CACHE_CONTROL], "no-store");
        assert_eq!(
            json_body(response).await,
            json!({
                "language": RGBSCRIPT_LANGUAGE_VERSION,
                "source": "red = x; green = y; blue = time & 255;",
                "summary": "A moving coordinate gradient.",
                "model": OPENAI_MODEL
            })
        );
        assert_eq!(generator.calls.load(Ordering::SeqCst), 1);
    }

    #[tokio::test]
    async fn rate_limit_prevents_an_upstream_call() {
        let limits = Limits {
            max_requests_per_window: 1,
            ..Limits::default()
        };
        let (app, generator) = test_router(Ok(fake_success()), limits);
        assert_eq!(
            app.clone()
                .oneshot(request(Some(TOKEN), valid_body()))
                .await
                .unwrap()
                .status(),
            StatusCode::OK
        );
        assert_eq!(
            app.oneshot(request(Some(TOKEN), valid_body()))
                .await
                .unwrap()
                .status(),
            StatusCode::TOO_MANY_REQUESTS
        );
        assert_eq!(generator.calls.load(Ordering::SeqCst), 1);
    }

    #[tokio::test]
    async fn concurrency_saturation_fails_without_queueing() {
        let generator = Arc::new(BlockingGenerator {
            calls: AtomicUsize::new(0),
            started: Notify::new(),
            release: Notify::new(),
        });
        let limits = Limits {
            max_concurrent_requests: 1,
            ..Limits::default()
        };
        let state = AppState::new(token_digest(), generator.clone(), limits).unwrap();
        let app = router(state);
        let first_app = app.clone();
        let first = tokio::spawn(async move {
            first_app
                .oneshot(request(Some(TOKEN), valid_body()))
                .await
                .unwrap()
        });
        generator.started.notified().await;

        let second = app
            .oneshot(request(Some(TOKEN), valid_body()))
            .await
            .unwrap();
        assert_eq!(second.status(), StatusCode::TOO_MANY_REQUESTS);
        assert_eq!(generator.calls.load(Ordering::SeqCst), 1);

        generator.release.notify_one();
        assert_eq!(first.await.unwrap().status(), StatusCode::OK);
    }

    #[tokio::test]
    async fn method_errors_use_the_bounded_json_envelope() {
        let (app, _) = test_router(Ok(fake_success()), Limits::default());
        let response = app
            .oneshot(
                Request::get("/v1/rgbscript/generate")
                    .body(Body::empty())
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::METHOD_NOT_ALLOWED);
        assert_eq!(response.headers()[header::CACHE_CONTROL], "no-store");
    }

    #[tokio::test]
    async fn upstream_details_are_not_returned() {
        let (app, _) = test_router(Err(GeneratorError::Unavailable), Limits::default());
        let response = app
            .oneshot(request(Some(TOKEN), valid_body()))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::SERVICE_UNAVAILABLE);
        assert_eq!(
            json_body(response).await,
            json!({"error": {"code": "upstream_unavailable", "message": "generation service is unavailable"}})
        );
    }

    #[tokio::test]
    async fn server_compiler_rejects_invalid_model_source_before_returning_it() {
        let invalid = GeneratedDraft {
            language: RGBSCRIPT_LANGUAGE_VERSION.to_owned(),
            source: "red = nope;".to_owned(),
            summary: "Invalid boundary fixture.".to_owned(),
        };
        let (app, generator) = test_router(Ok(invalid), Limits::default());
        let response = app
            .oneshot(request(Some(TOKEN), valid_body()))
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::BAD_GATEWAY);
        let body = json_body(response).await;
        assert_eq!(body["error"]["code"], "invalid_model_output");
        assert!(!body.to_string().contains("red = nope"));
        assert_eq!(generator.calls.load(Ordering::SeqCst), 1);
    }

    #[test]
    fn constructs_the_exact_luna_structured_output_request() {
        let generator = OpenAiGenerator::new("test-key-without-whitespace").unwrap();
        let body = generator.request_body(&GenerationInput {
            prompt: "blue waves".to_owned(),
            current_source: None,
        });
        assert_eq!(body["model"], OPENAI_MODEL);
        assert_eq!(body["store"], false);
        assert_eq!(body["tools"], json!([]));
        assert_eq!(body["text"]["format"]["type"], "json_schema");
        assert_eq!(body["text"]["format"]["strict"], true);
        assert_eq!(body["reasoning"]["effort"], "low");
    }

    #[test]
    fn parses_only_completed_structured_output() {
        let response = json!({
            "status": "completed",
            "error": null,
            "output": [{
                "type": "message",
                "content": [{
                    "type": "output_text",
                    "text": serde_json::to_string(&fake_success()).unwrap()
                }]
            }]
        });
        assert_eq!(
            OpenAiGenerator::parse_response(response).unwrap(),
            fake_success()
        );
        assert_eq!(
            OpenAiGenerator::parse_response(json!({"status": "incomplete", "output": []})),
            Err(GeneratorError::InvalidOutput)
        );
    }

    #[test]
    fn parses_only_exact_sha256_hex() {
        assert_eq!(parse_sha256_hex(&"ab".repeat(32)).unwrap(), [0xab; 32]);
        assert_eq!(
            parse_sha256_hex("abc"),
            Err(ConfigError::InvalidTokenDigest)
        );
        assert_eq!(
            parse_sha256_hex(&"zz".repeat(32)),
            Err(ConfigError::InvalidTokenDigest)
        );
    }
}
