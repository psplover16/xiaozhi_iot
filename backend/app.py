"""G-06B backend MVP (FastAPI + SQLite): receive, verify Token,
store, ACK. Contract is fixed by G-06A (device side):
  POST /v1/records/batch  JSON v1, <=50 records, prefix ACK
  GET  /v1/health         test-connection probe (schema_version=1)
  POST /v1/voice/chat     stub: explicit 501, never fakes success
Every request carries Authorization: Bearer <token> and
X-Device-Id. The Token comes from the environment and only its
SHA-256 hash is kept (XIAOZHI_CLOUD_TOKEN, or pre-hashed
XIAOZHI_CLOUD_TOKEN_SHA256); it is never logged or stored.
UnACKed data stays on the device: every error here is non-2xx or
a partial ACK covering only the stored prefix."""
import hashlib
import hmac
import json
import os
import re

from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse

from store import RecordStore
from validation import DEVICE_ID_RE, BatchError, validate_batch

SCHEMA_VERSION = 1
# Device batch JSON is <=10 KiB (CLOUD_BATCH_JSON_MAX); 64 KiB cap
# leaves headroom while bounding memory. Voice PCM cap 2 MiB.
MAX_BATCH_BODY_BYTES = 64 * 1024
MAX_VOICE_BODY_BYTES = 2 * 1024 * 1024
_TOKEN_HASH_RE = re.compile(r"^[0-9a-fA-F]{64}$")


def _validate_token_hash(value, source):
    """A malformed pre-hashed token would 401 every request forever;
    fail loudly at startup instead."""
    if not _TOKEN_HASH_RE.match(value or ""):
        raise ValueError(
            f"{source} must be a 64-char hex SHA-256 hash")
    return value.lower()


def _token_hash_from_env():
    prehashed = os.environ.get("XIAOZHI_CLOUD_TOKEN_SHA256", "").strip()
    if prehashed:
        return _validate_token_hash(prehashed,
                                    "XIAOZHI_CLOUD_TOKEN_SHA256")
    token = os.environ.get("XIAOZHI_CLOUD_TOKEN", "")
    if token:
        return hashlib.sha256(token.encode()).hexdigest()
    return None  # not configured: endpoints answer 503, device retains


def _error(status, code, detail):
    return JSONResponse(status_code=status,
                        content={"error": code, "detail": detail})


async def _read_body_capped(request, limit):
    """Read the request body, returning None if it exceeds limit
    (declared Content-Length or actual streamed bytes)."""
    length = request.headers.get("content-length", "")
    if length.isdigit() and int(length) > limit:
        return None
    chunks = []
    total = 0
    async for chunk in request.stream():
        total += len(chunk)
        if total > limit:
            return None
        chunks.append(chunk)
    return b"".join(chunks)


def create_app(db_path=None, token=None, token_sha256=None):
    if token_sha256:
        expected_hash = _validate_token_hash(token_sha256, "token_sha256")
    elif token:
        expected_hash = hashlib.sha256(token.encode()).hexdigest()
    else:
        expected_hash = _token_hash_from_env()
    default_db = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "data", "xiaozhi.db")
    store = RecordStore(db_path or os.environ.get(
        "XIAOZHI_DB_PATH", default_db))
    app = FastAPI(title="xiaozhi backend MVP", version="1")
    app.state.store = store

    def authorize(request):
        """None if authorized, else the error response to return."""
        if expected_hash is None:
            return _error(503, "server_not_configured",
                          "cloud token is not configured on the server")
        auth = request.headers.get("authorization", "")
        presented = auth[7:] if auth.startswith("Bearer ") else ""
        digest = hashlib.sha256(presented.encode()).hexdigest()
        if not presented or not hmac.compare_digest(digest,
                                                    expected_hash):
            return _error(401, "unauthorized", "invalid bearer token")
        device_id = request.headers.get("x-device-id", "")
        if not DEVICE_ID_RE.match(device_id):
            return _error(400, "invalid_device_id",
                          "X-Device-Id must be xiaozhi-<12 lowercase hex>")
        return None

    @app.get("/v1/health")
    async def health(request: Request):
        denied = authorize(request)
        if denied is not None:
            return denied
        return {"schema_version": SCHEMA_VERSION, "ok": True,
                "service": "xiaozhi-backend"}

    @app.post("/v1/records/batch")
    async def records_batch(request: Request):
        denied = authorize(request)
        if denied is not None:
            return denied
        if "application/json" not in request.headers.get(
                "content-type", ""):
            return _error(415, "unsupported_media_type",
                          "Content-Type must be application/json")
        raw = await _read_body_capped(request, MAX_BATCH_BODY_BYTES)
        if raw is None:
            return _error(413, "body_too_large",
                          f"body exceeds {MAX_BATCH_BODY_BYTES} bytes")
        try:
            body = json.loads(raw)
        except ValueError:
            return _error(400, "invalid_json", "body is not valid JSON")
        try:
            device_id, epoch, records = validate_batch(
                body, request.headers.get("x-device-id", ""))
        except BatchError as exc:
            return _error(422, "invalid_batch", str(exc))
        accepted, conflict_seq = store.insert_batch(device_id, epoch,
                                                    records)
        if conflict_seq is not None:
            # Payload conflict for an existing (device, epoch, seq):
            # 409 with no ACK fields; device retains and backs off.
            return _error(409, "payload_conflict",
                          f"seq_id {conflict_seq} already stored with "
                          "different payload; batch not accepted")
        if accepted == 0:
            # Nothing stored: no ACK at all, device retains the batch.
            return _error(500, "storage_failed",
                          "no records could be stored; retry later")
        seq_from = records[0]["seq_id"]
        return {"schema_version": SCHEMA_VERSION,
                "accepted_from": seq_from,
                "accepted_to": seq_from + accepted - 1,
                "accepted_count": accepted}

    @app.post("/v1/voice/chat")
    async def voice_chat(request: Request):
        denied = authorize(request)
        if denied is not None:
            return denied
        length = request.headers.get("content-length", "")
        if length.isdigit() and int(length) > MAX_VOICE_BODY_BYTES:
            return _error(413, "body_too_large",
                          f"body exceeds {MAX_VOICE_BODY_BYTES} bytes")
        return _error(501, "not_implemented",
                      "voice chat is not implemented in the backend MVP")

    return app


app = create_app()
