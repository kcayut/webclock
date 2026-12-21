// Run with: node tests/test_alarms.js (no browser or test framework required).
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const root = path.join(__dirname, '..');
const script = fs.readFileSync(path.join(root, 'static/alarms.js'), 'utf8');
const audioScript = fs.readFileSync(path.join(root, 'static/alarm-audio.js'), 'utf8');
for (const code of [script, audioScript]) {
    assert.doesNotMatch(code, /\b(?:const|let|async)\b|=>|\?\./, 'clock extras must remain ES5');
}
assert.ok(!fs.readFileSync(path.join(root, 'index.html'), 'utf8').includes('alarms.js'));
assert.doesNotMatch(script, /alarm-status|alarm_sync_error|alarm_unknown_holiday|alarm_sound_unavailable/,
    'alarm faults must not create automatic main-screen status text');
const loopTones = ['webclock', 'digital', 'pulse', 'sonar', 'synthwave', 'jazz', 'metal', 'birds', 'rooster',
    'school_bell', 'wake_zh', 'wake_en', 'wake_ja'];

function browser(storage = {}, usePerformance = false, managed = false) {
    let instant = Date.parse('2026-09-30T00:00:00Z');
    let elapsed = 0;
    const nodes = {}, handlers = {}, requests = [], timers = [], clips = [];
    const node = id => nodes[id] || (nodes[id] = {
        textContent: '', style: {}, attrs: {}, checked: true,
        classList: {items: new Set(), add(x) { this.items.add(x); }, remove(x) { this.items.delete(x); },
            toggle(x, on) { on ? this.add(x) : this.remove(x); }},
        setAttribute(key, value) { this.attrs[key] = value; },
        getAttribute(key) { return key === 'data-deployment-mode' ? (managed ? 'managed' : 'self') : this.attrs[key]; },
    });
    const addEventListener = (name, handler) => (handlers[name] || (handlers[name] = [])).push(handler);
    const sound = {ready: false, played: [], volumes: [], stopped: 0, unlocked: 0,
        vibrations: [], vibrate(value) { this.vibrations.push(value); return true; },
        isReady() { return this.ready; }, unlock() { this.ready = true; ++this.unlocked; },
        play(value, volume) {
            if (this.ready) { this.played.push(value); this.volumes.push(volume); this.builtInPlaying = loopTones.includes(value); }
            return this.ready;
        },
        stop() { ++this.stopped; this.clipPlaying = this.builtInPlaying = false; },
        isRingtoneId: id => typeof id === 'string' && /^[a-f0-9]{32}$/.test(id),
        isBuiltInPlaying() { return this.builtInPlaying; },
        isRingtonePlaying() { return this.clipPlaying; },
        loadRingtone(id, audience, callback, allowed) {
            assert.ok(allowed(), 'starts requests under the current scope and lease');
            const clip = {id, audience, reply(buffer) { if (allowed()) callback(buffer); }, cancelled: false};
            clips.push(clip);
            return () => { clip.cancelled = true; };
        },
        playRingtone(buffer, volume) {
            this.builtInPlaying = false;
            this.played.push(buffer);
            this.volumes.push(volume);
            this.clipPlaying = true;
            return true;
        }};
    const window = {serverUrl: 'http://clock.example', location: {origin: 'http://clock.example'},
        AlarmAudio: sound, addEventListener};
    if (usePerformance) window.performance = {now: () => elapsed};
    const subscribers = [];
    let lease = true, scope = 'https://clock.example|group-a', identity = {device_id: 'a'};
    const session = {getState: () => ({scope, identity}), subscribe: callback => subscribers.push(callback),
        expire() {}, hasLease: () => lease,
        fetchAlarms(accept) { requests.push({accept, url: '/api/v2/device/browser-alarms'}); },
        clear(type = 'revoked') { lease = false; if (type === 'revoked') identity = null;
            subscribers.forEach(callback => callback({type, resource: type === 'expired' ? 'alarms' : 'all', state: {scope, identity}})); },
        changeScope(value) { scope = value; identity = {device_id: value}; lease = true;
            subscribers.forEach(callback => callback({type: 'identity', resource: 'all', state: {scope, identity}})); }};
    if (managed) window.WebClockDeviceSession = session;
    const context = vm.createContext({window,
        document: {getElementById(id) {
            if (id === 'alarm-motion' || id === 'alarm-motion-label') return null;
            if (managed && id === 'alarm-manage') return null;
            assert.ok(!['alarm-status', 'notice', 'notice-text'].includes(id),
                'optional alarms must not use an automatic error notice surface');
            return node(id);
        }, body: node('body'), addEventListener, hidden: false},
        Date: function () { this.getTime = () => instant; },
        t: key => key,
        readStoredJson: (key, fallback) => storage[key] ? JSON.parse(storage[key]) : fallback,
        writeStoredJson: (key, value) => { storage[key] = JSON.stringify(value); },
        readStoredValue: (key, fallback) => storage[key] || fallback,
        writeStoredValue: (key, value) => { storage[key] = value; },
        setInterval: (callback, delay) => timers.push({callback, delay}),
        XMLHttpRequest: function () {
            this.open = (method, url) => { this.url = url; };
            this.send = () => requests.push(this);
        },
        Intl: undefined, Promise: undefined, fetch: undefined,
    });
    vm.runInContext('Number.isFinite = undefined;', context);
    vm.runInContext(script, context);
    const tick = () => timers.find(timer => timer.delay === 1000).callback();
    const poll = () => timers.find(timer => timer.delay === 15000).callback();
    function dispatch(type) {
        const event = {type, preventDefault() { this.prevented = true; }, stopPropagation() {}, stopImmediatePropagation() {}};
        (handlers[type] || []).forEach(handler => handler(event));
        if (type === 'click' && !event.prevented) node('alarm-bell').onclick();
    }
    function reply(alarms, request = requests[requests.length - 1], enabledIds = alarms.map(item => item.id), serverTimestamp = instant) {
        request.status = 200;
        request.responseText = JSON.stringify({alarms, enabled_count: enabledIds.length, enabled_ids: enabledIds,
            server_timestamp: serverTimestamp, holiday_known: true});
        if (request.accept) request.accept(JSON.parse(request.responseText), true);
        else request.onload();
    }
    return {node, window, sound, requests, clips, tick, poll, dispatch, reply, session,
        advance(ms) { instant += ms; elapsed += ms; }, adjustClock(ms) { instant += ms; }, now: () => instant,
        ringing: () => node('body').classList.items.has('alarm-ringing')};
}
const alarm = (browser, name = 'Morning', sound = 'bell', offset = 1000) => ({
    id: name, occurrence_id: name + '@' + (browser.now() + offset), name, sound, starts_at: browser.now() + offset,
});

