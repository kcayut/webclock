const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

async function phone(linked = true, memoAudiences, { initial, decision, configure, ios = false } = {}) {
    const handlers = {}, timers = {}, requests = [];
    const node = {
        style: {}, classList: { toggle() {} }, contains: () => false, querySelector: () => null,
        querySelectorAll: () => [], setAttribute() {}, removeAttribute() {},
        addEventListener(type, fn) { handlers[type] = fn; }
    };
    const state = { profile: { owner: 'owner', client: 'phone', url: 'https://clock.local', paused: false }, alarms: [], defaults: {},
        cache: { devices: [], groups: [], schedules: [], targets: { devices: [], groups: [] } } };
    if (!linked) state.profile = null;
    Object.assign(state, initial);
    const targets = { ...state.cache.targets, desk_pairing: true, device_pairing_code: true, alarm_ring_duration: true };
    if (memoAudiences) Object.assign(targets, { memo_audiences: memoAudiences,
        devices: [{ id: 'd', name: null }], groups: [{ id: 'g', name: 'Kitchen' }] });
    const bridge = { invite: null, count: 0, decision, journal: state, schedules: state.cache.schedules, postMessage(input) {
        const req = JSON.parse(input);
        requests.push(req);
        let result = { language: 'zh-Hant', mono: 0 };
        const fail = (code, status) => window.clockReply(req.id, { ok: false, code, status });
        if (req.op === 'load') result = this.journal;
        if (req.op === 'save') this.journal = req.state;
        if (req.op === 'api') {
            if (req.route === '/retention') {
                if (req.method === 'GET') {
                    if (this.retentionFailure) return fail(...this.retentionFailure);
                    if (!this.decision) return fail('not_found', 404);
                    result = this.decision;
                } else {
                    if (this.ackFailure) return fail(...this.ackFailure(req));
                    result = { status: 'acknowledged' };
                }
            } else if (this.privateFailure) return fail(...this.privateFailure(req));
            else if (this.failure) return fail(this.failure);
            else if (req.route === '/alarms' && req.method === 'GET') result = { schedules: this.schedules };
            else if (req.route === '/alarms' && req.method === 'POST') {
                const schedule = { ...req.body.schedule, id: 'created', revision: 'acked' };
                this.schedules = [...this.schedules, schedule];
                result = { schedule, revision: schedule.revision };
            }
            else if (req.route.startsWith('/alarms/') && req.method === 'PATCH') {
                const id = req.route.split('/').at(-1);
                const schedule = { ...this.schedules.find(item => item.id === id), ...req.body, revision: 'acked' };
                this.schedules = this.schedules.map(item => item.id === id ? schedule : item);
                result = { schedule, revision: schedule.revision };
            }
            else if (req.route === '/reminders') {
                result = { display_date: '2026-12-05', revision: 'loaded' };
            } else if (req.route === '/devices/pairing-code') {
                if (this.offline) return window.clockReply(req.id, { ok: false, code: 'network' });
                if (req.method === 'POST') this.invite = { id: String(++this.count), status: 'active', used: 0,
                    revision: 'v1', expires_at: new Date(Date.now() + 580000).toISOString(), code: this.count === 1 ? 'AB2345' : 'CD6789' };
                result = req.method === 'GET' ? { invite: this.invite } : this.invite;
            } else result = req.route === '/targets' ? targets : { schedules: [], groups: [], devices: [] };
        }
        if (req.op === 'scanDeskSettings' && req.mode === 'alarmAccess')
            this.deskKeys.push({ name: 'WA345678', pending: true });
        if (req.op.startsWith('scanDesk') && this.scanFailure)
            return window.clockReply(req.id, { ok: false, code: this.scanFailure });
        if (req.op === 'scanDeskPairing' && this.lost) {
            this.lost = false;
            return window.clockReply(req.id, { ok: false, code: 'desk_portal_failed' });
        }
        if (req.op === 'deskAlarmKeys') result = this.deskKeys || [];
        if (req.op === 'deskAlarmForget') this.deskKeys = this.deskKeys.filter(key => key.name !== req.name);
        if (req.op === 'deskAlarm') result = this.deskAlarm?.(req);
        if (req.op === 'unlink' && !req.localOnly && !this.unlinkSuccess) return window.clockReply(req.id, { ok: false, code: 'network' });
        window.clockReply(req.id, { ok: true, result });
    } };
    configure?.(bridge);
    const window = { WC: bridge, webkit: ios ? { messageHandlers: { WC: bridge } } : null,
        scrollTo() {}, addEventListener(name, fn) { handlers[name] = fn; } };
    let now = performance.now();
    const context = { window, document: { body: node, documentElement: node, getElementById: () => node,
        addEventListener() {} }, navigator: { language: 'zh-TW' }, setInterval(fn, ms) { timers[ms] = fn; },
        setTimeout, clearTimeout, performance: { now: () => now }, TextEncoder, crypto: require('node:crypto').webcrypto,
        FormData: class extends Map {
            constructor(form) { super(Object.entries(form.fields || {})); }
            getAll(name) { return this.get(name) || []; }
            get(name) { return super.get(name) ?? null; }
        },
        ClockSync: require('../shared/sync.js'),
        ClockTools: require('../shared/clock-tools.js'), ClockI18n: require('../shared/i18n.js') };
    vm.runInNewContext(fs.readFileSync(require.resolve('../shared/app.js'), 'utf8'), context);
    const settle = () => new Promise(resolve => setImmediate(resolve));
    await settle();
    return { node, requests, bridge, timers, settle, handlers, window, advance(ms) { now += ms; },
        click(task, value) { handlers.click({ target: { closest: () => ({ dataset: { task, value } }) } }); return settle(); },
        toggle(id, checked) {
            handlers.change({ target: { dataset: { toggle: id }, checked, matches: () => false } });
            return settle();
        },
        submit(form, fields, submitter) {
            handlers.submit({ preventDefault() {}, target: { dataset: { form }, fields }, submitter });
            return settle();
        },
        pair(fields) { return this.submit('pair-desk', fields); }
    };
}

