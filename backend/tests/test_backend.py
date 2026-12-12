"""G-06B acceptance tests: full ACK, lost-ACK retransmit dedup,
token/format errors store nothing, seq wrap across 65535 (split by
epoch, as the device sends), and partial ACK on DB failure."""
import os
import sqlite3
import sys

import pytest
from fastapi.testclient import TestClient

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from app import create_app  # noqa: E402

TOKEN = "test-token-0123456789abcdef"
DEVICE = "xiaozhi-aabbccddeeff"
HEADERS = {"Authorization": f"Bearer {TOKEN}", "X-Device-Id": DEVICE}


def record(seq, **over):
    rec = {"seq_id": seq, "timestamp": 1765000000 + seq,
           "temperature_c": 26.5, "humidity_rh": 55.0, "lux": 320,
           "voc_index": 120, "nox_index": 10, "peak_voc": 180,
           "status_flags": 31}
    rec.update(over)
    return rec


def batch(epoch, seq_from, count, **over):
    seq_to = seq_from + count - 1
    body = {"schema_version": 1, "device_id": DEVICE,
            "batch_id": f"{DEVICE}-{epoch}-{seq_from}-{seq_to}",
            "seq_epoch": epoch, "seq_from": seq_from, "seq_to": seq_to,
            "record_count": count,
            "records": [record(seq_from + i) for i in range(count)]}
    body.update(over)
    return body


@pytest.fixture()
def client(tmp_path):
    app = create_app(db_path=str(tmp_path / "test.db"), token=TOKEN)
    with TestClient(app) as c:
        c.store = app.state.store
        yield c


def post(client, body, headers=HEADERS):
    return client.post("/v1/records/batch", json=body, headers=headers)


def test_health_ok_and_auth(client):
    r = client.get("/v1/health", headers=HEADERS)
    assert r.status_code == 200
    assert r.json()["schema_version"] == 1 and r.json()["ok"] is True
    bad = dict(HEADERS, Authorization="Bearer wrong")
    assert client.get("/v1/health", headers=bad).status_code == 401
    assert client.get("/v1/health").status_code == 401


def test_full_ack(client):
    r = post(client, batch(0, 10, 3))
    assert r.status_code == 200
    assert r.json() == {"schema_version": 1, "accepted_from": 10,
                        "accepted_to": 12, "accepted_count": 3}
    assert client.store.count(DEVICE) == 3


def test_retransmit_dedup_same_ack(client):
    body = batch(0, 10, 3)
    first = post(client, body)
    again = post(client, body)  # lost ACK: identical retransmit
    assert again.status_code == 200
    assert again.json() == first.json()
    assert client.store.count(DEVICE) == 3  # no duplicates


def test_token_error_stores_nothing(client):
    bad = dict(HEADERS, Authorization="Bearer nope")
    r = post(client, batch(0, 0, 2), headers=bad)
    assert r.status_code == 401
    assert client.store.count() == 0


@pytest.mark.parametrize("mutate", [
    lambda b: b.update(schema_version=2),
    lambda b: b.update(record_count=2),               # count mismatch
    lambda b: b.update(seq_to=99),                    # range mismatch
    lambda b: b.update(batch_id="bogus"),
    lambda b: b.update(device_id="xiaozhi-XYZ"),
    lambda b: b["records"].__setitem__(1, record(77)),  # non-contiguous
    lambda b: b["records"][0].update(voc_index=501),  # out of range
    lambda b: b["records"][0].update(temperature_c="hot"),
    lambda b: b["records"][0].pop("lux"),             # missing field
    lambda b: b.update(extra_field=1),
])
def test_format_errors_store_nothing(client, mutate):
    body = batch(0, 10, 3)
    mutate(body)
    r = post(client, body)
    assert r.status_code == 422
    assert client.store.count() == 0


def test_device_header_mismatch(client):
    other = dict(HEADERS, **{"X-Device-Id": "xiaozhi-112233445566"})
    assert post(client, batch(0, 0, 1), headers=other).status_code == 422
    assert client.store.count() == 0


def test_null_sensor_values_accepted(client):
    body = batch(0, 5, 1)
    body["records"][0].update(temperature_c=None, humidity_rh=None,
                              voc_index=None, nox_index=None,
                              peak_voc=None)
    assert post(client, body).status_code == 200