const saved = {};
const page = browser(saved);
const due = alarm(page);
page.reply([due]);
assert.equal(page.node('alarm-bell').style.display, 'block');
assert.equal(page.node('alarm-bell').attrs['aria-label'], 'alarm_set · alarm_enable_sound');
page.node('alarm-bell').onclick();
page.advance(1000); page.tick();
assert.ok(page.ringing());
assert.deepEqual(page.sound.played, ['bell']);
assert.deepEqual(page.sound.volumes, [100], 'old API responses default to maximum volume');
page.dispatch('touchend');
assert.equal(page.node('alarm-prompt').textContent, 'alarm_second_tap');
page.dispatch('click');
assert.ok(page.ringing(), 'one touch plus its generated click must not dismiss');
page.advance(150); page.dispatch('touchend');
assert.ok(!page.ringing());
page.dispatch('click');
assert.equal(page.sound.unlocked, 1, 'generated click after dismissal must not unlock/replay sound');
page.poll(); page.reply([due]); page.tick();
assert.ok(!page.ringing(), 'same occurrence must stay dismissed');
const reloaded = browser(saved);
reloaded.advance(1500); reloaded.reply([due]); reloaded.tick();
assert.ok(!reloaded.ringing(), 'dismissal survives a reload in the same minute');
reloaded.reply([alarm(reloaded, 'Morning', 'digital')]);
reloaded.advance(1000); reloaded.tick();
assert.ok(reloaded.ringing(), 'next occurrence still rings without unlocking audio');
assert.equal(reloaded.sound.played.length, 0, 'locked audio still has the visual alarm');
reloaded.dispatch('click'); reloaded.dispatch('click');
assert.ok(!reloaded.ringing());