const sync = require('../shared/sync.js');
const retention = (state, revision, keep = ['alarms']) => ({ state, revision: revision.repeat(64), owner_id: 'owner',
    client_id: 'phone', keep, public_memos: false, server_timestamp: 1_800_000_000_000 });
const remoteSchedule = { id: 'desk', revision: 'old', name: 'Desk clock', time: '07:30', enabled: true,
    rule: { weekdays: [1, 3, 5] }, targets: { group_ids: ['group'], device_ids: [] } };
const localId = '128990b7-a4bf-4b92-bfe3-62f8b1e038fe';
const alarmJournal = () => ({
    alarms: [{ id: localId, name: 'Phone alarm', time: '06:30', days: [1, 3, 5], date: '', phone: true, enabled: true,
        remote: { ...sync.adopt(remoteSchedule), desired: { ...sync.shape(remoteSchedule), name: 'Pending name' } } }],
    defaults: { phone: false, group_ids: ['group'] }, tools: { cities: ['Asia/Taipei'] },
    cache: { targets: { devices: [], groups: [] }, devices: [], groups: [{ id: 'group', name: 'Private group' }],
        schedules: [remoteSchedule, { ...remoteSchedule, id: 'other-desk', name: 'Read-only alarm' }] }
});
const privateCalls = requests => requests.filter(req => req.op === 'api' && req.route !== '/retention');

for (const ios of [false, true]) {
    test(`clearing received alarms keeps unsent local drafts private until resume (${ios ? 'iOS' : 'Android'} bridge)`, async () => {
        const initial = alarmJournal();
        const desired = { ...sync.shape(remoteSchedule), name: 'Offline draft' };
        initial.alarms.push({ ...initial.alarms[0], id: 'new', name: desired.name, phone: false,
            remote: { id: null, base: null, desired, flight: null, issue: null } });
        const p = await phone(true, null, { initial, decision: retention('paused', 'a', []), ios });
        const ack = p.requests.find(req => req.route === '/retention' && req.method === 'POST');
        assert.equal(ack.body.counts.alarms, 0);
        assert.deepEqual(privateCalls(p.requests), []);
        assert.doesNotMatch(p.node.innerHTML, /Offline draft|Read-only alarm/);
        assert.deepEqual(p.bridge.journal.cache.schedules, []);
        assert.deepEqual(p.bridge.journal.alarms[1]?.remote.desired, desired);

        const resumed = await phone(true, null, { initial: p.bridge.journal, decision: retention('active', 'b'), ios });
        const sends = privateCalls(resumed.requests).filter(req => req.method === 'POST');
        assert.equal(sends.length, 1);
        assert.equal(sends[0].body.schedule.name, desired.name);
        assert.equal(resumed.bridge.journal.cache.schedules.find(item => item.id === 'created').name, desired.name);

        const revoked = await phone(true, null, { initial: p.bridge.journal, decision: retention('revoked', 'c', []), ios });
        assert.deepEqual(privateCalls(revoked.requests), []);
        assert.deepEqual(revoked.bridge.journal.alarms.map(item => item.name), ['Phone alarm']);
    });

    test(`pause preserves the linked scope and queue through local edits and idle checks (${ios ? 'iOS' : 'Android'} bridge)`, async () => {
        const initial = alarmJournal();
        const p = await phone(true, null, { initial, decision: retention('paused', 'a'), ios });
        assert.deepEqual(privateCalls(p.requests), []);
        assert.deepEqual(p.bridge.journal.profile, { url: 'https://clock.local', owner: 'owner', client: 'phone', paused: false });
        assert.match(p.node.innerHTML, /伺服器已暫停私人同步/);
        assert.match(p.node.innerHTML, /Read-only alarm/);
        assert.doesNotMatch(p.node.innerHTML, /data-(toggle|value)="server:other-desk"/);
        const ack = p.requests.find(req => req.route === '/retention' && req.method === 'POST');
        assert.deepEqual(ack.body, { state: 'paused', revision: 'a'.repeat(64), counts: { alarms: 2 } });
        assert.ok(p.requests.some(req => req.op === 'save' && req.id < ack.id && req.state.retention.state === 'paused'));
        await p.toggle(localId, false);
        assert.equal(p.bridge.journal.alarms[0].enabled, false);
        assert.deepEqual(p.bridge.journal.alarms[0].remote, initial.alarms[0].remote);
        const before = p.requests.length;
        p.timers[15000]();
        await p.settle();
        assert.equal(p.requests.length, before);
        p.advance(60_001);
        p.timers[15000]();
        await p.settle();
        assert.deepEqual(p.requests.slice(before).map(req => [req.op, req.method, req.route]), [['api', 'GET', '/retention']]);
    });
}

test('resume reads remote revisions first and leaves a conflicting update for the user', async () => {
    const p = await phone(true, null, { initial: alarmJournal(), decision: retention('paused', 'a') });
    p.bridge.decision = retention('active', 'b');
    p.bridge.schedules = [{ ...remoteSchedule, revision: 'remote-change', name: 'Server name' }];
    const before = p.requests.length;
    p.advance(60_001);
    p.timers[15000]();
    await p.settle();
    const calls = privateCalls(p.requests.slice(before));
    assert.ok(calls.some(req => req.method === 'GET' && req.route === '/alarms'));
    assert.ok(calls.every(req => req.method === 'GET'));
    assert.equal(p.bridge.journal.alarms[0].remote.issue, 'conflict');
    assert.equal(p.bridge.journal.alarms[0].remote.base.name, 'Server name');
    assert.equal(p.bridge.journal.alarms[0].remote.desired.name, 'Pending name');
    await p.click('edit', localId);
    assert.match(p.node.innerHTML, /採用伺服器版本/);
    assert.match(p.node.innerHTML, /以手機變更覆寫/);
});

