"""G-06B JSON v1 batch validation, mirroring the G-06A device
contract (components/net_manager/include/cloud_proto_core.h):
schema_version=1, device_id xiaozhi-<12 lowercase hex eFuse MAC>,
batch_id <device_id>-<seq_epoch>-<seq_from>-<seq_to>, <=50 records,
single seq_epoch per batch (never straddles the 65535->0 wrap),
contiguous seq_id from seq_from to seq_to. Any violation rejects
the whole batch; nothing is stored."""
import re

DEVICE_ID_RE = re.compile(r"^xiaozhi-[0-9a-f]{12}$")
BATCH_MAX = 50
RECORD_FIELDS = {"seq_id", "timestamp", "temperature_c", "humidity_rh",
                 "lux", "voc_index", "nox_index", "peak_voc",
                 "status_flags"}
BATCH_FIELDS = {"schema_version", "device_id", "batch_id", "seq_epoch",
                "seq_from", "seq_to", "record_count", "records"}


class BatchError(ValueError):
    """Validation failure -> HTTP 422, batch not stored."""


def _is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def _int_range(v, lo, hi, name):
    if not _is_int(v) or not lo <= v <= hi:
        raise BatchError(f"{name} must be an integer in [{lo}, {hi}]")
    return v


def _x10_or_null(v, lo, hi, name):
    """Device sends x10 fixed point as a 1-decimal JSON number, or
    null for an invalid sensor value."""
    if v is None:
        return None
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise BatchError(f"{name} must be a number or null")
    if not lo <= v <= hi or abs(v * 10 - round(v * 10)) > 1e-6:
        raise BatchError(f"{name} out of range or not 1-decimal")
    return float(v)


def _index_or_null(v, name):
    if v is None:
        return None
    return _int_range(v, 0, 500, name)  # SGP41 index range


def validate_record(rec, expected_seq):
    if not isinstance(rec, dict) or set(rec) != RECORD_FIELDS:
        raise BatchError("record fields must match JSON v1 exactly")
    seq = _int_range(rec["seq_id"], 0, 65535, "seq_id")
    if seq != expected_seq:
        raise BatchError("records must be seq-contiguous from seq_from")
    return {
        "seq_id": seq,
        "timestamp": _int_range(rec["timestamp"], 0, 4294967295,
                                "timestamp"),
        "temperature_c": _x10_or_null(rec["temperature_c"], -40.0,
                                      125.0, "temperature_c"),
        "humidity_rh": _x10_or_null(rec["humidity_rh"], 0.0, 100.0,
                                    "humidity_rh"),
        "lux": _int_range(rec["lux"], 0, 4294967295, "lux"),
        "voc_index": _index_or_null(rec["voc_index"], "voc_index"),
        "nox_index": _index_or_null(rec["nox_index"], "nox_index"),
        "peak_voc": _index_or_null(rec["peak_voc"], "peak_voc"),
        "status_flags": _int_range(rec["status_flags"], 0, 65535,
                                   "status_flags"),
    }


def validate_batch(body, header_device_id):
    """Returns (device_id, seq_epoch, [record, ...]) or raises."""
    if not isinstance(body, dict) or set(body) != BATCH_FIELDS:
        raise BatchError("batch fields must match JSON v1 exactly")
    if body["schema_version"] != 1 or not _is_int(body["schema_version"]):
        raise BatchError("schema_version must be 1")
    device_id = body["device_id"]
    if not isinstance(device_id, str) or not DEVICE_ID_RE.match(device_id):
        raise BatchError("device_id must be xiaozhi-<12 lowercase hex>")
    if header_device_id != device_id:
        raise BatchError("X-Device-Id header must match body device_id")
    epoch = _int_range(body["seq_epoch"], 0, 4294967295, "seq_epoch")
    seq_from = _int_range(body["seq_from"], 0, 65535, "seq_from")
    seq_to = _int_range(body["seq_to"], 0, 65535, "seq_to")
    count = _int_range(body["record_count"], 1, BATCH_MAX,
                       "record_count")
    records = body["records"]
    if not isinstance(records, list) or len(records) != count:
        raise BatchError("record_count must equal len(records)")
    if seq_to != seq_from + count - 1:
        raise BatchError("seq_to must equal seq_from + record_count - 1"
                         " (no 65535 wrap inside one batch)")
    expected_batch = f"{device_id}-{epoch}-{seq_from}-{seq_to}"
    if body["batch_id"] != expected_batch:
        raise BatchError(f"batch_id must be {expected_batch}")
    validated = [validate_record(r, seq_from + i)
                 for i, r in enumerate(records)]
    return device_id, epoch, validated