const composed = browser({}, true);
composed.reply([{...alarm(composed, 'Morning', 'beep'), browser_sound: 'jazz'}]);
composed.node('alarm-bell').onclick();
composed.advance(1000); composed.tick();
assert.deepEqual(composed.sound.played, ['jazz'], 'a long tone starts immediately when its alarm is due');
composed.advance(18000); composed.tick();
assert.deepEqual(composed.sound.played, ['jazz'], 'a native loop must play without the clock restarting it');
composed.dispatch('click'); composed.dispatch('click');
assert.equal(composed.sound.isBuiltInPlaying(), false, 'dismissal stops the loop');
const futureTone = browser();
futureTone.reply([{...alarm(futureTone, 'Morning', 'beep'), browser_sound: 'future-tone'}]);
futureTone.node('alarm-bell').onclick();
futureTone.advance(1000); futureTone.tick();
assert.deepEqual(futureTone.sound.played, ['beep'], 'an unrecognized optional tone keeps the fallback');

const mixedTones = browser();
mixedTones.reply([alarm(mixedTones, 'Later', 'future-tone', 2000), alarm(mixedTones, 'First', 'beep')]);
mixedTones.node('alarm-bell').onclick();
mixedTones.advance(1000); mixedTones.tick();
assert.deepEqual(mixedTones.sound.played, ['beep']);
mixedTones.dispatch('click'); mixedTones.dispatch('click');
mixedTones.advance(1000); mixedTones.tick();
assert.deepEqual(mixedTones.sound.played, ['beep', 'bell']);

const simultaneous = browser();
simultaneous.reply([alarm(simultaneous, 'A', 'silent'), alarm(simultaneous, 'B', 'beep')]);
simultaneous.node('alarm-bell').onclick();
simultaneous.advance(1000); simultaneous.tick();
assert.ok(simultaneous.node('alarm-name').textContent.includes('(+1)'));
assert.deepEqual(simultaneous.sound.played, ['beep']);
simultaneous.reply([], undefined, ['A', 'B']);
assert.ok(simultaneous.ringing(), 'a one-time alarm continues after its occurrence leaves the next-event list');
simultaneous.reply([], undefined, ['A']);
assert.ok(simultaneous.ringing(), 'disabling one simultaneous alarm preserves the other');
assert.equal(simultaneous.node('alarm-name').textContent, 'alarm_ringing · A');
simultaneous.dispatch('click'); simultaneous.dispatch('click');
assert.ok(!simultaneous.ringing());

const longRing = browser();
longRing.reply([alarm(longRing)]);
longRing.node('alarm-bell').onclick();
longRing.advance(1000); longRing.tick();
assert.ok(longRing.ringing());
longRing.advance(599000); longRing.tick();
assert.ok(longRing.ringing(), 'an unattended alarm keeps ringing before ten minutes');
longRing.advance(1000); longRing.tick();
assert.ok(!longRing.ringing(), 'an unattended alarm stops automatically after ten minutes');
assert.equal(longRing.node('alarm-message').style.display, 'none');
const configuredRings = browser();
configuredRings.reply([{...alarm(configuredRings, 'First'), ring_duration_minutes: 1},
    {...alarm(configuredRings, 'Second'), ring_duration_minutes: 3}]);