test('restore sends a compatible pending edit against the fetched revision and does not rearm local alarms', async () => {
    const p = await phone(true, null, { initial: alarmJournal(), decision: retention('paused', 'a') });
    p.bridge.decision = retention('active', 'b');
    p.bridge.schedules = [{ ...remoteSchedule, revision: 'remote-change', time: '07:45' }];
    const before = p.requests.length;
    p.advance(60_001);
    p.timers[15000]();
    await p.settle();
    const calls = privateCalls(p.requests.slice(before));
    const read = calls.find(req => req.method === 'GET' && req.route === '/alarms');
    const write = calls.find(req => req.method === 'PATCH');
    assert.ok(read.id < write.id);
    assert.equal(write.match, 'remote-change');
    assert.deepEqual(write.body, { name: 'Pending name' });
    assert.equal(p.bridge.journal.alarms[0].remote.base.time, '07:45');
    assert.equal(p.bridge.journal.alarms[0].time, '06:30');
    assert.ok(!p.requests.slice(before).some(req => req.arm));
});

test('expired queued single-occurrence alarms are not sent when access resumes', async () => {
    const initial = alarmJournal();
    const pending = initial.alarms[0].remote;
    initial.alarms[0].remote = { ...pending, id: null, base: null, desired: { ...pending.desired, rule: { dates: ['2020-01-01'] } } };
    const p = await phone(true, null, { initial, decision: retention('paused', 'a') });
    p.bridge.decision = retention('active', 'b');
    p.window.clockResume();
    await p.settle();
    assert.equal(p.bridge.journal.alarms[0].remote.issue, 'expired');
    assert.ok(privateCalls(p.requests).every(req => req.method === 'GET'));
});

test('revocation is written before ACK and survives a lost response and process restart', async () => {
    const p = await phone(true, null, { initial: alarmJournal(), decision: retention('revoked', 'c'), configure(bridge) {
        bridge.ackFailure = () => ['network'];
    } });
    const ack = p.requests.find(req => req.method === 'POST');
    const journal = p.bridge.journal;
    assert.deepEqual(ack.body, { state: 'revoked', revision: 'c'.repeat(64), counts: { alarms: 0 } });
    assert.equal(journal.alarms[0].remote, null);
    assert.equal(journal.alarms[0].name, 'Phone alarm');
    assert.deepEqual(journal.tools, { cities: ['Asia/Taipei'] });
    assert.deepEqual(journal.defaults, { phone: false });
    assert.ok(p.requests.some(req => req.op === 'save' && req.id < ack.id && req.state.retention.state === 'revoked'));
    assert.ok(!p.requests.some(req => req.op === 'unlink'));
    assert.deepEqual(privateCalls(p.requests), []);

    const resumed = await phone(true, null, { initial: journal, configure(bridge) {
        bridge.retentionFailure = ['unauthorized', 401];
    } });
    assert.equal(resumed.bridge.journal.profile, null);
    const unlink = resumed.requests.find(req => req.op === 'unlink');
    assert.equal(unlink.scope.client, 'phone');
    assert.equal(unlink.localOnly, true);
    assert.deepEqual(privateCalls(resumed.requests), []);
    assert.match(resumed.node.innerHTML, /已撤銷/);
});

test('a stale acknowledgement re-reads the decision and reports only the retained category count', async () => {
    const p = await phone(true, null, { initial: alarmJournal(), decision: retention('paused', 'a'), configure(bridge) {
        bridge.ackFailure = () => {
            bridge.decision = retention('paused', 'b', ['display']);
            bridge.ackFailure = null;
            return ['revision_conflict', 409];
        };
    } });
    assert.deepEqual(p.requests.filter(req => req.route === '/retention').map(req => [req.method, req.body?.revision, req.body?.counts.alarms]), [
        ['GET', undefined, undefined], ['POST', 'a'.repeat(64), 2], ['GET', undefined, undefined], ['POST', 'b'.repeat(64), 0]
    ]);
    assert.equal(p.bridge.journal.alarms[0].remote, null);
    assert.equal(p.bridge.journal.alarms[0].name, 'Phone alarm');
    assert.doesNotMatch(p.node.innerHTML, /Read-only alarm/);
});

test('a private 403 sync signal records a pending check when retention is temporarily unavailable', async () => {
    for (const code of ['sync_paused', 'sync_revoked']) {
        const p = await phone(true, null, { initial: alarmJournal(), decision: retention('active', 'a'), configure(bridge) {
            bridge.journal.alarms[0].remote.desired.name = remoteSchedule.name;
        } });
        p.bridge.privateFailure = () => {
            p.bridge.retentionFailure = ['unauthorized', 403];
            return [code, 403];
        };
        const before = p.requests.length;
        await p.click('screen', 'devices');
        const apiCalls = p.requests.slice(before).filter(req => req.op === 'api');
        assert.deepEqual(apiCalls.map(req => req.route), ['/retention', '/targets', '/retention']);
        assert.equal(p.bridge.journal.retention.state, 'active');
        assert.equal(p.bridge.journal.retentionChallenge, true);
        assert.equal(p.bridge.journal.retentionBlocked, true);

        const requests = p.requests.length;
        p.timers[15000]();
        await p.settle();
        assert.equal(p.requests.length, requests);
        const restarted = await phone(true, null, { initial: p.bridge.journal, decision: retention('paused', 'b') });
        assert.deepEqual(privateCalls(restarted.requests), []);
        assert.equal(restarted.bridge.journal.retention.state, 'paused');
        assert.equal(restarted.bridge.journal.retentionChallenge, undefined);
    }
});

test('decisions from another account or client and ordinary authorization failures cannot grant retention', async () => {
    for (const extra of [{ owner_id: 'other' }, { client_id: 'other' }, { revision: 'old' }, { keep: ['unexpected'] }]) {
        const p = await phone(true, null, { initial: alarmJournal(), decision: { ...retention('paused', 'a'), ...extra } });
        assert.equal(p.bridge.journal.retention, undefined);
        assert.ok(!p.requests.some(req => req.method === 'POST'));
        assert.deepEqual(privateCalls(p.requests), []);
        assert.doesNotMatch(p.node.innerHTML, /保留的伺服器資料|Read-only alarm/);
    }
    const unauthorized = await phone(true, null, { initial: alarmJournal(), configure(bridge) {
        bridge.retentionFailure = ['unauthorized', 401];
    } });
    assert.deepEqual(privateCalls(unauthorized.requests), []);
    assert.equal(unauthorized.bridge.journal.retention, undefined);
    assert.match(unauthorized.node.innerHTML, /授權已失效/);
});

