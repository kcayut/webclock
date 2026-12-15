"""Small cookie-free client for the existing managed-device contract."""
from __future__ import annotations

import asyncio
import json
import math
import re
from time import monotonic
from urllib.parse import urlencode, urlsplit, urlunsplit

from aiohttp import ClientError
from .const import VERSION


class ApiError(Exception):
    """A safe error code, never a response body, URL or credential."""

    def __init__(self, code="cannot_connect", status=0):
        super().__init__(code)
        self.code = code
        self.status = status


def normalize_url(value):
    """Require a server origin; credentials, fragments and query strings are not settings."""
    if not isinstance(value, str):
        raise ValueError("invalid_url")
    value = value.strip()
    parsed = urlsplit(value)
    if (parsed.scheme not in ("http", "https") or not parsed.hostname
            or parsed.username is not None or parsed.password is not None
            or parsed.query or parsed.fragment or parsed.path not in ("", "/")
            or any(char.isspace() for char in value)):
        raise ValueError("invalid_url")
    try:
        parsed.port
    except ValueError:
        raise ValueError("invalid_url") from None
    return urlunsplit((parsed.scheme, parsed.netloc.lower(), "", "", ""))


def number(value):
    return type(value) in (int, float) and math.isfinite(value)


class WebClockClient:
    def __init__(self, session, url, token=None):
        self.session = session
        self.url = normalize_url(url)
        self.token = token
        self.attempt_id = None

    async def request(self, path, body=None):
        return await self._request("GET" if body is None else "POST",
                                   "/api/v2/device/" + path, body, self.token)

    async def control(self, method, resource, body=None, item_id=None, target_kind=None, target_id=None, *, token):
        """Use only fixed API paths; display credentials never authorize writes."""
        if resource not in ("schedules", "events") or method not in ("GET", "POST", "PATCH", "DELETE", "PUT"):
            raise ApiError("invalid_request")
        path = "/api/v1/control/" + resource
        if item_id is not None:
            if not isinstance(item_id, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", item_id):
                raise ApiError("invalid_request")
            path += "/" + item_id
        if target_kind is not None or target_id is not None:
            if (item_id is None or target_kind not in ("group", "device")
                    or not isinstance(target_id, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", target_id)
                    or method not in ("GET", "PUT")):
                raise ApiError("invalid_request")
            path += "/targets/" + target_kind + "/" + target_id
        elif method not in (("GET", "POST") if item_id is None else ("GET", "PATCH", "DELETE")):
            raise ApiError("invalid_request")
        if not isinstance(token, str) or not re.fullmatch(r"[\x21-\x7e]{1,512}", token):
            raise ApiError("authentication_required")
        return await self._request(method, path, body, token)

    async def alarm_events(self, token):
        if not isinstance(token, str) or not re.fullmatch(r"[!-~]{1,512}", token):
            raise ApiError("authentication_required")
        result = await self._request("GET", "/api/v1/control/alarm-events", None, token)
        stamp, rows = result.get("server_timestamp"), result.get("events")
        if (type(stamp) is not int or not 0 < stamp < 253_402_300_800_000
                or not isinstance(rows, list) or len(rows) > 1000):
            raise ApiError("invalid_response")
        devices = set()
        for row in rows:
            if (not isinstance(row, dict) or set(row) != {"device_id", "session_id", "sequence", "event",
                    "event_id", "changed_at", "observed_at", "snooze_minutes"}
                    or not all(isinstance(row[k], str) and re.fullmatch(pattern, row[k]) for k, pattern in (
                        ("device_id", r"[a-zA-Z0-9_-]{1,128}"), ("session_id", "[0-9a-f]{32}"),
                        ("event_id", "[0-9a-f]{64}")))
                    or row["device_id"] in devices or type(row["sequence"]) is not int
                    or not 1 <= row["sequence"] <= 2**32 - 1
                    or row["event"] not in ("alarm_started", "alarm_snoozed", "alarm_timeout",
                                            "alarm_dismissed", "alarm_cancelled")
                    or type(row["snooze_minutes"]) is not int
                    or row["snooze_minutes"] not in ((5, 10, 15) if row["event"] == "alarm_snoozed" else (0,))
                    or type(row["changed_at"]) is not int or type(row["observed_at"]) is not int
                    or not 0 < row["changed_at"] <= row["observed_at"]
                    or (row["event"] != "alarm_started" and row["changed_at"] != row["observed_at"])
                    or not stamp - 15000 < row["observed_at"] <= stamp + 2000):
                raise ApiError("invalid_response")
            devices.add(row["device_id"])
        return result

    async def calendar_catalog(self, source_ids, *, token):
        if (not isinstance(source_ids, list) or not 1 <= len(source_ids) <= 50
                or any(not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,80}", value)
                       for value in source_ids)):
            raise ApiError("invalid_request")
        if not isinstance(token, str) or not re.fullmatch(r"[\x21-\x7e]{1,512}", token):
            raise ApiError("authentication_required")
        return await self._request("GET", "/api/v1/control/calendar-events?" +
            urlencode([("source_id", value) for value in source_ids]), None, token)

    async def _request(self, method, path, body, token):
        headers = {"X-WebClock-Client": "native-v1", "Accept": "application/json"}
        if path in ("/api/v2/device/display", "/api/v2/device/browser-alarms"):
            headers.update({"X-WebClock-Retention": "1", "X-WebClock-Event-Kinds": "1"})
        if token:
            headers["Authorization"] = "Bearer " + token
        try:
            async with asyncio.timeout(15):
                async with self.session.request(
                    method, self.url + path,
                    json=body, headers=headers, allow_redirects=False,
                ) as response:
                    raw = bytearray()
                    async for chunk in response.content.iter_chunked(65536):
                        raw.extend(chunk)
                        if len(raw) > 2_000_000:
                            raise ApiError("invalid_response", response.status)
                    if response.content_type != "application/json":
                        raise ApiError("invalid_response", response.status)
                    result = json.loads(raw)
                    if not isinstance(result, dict):
                        raise ApiError("invalid_response", response.status)
                    if response.status not in (200, 201):
                        code = result.get("code")
                        allowed = {"invalid_invitation", "rate_limited", "https_required",
                                   "join_attempt_conflict", "device_authentication_required",
                                   "device_authorization_revoked", "display_scope_changed",
                                   "authentication_required", "permission_denied", "not_found",
                                   "revision_conflict", "idempotency_conflict", "request_incomplete",
                                   "invalid_request", "storage_failure", "control_not_ready", "tls_required",
                                   "capacity_reached", "source_id_conflict", "calendar_not_ready",
                                   "sync_paused", "sync_revoked", "retention_changed"}
                        raise ApiError(code if isinstance(code, str) and code in allowed else "cannot_connect", response.status)
                    return result
        except (ClientError, TimeoutError):
            raise ApiError() from None
        except (UnicodeError, json.JSONDecodeError):
            raise ApiError("invalid_response") from None

    async def join(self, code):
        # Keep the prepared secret across retries, including a lost successful reply.
        if self.attempt_id is None:
            prepared = await self.request("token/prepare", {})
            if (not isinstance(prepared.get("token"), str)
                    or not re.fullmatch(r"[A-Za-z0-9_-]{43}", prepared["token"])
                    or not isinstance(prepared.get("attempt_id"), str)):
                raise ApiError("invalid_response")
            self.token, self.attempt_id = prepared["token"], prepared["attempt_id"]
        try:
            result = await self.request("token/join", {"attempt_id": self.attempt_id, "code": code})
        except ApiError as error:
            if error.code == "join_attempt_conflict":
                self.token = self.attempt_id = None
            raise
        identity = result.get("identity", {})
        if result.get("schema_version") != 3 or not isinstance(identity.get("device_id"), str):
            raise ApiError("invalid_response")
        return identity

    async def retention(self):
        view = await self.request("retention")
        if (view.get("state") not in ("active", "paused", "revoked")
                or not isinstance(view.get("revision"), str) or not re.fullmatch("[a-f0-9]{64}", view["revision"])
                or not all(isinstance(view.get(k), str) and view[k] for k in ("device_id", "owner_id"))
                or not isinstance(view.get("keep"), list)
                or any(k not in ("display", "memos", "calendar", "alarms", "ringtones") for k in view["keep"])
                or type(view.get("public_memos")) is not bool
                or not number(view.get("server_timestamp")) or not 0 < view["server_timestamp"] < 253_402_300_800_000):
            raise ApiError("invalid_response")
        return view

    async def public_memos(self):
        result = await self._request("GET", "/api/time?memos=1", None, None)
        rows = result.get("public_memos")
        if not isinstance(rows, list):
            raise ApiError("invalid_response")
        return [{"text": item["text"], "time": item["time"]} for item in rows if isinstance(item, dict)
                and isinstance(item.get("text"), str) and isinstance(item.get("time"), str)]

    async def snapshot(self, acknowledgements=()):
        display = await self.request("display")
        alarms = await self.request("browser-alarms")
        self.validate_snapshot(display, alarms)
        # Capture the server clock before status I/O, then advance using monotonic time.
        sampled_at = monotonic()
        status = await self.request("status", {
            "name": "Home Assistant", "device_type": "homeassistant", "firmware": "ha-" + VERSION,
            "capabilities": {"display": True, "calendar": True, "background": True, "audio": False},
            **{key: display[key] for key in ("config_revision", "schedule_revision", "holiday_revision")},
            "acknowledged_commands": list(acknowledgements),
        })
        if status.get("identity") != display["identity"]:
            raise ApiError("display_scope_changed", 409)
        commands = status.get("commands")
        if (status.get("schema_version") != 3 or not isinstance(commands, list) or len(commands) > 100
                or not all(isinstance(row, dict) and row.get("action") == "sync"
                           and isinstance(row.get("id"), str)
                           and re.fullmatch(r"[A-Za-z0-9_-]{1,64}", row["id"]) for row in commands)):
            raise ApiError("invalid_response")
        return {"display": display, "alarms": alarms, "status": status, "sampled_at": sampled_at}

    @staticmethod
    def validate_snapshot(display, alarms):
        for data in (display, alarms):
            identity = data.get("identity")
            lease = data.get("lease")
            if (data.get("schema_version") != 3 or not isinstance(identity, dict)
                    or not all(isinstance(identity.get(key), str) and identity[key]
                               for key in ("device_id", "identity_revision"))
                    or "group_id" not in identity
                    or (identity["group_id"] is not None
                        and (not isinstance(identity["group_id"], str) or not identity["group_id"]))
                    or not all(isinstance(data.get(key), str) and data[key]
                               for key in ("config_revision", "schedule_revision", "holiday_revision"))
                    or not number(data.get("server_timestamp")) or not isinstance(lease, dict)
                    or not 0 < data["server_timestamp"] < 253_402_300_800_000
                    or not number(lease.get("expires_at")) or not number(lease.get("issued_at"))
                    or not 0 < lease["expires_at"] - data["server_timestamp"] <= 300_000):
                raise ApiError("invalid_response")
        if any(display[key] != alarms[key] for key in
               ("identity", "config_revision", "schedule_revision", "holiday_revision")):
            raise ApiError("display_scope_changed", 409)
        revision = display.get("retention_revision")
        if revision != alarms.get("retention_revision") or (revision is not None and (
                not isinstance(revision, str) or not re.fullmatch("[a-f0-9]{64}", revision)
                or not isinstance(display["identity"].get("owner_id"), str) or not display["identity"]["owner_id"])):
            raise ApiError("display_scope_changed", 409)
        settings = display.get("settings")
        if (not isinstance(settings, dict) or not number(settings.get("timezone_offset"))
                or not -12 <= settings["timezone_offset"] <= 14
                or settings.get("time_format") not in ("12h", "24h")
                or settings.get("language") not in ("zh-TW", "en", "ja")
                or not isinstance(display.get("events"), list)
                or not all(isinstance(row, dict) and isinstance(row.get("text"), str)
                           and isinstance(row.get("time"), str) for row in display["events"])
                or not isinstance(alarms.get("alarms"), list)
                or type(alarms.get("enabled_count")) is not int or alarms["enabled_count"] < 0
                or len(alarms["alarms"]) > 1000):
            raise ApiError("invalid_response")
        for row in alarms["alarms"]:
            if (not isinstance(row, dict) or not number(row.get("starts_at"))
                    or not 0 < row["starts_at"] < 253_402_300_800_000
                    or not all(isinstance(row.get(key), str) and row[key] for key in ("id", "occurrence_id"))
                    or not isinstance(row.get("name"), str)):
                raise ApiError("invalid_response")
