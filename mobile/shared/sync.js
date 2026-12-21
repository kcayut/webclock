/* The native bridge persists this journal before any write reaches the Server. */
(() => {
    const calendar = typeof module !== 'undefined' ? require('./workdays.js') : globalThis.ClockCalendar;
    const clone = value => JSON.parse(JSON.stringify(value));
    const canonical = value => JSON.stringify(value, (_, entry) => {
        if (!entry || typeof entry !== 'object' || Array.isArray(entry)) return entry;
        return Object.fromEntries(Object.keys(entry).sort().map(key => [key, entry[key]]));
    });
    const equal = (a, b) => canonical(a) === canonical(b);
    const defaultRingMinutes = 10;
    const fields = ['name', 'time', 'rule', 'enabled', 'targets', 'skipped_occurrences', 'skip_holidays', 'ring_duration_minutes'];
    const shape = schedule => ({ name: schedule.name, time: schedule.time, rule: schedule.rule || {},
        enabled: schedule.enabled !== false, targets: { device_ids: [...(schedule.targets?.device_ids || [])].sort(),
            group_ids: [...(schedule.targets?.group_ids || [])].sort() },
        skip_holidays: !!schedule.skip_holidays,
        skipped_occurrences: [...(schedule.skipped_occurrences || [])],
        ring_duration_minutes: schedule.ring_duration_minutes ?? defaultRingMinutes });
    const path = id => '/alarms/' + encodeURIComponent(id);

    function dateAt(time, zone, now = new Date()) {
        const options = { year: 'numeric', month: '2-digit', day: '2-digit', hour: '2-digit',
            minute: '2-digit', hourCycle: 'h23', timeZone: zone };
        const parts = Object.fromEntries(new Intl.DateTimeFormat('en-CA', options)
            .formatToParts(now).map(({ type, value }) => [type, value]));
        const day = new Date(Date.UTC(+parts.year, +parts.month - 1, +parts.day + Number(time <= parts.hour + ':' + parts.minute)));
        return day.toISOString().slice(0, 10);
    }

    const localDay = date => [date.getFullYear(), date.getMonth() + 1, date.getDate()]
        .map(value => String(value).padStart(2, '0')).join('-');

    function nextLocal(alarm, now = new Date()) {
        if (!alarm.phone || !alarm.enabled) return null;
        const [hour, minute] = alarm.time.split(':').map(Number);
        if (!alarm.days.length) {
            const time = new Date(alarm.date + 'T' + alarm.time + ':00');
            return time > now && (!alarm.skipHolidays || calendar.workday(alarm.date)) ? time : null;
        }
        for (let day = 0; day <= (alarm.skipHolidays ? 366 : 14); day++) {
            const time = new Date(now.getFullYear(), now.getMonth(), now.getDate() + day, hour, minute);
            if (time > now && alarm.days.includes(time.getDay() || 7) && alarm.skipDate !== localDay(time) &&
                (!alarm.skipHolidays || calendar.workday(localDay(time)))) return time;
        }
        return null;
    }

    function nextTaipei(schedule, now) {
        const skips = new Set((schedule.skipped_occurrences || []).map(Date.parse));
        const occurrence = day => day + 'T' + schedule.time + ':00+08:00';
        const upcoming = iso => Date.parse(iso) > now && !skips.has(Date.parse(iso)) &&
            (!schedule.skip_holidays || calendar.workday(iso.slice(0, 10)));
        if (schedule.rule.dates?.length) return [...schedule.rule.dates].sort().map(occurrence).find(upcoming) ?? null;
        const days = schedule.rule.weekdays ?? [1, 2, 3, 4, 5, 6, 7];
        const first = new Date(now.getTime() + 8 * 3600_000);
        first.setUTCHours(0, 0, 0, 0);
        for (let i = 0; i <= 7 * (skips.size + 1) + (schedule.skip_holidays ? 366 : 0); i++) {
            const day = new Date(first.getTime() + i * 86400_000);
            const iso = occurrence(day.toISOString().slice(0, 10));
            if (days.includes(day.getUTCDay() || 7) && upcoming(iso)) return iso;
        }
        return null;
    }

    function adopt(schedule, revision = schedule.revision) {
        const value = shape(schedule);
        return { id: schedule.id, revision, base: value, desired: clone(value), flight: null, issue: null };
    }

    function diff(before, after) {
        return Object.fromEntries(fields.flatMap(key => {
            const fallback = key === 'skip_holidays' ? false : key === 'skipped_occurrences' ? [] : key === 'ring_duration_minutes' ? defaultRingMinutes : undefined;
            const value = after[key] ?? fallback;
            return equal(before[key] ?? fallback, value) ? [] : [[key, value]];
        }));
    }

    function uuid() {
        const bytes = crypto.getRandomValues(new Uint8Array(16));
        bytes[6] = (bytes[6] & 15) | 64;
        bytes[8] = (bytes[8] & 63) | 128;
        const hex = Array.from(bytes, value => value.toString(16).padStart(2, '0')).join('');
        return hex.replace(/^(.{8})(.{4})(.{4})(.{4})(.{12})$/, '$1-$2-$3-$4-$5');
    }

    function plan(remote, client) {
        if (remote.issue) return null;
        if (remote.flight) return remote.flight;
        if (!remote.id) {
            if (!remote.desired) return null;
            const schedule = clone(remote.desired);
            if (schedule.ring_duration_minutes === defaultRingMinutes) delete schedule.ring_duration_minutes;
            return { method: 'POST', route: '/alarms', client, body: { request_id: uuid(), schedule } };
        }
        if (!remote.desired) return { method: 'DELETE', route: path(remote.id), match: remote.revision };
        const body = diff(remote.base, remote.desired);
        return Object.keys(body).length ? { method: 'PATCH', route: path(remote.id), match: remote.revision, body } : null;
    }

    function requiresServerDuration(remote) {
        if (remote.flight) {
            const body = remote.flight.body;
            return 'ring_duration_minutes' in (body?.schedule ?? body ?? {});
        }
        return !!remote.desired && (remote.desired.ring_duration_minutes ?? defaultRingMinutes) !==
            (remote.base?.ring_duration_minutes ?? defaultRingMinutes);
    }

    function acknowledge(remote, flight, result) {
        const old = flight.method === 'POST' ? flight.body.schedule :
            flight.method === 'PATCH' ? { ...remote.base, ...flight.body } : null;
        const next = flight.method === 'DELETE' ? null : adopt(result.schedule, result.revision);
        if (next && remote.desired) next.desired = { ...next.base, ...diff(old, remote.desired) };
        if (next && !remote.desired) next.desired = null;
        if (!next && remote.desired) return { id: null, base: null, desired: remote.desired, flight: null, issue: null };
        return next;
    }

    function reconcile(remote, latest) {
        if (!latest) {
            if (!remote.desired) return null;
            return { ...remote, flight: null, issue: 'gone' };
        }
        const current = adopt(latest.schedule, latest.revision);
        if (remote.flight?.method === 'PATCH' && Object.entries(remote.flight.body)
            .every(([key, value]) => equal(value, current.base[key]))) return acknowledge(remote, remote.flight, latest);
        if (!remote.desired) {
            return { ...remote, base: current.base, revision: current.revision, flight: null, issue: 'conflict' };
        }
        const changed = diff(remote.base, remote.desired);
        const serverChanges = diff(remote.base, current.base);
        const collision = Object.keys(changed).some(key => key in serverChanges && !equal(changed[key], serverChanges[key])) ||
            ('skipped_occurrences' in changed && ('time' in serverChanges || 'rule' in serverChanges));
        return { ...current, desired: { ...current.base, ...changed }, issue: collision ? 'conflict' : null };
    }

    function retention(value, profile) {
        if (!value || !['active', 'paused', 'revoked'].includes(value.state) ||
            typeof value.revision !== 'string' || !/^[a-f0-9]{64}$/i.test(value.revision) ||
            typeof value.owner_id !== 'string' || !value.owner_id || value.owner_id !== profile.owner ||
            typeof value.client_id !== 'string' || !value.client_id || value.client_id !== profile.client ||
            !Array.isArray(value.keep) || !value.keep.every(item => ['display', 'memos', 'calendar', 'alarms', 'ringtones'].includes(item)) ||
            new Set(value.keep).size !== value.keep.length || typeof value.public_memos !== 'boolean' ||
            !Number.isSafeInteger(value.server_timestamp) || value.server_timestamp < 0) return null;
        return { state: value.state, revision: value.revision, keep: value.keep, url: profile.url,
            owner: value.owner_id, client: value.client_id };
    }

    function reviewAlarm(remote, latest) {
        if (!remote.id || remote.issue || latest?.revision === remote.revision) return remote;
        return reconcile(remote, latest && { schedule: latest, revision: latest.revision });
    }

    const sync = { calendar, clone, uuid, dateAt, localDay, nextLocal, nextTaipei, shape, adopt, diff, plan, acknowledge, reconcile,
        equal, defaultRingMinutes, requiresServerDuration, retention, reviewAlarm };
    if (typeof module !== 'undefined') module.exports = sync;
    else globalThis.ClockSync = sync;
})();