test('loading a journal associated with another server clears its private records before any sync', async () => {
    const initial = alarmJournal();
    initial.retention = { ...retention('paused', 'a'), url: 'https://other.local', owner: 'owner', client: 'phone' };
    const p = await phone(true, null, { initial, decision: retention('paused', 'b'), configure(bridge) {
        bridge.schedules = [];
    } });
    const ack = p.requests.find(req => req.method === 'POST');
    assert.equal(ack.scope.url, 'https://clock.local');
    assert.deepEqual(ack.body.counts, { alarms: 0 });
    assert.deepEqual(privateCalls(p.requests), []);
    assert.equal(p.bridge.journal.alarms[0].remote, null);
    assert.equal(p.bridge.journal.alarms[0].name, 'Phone alarm');
});

test('a shared memo requires server support and only an authorized publisher can broadcast', async () => {
    const legacy = await phone();
    await legacy.click('screen', 'devices');
    assert.doesNotMatch(legacy.node.innerHTML, /new-reminder/);
    const member = await phone(true, ['paired', 'selected']);
    await member.click('screen', 'devices');
    await member.click('new-reminder');
    assert.doesNotMatch(member.node.innerHTML, /公開廣播|>null</);
    assert.match(member.node.innerHTML, />d<\/label>/);
    const submit = (p, params) => p.submit('send-reminder', { text: '  提醒  ', ...params });
    const writes = p => p.requests.filter(r => r.method === 'POST');
    await submit(member, { audience: 'public' });
    await submit(member, { audience: 'selected' });
    assert.equal(writes(member).length, 0);
    await submit(member, { audience: 'selected', group_ids: ['g'], device_ids: ['d'] });
    assert.deepEqual(writes(member)[0].body, { text: '提醒', display_date: '2026-12-05', audience: 'selected',
        targets: { group_ids: ['g'], device_ids: ['d'] } });
    const admin = await phone(true, ['paired', 'selected', 'public']);
    await admin.click('screen', 'devices');
    for (const audience of ['paired', 'public']) {
        await admin.click('new-reminder');
        assert.match(admin.node.innerHTML, /name="audience"[^>]*><option value="paired"/);
        assert.match(admin.node.innerHTML, /所有畫面（公開廣播）/);
        await submit(admin, { audience, group_ids: ['g'] });
        const request = writes(admin).at(-1);
        assert.equal(request.route, '/reminders');
        assert.equal(request.match, 'loaded');
        assert.deepEqual(request.body, { text: '提醒', display_date: '2026-12-05', audience });
        assert.match(admin.node.innerHTML, /已送出備忘/);
    }
    await admin.click('new-reminder');
    admin.bridge.failure = 'revision_conflict';
    await submit(admin, { audience: 'public' });
    assert.match(admin.node.innerHTML, /備忘清單已變更/);
    assert.equal(writes(admin).length, 3);
    admin.window.clockBack();
    await admin.settle();
    assert.doesNotMatch(admin.node.innerHTML, /name="audience"/);
});

test('offline retries stay quiet until the phone reconnects, without hiding authorization failures', async () => {
    const p = await phone();
    p.bridge.failure = 'network';
    await p.click('screen', 'devices');
    assert.match(p.node.innerHTML, /連線恢復後會自動同步/);
    assert.doesNotMatch(p.node.innerHTML, /連不到伺服器/);
    await p.click('screen', 'alarms');
    assert.doesNotMatch(p.node.innerHTML, /連不到伺服器|連線恢復後會自動同步/);
    const before = p.requests.length;
    await p.timers[15000]();
    assert.equal(p.requests.length, before);
    p.bridge.failure = null;
    p.handlers.online();
    await p.settle();
    assert.ok(p.requests.slice(before).some(r => r.route === '/alarms'));
    p.bridge.failure = 'unauthorized';
    await p.click('screen', 'devices');
    assert.match(p.node.innerHTML, /伺服器授權已失效/);
    p.bridge.failure = 'network';
    await p.click('refresh');
    assert.match(p.node.innerHTML, /伺服器授權已失效/);
});

test('a lost acknowledgement permits retry, a consumed code cannot be sent to a second clock', async () => {
    const p = await phone();
    await p.click('screen', 'devices');
    await p.click('pair-desk');
    await p.pair();
    assert.match(p.node.innerHTML, /已送到裝置/);
    await p.submit('rescan-desk-pair');
    p.bridge.invite.used++;
    p.bridge.invite.status = 'full';
    await p.timers[4000]();
    await p.settle();
    assert.match(p.node.innerHTML, /伺服器已接受/);
    await p.click('pair-desk');
    await p.pair();
    assert.deepEqual(p.requests.filter(r => r.op === 'scanDeskPairing').map(r => JSON.parse(r.value).code),
        ['AB2345', 'AB2345', 'CD6789']);
});

test('a missing hotspot receipt can be retried before the phone regains server access', async () => {
    const p = await phone();
    await p.click('screen', 'devices');
    await p.click('pair-desk');
    p.bridge.lost = true;
    await p.pair();
    p.bridge.offline = true;
    await p.submit('rescan-desk-pair');
    assert.match(p.node.innerHTML, /已送到裝置/);
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 2);
});

