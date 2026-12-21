const { test } = require('node:test');
const assert = require('node:assert/strict');
const S = require('../shared/sync.js');

const base = { id: 'existing', name: '起床', time: '07:30', enabled: true,
    rule: { weekdays: [1, 2, 3, 4, 5] }, targets: { group_ids: ['bedroom'], device_ids: [] } };
const latest = (fields, revision = 'r2') => ({ schedule: { ...base, ...fields }, revision });

test('alarm duration uses ten minutes for older rows and can be set and reset', () => {
    const remote = S.adopt(base, 'r1');
    assert.equal(remote.desired.ring_duration_minutes, 10);
    remote.desired.ring_duration_minutes = 3;
    const flight = S.plan(remote, 'client');
    assert.deepEqual(flight.body, { ring_duration_minutes: 3 });
    const saved = S.acknowledge(remote, flight, latest({ ring_duration_minutes: 3 }));
    saved.desired.ring_duration_minutes = 10;
    assert.deepEqual(S.plan(saved, 'client').body, { ring_duration_minutes: 10 });
});

test('queued duration changes require server support without changing the saved request', () => {
    const remote = S.adopt(base, 'r1');
    remote.desired.name = 'New name';
    assert.equal(S.requiresServerDuration(remote), false);
    remote.desired.ring_duration_minutes = 4;
    assert.equal(S.requiresServerDuration(remote), true);
    remote.flight = S.plan(remote, 'client');
    remote.desired.ring_duration_minutes = 10;
    assert.equal(S.requiresServerDuration(remote), true);
    assert.deepEqual(S.plan(remote, 'client').body, { name: 'New name', ring_duration_minutes: 4 });
    remote.flight = null;
    remote.desired = null;
    assert.equal(S.requiresServerDuration(remote), false);
});

test('once dates use the intended clock and survive midnight', () => {
    const moment = new Date('2026-12-01T16:05:00Z');
    assert.equal(S.dateAt('00:05', 'Asia/Taipei', moment), '2026-12-03');
    assert.equal(S.dateAt('07:30', 'Asia/Taipei', moment), '2026-12-02');
    const date = new Date('2026-12-01T08:00:00');
    assert.equal(S.nextLocal({ phone: true, enabled: true, days: [], time: '07:30', date: '2026-12-01' }, date), null);
    assert.equal(S.nextLocal({ phone: false, enabled: true, days: [3], time: '07:30' }, date), null);
});

test('next weekly alarm uses ISO weekdays and next permitted local date', () => {
    const now = new Date(2026, 11, 4, 20, 0); // Friday
    const alarm = { phone: true, enabled: true, days: [1, 5], time: '07:30' };
    assert.equal(S.nextLocal(alarm, now).getTime(), new Date(2026, 11, 7, 7, 30).getTime());
});

test('skipping a weekly phone alarm advances one occurrence and resumes the regular cadence', () => {
    const alarm = { phone: true, enabled: true, days: [1], time: '07:30', skipDate: '2026-12-07' };
    const before = new Date(2026, 11, 6, 20);
    assert.equal(S.nextLocal(alarm, before).getTime(), new Date(2026, 11, 14, 7, 30).getTime());
    assert.equal(S.nextLocal({ ...alarm, skipDate: null }, before).getTime(), new Date(2026, 11, 7, 7, 30).getTime());
    assert.equal(S.nextLocal(alarm, new Date(2026, 11, 14, 8)).getTime(), new Date(2026, 11, 21, 7, 30).getTime());
});

test('Taipei weekly preview shows the next scheduled day after a skipped date', () => {
    const before = new Date('2026-12-04T16:30:00Z');
    const skipped = '2026-12-07T07:30:00+08:00';
    assert.equal(S.nextTaipei(base, before), skipped);
    assert.equal(S.nextTaipei({ ...base, skipped_occurrences: [skipped] }, before), '2026-12-08T07:30:00+08:00');
});

test('Taipei date rules use the specified future dates across the phone day boundary', () => {
    const rule = { dates: ['2026-12-06', '2026-12-05'] };
    const schedule = { ...base, rule };
    assert.equal(S.nextTaipei(schedule, new Date('2026-12-04T23:29:00Z')), '2026-12-05T07:30:00+08:00');
    assert.equal(S.nextTaipei(schedule, new Date('2026-12-04T23:31:00Z')), '2026-12-06T07:30:00+08:00');
    assert.equal(S.nextTaipei(schedule, new Date('2026-12-06T00:00:00Z')), null);
});

test('a queued skip is attached to its original occurrence, even after turning off is acknowledged', () => {
    const prior = S.adopt(base, 'r1');
    prior.desired.enabled = false;
    const disable = S.plan(prior, 'client-a');
    const skipped = '2026-12-07T07:30:00+08:00';
    prior.desired.enabled = true;
    prior.desired.skipped_occurrences = [skipped];
    const queued = S.acknowledge(prior, disable, latest({ enabled: false }));
    const flight = S.plan(queued, 'client-a');
    assert.deepEqual(flight.body, { enabled: true, skipped_occurrences: [skipped] });
    assert.equal(flight.match, 'r2');
    queued.flight = flight;
    assert.equal(S.reconcile(queued, latest({ time: '08:30', enabled: false }, 'r3')).issue, 'conflict');
    const receipt = S.reconcile(queued, latest({ skipped_occurrences: [skipped] }, 'r3'));
    assert.equal(S.plan(receipt, 'client-a'), null);
});

