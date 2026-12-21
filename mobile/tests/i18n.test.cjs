const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const I = require('../shared/i18n.js');
const T = require('../shared/clock-tools.js');

test('system language variants map to Traditional Chinese, Japanese, or English', () => {
    for (const [tag, language] of Object.entries({ 'zh-HK': 'zh-Hant', 'zh-Hans-CN': 'zh-Hant',
        'ja-JP': 'ja', 'en-GB': 'en', 'de-DE': 'en', 'ar-SA': 'en', '': 'en' })) {
        assert.equal(I.resolve(tag), language);
    }
});

test('every shared UI message has an English translation and keeps the required parameters', () => {
    const source = fs.readFileSync(path.join(__dirname, '../shared/app.js'), 'utf8');
    const keys = [...source.matchAll(/'([^'\n]*[\u3400-\u9fff][^'\n]*)'/g)].map(match => match[1]);
    const parameters = text => (text.match(/\{\w+\}/g) ?? []).sort();
    for (const key of new Set(keys)) {
        const english = I.text('en', key);
        assert.doesNotMatch(english, /[\u3400-\u9fff]/, key);
        assert.deepEqual(parameters(english), parameters(key), key);
        assert.deepEqual(parameters(I.text('ja', key)), parameters(key), key);
    }
    assert.equal(I.text('ja', '跳過下一次'), '次回をスキップ');
    assert.equal(I.text('en', '編輯 {name}', { name: '東京' }), 'Edit 東京');
});

test('weekdays and city names use the selected locale without changing zone IDs', () => {
    assert.equal(I.weekday('en', 1, 'long'), 'Monday');
    assert.equal(I.weekday('ja', 7, 'narrow'), '日');
    assert.equal(T.cityName('America/New_York', 'en'), 'New York');
    assert.equal(T.cityName('America/New_York', 'ja'), 'ニューヨーク');
    assert.equal(T.findCities('ヨハネスブルク', [], 'ja')[0][0], 'Africa/Johannesburg');
    assert.equal(T.findCities('Taipei', [], 'ja')[0][0], 'Asia/Taipei');
});

test('hardware labels are generic while user names and world clocks stay intact', () => {
    const source = fs.readFileSync(path.join(__dirname, '../shared/app.js'), 'utf8');
    assert.doesNotMatch(source, /桌鐘/);
    for (const [locale, label] of [['zh-Hant', '裝置'], ['en', 'Device'], ['ja', '端末']]) {
        assert.equal(I.text(locale, '裝置'), label);
        assert.notEqual(I.text(locale, '裝置管理'), label);
        for (const key of ['裝置鬧鐘', '附近裝置', '掃描裝置 QR Code', '手機與伺服器']) {
            assert.doesNotMatch(I.text(locale, key), /桌鐘|clock|時計/i);
        }
        assert.ok(I.text(locale, '編輯 {name}', { name: '臥室桌鐘' }).includes('臥室桌鐘'));
    }
    assert.equal(I.text('en', '世界時鐘'), 'World Clock');
});