configuredRings.advance(1000); configuredRings.tick();
configuredRings.advance(60000); configuredRings.tick();
assert.equal(configuredRings.node('alarm-name').textContent, 'alarm_ringing · Second');
configuredRings.advance(120000); configuredRings.tick();
assert.ok(!configuredRings.ringing());
const silent = browser({'webclock.alarmFlash': 'off'});
silent.reply([alarm(silent, 'Quiet', 'silent')]); silent.advance(1000); silent.tick();
assert.ok(silent.ringing()); assert.deepEqual(silent.sound.played, []);
assert.ok(!silent.node('body').classList.items.has('alarm-steady'),
    'a saved flash-off preference must not suppress the default visual alarm');
silent.reply([]);
assert.ok(!silent.ringing(), 'management disable/delete stops the active alarm');

assert.deepEqual(silent.sound.vibrations, []);
const haptic = browser();
haptic.window.activeSettings = {alarm_vibration: true};
haptic.reply([alarm(haptic, 'Quiet', 'silent'), alarm(haptic, 'Also quiet', 'silent')]);
haptic.advance(1000); haptic.tick(); haptic.advance(2000); haptic.tick();
assert.deepEqual(haptic.sound.vibrations, [undefined], 'simultaneous silent alarms vibrate once');
haptic.dispatch('click'); haptic.dispatch('click');
assert.deepEqual(haptic.sound.vibrations, [undefined, 0], 'dismissal cancels vibration');

const volumes = browser();
volumes.reply([{...alarm(volumes, 'Muted'), volume: 0}, {...alarm(volumes, 'Soft', 'chime'), volume: 25}]);
volumes.node('alarm-bell').onclick();
volumes.advance(1000); volumes.tick();
assert.ok(volumes.ringing());
assert.deepEqual(volumes.sound.played, ['chime'], 'a muted alarm must not block a simultaneous audible alarm');
assert.deepEqual(volumes.sound.volumes, [25]);
const muted = browser();
muted.reply([{...alarm(muted), volume: 0}]);
assert.equal(muted.node('alarm-bell').attrs['aria-label'], 'alarm_set');
muted.advance(1000); muted.tick();
assert.ok(muted.ringing(), 'zero volume keeps the visual reminder');
assert.deepEqual(muted.sound.played, []);
for (const volume of [-1, 101, 2.5, null, '25']) {
    const invalid = browser();
    invalid.node('alarm-bell').onclick();
    invalid.reply([{...alarm(invalid), volume}]);
    invalid.advance(1000); invalid.tick();
    assert.ok(!invalid.ringing(), 'invalid alarm data remains inert without showing an error on the clock');
    assert.deepEqual(invalid.sound.played, [], 'invalid alarm data never plays a tone at its due time');
}

for (const fail of [
    xhr => { xhr.status = 401; xhr.onload(); },
    xhr => { xhr.status = 403; xhr.onload(); },
    xhr => { xhr.status = 503; xhr.onload(); },
    xhr => { xhr.status = 200; xhr.responseText = '{broken'; xhr.onload(); },
    xhr => { xhr.status = 200; xhr.responseText = '<!doctype html><title>Login</title>'; xhr.onload(); },
    xhr => xhr.onerror(),
    xhr => xhr.ontimeout(),
]) {
    const failed = browser();
    fail(failed.requests.at(-1));
    failed.advance(1000); failed.tick();
    assert.equal(failed.node('alarm-bell').style.display, 'none');
    assert.equal(failed.node('alarm-message').style.display, 'none');
    assert.ok(!failed.ringing(), 'an API fault never becomes a visual alarm');
    assert.equal(failed.node('connection-panel').classList.items.has('open'), false);

    // A valid reply after the fault still enables the existing local gesture
    // and ringing flow; removing diagnostics must not disable the feature.
    failed.poll(); failed.reply([alarm(failed)]);
    failed.node('alarm-bell').onclick();
    failed.advance(1000); failed.tick();
    assert.ok(failed.ringing());
    assert.deepEqual(failed.sound.played, ['bell']);
    failed.dispatch('click'); failed.dispatch('click');
    assert.ok(!failed.ringing());
}