test('nearby setup works without a server and sends one confirmed action at a time', async () => {
    const p = await phone(false);
    await p.click('screen', 'devices');
    assert.match(p.node.innerHTML, /附近裝置/);
    await p.click('nearby', 'wifi');
    assert.match(p.node.innerHTML, /type="password"/);
    await p.submit('nearby', { ssid: '家'.repeat(11), psk: 'password' });
    assert.match(p.node.innerHTML, /32 位元組/);
    await p.submit('nearby', { ssid: '家', psk: 'test-only' });
    assert.match(p.node.innerHTML, /在裝置核對後確認/);
    assert.doesNotMatch(p.node.innerHTML, /test-only/);
    await p.click('nearby', 'alarm');
    await p.submit('nearby', { time: '07:30', enabled: 'on' });
    await p.click('nearby', 'alarm');
    await p.submit('nearby', { time: '00:00' });
    await p.click('nearby', 'clock');
    await p.submit('nearby');
    assert.deepEqual(p.requests.filter(r => r.op === 'scanDeskSettings').map(({ id, op, ...args }) => args), [
        { mode: 'wifi', ssid: '家', psk: 'test-only' }, { mode: 'alarm', alarm: 1890 },
        { mode: 'alarm', alarm: 0 }, { mode: 'clock' }
    ]);
    assert.ok(!p.requests.some(r => ['api', 'save'].includes(r.op)));
});

test('quiet reconnect never invokes BLE automatically and local cancel is harmless', async () => {
    const p = await phone();
    p.bridge.failure = 'network';
    await p.click('screen', 'devices');
    await p.timers[15000]();
    assert.match(p.node.innerHTML, /附近裝置/);
    assert.ok(!p.requests.some(r => r.op.startsWith('scanDesk')));
    await p.click('nearby', 'clock');
    p.bridge.scanFailure = 'desk_scan_cancelled';
    await p.submit('nearby');
    assert.doesNotMatch(p.node.innerHTML, /設定已送到|請允許相機/);
    p.bridge.scanFailure = 'desk_ble_unavailable';
    await p.submit('nearby');
    assert.match(p.node.innerHTML, /請允許相機與藍牙/);
    p.bridge.scanFailure = 'desk_portal_failed';
    await p.submit('nearby');
    assert.match(p.node.innerHTML, /請先查看裝置是否收到設定/);
    assert.equal(p.window.clockBack(), true);
    await p.settle();
    assert.match(p.node.innerHTML, /新增裝置/);
});

test('Wi-Fi credentials stay out of invitations, browser pairing, server calls, storage and rescans', async () => {
    const p = await phone();
    await p.click('screen', 'devices');
    await p.click('pair-desk');
    assert.match(p.node.innerHTML, /一起設定 Wi-Fi/);
    const wifi = { ssid: 'Home', psk: 'test-only' };
    await p.submit('pair-desk', wifi, { name: 'manual' });
    assert.match(p.node.innerHTML, /一起設定 Wi-Fi 時/);
    assert.equal(p.bridge.count, 0);
    await p.pair(wifi);
    assert.doesNotMatch(p.node.innerHTML, /test-only/);
    const scan = p.requests.find(r => r.op === 'scanDeskPairing');
    assert.equal(scan.psk, wifi.psk);
    assert.equal(scan.ssid, wifi.ssid);
    assert.doesNotMatch(scan.value, /test-only|Home/);
    await p.submit('rescan-desk-pair');
    assert.match(p.node.innerHTML, /沿用裝置的 Wi-Fi/);
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 1);
    await p.click('use-desk-wifi');
    await p.submit('rescan-desk-pair');
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 2);
    assert.ok(!p.requests.some(r => r !== scan && JSON.stringify(r).includes('test-only')));
});

test('a paused phone can cancel or explicitly retire its own link with pending edits', async () => {
    const p = await phone(true, null, { initial: alarmJournal(), decision: retention('paused', 'a') });
    p.bridge.unlinkSuccess = true;
    await p.click('screen', 'settings');
    await p.click('confirm-unlink');
    assert.match(p.node.innerHTML, /捨棄這支手機尚未同步的變更/);
    await p.click('cancel-unlink');
    assert.equal(p.bridge.journal.alarms[0].remote.desired.name, 'Pending name');
    assert.ok(!p.requests.some(req => req.op === 'unlink'));
    await p.click('confirm-unlink');
    await p.click('unlink');
    assert.equal(p.requests.find(req => req.op === 'unlink').localOnly, false);
    assert.equal(p.bridge.journal.profile, null);
    assert.equal(p.bridge.journal.alarms[0].remote, null);
    assert.equal(p.bridge.journal.alarms[0].name, 'Phone alarm');
    assert.deepEqual(privateCalls(p.requests), []);
});

test('a changed alarm count updates the inventory without another policy change', async () => {
    const p = await phone(true, null, { decision: retention('active', 'a'), configure(bridge) {
        bridge.schedules = [remoteSchedule];
    } });
    p.advance(60_001);
    p.timers[15000]();
    await p.settle();
    const reports = p.requests.filter(req => req.route === '/retention' && req.method === 'POST');
    assert.deepEqual(reports.map(req => req.body.counts.alarms), [0, 1]);
});

test('a failed remote unlink retains the link until the user explicitly removes the local copy', async () => {
    const p = await phone();
    await p.click('screen', 'settings');
    await p.click('pause');
    await p.click('confirm-unlink');
    await p.click('unlink');
    assert.match(p.node.innerHTML, /僅清除此手機/);
    assert.match(p.node.innerHTML, /連結已暫停/);
    await p.click('unlink-local');
    assert.match(p.node.innerHTML, /未連結。手機鬧鐘可獨立使用/);
    assert.deepEqual(p.requests.filter(r => r.op === 'unlink').map(r => r.localOnly), [false, true]);
});

