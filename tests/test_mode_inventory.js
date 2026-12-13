// Run with node tests/test_mode_inventory.js
const assert = require('node:assert/strict');
const plan = require('../static/mode-inventory');
const desk = {key: 'device:desk', owner_id: 'member', current: 'active', recommended: 'paused',
    can_sync: false, keep: ['memos', 'alarms'], public_memos: true};
const phone = {...desk, key: 'client:phone', current: 'paused', recommended: 'active', can_sync: true};
const retired = {...desk, key: 'device:old', current: 'revoked', recommended: 'revoked', locked: true};
const preview = [desk, phone, retired];
const state = plan(preview);
for (const device_type of ['rlcd', 'esp32-rlcd', 'ee04', 'homeassistant', 'browser']) {
    const row = {kind: 'device', device_type};
    assert.equal(state.supports(row, 'ringtones'), device_type === 'browser');
    assert.equal(state.supports(row, 'display'), device_type !== 'ee04');
    assert.equal(state.supports(row, 'alarms'), true);
    assert.equal(state.supports({...row, counts: {ringtones: 1}}, 'ringtones'), true);
}
assert.equal(state.supports({kind: 'mobile'}, 'alarms'), true);
assert.equal(state.supports({kind: 'mobile'}, 'calendar'), false);
assert.equal(state.supports({kind: 'api'}, 'memos'), false);
assert.deepEqual(state.result(), {totals: {active: 1, paused: 1, revoked: 0}, decisions: {}, clear: []});
state.set(desk, 'active');
state.set(retired, 'active');
assert.deepEqual(state.result().decisions, {});
state.set(phone, 'paused');
state.choices[desk.key].public_memos = false;
assert.deepEqual(state.result().decisions, {
    'client:phone': {state: 'paused'},
    'device:desk': {state: 'paused', keep: ['memos', 'alarms'], public_memos: false}
});
assert.deepEqual(state.result().clear, []);
state.choices[desk.key].keep.pop();
assert.deepEqual(state.result().clear, [desk]);
assert.deepEqual(desk.keep, ['memos', 'alarms']);
state.set(phone, 'revoked');
assert.deepEqual(state.result().clear, [desk, phone]);
assert.deepEqual(plan(preview, state.choices).result(), state.result());
assert.deepEqual(plan([{...desk, owner_id: 'other'}, {...phone, locked: true}], state.choices).result().decisions, {});
state.set(phone, 'reset');
state.set(desk, 'reset');
assert.deepEqual(state.result().decisions, {});
console.log('Mode recommendations, partial removal, restore choices and changed permissions passed.');
