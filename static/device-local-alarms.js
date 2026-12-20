/* The device pulls these changes through its own local alarm API. */
(function () {
    "use strict";

    function create({t, request, originOrder, originGroup, originTitle, lastEdit}) {
        let active;
        const bytes = new TextEncoder();
        const format = (key, values) => t(key).replace(/\{(\w+)\}/g, (_, name) => values[name]);
        const make = (tag, text) => {
            const el = document.createElement(tag);
            if (text) el.textContent = text;
            return el;
        };
        function translate(el, key) {
            el.dataset.localAlarmLabel = key;
            el.textContent = key ? t(key) : "";
            return el;
        }
        function button(key, action, className = "") {
            const el = translate(make("button"), key);
            el.type = "button";
            el.className = className;
            el.addEventListener("click", action);
            return el;
        }
        function label(key, input) {
            const el = make("label");
            el.append(translate(make("span"), key), input);
            return el;
        }
        function status() {
            const el = make("p");
            el.className = "help";
            el.setAttribute("role", "status");
            return el;
        }
        function editRow(state, slot) {
            const section = make("details");
            const summary = make("summary");
            const form = make("form");
            const fields = make("fieldset");
            const name = make("input");
            const time = make("input");
            time.type = "time";
            time.required = true;
            const tone = make("select");
            ["local_alarm_normal", "local_alarm_beep"].forEach((key, value) => {
                const option = translate(make("option"), key);
                option.value = value;
                tone.append(option);
            });
            const enabled = make("input");
            enabled.type = "checkbox";
            const weekdays = make("fieldset");
            weekdays.append(translate(make("legend"), "local_alarm_days"));
            const dayChoices = t("weekdays").map((day, index) => {
                const input = make("input");
                input.type = "checkbox";
                const text = make("label");
                const caption = make("span", day);
                caption.dataset.localAlarmWeekday = index;
                text.append(input, caption);
                weekdays.append(text);
                return input;
            });
            const message = status();
            const actions = make("div");
            actions.className = "actions";
            const save = translate(make("button"), "save");
            save.type = "submit";
            save.className = "primary";
            const remove = button("delete", () => {
                if (window.confirm(format("local_alarm_delete_confirm", {slot: slot + 1}))) {
                    void update(state, row, null);
                }
            }, "danger");
            const reload = button("local_alarm_reload", () => refresh(state, row));
            actions.append(save, remove, reload);
            fields.append(label("local_alarm_name", name), label("local_alarm_time", time), weekdays,
                label("local_alarm_tone", tone), label("enabled", enabled), actions);
            form.append(fields, message);
            section.append(summary, form);
            const row = {slot, section, summary, fields, name, time, dayChoices, tone, enabled, message, save, remove, reload};
            form.addEventListener("input", () => {
                row.dirty = true;
                if (!row.conflict) translate(row.message, "");
                row.reload.hidden = false;
            });
            form.addEventListener("submit", event => {
                event.preventDefault();
                const days = dayChoices.reduce((mask, input, index) => mask | (input.checked ? 1 << index : 0), 0);
                if (bytes.encode(name.value).length > 48 || /\p{Cc}/u.test(name.value)) {
                    translate(message, "local_alarm_name_invalid");
                } else if (!days) {
                    translate(message, "local_alarm_days_required");
                } else {
                    void update(state, row, {name: name.value, time: time.value, days,
                        enabled: enabled.checked, tone: Number(tone.value)});
                }
            });
            return row;
        }
        function paintSummary(row) {
            if (!row.snapshot) return;
            const value = row.snapshot.value;
            const empty = t("local_alarm_empty");
            const display = value ? [value.time, value.name, value.enabled ? "" : t("disabled")].filter(Boolean).join(" · ") : empty;
            row.summary.textContent = format("local_alarm_slot", {slot: row.slot + 1}) + " · " + display +
                (value ? " · " + lastEdit(row.origin) : "");
            row.summary.title = display;
        }
        function sameValue(previous, current) {
            return previous === current || !!(previous && current && previous.name === current.name
                && previous.time === current.time && previous.days === current.days
                && previous.enabled === current.enabled && previous.tone === current.tone);
        }
        function groupSlots(state) {
            const groups = new Map(originOrder.map(source => [source, []]));
            for (const row of state.rows) {
                const source = row.snapshot?.value ? originGroup(row.origin) : "empty";
                groups.get(source).push(row.section);
            }
            // Keep slot indices, open forms and unsaved edits on the original nodes.
            const children = [];
            for (const [source, rows] of groups) {
                if (rows.length) children.push(make("h3", originTitle(source)), ...rows);
            }
            state.list.replaceChildren(...children);
        }
        function paintSlot(row, snapshot, scope, origin) {
            row.origin = origin;
            row.scope = scope;
            row.snapshot = snapshot;
            row.dirty = false;
            row.conflict = false;
            translate(row.message, "");
            paintSummary(row);
            const value = snapshot.value;
            row.name.value = value?.name ?? "";
            row.time.value = value?.time ?? "07:00";
            row.dayChoices.forEach((input, index) => input.checked = !!((value?.days ?? 127) & (1 << index)));
            row.enabled.checked = value?.enabled ?? true;
            row.tone.value = value?.tone ?? 0;
        }
        function paintBusy(state, busy) {
            state.busy = busy;
            state.refresh.disabled = busy;
            for (const row of state.rows) {
                row.fields.disabled = busy || !row.snapshot;
                row.save.disabled = row.conflict === true;
                row.remove.hidden = !row.snapshot?.value;
                row.remove.disabled = row.conflict === true;
                row.reload.hidden = row.conflict !== true && row.dirty !== true;
            }
        }
        function conflict(row) {
            row.conflict = true;
            translate(row.message, "local_alarm_conflict");
        }
        function reject(state, error, target) {
            if (["not_found", "authentication_required", "device_authorization_revoked", "sync_paused", "sync_revoked"]
                    .includes(error.code)) {
                state.list.hidden = true;
                translate(state.message, "local_alarm_unavailable");
            } else {
                translate(target, "request_failed");
            }
        }
        async function refresh(state, selected) {
            if (state.busy || active !== state) return;
            paintBusy(state, true);
            translate(state.message, "loading");
            try {
                const {scope, slots, origins} = await request(state.id, "GET");
                if (active !== state) return;
                state.rows.forEach((row, index) => {
                    const current = slots[index];
                    if (row === selected || !row.dirty) paintSlot(row, current, scope, origins?.[index]);
                    else if (row.scope !== scope || row.snapshot.rev !== current.rev
                        || !sameValue(row.snapshot.value, current.value)) conflict(row);
                });
                groupSlots(state);
                state.list.hidden = false;
                translate(state.message, "");
            } catch (error) {
                if (active === state) reject(state, error, state.message);
            } finally {
                if (active === state) paintBusy(state, false);
            }
        }
        async function update(state, row, value) {
            if (state.busy || active !== state || row.conflict || !row.snapshot) return;
            translate(row.message, "loading");
            paintBusy(state, true);
            try {
                const {scope, slots, origins} = await request(state.id, "PATCH", {
                    slot: row.slot, rev: row.snapshot.rev, base: row.snapshot.value, value, scope: row.scope
                });
                if (active !== state) return;
                paintSlot(row, slots[row.slot], scope, origins?.[row.slot]);
                groupSlots(state);
                translate(row.message, "local_alarm_saved");
            } catch (error) {
                if (active === state) {
                    if (error.code === "revision_conflict") {
                        row.dirty = true;
                        conflict(row);
                    }
                    else reject(state, error, row.message);
                }
            } finally {
                if (active === state) paintBusy(state, false);
            }
        }
        function render(device) {
            if (active?.id === device.id) {
                if (active.language !== document.documentElement.lang) {
                    active.language = document.documentElement.lang;
                    for (const el of active.root.querySelectorAll("[data-local-alarm-label]")) {
                        translate(el, el.dataset.localAlarmLabel);
                    }
                    for (const el of active.root.querySelectorAll("[data-local-alarm-weekday]")) {
                        el.textContent = t("weekdays")[Number(el.dataset.localAlarmWeekday)];
                    }
                    active.rows.forEach(paintSummary);
                    groupSlots(active);
                }
                return active.root;
            }
            const root = make("section");
            root.className = "panel device-local-alarms";
            const hint = translate(make("p"), "local_alarm_hint");
            hint.className = "help";
            const list = make("div");
            list.hidden = true;
            const message = status();
            const state = {id: device.id, root, message, list, language: document.documentElement.lang};
            state.rows = Array.from({length: 8}, (_, slot) => editRow(state, slot));
            state.refresh = button("local_alarm_refresh", () => refresh(state));
            list.append(...state.rows.map(row => row.section));
            root.append(translate(make("h2"), "device_local_alarms_title"), hint, state.refresh, message, list);
            active = state;
            void refresh(state);
            return root;
        }
        return {render, leave() { active = null; }};
    }
    window.WebClockDeviceLocalAlarms = {create};
}());
