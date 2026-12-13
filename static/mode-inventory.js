/* Keep the preview immutable. The server validates every override again under the scope lock. */
(function () {
    'use strict';
    var categories = ['display', 'memos', 'calendar', 'alarms', 'ringtones'];

    function plan(rows, previous) {
        var choices = Object.create(null);
        rows.forEach(function (row) {
            var old = previous && previous[row.key];
            if (!row.locked && old && old.owner === row.owner_id && old.current === row.current &&
                old.recommended === row.recommended && (old.state !== 'active' || row.can_sync) &&
                old.keep.every(function (k) { return row.keep.indexOf(k) >= 0; })) {
                choices[row.key] = old;
            } else reset(row);
        });
        function reset(row) {
            choices[row.key] = {state: row.recommended, owner: row.owner_id, current: row.current,
                recommended: row.recommended, keep: row.keep.slice(), public_memos: row.public_memos};
        }
        function supports(row, category) {
            if (row.kind === 'mobile') return category === 'alarms';
            if (row.kind !== 'device') return false;
            if (row.counts && row.counts[category] !== undefined) return true;
            if (category === 'display' && row.device_type === 'ee04') return false;
            return category !== 'ringtones' || ['rlcd', 'esp32-rlcd', 'ee04', 'homeassistant'].indexOf(row.device_type) < 0;
        }
        function set(row, action) {
            if (row.locked || (action === 'active' && !row.can_sync)) return;
            if (action === 'reset') reset(row);
            else choices[row.key].state = action;
        }
        function result() {
            var changes = {}, clear = [], totals = {active: 0, paused: 0, revoked: 0};
            rows.forEach(function (row) {
                if (row.locked) return;
                var choice = choices[row.key], state = choice.state, value = {state: state};
                totals[state] += 1;
                var remove = state === 'paused' && row.keep.length > choice.keep.length;
                if (state === 'paused' && (remove || row.public_memos !== choice.public_memos)) {
                    value.keep = choice.keep.slice();
                    value.public_memos = choice.public_memos;
                } else if (state === row.recommended) return;
                if (state === 'revoked' || remove) clear.push(row);
                changes[row.key] = value;
            });
            return {decisions: changes, clear: clear, totals: totals};
        }
        return {choices: choices, set: set, result: result, supports: supports};
    }

    function mount(text, notify) {
        function id(name) { return document.getElementById(name); }
        function element(tag, value, className) {
            var el = document.createElement(tag);
            if (value !== undefined) el.textContent = value;
            if (className) el.className = className;
            return el;
        }
        function label(key) {
            return text(key === 'active' ? 'sync' : key === 'paused' || key === 'revoked' ? key + '_state' : key);
        }
        function date(value) { return value ? new Date(value).toLocaleString(document.documentElement.lang) : text('unknown'); }
        function counts(data) { return Object.keys(data).map(function (k) { return text(k) + ' ' + data[k]; }).join(' · '); }
        function progress(row) {
            if (row.kind === 'api' || row.kind === 'legacy') return '';
            return row.cleared_at ? 'cleared' : row.detached ? 'unconfirmed' : row.pending ? 'pending' :
                row.reported_current ? 'received' : 'unreported';
        }
        function connection(row) { return row.online == null ? 'unknown' : row.online ? 'online' : 'offline'; }
        var root = id('mode-inventory'), list = id('mode-rows'), search = id('mode-query');
        var filters = root.querySelectorAll('[data-mode-filter]'), all = id('mode-select');
        var buttons = root.querySelectorAll('[data-bulk]');
        var data, model, review, selected = new Set(), visible = [];
        function value(row, key) {
            return {user: row.owner_id, kind: row.kind, group: row.group_id, connectivity: connection(row),
                state: row.current, progress: progress(row)}[key];
        }
        function filterOptions() {
            filters.forEach(function (filter) {
                var key = filter.dataset.modeFilter, previous = filter.value, options = new Map();
                if (key === 'category') categories.forEach(function (k) { options.set(k, text(k)); });
                else data.inventory.forEach(function (row) {
                    var v = value(row, key);
                    if (key === 'kind' && row.kind === 'device' && row.device_type) {
                        options.set('type:' + row.device_type, row.device_type);
                    }
                    if (v) options.set(v, key === 'user' ? row.username : key === 'group' ? row.username + ' · ' + row.group_name : label(v));
                });
                filter.textContent = '';
                filter.add(new Option(text('all'), ''));
                options.forEach(function (title, v) { filter.add(new Option(title, v)); });
                filter.value = options.has(previous) ? previous : '';
            });
        }
        function matches(row) {
            var query = search.value.trim().toLowerCase();
            if (query && [row.name, row.id, row.device_type, row.username, row.group_name].join(' ').toLowerCase().indexOf(query) < 0) return false;
            return Array.from(filters).every(function (filter) {
                var key = filter.dataset.modeFilter, v = filter.value;
                if (!v) return true;
                if (key === 'kind' && v.indexOf('type:') === 0) return row.kind === 'device' && row.device_type === v.slice(5);
                if (key !== 'category') return value(row, key) === v;
                var choice = model.choices[row.key];
                return choice.state !== 'revoked' && choice.keep.indexOf(v) >= 0 && model.supports(row, v);
            });
        }
        function writeSummary() {
            var result = model.result(), summary = id('mode-summary'), totals = result.totals;
            summary.textContent = '';
            summary.appendChild(element('h3', text('summary')));
            summary.appendChild(element('p', [text('sync') + ' ' + totals.active, text('paused') + ' ' + totals.paused,
                text('revoked') + ' ' + totals.revoked, text('pending') + ' ' + data.inventory.filter(function (r) { return r.pending; }).length].join(' · ')));
            var recovering = data.inventory.filter(function (row) { return row.current === 'paused' && row.can_sync && row.recommended === 'active'; });
            if (recovering.length) {
                var actions = element('div', undefined, 'mode-actions');
                [['active', 'all_resume'], ['paused', 'stay_paused']].forEach(function (option) {
                    var button = element('button', text(option[1])); button.type = 'button';
                    button.onclick = function () { recovering.forEach(function (row) { model.set(row, option[0]); }); render(); };
                    actions.appendChild(button);
                });
                summary.appendChild(actions);
            }
            var changed = Object.keys(result.decisions).length, footer = id('mode-change-summary');
            footer.textContent = changed ? text('changed') + ' ' + changed + ' · ' + text('revoked') + ' ' + totals.revoked : '';
            if (totals.revoked) footer.appendChild(element('p', text('revoke_hint'), 'help'));
            if (result.clear.length > totals.revoked) footer.appendChild(element('p', text('pause_hint'), 'help'));
            notify(changed);
        }
        function check(label, checked, handler) {
            var wrap = element('label', undefined, 'check'), box = element('input');
            box.type = 'checkbox'; box.checked = checked;
            box.onchange = function () { handler(box.checked); };
            wrap.appendChild(box); wrap.appendChild(element('span', label));
            return wrap;
        }
        function selection() {
            var eligible = visible.filter(function (row) { return !row.locked; });
            all.disabled = !eligible.length;
            all.checked = !!eligible.length && selected.size === eligible.length;
            all.indeterminate = selected.size > 0 && !all.checked;
            id('mode-selected').textContent = text('selected') + ' ' + selected.size + ' / ' + visible.length;
            buttons.forEach(function (button) {
                button.disabled = !selected.size || (button.dataset.bulk === 'active' &&
                    eligible.some(function (r) { return selected.has(r.key) && !r.can_sync; }));
            });
        }
        function renderRow(row) {
            var choice = model.choices[row.key], item = element('article', undefined, 'mode-row');
            var name = row.name || row.id, header = element('div', undefined, 'mode-row-header');
            if (!row.locked) {
                var select = element('input'); select.type = 'checkbox'; select.checked = selected.has(row.key);
                select.setAttribute('aria-label', text('selected') + ' ' + name);
                select.onchange = function () { if (select.checked) selected.add(row.key); else selected.delete(row.key); selection(); };
                header.appendChild(select);
            }
            var title = element('div', undefined, 'mode-row-title');
            title.appendChild(element('strong', name));
            title.appendChild(element('div', [row.username, row.group_name, text(row.kind), row.device_type, text(connection(row))]
                .filter(Boolean).join(' · '), 'meta'));
            header.appendChild(title);
            var state = element('div');
            state.appendChild(element('span', label(row.current) + ' →', 'mode-state'));
            if (progress(row)) state.appendChild(element('div', text(progress(row)), 'meta'));
            header.appendChild(state);
            var details = element('details'), body = element('div', undefined, 'mode-row-body');
            details.appendChild(element('summary', text('copies')));
            function bodyContent() {
                body.textContent = '';
                body.appendChild(element('p', text('last_seen') + ' ' + date(row.last_seen), 'meta'));
                body.appendChild(element('p', 'ID · ' + row.id, 'meta'));
                if (row.expires_at) body.appendChild(element('p', text('expires') + ' ' + date(row.expires_at) + ' · ' + row.scopes.join(', '), 'meta'));
                if (row.assigned) body.appendChild(element('p', text('assigned') + ' · ' + counts(row.assigned)));
                if (row.counts) body.appendChild(element('p', text('reported') + ' · ' + counts(row.counts) + ' · ' + date(row.reported_at)));
                else if (!row.locked && row.kind !== 'api') body.appendChild(element('p', text('support_unknown'), 'help'));
                if (row.kind === 'legacy') body.appendChild(element('p', text('legacy_hint'), 'help'));
                if (row.kind === 'api') body.appendChild(element('p', text('api_hint'), 'help'));
                if (row.locked) return;
                if (choice.state === 'revoked') body.appendChild(element('p', text('revoke_hint'), 'error'));
                if (choice.state !== 'paused' || row.kind === 'api') return;
                body.appendChild(element('p', text('pause_hint'), 'help'));
                var options = element('div', undefined, 'mode-actions');
                row.keep.forEach(function (k) {
                    if (!model.supports(row, k)) return;
                    options.appendChild(check(text(k), choice.keep.indexOf(k) >= 0, function (on) {
                        if (on) choice.keep.push(k);
                        else choice.keep = choice.keep.filter(function (item) { return item !== k; });
                        writeSummary();
                    }));
                });
                if (row.kind === 'device') options.appendChild(check(text('public_memos'), choice.public_memos, function (v) {
                    choice.public_memos = v; writeSummary();
                }));
                body.appendChild(options);
            }
            if (!row.locked) {
                var action = element('select');
                action.setAttribute('aria-label', text('chosen') + ' · ' + name);
                if (row.can_sync) action.add(new Option(text('sync'), 'active'));
                action.add(new Option(text('paused'), 'paused'));
                action.add(new Option(text('revoked'), 'revoked'));
                action.value = choice.state;
                action.onchange = function () {
                    model.set(row, action.value);
                    bodyContent();
                    details.open = choice.state !== 'active';
                    writeSummary();
                };
                header.appendChild(action);
            } else header.appendChild(element('span', label(row.recommended), 'meta'));
            item.appendChild(header); bodyContent(); details.appendChild(body); item.appendChild(details);
            return item;
        }
        function render() {
            list.textContent = '';
            visible = data.inventory.filter(matches);
            visible.forEach(function (row) { list.appendChild(renderRow(row)); });
            if (!visible.length) list.appendChild(element('p', text('nothing'), 'help'));
            selection(); writeSummary();
        }
        function refresh() {
            if (!data) return;
            filterOptions(); render();
            var history = id('mode-history'), box = history.querySelector('div');
            history.hidden = !data.history.length;
            box.textContent = '';
            data.history.slice().reverse().forEach(function (event) {
                var owner = data.spaces.find(function (space) { return space.owner_id === event.actor; });
                var change = event.before === event.after ? text('review') : text('switch_' + event.after);
                box.appendChild(element('p', date(event.at) + ' · ' + (owner ? owner.username : event.actor) + ' · ' + change));
                box.appendChild(element('p', counts({active: event.active, paused: event.paused, revoked: event.revoked}) + ' · ' + event.backup_id, 'meta'));
            });
        }
        function resetFilters() {
            search.value = ''; filters.forEach(function (filter) { filter.value = ''; }); selected.clear();
        }
        filters.forEach(function (filter) { filter.onchange = function () { selected.clear(); render(); }; });
        search.oninput = function () { selected.clear(); render(); };
        id('mode-clear-filters').onclick = function () { resetFilters(); render(); };
        all.onchange = function () {
            selected.clear();
            if (all.checked) visible.forEach(function (row) { if (!row.locked) selected.add(row.key); });
            render();
        };
        buttons.forEach(function (button) {
            button.onclick = function () {
                visible.forEach(function (row) { if (selected.has(row.key)) model.set(row, button.dataset.bulk); });
                selected.clear(); render();
            };
        });
        return {
            load: function (preview, current, preserve) {
                data = preview; review = current;
                model = plan(data.inventory, preserve && model && model.choices);
                if (!preserve) resetFilters();
                selected.clear();
                root.open = review || preserve || data.inventory.length > 0;
                refresh();
            },
            clear: function () {
                data = model = null; list.textContent = ''; id('mode-summary').textContent = '';
                id('mode-history').querySelector('div').textContent = ''; resetFilters();
                filters.forEach(function (filter) { filter.textContent = ''; });
            },
            result: function () { return model.result(); },
            refresh: refresh
        };
    }
    if (typeof module !== 'undefined') module.exports = plan;
    else window.WebClockModeInventory = mount;
}());