const late = browser();
late.reply([alarm(late)]); late.advance(61000); late.tick();
assert.ok(!late.ringing(), 'suspended pages must not replay stale alarms');
const offline = browser();
offline.reply([alarm(offline)]); offline.poll(); offline.requests.at(-1).onerror();
offline.advance(1000); offline.tick();
assert.ok(offline.ringing(), 'already loaded next occurrence survives a temporary network failure');
offline.window.serverUrl = 'http://other.example'; offline.tick();
assert.ok(!offline.ringing(), 'switching servers drops the previous server alarm');
const stale = browser();
const oldRequest = stale.requests[0];
stale.poll(); stale.reply([]); stale.reply([alarm(stale)], oldRequest);
stale.advance(2000); stale.tick();
assert.ok(!stale.ringing(), 'old responses cannot restore a deleted alarm');

const monotonic = browser({}, true);
const serverStart = monotonic.now();
const monotonicDue = alarm(monotonic);
monotonic.reply([monotonicDue]); monotonic.node('alarm-bell').onclick();
monotonic.adjustClock(-120000);
monotonic.advance(1000); monotonic.tick();
assert.ok(monotonic.ringing(), 'device clock corrections must not delay the server alarm');
assert.deepEqual(monotonic.sound.played, ['bell']);
monotonic.poll(); monotonic.reply([monotonicDue], undefined, [monotonicDue.id], serverStart + 1000);
monotonic.advance(2000); monotonic.tick();
assert.deepEqual(monotonic.sound.played, ['bell', 'bell'], 'sound repeats after a backward clock correction and server resync');
monotonic.dispatch('touchend'); monotonic.adjustClock(600000); monotonic.dispatch('click');
assert.ok(monotonic.ringing(), 'clock corrections must not turn a generated click into a second tap');
monotonic.advance(150); monotonic.dispatch('touchend'); monotonic.dispatch('click');
assert.ok(!monotonic.ringing());
assert.equal(monotonic.sound.unlocked, 1);

let created = 0, starts = 0, stops = 0, context;
const peaks = [], frequencies = [], waves = [], ends = [], requests = [], sources = [];
function LegacyAudioContext() {
    ++created; context = this; this.currentTime = 0; this.destination = {}; this.sampleRate = 24000;
    this.createOscillator = () => ({frequency: {}, connect() {}, disconnect() {},
        start() { ++starts; frequencies.push(this.frequency.value); waves.push(this.type); },
        stop(time) { ++stops; if (time !== undefined) ends.push(time); }});
    this.createGain = () => ({gain: {setValueAtTime() {}, linearRampToValueAtTime(value) { if (value) peaks.push(value); }}, connect() {}, disconnect() {}});
    this.createBufferSource = () => ({connect(gain) { this.gain = gain; }, disconnect() {},
        start() { sources.push(this); }, stop() { this.stopped = true; }});
    this.decodeAudioData = (_bytes, callback) => callback({duration: 6});
}
const legacyWindow = {webkitAudioContext: LegacyAudioContext, location: {origin: 'http://clock.example'}};
function SampleRequest() {
    this.open = (_method, url) => { this.url = url; };
    this.send = () => requests.push(this);
    this.abort = () => { this.aborted = true; };
    this.respond = () => { this.status = 200; this.response = new ArrayBuffer(64); this.onload(); };
}
vm.runInNewContext(audioScript, {window: legacyWindow, XMLHttpRequest: SampleRequest,
    document: {currentScript: {src: 'http://clock.example/mount/static/alarm-audio.js?v=test'}}});
