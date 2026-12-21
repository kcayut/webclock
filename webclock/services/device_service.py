"""Persist device reports and commands until the device acknowledges them."""

from collections import OrderedDict
from copy import deepcopy
from datetime import datetime, timedelta, timezone
import re
import time
from uuid import uuid4

from . import local_alarms
from .storage import load_json, save_json, storage_lock

REPORT_FIELDS = {"firmware", "config_revision", "schedule_revision", "holiday_revision"}
CAPABILITY_FIELDS = {"display", "audio", "vibration", "light", "notifications", "background", "calendar"}
SYNC_ACK_TIMEOUT_SECONDS = 300
# Managed alarm renewals are frequent. Keep the last offered snapshot in memory.
_alarm_offers = OrderedDict()


def _alarm_offer_key(path, owner_id, device_id, scope):
    return path, owner_id, device_id, scope['group_id'], scope['assignment_revision']


def _text(value, field, maximum=128):
    if not isinstance(value, str) or not value.strip() or len(value) > maximum:
        raise ValueError(f"{field} must be a non-empty string (max {maximum})")
    return value.strip()


def _identifier(value):
    if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", value):
        raise ValueError("id must contain 1-64 letters, numbers, underscores or hyphens")
    return value


def _now():
    return datetime.now(timezone.utc).isoformat()


def _online(last_seen, now):
    return bool(last_seen) and 0 <= (now - datetime.fromisoformat(last_seen)).total_seconds() < 120


def _capabilities(value):
    if not isinstance(value, dict) or not value or set(value) - CAPABILITY_FIELDS:
        raise ValueError("capabilities must be a non-empty object with known fields")
    if any(type(supported) is not bool for supported in value.values()):
        raise ValueError("capability values must be booleans")
    return deepcopy(value)


def _sync_status(device):
    pending = [command for command in device.get("commands", []) if command.get("action") == "sync"]
    if pending:
        command = pending[0]
        requested_at = command.get("created_at")
        try:
            timeout = datetime.fromisoformat(requested_at) + timedelta(seconds=SYNC_ACK_TIMEOUT_SECONDS)
            timed_out = datetime.fromisoformat(_now()) >= timeout
            timeout_at = timeout.isoformat()
        except (TypeError, ValueError):
            timed_out, timeout_at = False, None
        return {"state": "timed_out" if timed_out else "pending",
                "command_id": command.get("id"), "requested_at": requested_at,
                "timeout_at": timeout_at}
    acknowledged = device.get("last_sync_ack")
    if isinstance(acknowledged, dict):
        return {"state": "confirmed",
                "command_id": acknowledged.get("command_id"),
                "requested_at": acknowledged.get("requested_at"),
                "acknowledged_at": acknowledged.get("acknowledged_at")}
    return {"state": "idle"}


