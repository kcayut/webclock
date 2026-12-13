const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');

async function phone() {
    const handlers = {}, timers = {}, requests = [];
    const node = {
        style: {}, classList: { toggle() {} }, contains: () => false, querySelector: () => null,
        querySelectorAll: () => [], setAttribute() {}, removeAttribute() {},
        addEventListener(type, fn) { handlers[type] = fn; }
    };
    const state = { profile: { client: 'phone', url: 'https://clock.local', paused: false }, alarms: [], defaults: {},
        cache: { devices: [], groups: [], schedules: [], targets: { devices: [], groups: [] } } };
    const targets = { ...state.cache.targets, desk_pairing: true, device_pairing_code: true, alarm_ring_duration: true };
    const bridge = { invite: null, count: 0, postMessage(input) {
        const req = JSON.parse(input);
        requests.push(req);
        let result = { language: 'zh-Hant', mono: 0 };
        if (req.op === 'load') result = state;
        if (req.op === 'api') {
            if (this.failure) return window.clockReply(req.id, { ok: false, code: this.failure });
            if (req.route === '/devices/pairing-code') {
                if (this.offline) return window.clockReply(req.id, { ok: false, code: 'network' });
                if (req.method === 'POST') this.invite = { id: String(++this.count), status: 'active', used: 0,
                    revision: 'v1', expires_at: new Date(Date.now() + 580000).toISOString(), code: this.count === 1 ? 'AB2345' : 'CD6789' };
                result = req.method === 'GET' ? { invite: this.invite } : this.invite;
            } else result = req.route === '/targets' ? targets : { schedules: [], groups: [], devices: [] };
        }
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
        setTimeout, clearTimeout, performance, FormData: class {}, ClockSync: require('../shared/sync.js'),
        ClockTools: require('../shared/clock-tools.js'), ClockI18n: require('../shared/i18n.js') };
    vm.runInNewContext(fs.readFileSync(require.resolve('../shared/app.js'), 'utf8'), context);
    const settle = () => new Promise(resolve => setImmediate(resolve));
    await settle();
    return { node, requests, bridge, timers, settle, handlers,
        click(task, value) { handlers.click({ target: { closest: () => ({ dataset: { task, value } }) } }); return settle(); },
        pair() { handlers.submit({ preventDefault() {}, target: { dataset: { form: 'pair-desk' } } }); return settle(); }
    };
}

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
    await p.click('scan-desk-pair');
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
    await p.click('scan-desk-pair');
    assert.match(p.node.innerHTML, /已送到桌鐘/);
    assert.equal(p.requests.filter(r => r.op === 'scanDeskPairing').length, 2);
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