for (const ios of [false, true]) {
    test(`local clock alarms use explicit BLE requests without a server (${ios ? 'iOS' : 'Android'} bridge)`, async () => {
        const alarm = { name: '第一組', time: '07:35', days: 65, enabled: true, tone: 1 };
        const slots = Array.from({ length: 8 }, () => ({ rev: 0, value: null, state: 'local' }));
        const name = 'WA345678';
        const p = await phone(false, null, { ios, configure(bridge) {
            bridge.deskKeys = [{ name: 'WA123ABC', pending: false }];
            bridge.deskAlarm = ({ command }) => {
                if (command.op === 'unlink') {
                    bridge.deskKeys = bridge.deskKeys.filter(key => key.name !== name);
                    return { status: 'ok' };
                }
                if (command.op === 'list') bridge.deskKeys.find(key => key.name === name).pending = false;
                if (command.op === 'set') {
                    const row = slots[command.slot];
                    if (command.rev !== row.rev) return { status: 'stale', linked: false, slots };
                    row.value = command.value;
                    row.rev++;
                } else if (command.op === 'resolve') {
                    const row = slots[command.slot];
                    row.value = row[command.use === 'server' ? 'server' : 'value'];
                    row.state = 'synced';
                    row.rev++;
                    delete row.server;
                }
                return { status: 'ok', linked: false, slots, rebind: true };
            };
        }});
        await p.click('screen', 'devices');
        assert.match(p.node.innerHTML, /裝置鬧鐘/);
        await p.click('desk-alarm-open');
        await p.window.clockResume();
        assert.equal(p.requests.some(req => req.op === 'deskAlarm' || req.op.startsWith('scanDesk')), false);
        p.bridge.scanFailure = 'desk_ble_unavailable';
        await p.click('desk-alarm-pair');
        assert.match(p.node.innerHTML, /核對裝置畫面上的驗證碼 WA345678/);
        assert.match(p.node.innerHTML, /請允許相機與藍牙權限/);
        assert.equal(p.requests.find(req => req.op === 'scanDeskSettings').mode, 'alarmAccess');
        await p.click('desk-alarm-list');
        assert.match(p.node.innerHTML, /裝置獨立運作/);
        assert.match(p.node.innerHTML, /長按左鍵 3 秒後確認/);
        await p.click('desk-alarm-edit', '0');
        await p.submit('desk-alarm', { name: '中文字'.repeat(6), time: '07:35', days: ['1', '7'], enabled: 'on', tone: '1' });
        assert.match(p.node.innerHTML, /最多 48 位元組/);
        assert.equal(p.requests.filter(req => req.op === 'deskAlarm').length, 1);
        await p.submit('desk-alarm', { name: alarm.name, time: alarm.time, days: ['1', '7'], enabled: 'on', tone: '1' });
        assert.deepEqual(p.requests.filter(req => req.op === 'deskAlarm').at(-1).command,
            { op: 'set', slot: 0, rev: 0, value: alarm });
        assert.match(p.node.innerHTML, /第一組/);
        await p.click('desk-alarm-edit', '0');
        slots[0].rev++;
        await p.submit('desk-alarm', { name: 'Too late', time: '08:00', days: ['1'], tone: '0' });
        assert.match(p.node.innerHTML, /裝置資料已變更/);
        assert.match(p.node.innerHTML, /你要儲存的版本 · Too late/);
        assert.match(p.node.innerHTML, /裝置目前的版本 · 第一組/);
        let writes = p.requests.filter(req => req.command?.op === 'set');
        assert.equal(writes.length, 2);
        await p.click('desk-alarm-reapply');
        writes = p.requests.filter(req => req.command?.op === 'set');
        assert.equal(writes.length, 3);
        assert.deepEqual(writes.at(-1).command, { op: 'set', slot: 0, rev: 2,
            value: { name: 'Too late', time: '08:00', days: 1, enabled: false, tone: 0 } });
        await p.click('desk-alarm-edit', '0');
        slots[0].rev++;
        await p.submit('desk-alarm', { name: 'Discard me', time: '08:00', days: ['1'], tone: '0' });
        await p.click('desk-alarm-cancel-edit');
        assert.doesNotMatch(p.node.innerHTML, /Discard me/);
        assert.equal(p.requests.filter(req => req.command?.op === 'set').length, 4);
        slots[7] = { rev: 9, value: null, state: 'conflict', server: { ...alarm, name: '伺服器名稱' } };
        await p.click('desk-alarm-list');
        assert.match(p.node.innerHTML, /第 8 組 · 同步衝突/);
        assert.match(p.node.innerHTML, /伺服器名稱/);
        await p.click('desk-alarm-resolve-server', '7');
        assert.deepEqual(p.requests.filter(req => req.op === 'deskAlarm').at(-1).command,
            { op: 'resolve', slot: 7, rev: 9, use: 'server' });
        await p.click('desk-alarm-edit', '0');
        await p.click('desk-alarm-confirm-delete');
        await p.click('desk-alarm-delete');
        assert.deepEqual(p.requests.filter(req => req.op === 'deskAlarm').at(-1).command,
            { op: 'set', slot: 0, rev: 4, value: null });
        await p.click('desk-alarm-confirm', 'unlink');
        await p.click('desk-alarm-unlink');
        assert.deepEqual(p.requests.filter(req => req.op === 'deskAlarm').at(-1).command, { op: 'unlink' });
        assert.match(p.node.innerHTML, /已解除這支手機的授權/);
        assert.deepEqual(p.bridge.deskKeys, [{ name: 'WA123ABC', pending: false }]);
        await p.click('desk-alarm-confirm', 'forget');
        await p.click('desk-alarm-forget');
        assert.equal(p.requests.filter(req => req.op === 'deskAlarm').at(-1).name, name);
        assert.equal(p.requests.some(req => req.op === 'api'), false);
        assert.deepEqual(p.bridge.journal.alarms, []);
    });
}

function pairedPhone({ old = false, full = false, stale = false, ios = false } = {}) {
    const alarm = { time: '06:15', name: '晨跑', days: 31, tone: 0, enabled: true };
    const slots = Array.from({ length: 8 }, (_, i) => ({
        rev: 4, state: 'local', value: i && !full ? null : alarm
    }));
    return phone(false, null, { ios, configure(bridge) {
        bridge.deskKeys = [{ name: 'WA123ABC', pending: false }];
        bridge.deskAlarm = ({ command }) => {
            const result = { status: 'ok', slots, linked: false, ...(!old && { workdaysEnd: '2027-12-31' }) };
            if (command.op === 'set') {
                const row = slots[command.slot];
                if (stale || row.rev !== command.rev) return { ...result, status: 'stale' };
                row.value = command.value;
                if ('skipHolidays' in command) row.skipHolidays = command.skipHolidays;
                row.rev++;
            }
            return result;
        };
    } });
}
const both = { name: '通勤', hour: '7', minute: '30', days: ['1', '2', '3', '4', '5'],
    phone: 'on', location: 'both', deskName: 'WA123ABC', skipHolidays: 'on', sound: 'classic', snooze: '5' };

