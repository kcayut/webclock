const { test } = require('node:test');
const assert = require('node:assert/strict');
const T = require('../shared/clock-tools.js');

process.env.TZ = 'Asia/Taipei';

test('world clock reports the city date and adjusts for daylight saving', () => {
    assert.deepEqual(T.cityTime('America/New_York', new Date('2026-01-01T00:30:00+08:00')),
        { time: '11:30', day: '昨天', date: '12/31' });
    assert.deepEqual(T.cityTime('America/New_York', new Date('2026-07-01T00:30:00+08:00')),
        { time: '12:30', day: '昨天', date: '6/30' });
    assert.equal(T.cityTime('Asia/Taipei', new Date('2026-07-01T00:30:00+08:00')).day, '今天');
    assert.equal(T.cityTime('Asia/Kathmandu', new Date('2026-07-01T00:00:00Z')).time, '05:45');
});

test('city search matches Chinese, English and time zone and excludes selected entries', () => {
    assert.equal(T.findCities('台北', [])[0][0], 'Asia/Taipei');
    assert.equal(T.findCities('LONDON', [])[0][0], 'Europe/London');
    assert.equal(T.findCities('America/Los_Angeles', [])[0][1], '洛杉磯');
    assert.deepEqual(T.findCities('倫敦', ['Europe/London']), []);
});

test('stopwatch uses monotonic time across wall clock changes and freezes while stopped', () => {
    const now = { boot: 'same', mono: 4000, wall: 10 };
    const watch = { spent: 950, start: { boot: 'same', mono: 2000, wall: 10000 }, laps: [] };
    assert.equal(T.watchTime(watch, now), 2950);
    assert.equal(T.watchTime({ ...watch, start: null }, now), 950);
    assert.equal(T.formatWatch(61239), '01:01.23');
    assert.equal(T.formatWatch(3661239), '01:01:01.23');
});

test('timer keeps paused remaining time and uses its new start when resumed', () => {
    const stamp = { boot: 'one', mono: 10000, wall: 100000 };
    const timer = { durationMs: 60000, left: 19000, run: null };
    const now = { ...stamp, mono: stamp.mono + 1500 };
    assert.equal(T.timerLeft(timer, now), 19000);
    const resumed = { ...timer, run: T.newRun(timer.left, stamp, 'new-id') };
    assert.equal(T.timerLeft(resumed, now), 17500);
    assert.equal(T.formatTimer(T.timerLeft(resumed, now)), '00:00:18');
    assert.equal(T.timerLeft(resumed, { ...now, mono: stamp.mono + 40000 }), 0);
});

test('countdown uses the last saved wall time after a reboot and avoids negative elapsed time', () => {
    const stamp = { boot: 'one', mono: 10000, wall: 100000 };
    const countdown = { run: T.newRun(5000, stamp, 'old-id') };
    assert.equal(T.timerLeft(countdown, { boot: 'two', mono: 50, wall: 105001 }), 0);
    assert.equal(T.timerLeft(countdown, { boot: 'two', mono: 50, wall: 103000 }), 2000);
    assert.equal(T.elapsed(stamp, { boot: 'two', mono: 50, wall: 99000 }), 0);
});

test('timer setup supports one second through 99 hours and rejects invalid input', () => {
    assert.equal(T.timerDuration(0, 0, 1), 1000);
    assert.equal(T.timerDuration(99, 59, 59), 359999000);
    assert.equal(T.formatTimer(359999000), '99:59:59');
    assert.equal(T.timerDuration(0, 60, 0), 0);
    assert.equal(T.timerDuration(100, 0, 0), 0);
    assert.equal(T.timerDuration(1.5, 0, 0), 0);
});

test('multiple presets persist by ID and can share the same duration', () => {
    const first = { id: 'coffee', name: '煮咖啡', durationMs: 180000 };
    const second = { id: 'exercise', name: '運動', durationMs: 180000 };
    const saved = T.saveTimerPreset(T.saveTimerPreset(undefined, first), second);
    const restored = JSON.parse(JSON.stringify(saved));
    assert.deepEqual(T.timerPresets(restored).slice(0, 2), [second, first]);
    assert.deepEqual(T.saveTimerPreset(restored, { ...first, durationMs: 210000 }).slice(0, 2), [
        second, { ...first, durationMs: 210000 }
    ]);
    assert.deepEqual(T.timerPresets([]), []);
    assert.equal(T.timerPresets().length, 4);
});

test('preset ordering moves in both directions and persists without changing preset values', () => {
    const custom = { id: 'tea', name: '泡茶', durationMs: 420000 };
    const rows = T.saveTimerPreset(undefined, custom);
    const last = T.moveTimerPreset(rows, 'tea', 4);
    assert.deepEqual(last.map(item => item.id), ['default-1', 'default-5', 'default-10', 'default-30', 'tea']);
    const reloaded = JSON.parse(JSON.stringify(last));
    const middle = T.moveTimerPreset(T.timerPresets(reloaded), 'tea', 1);
    assert.deepEqual(middle.map(item => item.id), ['default-1', 'tea', 'default-5', 'default-10', 'default-30']);
    assert.deepEqual(middle[1], custom);
    assert.deepEqual(rows[0], custom);
    assert.equal(T.moveTimerPreset(middle, 'tea', -1), middle);
    assert.equal(T.moveTimerPreset(middle, 'missing', 0), middle);
});