assert.equal(legacyWindow.AlarmAudio.play('bell'), false);
assert.equal(legacyWindow.AlarmAudio.unlock('bell'), true);
assert.equal(starts, 2);
assert.equal(legacyWindow.AlarmAudio.isReady(), true, 'old contexts without state/resume work');
assert.equal(legacyWindow.AlarmAudio.play('chime'), true);
assert.equal(starts, 5); assert.equal(created, 1);
context.state = 'interrupted';
assert.equal(legacyWindow.AlarmAudio.isReady(), false);
assert.equal(legacyWindow.AlarmAudio.play('beep'), false);
context.resume = () => { context.state = 'running'; };
assert.equal(legacyWindow.AlarmAudio.unlock('beep'), true);
assert.equal(starts, 6); assert.equal(created, 1);
assert.equal(frequencies.at(-1), 880);
assert.equal(waves.at(-1), 'sine');
legacyWindow.AlarmAudio.stop(); assert.ok(stops >= starts);
peaks.length = 0;
legacyWindow.AlarmAudio.play('bell', 25);
assert.deepEqual(peaks, [0.035, 0.035], 'ringing uses a quarter of full gain at 25%');
peaks.length = 0;
legacyWindow.AlarmAudio.unlock('bell', 25);
assert.deepEqual(peaks, [0.035, 0.035], 'preview and actual ringing use the same volume');
const beforeMute = starts;
legacyWindow.AlarmAudio.play('bell', 0);
assert.equal(starts, beforeMute, 'muting must not create oscillators');
const signatures = new Set();
const audible = ['bell', 'beep', 'chime', 'melody'];
for (const sound of audible) {
    frequencies.length = waves.length = ends.length = 0;
    assert.equal(legacyWindow.AlarmAudio.play(sound, 100), true);
    assert.ok(frequencies.length);
    signatures.add(JSON.stringify([frequencies, waves]));
    assert.ok(Math.max(...ends) <= legacyWindow.AlarmAudio.duration(sound) / 1000 + 1e-9,
        `${sound} must finish within its advertised duration`);
}
assert.equal(signatures.size, audible.length, 'each audible style has a distinct pattern');
const audio = legacyWindow.AlarmAudio;
for (const sound of loopTones) {
    assert.equal(audio.isBuiltInClip(sound), true);
    assert.equal(audio.unlock(sound, 25), true);
    const request = requests.at(-1);
    assert.match(request.url, /^http:\/\/clock\.example\/mount\/static\/sounds\/[a-z-]+\.wav\?v=test$/);
    request.respond();
    const source = sources.at(-1);
    assert.equal(source.loop, true);
    assert.equal(source.gain.gain.value, 0.25);
    audio.setBuiltInVolume(55);
    assert.equal(source.gain.gain.value, 0.55);
    assert.equal(audio.isBuiltInPlaying(), true);
    audio.stop();
    assert.equal(audio.isBuiltInPlaying(), false);
    assert.equal(source.stopped, true);
}
audio.unlock('digital', 70);
const pending = requests.at(-1), beforeStop = sources.length;
audio.stop();
assert.equal(pending.aborted, true);
pending.respond();
assert.equal(sources.length, beforeStop, 'stopping a pending load prevents late playback');
audio.unlock('digital', 70);
const fallbackNotes = starts;
requests.at(-1).onerror();
assert.equal(starts, fallbackNotes + 2, 'failed built-in fetch falls back to the bell during an alarm');
const unsupported = {};
vm.runInNewContext(audioScript, {window: unsupported});
assert.equal(unsupported.AlarmAudio.vibrate(), false);
const patterns = [];
unsupported.navigator = {vibrate(pattern) { patterns.push(JSON.stringify(pattern)); return true; }};
assert.equal(unsupported.AlarmAudio.vibrate(), true);
unsupported.AlarmAudio.vibrate(0);
assert.deepEqual(patterns, ['[160,100,160]', '0']);
assert.equal(unsupported.AlarmAudio.unlock('bell'), false);
console.log('Alarm checks passed: ES5/webkit audio, unlock, scheduling, holidays via server, touch deduplication, dismissal, stale/offline data and default visual alarms.');

// Private alarm queues, current ring and dismissals are scoped and memory-only.
const privateStorage = {};
const managedPage = browser(privateStorage, true, true);
assert.equal(managedPage.requests.at(-1).url, '/api/v2/device/browser-alarms',
    'display-only clock fetches alarms without the management link');