test('paired clock opens on demand, toggles with revision, and creates two separate workday alarms', async () => {
    for (const ios of [true, false]) {
        const p = await pairedPhone({ ios });
        assert.match(p.node.innerHTML, /desk-alarm-home/);
        assert.equal(p.requests.some(q => q.op === 'deskAlarm'), false);
        await p.click('desk-alarm-home');
        assert.match(p.node.innerHTML, /晨跑/);
        assert.match(p.node.innerHTML, /data-desk-next="0">下次 [^<]*06:15（臺北時間）/);
        await p.click('desk-alarm-toggle', '0');
        assert.doesNotMatch(p.node.innerHTML, /data-desk-next="0"/);
        assert.equal(p.requests.filter(q => q.command?.op === 'set').at(-1).command.value.enabled, false);
        await p.click('screen', 'alarms');
        await p.click('edit', '');
        await p.submit('alarm', both);
        assert.match(p.node.innerHTML, /手機尚未確認排程/);
        const write = p.requests.filter(q => q.command?.op === 'set').at(-1);
        assert.deepEqual(write.command, { op: 'set', slot: 1, rev: 4, skipHolidays: true,
            value: { name: '通勤', time: '07:30', days: 31, enabled: true, tone: 0 } });
        assert.equal(p.bridge.journal.alarms.length, 1);
        assert.equal(p.bridge.journal.alarms[0].skipHolidays, true);
        assert.equal(p.requests.some(q => q.op === 'api'), false);
    }
});

test('old firmware, full clock and stale revision never silently create unfiltered or duplicate alarms', async () => {
    for (const options of [{ old: true }, { full: true }, { stale: true }]) {
        const p = await pairedPhone(options);
        await p.click('edit', '');
        await p.submit('alarm', both);
        assert.match(p.node.innerHTML, /請更新裝置韌體|最多可儲存|裝置資料已變更/);
        assert.equal(p.requests.filter(q => q.command?.op === 'set').length, options.stale ? 1 : 0);
        assert.equal(p.bridge.journal.alarms.length, 0);
    }
});

test('phone and server schedule carry the same holiday preference', async () => {
    const p = await phone(true, ['paired']);
    await p.click('edit', '');
    const { location, deskName, ...fields } = both;
    await p.submit('alarm', { ...fields, device_ids: ['d'] });
    assert.equal(p.bridge.journal.alarms[0].skipHolidays, true);
    assert.equal(p.requests.find(q => q.route === '/alarms' && q.method === 'POST').body.schedule.skip_holidays, true);
});

test('lost write receipt completes the phone half after verification without another BLE write', async () => {
    const p = await pairedPhone();
    const handle = p.bridge.deskAlarm;
    let lost = true;
    p.bridge.deskAlarm = req => {
        const result = handle(req);
        if (req.command.op === 'set' && lost) {
            lost = false;
            return null;
        }
        return result;
    };
    await p.click('edit', '');
    await p.submit('alarm', both);
    assert.equal(p.bridge.journal.alarms.length, 0);
    await p.submit('alarm', both);
    assert.equal(p.bridge.journal.alarms.length, 1);
    assert.equal(p.requests.filter(q => q.command?.op === 'set').length, 1);
});

test('stale desk edit preserves both holiday intent and phone copy across explicit reapply', async () => {
    const p = await pairedPhone();
    const handle = p.bridge.deskAlarm;
    let stale = true;
    p.bridge.deskAlarm = req => {
        if (req.command.op === 'set' && stale) {
            stale = false;
            const result = handle({ command: { op: 'list' } });
            result.slots[1].rev++;
            return { ...result, status: 'stale' };
        }
        return handle(req);
    };
    await p.click('desk-alarm-home');
    await p.click('desk-alarm-edit', '1');
    await p.submit('desk-alarm', { ...both, tone: '0', enabled: 'on', copyPhone: 'on' });
    assert.match(p.node.innerHTML, /你要儲存的版本[^<]*假日不響/);
    assert.equal(p.bridge.journal.alarms.length, 0);
    await p.click('desk-alarm-reapply');
    assert.equal(p.bridge.journal.alarms[0].skipHolidays, true);
    assert.equal(p.requests.filter(q => q.command?.op === 'set').at(-1).command.skipHolidays, true);
});

test('a legacy linked weekly alarm adopts the server holiday setting and re-arms the phone', async () => {
    const initial = alarmJournal();
    initial.alarms[0].remote = sync.adopt(remoteSchedule);
    initial.cache.schedules[0] = { ...remoteSchedule, revision: 'new', skip_holidays: true };
    const p = await phone(true, null, { initial });
    assert.equal(p.bridge.journal.alarms[0].skipHolidays, true);
    assert.ok(p.requests.some(q => q.op === 'save' && q.arm && q.state.alarms[0].skipHolidays));
    await p.click('edit', localId);
    await p.submit('alarm', { hour: '7', minute: '0', phone: 'on', days: [], name: 'Morning', skipHolidays: 'on' });
    assert.match(p.node.innerHTML, /假日不響需要重複日期/);
    assert.deepEqual(p.bridge.journal.alarms[0].days, [1, 3, 5]);
});

test('resuming a paused server does not replace an independently changed phone holiday switch', async () => {
    const initial = alarmJournal();
    initial.cache.schedules[0] = { ...remoteSchedule, skip_holidays: false };
    initial.alarms[0].remote = sync.adopt(initial.cache.schedules[0]);
    const p = await phone(true, null, { initial, decision: retention('paused', 'a') });
    await p.click('edit', localId);
    await p.submit('alarm', { hour: '6', minute: '30', name: 'Phone alarm', days: ['1', '3', '5'], skipHolidays: 'on' });
    const resumed = await phone(true, null, { initial: p.bridge.journal, decision: retention('active', 'b') });
    assert.equal(resumed.bridge.journal.alarms[0].skipHolidays, true);
    assert.equal(resumed.bridge.journal.alarms[0].remote.desired.skip_holidays, false);
});