class DeviceService:
    def __init__(self, state_path):
        self.path = state_path

    def _load(self):
        devices = load_json(self.path, {})
        if not isinstance(devices, dict):
            raise ValueError("Invalid stored device data")
        return devices

    @staticmethod
    def _public(device):
        fields = {"id", "registered_at", "last_seen"} | REPORT_FIELDS
        result = {key: deepcopy(value) for key, value in device.items() if key in fields}
        reported_name = device.get("reported_name", device.get("name"))
        admin_name = device.get("admin_name")
        result.update(name=admin_name or reported_name,
                      reported_name=reported_name,
                      admin_name=admin_name,
                      device_type=deepcopy(device.get("device_type")),
                      capabilities=deepcopy(device.get("capabilities")),
                      capabilities_reported_at=device.get("capabilities_reported_at"))
        result["commands"] = [
            {key: deepcopy(command[key]) for key in ("id", "action", "created_at") if key in command}
            for command in device.get("commands", []) if command.get("action") == "sync"
        ]
        result["sync_status"] = _sync_status(device)
        if "alarm_sync" in device:
            result["alarm_sync"] = deepcopy(device["alarm_sync"])
        result["online"] = _online(result.get("last_seen"), datetime.now(timezone.utc))
        return result

    def register(self, data, authorized_ids=None, *, used_shared_key=None):
        fields = {"id", "name", "device_type", "capabilities"}
        if not isinstance(data, dict) or set(data) - fields:
            raise ValueError("Invalid registration fields")
        device_id = _identifier(data.get("id"))
        name = _text(data.get("name"), "name", 100)
        device_type = _text(data["device_type"], "device_type", 50) if "device_type" in data else None
        capabilities = _capabilities(data["capabilities"]) if "capabilities" in data else None
        with storage_lock:
            devices = self._load()
            if device_id not in devices and len(devices) >= 100 and authorized_ids is not None:
                # Managed mode cannot use legacy observations as authority.
                # Prune only at capacity, in the same write as the new report.
                devices = {key: row for key, row in devices.items() if key in authorized_ids}
            if device_id not in devices and len(devices) >= 100:
                raise ValueError("Device limit reached (100)")
            device = devices.get(device_id, {"id": device_id, "registered_at": _now(), "commands": []})
            device.setdefault("reported_name", device.get("name", name))
            device["reported_name"] = name
            device["name"] = device.get("admin_name") or name
            if device_type is not None:
                device["device_type"] = device_type
            if capabilities is not None:
                device["capabilities"] = capabilities
                device["capabilities_reported_at"] = _now()
            if used_shared_key is not None:
                device["used_shared_key"] = used_shared_key
            devices[device_id] = device
            save_json(self.path, devices)
            return self._public(device)

    def report(self, data, *, used_shared_key=None, secure=None):
        fields = {"id", "acknowledged_commands", "device_type", "capabilities"} | REPORT_FIELDS
        if not isinstance(data, dict) or set(data) - fields:
            raise ValueError("Invalid device status fields")
        device_id = _identifier(data.get("id"))
        report = {key: _text(data[key], key) for key in REPORT_FIELDS if key in data}
        if "device_type" in data:
            report["device_type"] = _text(data["device_type"], "device_type", 50)
        if "capabilities" in data:
            report["capabilities"] = _capabilities(data["capabilities"])
            report["capabilities_reported_at"] = _now()
        acknowledgements = data.get("acknowledged_commands", [])
        if not isinstance(acknowledgements, list) or len(acknowledgements) > 100:
            raise ValueError("acknowledged_commands must be a list (max 100)")
        for command_id in acknowledgements:
            _identifier(command_id)
        report["last_seen"] = _now()
        if secure is not None:
            report["last_transport"] = "https" if secure else "http"
        if secure:
            report["last_https_seen"] = report["last_seen"]
        if used_shared_key is not None:
            report["used_shared_key"] = used_shared_key
        with storage_lock:
            devices = self._load()
            if device_id not in devices:
                raise KeyError(device_id)
            device = devices[device_id]
            device.update(report)
            commands = device.get("commands", [])
            acknowledged = [command for command in commands
                            if command.get("action") == "sync" and command.get("id") in acknowledgements]
            if acknowledged:
                command = acknowledged[-1]
                device["last_sync_ack"] = {"command_id": command.get("id"),
                                           "requested_at": command.get("created_at"),
                                           "acknowledged_at": report["last_seen"]}
            device["commands"] = [command for command in commands
                                  if command.get("action") != "sync" or command["id"] not in acknowledgements]
            save_json(self.path, devices)
            public = self._public(device)
            return {"device": public, "commands": deepcopy(public["commands"])}

    def rename(self, device_id, data):
        device_id = _identifier(device_id)
        if not isinstance(data, dict) or set(data) != {"name"}:
            raise ValueError("Expected one administrator name")
        name = _text(data["name"], "name", 100)
        with storage_lock:
            devices = self._load()
            if device_id not in devices:
                raise KeyError(device_id)
            device = devices[device_id]
            device.setdefault("reported_name", device.get("name"))
            device["admin_name"] = name
            device["name"] = name
            save_json(self.path, devices)
            return self._public(device)

    def list(self, local_alarm_identities=None):
        with storage_lock:
            rows = []
            for device in self._load().values():
                row = self._public(device)
                identity = (local_alarm_identities or {}).get(row['id'])
                mirror = device.get('local_alarms')
                if identity and isinstance(mirror, dict) and mirror.get('scope') == local_alarms.scope(identity):
                    row['local_alarms_available'] = True
                # Keep connection metadata out of the firmware registration and status responses.
                used_shared_key = device.get("used_shared_key")
                if type(used_shared_key) is bool:
                    row["used_shared_key"] = used_shared_key
                rows.append(row)
            return rows

    def exchange_local_alarms(self, identity, changes, *, native=False, authorized_ids=None, include_origins=False, sources=None):
        # The caller holds storage_lock from identity validation through this exchange.
        local_alarms.validate_changes(changes)
        with storage_lock:
            devices = self._load()
            device_id = identity['device_id']
            device = devices.get(device_id)
            mirror = device.get('local_alarms') if device is not None else None
            scope = local_alarms.scope(identity)
            if mirror is not None:
                local_alarms.validate_mirror(mirror)
            initialize = mirror is None or mirror['scope'] != scope
            if initialize and not native:
                raise KeyError(device_id)
            if initialize:
                if device is None:
                    if len(devices) >= 100 and authorized_ids is not None:
                        allowed_ids = authorized_ids()
                        devices = {key: row for key, row in devices.items() if key in allowed_ids}
                    if len(devices) >= 100:
                        raise ValueError('Device limit reached (100)')
                    device = devices[device_id] = {'id': device_id, 'reported_name': 'WebClock device',
                                                   'registered_at': _now(), 'commands': []}
                mirror = device['local_alarms'] = {'scope': scope, 'slots': local_alarms.empty_slots()}
                device.pop('local_alarm_deletions', None)
            deleted = local_alarms.deletion_revisions(device)
            origins = mirror.get('origins', [None] * local_alarms.SLOT_COUNT)
            updated = local_alarms.apply_changes(mirror['slots'], changes, strict=not native,
                                                 origins=origins, sources=sources, deleted=deleted)
            if updated:
                mirror['origins'] = origins
                if any(deleted):
                    device['local_alarm_deletions'] = deleted
            if initialize or updated:
                save_json(self.path, devices)
            result = {'slots': mirror['slots']}
            if native and sources is not None:
                result['origin_codes'] = local_alarms.encode_sources(origins)
                if any(deleted):
                    result['deleted_revs'] = deleted
            elif include_origins and not native:
                result['origins'] = origins
            return result

    def transport_summary(self, paired, *, exclude):
        with storage_lock:
            devices = self._load()
        devices = {key: row for key, row in devices.items() if key in paired or (exclude is not None and key not in exclude)}
        try:
            https = [device["last_https_seen"] for device in devices.values() if device.get("last_https_seen")]
            observed = {device_id for device_id, device in devices.items() if device.get("last_transport")}
            now = datetime.now(timezone.utc)
            online = sum(_online(seen, now) for seen in https)
        except (AttributeError, TypeError) as error:
            raise ValueError("Invalid device transport observations") from error
        return {"https_online": online,
                "https_known": len(https), "unknown_devices": len((paired | devices.keys()) - observed)}

    def ids(self):
        with storage_lock:
            return set(self._load())

    def alarm_ack(self, device_id):
        with storage_lock:
            return self._load().get(device_id, {}).get('alarm_sync')

    def record_alarm_offer(self, identity, snapshot, schedule_revisions):
        key = _alarm_offer_key(self.path, identity['owner_id'], identity['device_id'], identity)
        duration = (snapshot['lease']['expires_at'] - snapshot['lease']['issued_at']) / 1000
        _alarm_offers[key] = (snapshot['revision'], time.monotonic() + duration,
                              schedule_revisions, snapshot['unsupported_schedule_ids'])
        _alarm_offers.move_to_end(key)
        if len(_alarm_offers) > 1024:
            _alarm_offers.popitem(last=False)

    def alarm_offer_status(self, owner_id, device):
        if not (device.get('enabled') and device.get('group_enabled') and not device.get('rejoin_required')):
            return None
        offer = _alarm_offers.get(_alarm_offer_key(self.path, owner_id, device['id'], device))
        if offer is None:
            return None
        version, expires_at, schedules, unsupported = offer
        report = device.get('alarm_sync') or {}
        state = 'pending'
        if expires_at <= time.monotonic():
            state = 'expired'
        elif report.get('revision') == version:
            state = 'applied' if report['clock_ready'] else 'clock_not_ready'
        return dict(state=state, schedules=schedules, unsupported_schedule_ids=unsupported)

    def acknowledge_alarms(self, device_id, revision, sequence, clock_ready):
        with storage_lock:
            devices = self._load()
            device = devices[device_id]
            previous = device.get('alarm_sync')
            if previous and sequence <= previous['sequence']:
                if (sequence == previous['sequence'] and revision == previous['revision']
                        and clock_ready == previous['clock_ready']):
                    return previous
                return None
            stamp = _now()
            ack = dict(revision=revision, sequence=sequence, clock_ready=clock_ready,
                       applied_at=stamp if clock_ready else None, reported_at=stamp)
            device.update(alarm_sync=ack, last_seen=stamp)
            save_json(self.path, devices)
            return ack

    def remove(self, device_id):
        device_id = _identifier(device_id)
        with storage_lock:
            devices = self._load()
            if device_id in devices:
                del devices[device_id]
                save_json(self.path, devices)

    def command(self, device_id, action):
        device_id = _identifier(device_id)
        if action != "sync":
            raise ValueError("Unknown device command")
        with storage_lock:
            devices = self._load()
            if device_id not in devices:
                raise KeyError(device_id)
            commands = devices[device_id]["commands"]
            # Repeated sync requests share one command until acknowledged.
            existing = next(iter(self._public(devices[device_id])["commands"]), None)
            if existing:
                return deepcopy(existing)
            command = {"id": uuid4().hex, "action": action, "created_at": _now()}
            commands.append(command)
            save_json(self.path, devices)
            return deepcopy(command)