managedPage.reply([]);
const firstPoll = managedPage.requests.at(-1);
managedPage.poll();
assert.notEqual(managedPage.requests.at(-1), firstPoll, 'display-only clock continues polling');
assert.equal(managedPage.requests.at(-1).url, '/api/v2/device/browser-alarms');
managedPage.node('alarm-bell').onclick();
managedPage.reply([{...alarm(managedPage, 'Private group alarm', 'sonar'), volume: 35, ring_duration_minutes: 2}]);
assert.equal(managedPage.node('alarm-bell').style.display, 'block');
managedPage.advance(1000); managedPage.tick();
assert.ok(managedPage.ringing());
assert.deepEqual(managedPage.sound.played, ['sonar']);
assert.deepEqual(managedPage.sound.volumes, [35]);
managedPage.session.clear('revoked');
assert.equal(managedPage.ringing(), false);
assert.equal(managedPage.node('alarm-name').textContent, '');
assert.equal(managedPage.node('alarm-message').style.display, 'none');
assert.ok(managedPage.sound.stopped > 0);
managedPage.advance(30000); managedPage.tick();
assert.equal(managedPage.ringing(), false, 'revoked queued alarms never resume');
assert.ok(!JSON.stringify(privateStorage).includes('Private group alarm'));
const privateDismissal = browser({}, true, true);
privateDismissal.reply([alarm(privateDismissal, 'Same occurrence')]);
privateDismissal.advance(1000); privateDismissal.tick();
privateDismissal.dispatch('touchend'); privateDismissal.advance(900); privateDismissal.dispatch('touchend');
assert.equal(privateDismissal.ringing(), false);
privateDismissal.session.changeScope('other-device-scope');
privateDismissal.poll(); privateDismissal.reply([alarm(privateDismissal, 'Same occurrence')]);
privateDismissal.advance(1000); privateDismissal.tick();
assert.equal(privateDismissal.ringing(), true, 'dismissals from another identity never suppress a new scope');
privateDismissal.session.clear('expired');
assert.equal(privateDismissal.ringing(), false, 'lease expiry stops an active private ring');
console.log('Managed alarm checks passed: scope partition, memory-only dismissals, active/queued revocation and lease expiry.');

const ringtoneId = 'a'.repeat(32);
const custom = browser({}, true);
const mutedCustom = {...alarm(custom, 'Muted custom'), custom_sound: 'b'.repeat(32), volume: 0};
const quiet = {...alarm(custom, 'Silent custom', 'silent'), custom_sound: 'c'.repeat(32)};
const audibleCustom = {...alarm(custom, 'Custom ringtone'), custom_sound: ringtoneId, volume: 20};
custom.reply([mutedCustom, quiet, audibleCustom]);
assert.equal(custom.clips.length, 0, 'a locked clock has no audio decoder yet');
custom.node('alarm-bell').onclick();
assert.deepEqual(custom.clips.map(clip => [clip.id, clip.audience]), [[ringtoneId, 'self']]);
custom.clips[0].reply('decoded clip');
custom.advance(1000); custom.tick();
assert.deepEqual(custom.sound.played, ['decoded clip']);
assert.deepEqual(custom.sound.volumes, [20]);
custom.advance(2000); custom.tick();
assert.deepEqual(custom.sound.played, ['decoded clip'], 'long custom clips finish before repeating');
custom.reply([], undefined, [audibleCustom.id]);
assert.ok(custom.sound.clipPlaying, 'removing silent simultaneous alarms preserves the full playback');
custom.sound.clipPlaying = false;
custom.advance(2000); custom.tick();
assert.deepEqual(custom.sound.played, ['decoded clip', 'decoded clip']);
custom.dispatch('click'); custom.dispatch('click');
assert.equal(custom.sound.clipPlaying, false, 'dismissing the alarm stops custom playback too');
assert.ok(custom.clips[0].cancelled);

