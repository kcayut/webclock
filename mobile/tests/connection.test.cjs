const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

async function phone(linked = true, memoAudiences) {
    const handlers = {}, timers = {}, requests = [];
    const node = {
        style: {}, classList: { toggle() {} }, contains: () => false, querySelector: () => null,
        querySelectorAll: () => [], setAttribute() {}, removeAttribute() {},
        addEventListener(type, fn) { handlers[type] = fn; }
    };
    const state = { profile: { client: 'phone', url: 'https://clock.local', paused: false }, alarms: [], defaults: {},
        cache: { devices: [], groups: [], schedules: [], targets: { devices: [], groups: [] } } };
    if (!linked) state.profile = null;
    const targets = { ...state.cache.targets, desk_pairing: true, device_pairing_code: true, alarm_ring_duration: true };
    if (memoAudiences) Object.assign(targets, { memo_audiences: memoAudiences,
        devices: [{ id: 'd', name: null }], groups: [{ id: 'g', name: 'Kitchen' }] });
    const bridge = { invite: null, count: 0, postMessage(input) {
        const req = JSON.parse(input);
        requests.push(req);
        let result = { language: 'zh-Hant', mono: 0 };
        if (req.op === 'load') result = state;
        if (req.op === 'api') {
            if (this.failure) return window.clockReply(req.id, { ok: false, code: this.failure });
            if (req.route === '/reminders') {
                result = { display_date: '2026-12-05', revision: 'loaded' };
            } else if (req.route === '/devices/pairing-code') {
                if (this.offline) return window.clockReply(req.id, { ok: false, code: 'network' });
                if (req.method === 'POST') this.invite = { id: String(++this.count), status: 'active', used: 0,
                    revision: 'v1', expires_at: new Date(Date.now() + 580000).toISOString(), code: this.count === 1 ? 'AB2345' : 'CD6789' };
                result = req.method === 'GET' ? { invite: this.invite } : this.invite;
            } else result = req.route === '/targets' ? targets : { schedules: [], groups: [], devices: [] };
        }
        if (req.op.startsWith('scanDesk') && this.scanFailure)
            return window.clockReply(req.id, { ok: false, code: this.scanFailure });
        if (req.op === 'scanDeskPairing' && this.lost) {
            this.lost = false;
            return window.clockReply(req.id, { ok: false, code: 'desk_portal_failed' });
        }
        if (req.op === 'unlink' && !req.localOnly) return window.clockReply(req.id, { ok: false, code: 'network' });
        window.clockReply(req.id, { ok: true, result });
    } };
    const window = { WC: bridge, scrollTo() {}, addEventListener(name, fn) { handlers[name] = fn; } };
    const context = { window, document: { body: node, documentElement: node, getElementById: () => node,
        addEventListener() {} }, navigator: { language: 'zh-TW' }, setInterval(fn, ms) { timers[ms] = fn; },
        setTimeout, clearTimeout, performance, TextEncoder,
        FormData: class extends Map {
            constructor(form) { super(Object.entries(form.fields || {})); }
            getAll(name) { return this.get(name) || []; }
        },
        ClockSync: require('../shared/sync.js'),
        ClockTools: require('../shared/clock-tools.js'), ClockI18n: require('../shared/i18n.js') };
    vm.runInNewContext(fs.readFileSync(require.resolve('../shared/app.js'), 'utf8'), context);
    const settle = () => new Promise(resolve => setImmediate(resolve));
    await settle();
    return { node, requests, bridge, timers, settle, handlers, window,
        click(task, value) { handlers.click({ target: { closest: () => ({ dataset: { task, value } }) } }); return settle(); },
        submit(form, fields, submitter) {
            handlers.submit({ preventDefault() {}, target: { dataset: { form }, fields }, submitter });
            return settle();
        },
        pair(fields) { return this.submit('pair-desk', fields); }
    };
}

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
    assert.match(p.node.innerHTML, /已送到桌鐘/);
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
    assert.match(p.node.innerHTML, /已送到桌鐘/);
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 2);
});

test('nearby setup works without a server and sends one confirmed action at a time', async () => {
    const p = await phone(false);
    await p.click('screen', 'devices');
    assert.match(p.node.innerHTML, /附近桌鐘設定/);
    await p.click('nearby', 'wifi');
    assert.match(p.node.innerHTML, /type="password"/);
    await p.submit('nearby', { ssid: '家'.repeat(11), psk: 'password' });
    assert.match(p.node.innerHTML, /32 位元組/);
    await p.submit('nearby', { ssid: '家', psk: 'test-only' });
    assert.match(p.node.innerHTML, /在桌鐘核對後確認/);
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
    assert.match(p.node.innerHTML, /附近桌鐘設定/);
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
    assert.match(p.node.innerHTML, /請先查看桌鐘是否收到設定/);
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
    assert.match(p.node.innerHTML, /沿用桌鐘的 Wi-Fi/);
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 1);
    await p.click('use-desk-wifi');
    await p.submit('rescan-desk-pair');
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 2);
    assert.ok(!p.requests.some(r => r !== scan && JSON.stringify(r).includes('test-only')));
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
