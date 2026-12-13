"""One poller and one alarm executor per enrolled HA instance."""
from __future__ import annotations

from datetime import timedelta
from hashlib import sha256
import logging
from time import monotonic, time

from homeassistant.exceptions import ConfigEntryAuthFailed
from homeassistant.helpers.storage import Store
from homeassistant.helpers.update_coordinator import DataUpdateCoordinator, UpdateFailed

from .api import ApiError, number
from .const import CONF_EMIT, CONF_TOKEN, CONF_URL, DOMAIN

_LOGGER = logging.getLogger(__name__)


def retained_store(hass, entry):
    return Store(hass, 1, f"{DOMAIN}.{entry.entry_id}.retained", private=True)


class WebClockCoordinator(DataUpdateCoordinator):
    def __init__(self, hass, entry, client):
        super().__init__(hass, _LOGGER, name=DOMAIN, config_entry=entry,
                         update_interval=timedelta(seconds=15))
        self.client = client
        self.entry = entry
        self.clock_anchor = None
        self.sampled_at = None
        self.private_valid = False
        self.deadline = 0
        self.wall_deadline = 0
        self._lease_timer = None
        self._alarm_timers = []
        self._acknowledgements = []
        self._closed = False
        self._fired = {}
        self._copies = retained_store(hass, entry)
        self._copy = self._candidate = self._paused = self._reported = None
        self._source = sha256((entry.data[CONF_URL] + "\n" + entry.data[CONF_TOKEN]).encode()).hexdigest()
        self._store = Store(hass, 1, f"{DOMAIN}.{entry.entry_id}.fired")

    async def _async_setup(self):
        saved = await self._store.async_load()
        if saved is not None and (not isinstance(saved, dict) or not all(
                isinstance(key, str) and type(value) in (int, float) for key, value in saved.items())):
            raise UpdateFailed("Invalid alarm delivery history")
        self._fired = saved or {}
        self._copy = await self._copies.async_load()
        if self._copy is not None and (not isinstance(self._copy, dict) or
                not isinstance(self._copy.get("binding"), list) or self._copy["binding"][:1] != [self._source]):
            await self._save_copy(None)

    def server_now(self):
        if self.clock_anchor is None:
            return None
        return self.clock_anchor + (monotonic() - self.sampled_at) * 1000

    def lease_valid(self):
        return self.private_valid and monotonic() < self.deadline and time() < self.wall_deadline

    async def _save_copy(self, copy):
        if copy is not None and copy == self._copy:
            return
        # A failed readback can leave a file even when no copy was confirmed in memory.
        self._candidate, self._copy = copy, None
        await self._copies.async_remove()
        if copy is not None:
            await self._copies.async_save(copy)
        if await self._copies.async_load() != copy:
            raise OSError("Unable to confirm retained storage")
        self._copy, self._candidate = copy, None

    async def _report(self, state, revision, copy):
        events = copy.get("events", [])
        counts = {"display": int(bool(copy.get("settings"))),
                  "calendar": sum(row["kind"] == "calendar" for row in events),
                  "memos": sum(row["kind"] == "reminder" for row in events),
                  "alarms": len(copy.get("alarms", []))}
        report = {"state": state, "revision": revision, "counts": counts}
        if report == self._reported or self._closed:
            return
        try:
            reply = await self.client.request("retention", report)
        except ApiError as error:
            if 400 <= error.status < 500:
                raise
            return  # A transient reporting failure cannot invalidate an allowed display.
        if reply.get("status") == "acknowledged":
            self._reported = report

    def _project(self, identity, keep, now):
        binding = [self._source, identity["device_id"], identity["owner_id"]]
        source = self._candidate or self._copy or {}
        if source.get("binding") != binding:
            source = {}
        return {"binding": binding, "settings": source.get("settings") if "display" in keep else None,
                "events": [row for row in source.get("events", [])
                           if ("memos" if row["kind"] == "reminder" else "calendar") in keep
                           and (row["visible_until"] is None or row["visible_until"] > now)],
                "alarms": [row for row in source.get("alarms", []) if "alarms" in keep and row["starts_at"] >= now]}

    def _active_copy(self, data):
        display = data["display"]
        identity = display["identity"]
        return {"binding": [self._source, identity["device_id"], identity["owner_id"]],
                "settings": {k: display["settings"][k] for k in ("timezone_offset", "language", "time_format")},
                "events": [{k: row[k] for k in ("text", "time", "kind", "visible_until")} for row in display["events"]
                           if (row.get("kind") == "calendar" or
                               (row.get("kind") == "reminder" and row.get("audience") == "paired"))
                           and "visible_until" in row and (row["visible_until"] is None or number(row["visible_until"]))],
                "alarms": [{"name": row["name"], "starts_at": row["starts_at"]} for row in data["alarms"]["alarms"]]}

    async def _paused_snapshot(self):
        online = True
        try:
            view = await self.client.retention()
        except ApiError as error:
            if not self._paused or error.status not in (0, 500, 502, 503, 504) or error.code == "invalid_response":
                raise
            view = dict(self._paused, server_timestamp=self.server_now())
            online = False
        if self._closed:
            raise UpdateFailed("Integration unloaded")
        if self.entry.data.get("device_id", view["device_id"]) != view["device_id"]:
            raise ApiError("display_scope_changed", 409)
        if view["state"] == "active":
            self._paused = None
            await self._save_copy(None)
            return None
        self._cancel_alarms()
        self._acknowledgements = []
        if view["state"] == "revoked":
            self._paused = None
            self._clear_private()
            await self._save_copy(None)
            await self._report("revoked", view["revision"], {})
            raise UpdateFailed("sync_revoked")
        now, sampled_at = view["server_timestamp"], monotonic()
        copy = self._project(view, view["keep"], now)
        if not self._paused or self._paused["revision"] != view["revision"]:
            self._clear_private()
        await self._save_copy(copy)
        public = []
        if online:
            await self._report("paused", view["revision"], copy)
            if view["public_memos"]:
                try:
                    public = [dict(row, visible_until=now + 30000) for row in await self.client.public_memos()]
                except ApiError:
                    pass
        self._paused = view
        # The HA card must stay connected to this coordinator. No private server lease is renewed.
        common = {"server_timestamp": now, "lease": {"expires_at": now + 300000}}
        settings = copy["settings"] or {"timezone_offset": 0, "time_format": "24h", "language": "en"}
        return {"paused": True, "sampled_at": sampled_at, "status": {},
                "display": dict(common, events=public + copy["events"], settings=settings),
                "alarms": dict(common, alarms=copy["alarms"], enabled_count=len(copy["alarms"]))}

    async def _read_snapshot(self):
        if self._paused or self._copy or self._candidate is not None:
            projected = await self._paused_snapshot()
            if projected is not None:
                return projected
        try:
            data = await self.client.snapshot(self._acknowledgements)
        except ApiError as error:
            if error.status != 403 or error.code not in ("sync_paused", "sync_revoked"):
                raise
            previous = self.data
            self._clear_private()
            if error.code == "sync_revoked":
                await self._save_copy(None)
            else:
                # Stop event delivery before awaiting the server, and hold the candidate only in memory.
                self._candidate = self._active_copy(previous) if previous and previous["display"].get("retention_revision") else {}
            projected = await self._paused_snapshot()
            if projected is not None:
                return projected
            raise ApiError("display_scope_changed", 409) from None
        device = data["display"]["identity"]["device_id"]
        if self.entry.data.get("device_id", device) != device:
            raise ApiError("display_scope_changed", 409)
        if version := data["display"].get("retention_revision"):
            await self._report("active", version, self._active_copy(data))
        return data

    async def _async_update_data(self):
        try:
            result = await self._read_snapshot()
        except (OSError, TypeError, KeyError, ValueError) as error:
            self._paused = None
            self._clear_private()
            raise UpdateFailed("Unable to apply retention") from error
        except ApiError as error:
            if error.status in (401, 403, 409) or error.code == "invalid_response":
                self._clear_private()
                self._paused = None
                if error.status in (401, 403):
                    await self._save_copy(None)
            if error.status == 401:
                raise ConfigEntryAuthFailed("Rejoin with a new WebClock invitation") from None
            raise UpdateFailed(error.code) from None
        if self._closed:
            raise UpdateFailed("Integration unloaded")
        self.clock_anchor = result["alarms"]["server_timestamp"]
        self.sampled_at = result["sampled_at"]
        expiry = min(result[key]["lease"]["expires_at"] for key in ("display", "alarms"))
        remaining = (expiry - self.server_now()) / 1000
        if remaining <= 0:
            self._clear_private()
            raise UpdateFailed("Authorization lease expired")
        self.private_valid = True
        self.deadline = monotonic() + remaining
        self.wall_deadline = time() + remaining
        if self._lease_timer:
            self._lease_timer.cancel()
        self._lease_timer = self.hass.loop.call_later(remaining, self._clear_private)
        # Acknowledge only sync requests received BEFORE this successful full fetch.
        self._acknowledgements = [row["id"] for row in result["status"].get("commands", [])
                                  if row.get("action") == "sync" and isinstance(row.get("id"), str)]
        if not result.get("paused"):
            self._schedule_alarms(result)
        return result

    def _cancel_alarms(self):
        for timer in self._alarm_timers:
            timer.cancel()
        self._alarm_timers.clear()

    def _clear_private(self):
        self.private_valid = False
        self._cancel_alarms()
        self._acknowledgements = []
        if self._lease_timer:
            self._lease_timer.cancel()
            self._lease_timer = None
        if self.data:
            self.data = None
            self.async_update_listeners()

    def _schedule_alarms(self, result):
        self._cancel_alarms()
        if not self.entry.options.get(CONF_EMIT, False):
            return
        now = self.server_now()
        identity = result["display"]["identity"]["identity_revision"]
        for alarm in result["alarms"]["alarms"]:
            # No replay after restart, resume or an offline gap.
            delay = (alarm["starts_at"] - now) / 1000
            if delay <= 0 or delay >= self.deadline - monotonic():
                continue
            key = result["display"]["identity"]["device_id"] + ":" + alarm["occurrence_id"]
            if key in self._fired:
                continue
            self._alarm_timers.append(self.hass.loop.call_later(
                delay, self._start_alarm, alarm, key, identity))

    def _start_alarm(self, alarm, key, identity):
        if not self._closed:
            self.hass.async_create_task(self._fire_alarm(alarm, key, identity))

    async def _fire_alarm(self, alarm, key, identity):
        if (self._closed or self._paused or not self.lease_valid() or key in self._fired
                or not self.entry.options.get(CONF_EMIT, False)
                or self.data["display"]["identity"]["identity_revision"] != identity):
            return
        # Persist before publishing: a crash can lose an event, but never replay it.
        # ponytail: at-most-once local delivery; distributed speaker coordination belongs to HA automations.
        now = self.server_now()
        if not 0 <= now - alarm["starts_at"] < 2000:
            return
        self._fired = {key: value for key, value in self._fired.items() if value > now - 86_400_000}
        self._fired[key] = alarm["starts_at"]
        try:
            await self._store.async_save(self._fired)
        except (OSError, ValueError):
            _LOGGER.error("Unable to persist WebClock alarm delivery; event suppressed")
            return
        if (self._closed or self._paused or not self.lease_valid()
                or not 0 <= self.server_now() - alarm["starts_at"] < 2000
                or self.data["display"]["identity"]["identity_revision"] != identity
                or alarm not in self.data["alarms"]["alarms"]):
            return
        self.hass.bus.async_fire("webclock_alarm", {
            "entry_id": self.entry.entry_id, "device_id": self.data["display"]["identity"]["device_id"],
            "occurrence_id": alarm["occurrence_id"], "alarm_id": alarm["id"],
            "name": alarm["name"], "starts_at": alarm["starts_at"],
        })

    def close(self):
        self._closed = True
        self._candidate = None
        self._clear_private()