const privateClip = browser({}, true, true);
privateClip.node('alarm-bell').onclick();
privateClip.reply([{...alarm(privateClip, 'Private clip'), custom_sound: ringtoneId}]);
assert.equal(privateClip.clips[0].audience, 'device');
privateClip.advance(1000); privateClip.tick();
assert.deepEqual(privateClip.sound.played, ['bell'], 'a slow custom download falls back to the built-in sound');
privateClip.clips[0].reply('private clip');
privateClip.advance(2000); privateClip.tick();
assert.deepEqual(privateClip.sound.played, ['bell', 'private clip']);
privateClip.session.clear('expired');
assert.equal(privateClip.sound.clipPlaying, false);
assert.ok(privateClip.clips[0].cancelled);
privateClip.session.changeScope('different-device');
privateClip.poll();
privateClip.reply([{...alarm(privateClip, 'New private clip'), custom_sound: ringtoneId}]);
assert.equal(privateClip.clips.length, 2, 'the same ID must be fetched anew in another scope');
privateClip.session.clear();
privateClip.clips[1].reply('late clip after revocation');
privateClip.advance(2000); privateClip.tick();
assert.deepEqual(privateClip.sound.played, ['bell', 'private clip']);

const remoteClip = browser({}, true, true);
remoteClip.window.serverUrl = 'https://another-clock.example';
remoteClip.node('alarm-bell').onclick();
remoteClip.reply([{...alarm(remoteClip), custom_sound: ringtoneId}]);
assert.equal(remoteClip.clips.length, 0, 'external clock sources cannot trigger custom-audio requests');

const audioRequests = [], decodedClips = [];
const clipWindow = {webkitAudioContext: LegacyAudioContext, webclockBase: 'https://clock.example/sub'};
vm.runInNewContext(audioScript, {window: clipWindow, XMLHttpRequest: function () {
    this.open = (method, url) => { this.url = url; };
    this.setRequestHeader = () => {};
    this.send = () => audioRequests.push(this);
    this.abort = () => { this.aborted = true; };
}});
const clipAudio = clipWindow.AlarmAudio;
clipAudio.unlock('silent');
context.decodeAudioData = (bytes, decode) => { decodedClips.push(decode); };
const playback = {connect() {}, disconnect() {}, start() { this.started = true; }, stop() { this.stopped = true; }};
context.createBufferSource = () => playback;
let decoded, allowed = true;
const cancelClip = clipAudio.loadRingtone(ringtoneId, 'device', buffer => { decoded = buffer; }, () => allowed);
const request = audioRequests[0];
assert.equal(request.url, 'https://clock.example/sub/api/v2/device/ringtones/' + ringtoneId);
assert.equal(request.withCredentials, false);
request.status = 200; request.response = new ArrayBuffer(44); request.onload();
allowed = false;
cancelClip();
decodedClips[0]({duration: 15});
assert.equal(decoded, undefined, 'decode callbacks must be discarded after revocation');
assert.ok(request.aborted);
clipAudio.loadRingtone(ringtoneId, 'management', buffer => { decoded = buffer; });
audioRequests[1].status = 200; audioRequests[1].response = new ArrayBuffer(44); audioRequests[1].onload();
decodedClips[1]({duration: 300});
assert.equal(decoded.duration, 300);
let ended = false;
assert.equal(clipAudio.playRingtone(decoded, 0), false);
assert.ok(clipAudio.playRingtone(decoded, 50, () => { ended = true; }));
assert.ok(playback.started && clipAudio.isRingtonePlaying());
clipAudio.stop();
assert.ok(playback.stopped && !clipAudio.isRingtonePlaying());
playback.onended();
assert.equal(ended, false, 'canceled playback cannot start a repeat');
clipAudio.loadRingtone('../custom.wav', 'management', buffer => assert.equal(buffer, null));
assert.equal(audioRequests.length, 2, 'only validated IDs may reach the audio endpoints');
console.log('Custom alarm checks passed: scoped preloading, full-length playback, fallback, volume, dismissal and revocation.');