test('an uncertain creation replays its original payload after the user edits', () => {
    const prior = { id: null, base: null, desired: S.shape(base), flight: null, issue: null };
    prior.flight = S.plan(prior, 'client-a');
    prior.desired.time = '08:00';
    assert.equal(S.plan(prior, 'client-a'), prior.flight);
    assert.equal(prior.flight.body.schedule.time, '07:30');
    assert.match(prior.flight.body.request_id, /^[a-f\d-]{36}$/);
    const result = S.acknowledge(prior, prior.flight, latest({}, 'r1'));
    assert.deepEqual(S.plan(result, 'client-a').body, { time: '08:00' });
});

test('a delayed acknowledgement keeps edits that arrived while the write was in flight', () => {
    const prior = S.adopt(base, 'r1');
    prior.desired.time = '08:00';
    prior.flight = S.plan(prior, 'client-a');
    prior.desired.time = '08:30';
    const found = S.reconcile(prior, latest({ name: '遠端新名稱', time: '08:00' }));
    assert.deepEqual(found.desired, { ...S.shape(base), name: '遠端新名稱', time: '08:30' });
    assert.deepEqual(S.plan(found, 'client-a').body, { time: '08:30' });
});

test('different edited fields merge and the original revision is replaced by the observed revision', () => {
    const prior = S.adopt(base, 'r1');
    prior.desired.name = '手機新名稱';
    prior.flight = S.plan(prior, 'client-a');
    assert.equal(prior.flight.match, 'r1');
    const next = S.reconcile(prior, latest({ time: '08:00' }));
    assert.equal(next.issue, null);
    assert.equal(next.desired.time, '08:00');
    assert.equal(S.plan(next, 'client-a').match, 'r2');
    assert.deepEqual(S.plan(next, 'client-a').body, { name: '手機新名稱' });
});

test('concurrent changes to the same field stay visible and await an explicit choice', () => {
    const prior = S.adopt(base, 'r1');
    prior.desired.time = '08:30';
    prior.flight = S.plan(prior, 'client-a');
    const next = S.reconcile(prior, latest({ time: '09:30' }));
    assert.equal(next.issue, 'conflict');
    assert.equal(next.base.time, '09:30');
    assert.equal(next.desired.time, '08:30');
    assert.equal(S.plan(next, 'client-a'), null);
});

test('delete waits for outstanding create acknowledgement and remembers the Server id', () => {
    const prior = { id: null, base: null, desired: S.shape(base), flight: null, issue: null };
    prior.flight = S.plan(prior, 'client-a');
    prior.desired = null;
    const next = S.acknowledge(prior, prior.flight, latest({}, 'r1'));
    assert.deepEqual(S.plan(next, 'client-a'), { method: 'DELETE', route: '/alarms/existing', match: 'r1' });
    assert.equal(S.reconcile(next, null), null);
});

test('Server target order is not treated as an edit', () => {
    const one = S.shape({ ...base, targets: { group_ids: ['right', 'left'] } });
    const two = S.shape({ ...base, targets: { group_ids: ['left', 'right'], device_ids: [] } });
    assert.deepEqual(S.diff(one, two), {});
});

test('offline calendar agrees with server dates including substitute leave, weekends and make-up work', () => {
    const data = require('../../webclock/data/taiwan_calendar.json');
    for (let d = Date.parse(data.coverage.start); d <= Date.parse(data.coverage.end); d += 86400000) {
        const day = new Date(d), iso = day.toISOString().slice(0, 10);
        assert.equal(S.calendar.workday(iso), data.makeup_workdays.includes(iso) ||
            (![0, 6].includes(day.getUTCDay()) && !data.holidays[iso]), iso);
    }
    assert.equal(S.calendar.workday('2028-01-03'), false);
    const before = new Date(2026, 11, 24, 23);
    const alarm = { phone: true, enabled: true, days: [5], time: '08:00', skipHolidays: true };
    assert.equal(S.localDay(S.nextLocal(alarm, before)), '2027-01-08');
    assert.equal(S.localDay(S.nextLocal({ ...alarm, skipDate: '2027-01-08' }, before)), '2027-01-15');
    assert.equal(S.nextLocal({ ...alarm, days: [], date: '2026-12-25' }, before), null);
    assert.equal(S.nextTaipei({ ...base, skip_holidays: true }, new Date('2026-12-24T20:00:00+08:00')),
        '2026-12-28T07:30:00+08:00');
    const remote = S.adopt({ ...base, skip_holidays: true }, 'v1');
    remote.desired.skip_holidays = false;
    assert.deepEqual(S.plan(remote, 'phone').body, { skip_holidays: false });
});