def test_seq_wrap_across_65535(client):
    # Device splits at the wrap: epoch e ends 65535, epoch e+1 starts 0.
    r1 = post(client, batch(3, 65534, 2))
    assert r1.json() == {"schema_version": 1, "accepted_from": 65534,
                         "accepted_to": 65535, "accepted_count": 2}
    r2 = post(client, batch(4, 0, 2))
    assert r2.json()["accepted_from"] == 0
    assert r2.json()["accepted_count"] == 2
    assert client.store.count(DEVICE) == 4
    # Same seq_id in a different epoch is a different record.
    assert post(client, batch(3, 0, 1)).status_code == 200
    assert client.store.count(DEVICE) == 5


def test_batch_over_50_rejected(client):
    body = batch(0, 0, 51)
    assert post(client, body).status_code == 422
    assert client.store.count() == 0


def test_partial_ack_on_db_failure(client, tmp_path):
    # Force the DB to fail on seq 12: ACK must cover only 10..11,
    # and only that prefix may be stored.
    conn = sqlite3.connect(str(tmp_path / "test.db"))
    conn.execute(
        "CREATE TRIGGER fail_seq12 BEFORE INSERT ON records "
        "WHEN NEW.seq_id = 12 BEGIN SELECT RAISE(ABORT, 'boom'); END")
    conn.commit()
    conn.close()
    r = post(client, batch(0, 10, 4))
    assert r.status_code == 200
    assert r.json() == {"schema_version": 1, "accepted_from": 10,
                        "accepted_to": 11, "accepted_count": 2}
    assert client.store.count(DEVICE) == 2


def test_voice_stub_501(client):
    r = client.post("/v1/voice/chat", content=b"\x00\x01",
                    headers={**HEADERS,
                             "Content-Type": "application/octet-stream"})
    assert r.status_code == 501
    assert r.json()["error"] == "not_implemented"
    bad = dict(HEADERS, Authorization="Bearer wrong")
    assert client.post("/v1/voice/chat", content=b"x",
                       headers=bad).status_code == 401


def test_unconfigured_token_503(tmp_path, monkeypatch):
    monkeypatch.delenv("XIAOZHI_CLOUD_TOKEN", raising=False)
    monkeypatch.delenv("XIAOZHI_CLOUD_TOKEN_SHA256", raising=False)
    app = create_app(db_path=str(tmp_path / "x.db"))
    with TestClient(app) as c:
        assert c.get("/v1/health", headers=HEADERS).status_code == 503


def test_payload_conflict_409_no_ack_rollback(client):
    assert post(client, batch(0, 10, 2)).status_code == 200
    # Same (device, epoch, seq) but different payload: 409, no ACK
    # fields, original retained, new prefix record rolled back.
    body = batch(0, 9, 3)  # seq 9 new, 10/11 conflict candidates
    body["records"][1] = record(10, temperature_c=30.0)
    r = post(client, body)
    assert r.status_code == 409
    assert "accepted_count" not in r.json()
    assert client.store.count(DEVICE) == 2  # seq 9 rolled back
    # Identical retransmit still earns the same ACK (not a conflict).
    assert post(client, batch(0, 10, 2)).status_code == 200


def test_oversized_body_413(client):
    big = b'{"pad":"' + b"x" * (64 * 1024) + b'"}'
    r = client.post("/v1/records/batch", content=big,
                    headers={**HEADERS,
                             "Content-Type": "application/json"})
    assert r.status_code == 413
    assert client.store.count() == 0


def test_bad_token_hash_format_fails_startup(tmp_path, monkeypatch):
    with pytest.raises(ValueError):
        create_app(db_path=str(tmp_path / "x.db"), token_sha256="xyz")
    monkeypatch.setenv("XIAOZHI_CLOUD_TOKEN_SHA256", "not-hex")
    monkeypatch.delenv("XIAOZHI_CLOUD_TOKEN", raising=False)
    with pytest.raises(ValueError):
        create_app(db_path=str(tmp_path / "y.db"))


def test_commit_failure_rolls_back_no_ack(client, monkeypatch):
    store = client.store
    real_conn = store._conn

    class FailingCommit:
        def __getattr__(self, name):
            return getattr(real_conn, name)

        def commit(self):
            raise sqlite3.Error("commit boom")

    monkeypatch.setattr(store, "_conn", FailingCommit())
    r = post(client, batch(0, 10, 2))
    assert r.status_code == 500  # accepted=0, no ACK
    monkeypatch.setattr(store, "_conn", real_conn)
    assert store.count(DEVICE) == 0  # rolled back, nothing stored