test('editing the time of a once-only filtered server alarm preserves its assigned date', async () => {
    const initial = alarmJournal();
    initial.alarms = [];
    initial.cache.schedules[0] = { ...remoteSchedule, rule: { dates: ['2026-12-28'] }, skip_holidays: true };
    const p = await phone(true, null, { initial });
    await p.click('edit', 'server:desk');
    await p.submit('alarm', { hour: '8', minute: '0', days: [], name: 'Desk clock', group_ids: ['group'], skipHolidays: 'on' });
    assert.equal(p.bridge.schedules[0].time, '08:00');
    assert.deepEqual(p.bridge.schedules[0].rule, { dates: ['2026-12-28'] });
});

test('after an app restart the exact desk alarm is reused without consuming another slot', async () => {
    const p = await pairedPhone();
    const handle = p.bridge.deskAlarm;
    p.bridge.deskAlarm = req => {
        const result = handle(req);
        return req.command.op === 'set' ? null : result;
    };
    await p.click('edit', '');
    await p.submit('alarm', both);
    assert.equal(p.bridge.journal.alarms.length, 0);
    const retry = await pairedPhone();
    retry.bridge.deskAlarm = handle;
    await retry.click('edit', '');
    await retry.submit('alarm', both);
    assert.equal(retry.requests.some(q => q.command?.op === 'set'), false);
    assert.equal(retry.bridge.journal.alarms.length, 1);
});

test('named hardware advertises only reported features and screenless targets skip individual text memos', async () => {
    const initial = alarmJournal();
    initial.alarms = [];
    initial.cache.targets = { groups: [], memo_audiences: ['paired', 'selected'], devices: [
        { id: 'paper', name: '客廳電子紙', capabilities: { display: true, audio: false } },
        { id: 'light', name: '床頭燈', capabilities: { display: false, light: true, audio: false } },
        { id: 'band', name: '手環', capabilities: { vibration: true } },
        { id: 'old', name: '桌鐘 <1>' }
    ] };
    const p = await phone(true, null, { initial });
    await p.click('edit', '');
    assert.match(p.node.innerHTML, /客廳電子紙<small class="meta">畫面顯示 · 不支援聲音/);
    assert.match(p.node.innerHTML, /床頭燈<small class="meta">燈光 · 不支援聲音/);
    assert.match(p.node.innerHTML, /手環<small class="meta">震動<\/small>/);
    assert.match(p.node.innerHTML, /桌鐘 &lt;1&gt;<\/label>/);
    await p.submit('alarm', { name: '上班', hour: '7', minute: '0', days: ['1'], phone: 'on', device_ids: ['paper','light'] });
    const write = p.requests.find(r => r.method === 'POST' && r.route === '/alarms');
    assert.deepEqual(write.body.schedule.targets.device_ids, ['light','paper']);
    await p.click('screen', 'devices');
    await p.click('new-reminder');
    assert.doesNotMatch(p.node.innerHTML, /床頭燈/);
    assert.match(p.node.innerHTML, /客廳電子紙/);
    assert.match(p.node.innerHTML, /桌鐘 &lt;1&gt;/);
});

test('nearby nicknames are local and multi-device saves require a specific authorized device', async () => {
    const p = await pairedPhone();
    p.bridge.deskKeys.push({ name: 'WA123DEF', pending: false }, { name: 'WA333FFF', pending: true });
    await p.click('screen', 'devices');
    await p.click('desk-alarm-open');
    await p.click('desk-alarm-select', 'WA123DEF');
    await p.click('desk-alarm-confirm', 'nickname');
    await p.submit('nickname', { nickname: '書房 <2>' });
    assert.equal(p.bridge.journal.nearbyNames.WA123DEF, '書房 <2>');
    assert.equal(p.requests.some(q => q.op === 'deskAlarm' || q.op === 'api'), false);
    await p.click('screen', 'alarms');
    await p.click('edit', '');
    assert.match(p.node.innerHTML, /書房 &lt;2&gt; · WA123DEF/);
    assert.doesNotMatch(p.node.innerHTML, /WA333FFF/);
    await p.submit('alarm', { ...both, deskName: '' });
    assert.match(p.node.innerHTML, /請選擇要儲存鬧鐘的裝置/);
    assert.equal(p.requests.some(q => q.op === 'deskAlarm'), false);
    await p.submit('alarm', { ...both, deskName: 'WA123DEF' });
    assert.deepEqual(p.requests.filter(q => q.op === 'deskAlarm').map(q => q.name), ['WA123DEF','WA123DEF']);
    assert.equal(p.bridge.journal.alarms.length, 1);
    await p.click('screen', 'devices');
    await p.click('desk-alarm-open');
    await p.click('desk-alarm-select', 'WA123DEF');
    await p.click('desk-alarm-confirm', 'forget');
    await p.click('desk-alarm-forget');
    assert.equal(p.bridge.journal.nearbyNames.WA123DEF, undefined);
});

test('an ambiguous device write cannot be retried on a different device', async () => {
    const p = await pairedPhone();
    p.bridge.deskKeys.push({ name: 'WA123DEF', pending: false });
    const handle = p.bridge.deskAlarm;
    p.bridge.deskAlarm = req => req.command.op === 'set' ? null : handle(req);
    await p.click('screen', 'devices');
    await p.click('desk-alarm-open');
    await p.click('screen', 'alarms');
    await p.click('edit', '');
    await p.submit('alarm', both);
    await p.submit('alarm', { ...both, deskName: 'WA123DEF' });
    assert.match(p.node.innerHTML, /請先確認上一台裝置/);
    assert.equal(p.requests.some(q => q.name === 'WA123DEF'), false);
    assert.equal(p.bridge.journal.alarms.length, 0);
});
