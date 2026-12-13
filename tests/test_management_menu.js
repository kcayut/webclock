'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const source = fs.readFileSync(path.join(__dirname, '../static/management.js'), 'utf8');

const attributes = {}, listeners = {};
const sidebar = {
    setAttribute: (key, value) => { attributes[key] = String(value); },
    getAttribute: key => attributes[key],
    querySelectorAll: () => links
};
const toggle = {
    attributes: {}, focused: false,
    setAttribute(key, value) { this.attributes[key] = String(value); },
    getAttribute(key) { return this.attributes[key]; },
    addEventListener(type, handler) { this.handler = handler; },
    focus() { this.focused = true; }
};
const links = [0, 1].map(index => ({
    index, attributes: {},
    setAttribute: toggle.setAttribute, removeAttribute(name) { delete this.attributes[name]; },
    addEventListener(type, handler) { this[type] = handler; }
}));
const documentListeners = {};
const document = {
    body: {getAttribute: () => 'display'},
    documentElement: {lang: 'zh-TW'},
    getElementById: id => id === 'management-menu-toggle' ? toggle : null,
    querySelector: selector => selector === '.management-sidebar' ? sidebar : null,
    querySelectorAll: () => [],
    addEventListener(type, handler) { documentListeners[type] = handler; }
};
const window = {
    location: {hash: ''},
    addEventListener() {},
    requestAnimationFrame(callback) { callback(); },
    scrollTo() {}
};
vm.runInNewContext(source, {window, document});

assert.equal(sidebar.getAttribute('data-menu-open'), 'false');
assert.equal(toggle.getAttribute('aria-expanded'), 'false');
toggle.handler.call(toggle);
assert.equal(sidebar.getAttribute('data-menu-open'), 'true');
assert.equal(toggle.getAttribute('aria-expanded'), 'true');
links[0].click();
assert.equal(links[0].attributes['data-visited'], '');
links[0].pointerleave();
assert.equal(links[0].attributes['data-visited'], undefined);
assert.equal(sidebar.getAttribute('data-menu-open'), 'false');
assert.equal(toggle.getAttribute('aria-expanded'), 'false');

toggle.handler.call(toggle);
assert.equal(toggle.getAttribute('aria-expanded'), 'true');
documentListeners.keydown({key: 'Escape'});
assert.equal(toggle.getAttribute('aria-expanded'), 'false');
assert.equal(toggle.focused, true, 'Escape returns focus to the menu button');
const template = fs.readFileSync(path.join(__dirname, '../templates/management_nav.html'), 'utf8');
assert.doesNotMatch(template.split('</aside>')[0], /<details|<summary/);
const boot = template.match(/<script>([\s\S]*?)<\/script>/)[1];
for (const saved of ['icons', 'full', 'invalid', 'unavailable']) {
    let stored = saved;
    const desktop = {...toggle, attributes: {}};
    const root = {attributes: {}, getAttribute: toggle.getAttribute, setAttribute: toggle.setAttribute};
    const localStorage = {
        getItem(key) {
            if (saved === 'unavailable') throw new Error('No storage');
            return key === 'webclock-management-sidebar' ? stored : null;
        },
        setItem(key, value) {
            assert.equal(key, 'webclock-management-sidebar');
            if (saved === 'unavailable') throw new Error('No storage');
            stored = value;
        }
    };
    const context = {window: {...window, localStorage}, document: {...document, documentElement: root,
        getElementById: id => id === 'management-sidebar-toggle' ? desktop : document.getElementById(id)}};
    vm.runInNewContext(boot, context);
    vm.runInNewContext(source, context);
    assert.equal(desktop.getAttribute('aria-expanded'), String(saved !== 'icons'));
    desktop.handler();
    const next = saved === 'icons' ? 'full' : 'icons';
    assert.equal(root.getAttribute('data-sidebar'), next);
    assert.equal(desktop.getAttribute('aria-expanded'), String(next === 'full'));
    assert.equal(stored, saved === 'unavailable' ? saved : next);
    assert.equal(toggle.getAttribute('aria-expanded'), 'false', 'Desktop preference must not open the mobile menu');
    toggle.handler();
    documentListeners.keydown({key: 'Escape'});
    assert.equal(root.getAttribute('data-sidebar'), next);
}
console.log('Mobile management menu opens, closes on navigation and Escape, and keeps aria-expanded in sync.');
