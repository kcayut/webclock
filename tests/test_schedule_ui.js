"use strict";

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const template = fs.readFileSync(path.join(__dirname, "../templates/schedules.html"), "utf8");
const source = fs.readFileSync(path.join(__dirname, "../static/schedules.js"), "utf8");
assert.doesNotMatch(template, /id="(?:schedule-(?:snooze|rule|special-rule|event-time)|sound-form|enable-audio|ringing)"/);
assert.match(template, /<details id="schedule-advanced"[\s\S]*id="schedule-ring-duration"[^>]*value="10"/);
assert.match(template, /id="schedule-repeat-mode"/);
assert.match(template, /id="repeat-summary"/);
assert.match(template, /id="calendar-source-error"/);
assert.match(template, /data-schedule-i18n="repeat_section"/);
assert.match(template, /alarm-audio\.js/);
assert.match(template, /data-time-format="\{\{ time_format \}\}"/);
assert.ok(template.indexOf("time-format.js") < template.indexOf("schedules.js"));
assert.ok(template.indexOf("time-inputs.js") < template.indexOf("schedules.js"));
assert.ok(template.indexOf("group-assignment.js") < template.indexOf("schedules.js"));
assert.match(template, /data-tab-group="devices"/);
assert.match(template, /id="devices-tab-groups"/);
assert.doesNotMatch(template, /id="device-target-select"/);
assert.match(template, /id="devices-panel-add"[\s\S]*id="desk-usb-open"/);
assert.ok(template.indexOf("schedules.js") < template.indexOf("management.js"), "Language controls wait for the schedule translation hook");
const row = {id: "alarm", name: "Morning", type: "alarm", enabled: true, time: "07:30", rule: {},
    skipped_occurrences: [], next_occurrence: "2026-10-01T07:30:00+08:00"};
const nextDate = "2026-10-02T07:30:00+08:00";
const plain = value => JSON.parse(JSON.stringify(value));
const flush = () => new Promise(resolve => setImmediate(resolve));
let activeElement = null;

function element(tag = "div") {
    const classes = new Set();
    return {
        tag, textContent: "", className: "", disabled: false, hidden: false, value: "", checked: false,
        open: false, returnValue: "", onclose: null,
        children: [], listeners: {}, attributes: {}, classList: {
            toggle(name, enabled) { if (enabled) classes.add(name); else classes.delete(name); },
            contains(name) { return classes.has(name); }
        },
        append(...children) {
            children.forEach(child => {
                if (child.parentNode) child.parentNode.children = child.parentNode.children.filter(item => item !== child);
                child.parentNode = this;
                this.children.push(child);
            });
        },
        replaceChildren(...children) { this.children = children; },
        contains(child) { return this === child || this.children.some(item => item.contains(child)); },
        remove() { this.parentNode.children = this.parentNode.children.filter(child => child !== this); },
        setAttribute(key, value) { this.attributes[key] = value; },
        getAttribute(key) { return this.attributes[key]; },
        removeAttribute(key) { delete this.attributes[key]; },
        addEventListener(type, listener) { this.listeners[type] = listener; },
        trigger(type) { return this.listeners[type].call(this, {preventDefault() {}}); },
        scrollIntoView() {}, focus() { this.focused = true; activeElement = this; },
        showModal() { assert.equal(this.open, false); this.open = true; },
        close(value = "") { this.returnValue = value; this.open = false; if (this.onclose) this.onclose(); }
    };
}
const elements = new Map(Array.from(template.matchAll(/\bid="([^"]+)"/g), match => [match[1], element()]));
const $ = id => {
    assert.ok(elements.has(id), "The management template must contain " + id);
    return elements.get(id);
};
$("csrf-token").content = "schedules-csrf-token";
$("schedule-ring-duration").value = $("schedule-ring-duration").defaultValue = "10";
const soundField = $("schedule-sound");
soundField.querySelectorAll = selector => soundField.children.filter(option => option.getAttribute(selector.slice(1, -1)) !== undefined);
soundField.querySelector = selector => soundField.querySelectorAll(selector)[0];
const englishLabels = {
    alarm: "Alarm",
    custom_sound_missing: "Unavailable custom ringtone",
    ring_time_section: "Ring time", repeat_section: "Repeat", alarm_section: "Alarm settings",
    ring_trigger: "Ring based on", repeat_mode: "Repeat", once_date: "Date (optional)",
    repeat_weekly: "Weekly", repeat_every_day_hint: "Rings every day, without weekday limits.",
    repeat_workday_hint: "Rings only on Taiwan workdays, including make-up workdays.",
    repeat_holiday_hint: "Rings only on Taiwan holidays.",
    no_calendar_occurrence: "No matching upcoming event in the selected calendars.",
    no_future_date: "No future ring time for the selected dates.",
    target_groups: "Selected groups", target_groups_hint: "When selected, show this alarm only on these groups.",
    target_groups_empty: "No groups are available.", target_groups_missing: "Removed group ({id})",
    target_groups_selected: "{count} group(s) selected.",
    target_groups_summary: "Selected groups: {groups}",
    target_devices: "Selected devices", target_devices_hint: "When selected, show this alarm only on these devices.",
    target_devices_empty: "No authorized devices are available.", target_devices_missing: "Removed device ({id})",
    target_devices_selected: "{count} device(s) selected; the alarm is delivered only to them.",
    target_devices_summary: "Selected devices: {devices}",
    weekday_select_all: "Select all", weekday_clear: "Clear", weekdays_hint: "Choose one or more days.",
    repeat_summary_pair: "{repeat} · {when}", repeat_when_at: "Rings at {time}",
    repeat_when_event: "{minutes} min before the event", repeat_when_day: "On event days at {time}",
    repeat_summary_skip: " · Skips Taiwan holidays", once_on: "Once · {date}",
    once: "Once", every_day: "Every day", weekdays_label: "Selected weekdays", workday_only: "Workdays (including make-up days)",
    holiday_only: "Holidays", dates: "Specific dates", weekly_summary: "Weekly {days}",
    once_date_past: "This date has passed. Choose today or a later date.",
    preview_waiting: "Finish the settings above first.",
    calendar_none_hint: "Rings at the fixed time; calendars are not used.",
    calendar_event_hint: "Only events with a specified start time ring.", calendar_day_hint: "All-day and multi-day events count.",
    date_once_hint: "Leave empty to ring at the next occurrence of this time.", dates_hint: "Pick a date, then choose Add date.",
    add_date: "Add date", clear_date: "Clear date", select_weekday: "Choose at least one weekday.",
    select_date: "Enter a valid date.", select_time: "Enter a valid time.", select_calendar_source: "Choose at least one available calendar source.",
    calendar_offset_error: "Advance minutes must be an integer from 0 to 1440.", calendar_target_required: "Choose a calendar target.",
    weekdays: ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"],
    today: "Today", tomorrow: "Tomorrow", this_week: "This {weekday}", next_week: "Next {weekday}", next_ring: "Next ring: {datetime}",
    calendar_event_summary: "{sources} · {minutes} min before events", calendar_day_summary: "{sources} · Days with events", calendar_missing: "Removed source ({id})",
    calendar_target_summary: "{title} · {scope}",
    skipped: "Skipped {datetime}", coverage: "{start} to {end}", delete_confirm: "Delete {name}?",
    current_datetime: "Now: {datetime}", ring_in: "In {duration}", saved_next: "Saved · in {duration}",
    duration_days: "{count} d", duration_hours: "{count} hr", duration_minutes: "{count} min", under_minute: "Under 1 min",
    weekly_summary: "Weekly {days}", pause_title: "Disable {name}?", pause_skip: "Skip {datetime}",
    resume_at: "Resumes {datetime} (in {duration})", resume_saved: "Skipped once · Resumes {datetime} (in {duration})",
    admin_name: "Administrator name", save_name: "Save name", reported_name: "Device-reported name", device_type: "Device type",
    registered_at: "Registered", capabilities: "Capabilities", capabilities_reported_at: "Capabilities reported",
    capability_display: "Display", capability_audio: "Audio", capability_notifications: "Notifications", capability_background: "Background", capability_calendar: "Calendar",
    yes: "Supported", no: "Not supported", sync_status: "Sync confirmation", sync_idle: "Not requested", sync_pending: "Awaiting confirmation",
    sync_confirmed: "Confirmed", sync_timed_out: "Timed out", sync_requested_at: "Requested", sync_acknowledged_at: "Confirmed at",
    device_key_not_required: "Shared key not required for report", device_connection_unconfirmed: "Connection method unconfirmed",
    no_authorized_devices: "No individually paired devices; expand the lists below",
    device_data_stale: "Device data stale", device_revoke: "Revoke access",
    device_revoke_confirm: "Revoke {name}? A new join code is required.", device_revoked: "Device access revoked",
    device_group: "Group", device_move_group: "Move group", device_disable: "Disable device", device_resume: "Resume device",
    device_access_state: "Device access", device_group_unavailable: "Current group unavailable", device_group_pending: "Group change not saved",
    device_authorization_failed: "Device authorization failed", device_rejoin_required: "Rejoin with a new code"
};
$("schedule-i18n").textContent = JSON.stringify({
    en: englishLabels,
    'zh-TW': {...englishLabels, alarm: "鬧鐘", edit_alarm: "編輯鬧鐘", admin_name: "管理者名稱", device_data_stale: "裝置資料未更新", weekdays: ["一", "二", "三", "四", "五", "六", "日"]},
    ja: {...englishLabels, alarm: "アラーム", edit_alarm: "アラームを編集", admin_name: "管理者名", device_data_stale: "端末データを更新できませんでした", weekdays: ["月", "火", "水", "木", "金", "土", "日"]}
});
$("editor").hidden = true;
const weekdays = Array.from({length: 7}, (_, i) => Object.assign(element("input"), {value: String(i + 1)}));
$("alarms-panel").setAttribute("data-management-panel", "alarms");
$("devices-panel").setAttribute("data-management-panel", "devices");
const deviceSections = ["devices", "add", "groups", "history"];
deviceSections.forEach(name => {
    $("devices-tab-" + name).setAttribute("data-device-section", name);
    $("devices-panel-" + name).setAttribute("data-tab-group", "devices");
    $("devices-panel-" + name).setAttribute("data-management-tab-panel", name);
});
const saveButton = element("button");
$("schedule-form").querySelector = selector => {
    assert.equal(selector, '[type="submit"]');
    return saveButton;
};
$("schedule-form").reset = () => {
    ["id", "name", "dates", "dates-picker", "date-picker"].forEach(key => $("schedule-" + key).value = "");
    // The repeat mode drives the visible fields; native reset returns to the first option.
    $("schedule-repeat-mode").value = "once";
    $("schedule-sound").value = "bell";
    $("schedule-skip-holidays").checked = false;
    $("schedule-enabled").checked = true;
    weekdays.forEach(input => input.checked = false);
};
const pending = [], requests = [], intervals = [], navigation = {}, inputRefreshes = [];
const assignmentValues = {alarm: {group_ids: ["work"], partial_group_ids: []}};
let assignmentGroups = [{id: "alpha", name: "Alpha", enabled: true}];
const assignmentSummaries = new Set();
let assignmentOptions, assignmentLoads = 0, assignmentLanguages = 0, groupRefreshes = 0;
let operatingIdentity = null, operatingIdentityFailed = false, operatingIdentityPending = null;
const timeouts = new Map();
let monotonicTime = 0, timeoutId = 0;
const body = element("body");
body.setAttribute("data-initial-panel", "alarms");
body.setAttribute("data-time-format", "24h");
class WrongDeviceDate extends Date {
    constructor(...args) { super(...(args.length ? args : ['2040-01-01T00:00:00Z'])); }
    static now() { return Date.parse('2040-01-01T00:00:00Z'); }
}
const context = vm.createContext({
    console, Date: WrongDeviceDate, Set, Map, Number, JSON, Object, Array, Promise,
    performance: {now: () => monotonicTime},
    document: {
        documentElement: {lang: "en"}, body,
        get activeElement() { return activeElement; },
        getElementById: id => elements.get(id) || null, createElement: element, addEventListener() {},
        querySelectorAll(selector) {
            if (selector === '[data-management-panel]') return [$("alarms-panel"), $("devices-panel")];
            if (selector === '[data-management-tab-panel]') return deviceSections.map(name => $("devices-panel-" + name));
            if (selector === '[data-device-section]') return deviceSections.map(name => $("devices-tab-" + name));
            if (selector === '[data-management-link]' || selector.startsWith('[data-schedule-')
                || selector === '[data-management-section]' || selector === '[data-management-tab]'
                || selector === '[data-filter-value]' || selector === '[data-filter-list]'
                || selector === '[data-dialog-open]' || selector === '[data-dialog-close]'
                || selector === 'dialog.management-dialog') return [];
            if (selector === '[name="calendar-source"]:checked') return descendants($("schedule-calendar-sources")).filter(input => input.name === "calendar-source" && input.checked);
            assert.ok(['[name="weekday"]', '[name="weekday"]:checked'].includes(selector));
            return selector.endsWith(":checked") ? weekdays.filter(input => input.checked) : weekdays;
        }
    },
    window: {confirm: () => true, location: {_hash: "", get hash() { return this._hash; }, set hash(value) { this._hash = value.startsWith("#") ? value : "#" + value; }}, scrollTo() {},
        WebClockAssignments: {create(options) {
            assignmentOptions = options;
            return {
                load() { assignmentLoads++; options.onChange(); return Promise.resolve(); },
                get(kind, id) { assert.equal(kind, "schedule"); return assignmentValues[id] || {group_ids: [], partial_group_ids: []}; },
                groups() { return plain(assignmentGroups); },
                summary(target, assignment) {
                    assignmentSummaries.add(target);
                    target.textContent = assignment.group_ids.join(" · ") || "Unassigned";
                },
                removeSummary(target) { assert.equal(assignmentSummaries.delete(target), true); },
                applyLanguage() { assignmentLanguages++; }
            };
        }},
        WebClockGroups: {refresh() { groupRefreshes++; }},
        WebClockTimeInputs: {refresh(root, format, language) {
            assert.equal(root, $("schedule-form"));
            inputRefreshes.push({format, language, required: $("schedule-time").required, disabled: $("schedule-time").disabled});
        }},
        addEventListener(type, handler) {
            const previous = navigation[type];
            navigation[type] = () => { if (previous) previous(); handler(); };
        }},
    fetch(url, options) {
        if (url === '/api/v2/device/identity') {
            assert.equal(options.credentials, 'same-origin');
            assert.equal(options.cache, 'no-store');
            if (operatingIdentityPending) return new Promise(resolve => { operatingIdentityPending.resolve = resolve; });
            if (operatingIdentityFailed) return Promise.reject(new Error('offline'));
            return Promise.resolve({ok: !!operatingIdentity, json: async () => ({status: 'active', identity: operatingIdentity})});
        }
        return new Promise(resolve => {
            const request = {url, options, resolve};
            requests.push(request);
            pending.push(request);
        });
    },
    setInterval(callback, delay) { intervals.push({callback, delay}); },
    setTimeout(callback, delay) { const id = ++timeoutId; timeouts.set(id, {callback, delay}); return id; },
    clearTimeout(id) { timeouts.delete(id); }
});
const probe = `globalThis.qa = {api, edit, loadSchedules, loadDevices, scheduleData, remainingTime, queuePreview, syncServerTime, get: () => schedules};`;
const instrumented = source.replace("    refresh();\n    setInterval", "    " + probe + "\n    refresh();\n    setInterval");
assert.notEqual(instrumented, source, "Management state probe must attach");
// Audio support is optional: initialization, forms and commands must work without it.
vm.runInContext(fs.readFileSync(path.join(__dirname, "../static/time-format.js"), "utf8"), context);
vm.runInContext(fs.readFileSync(path.join(__dirname, "../static/management.js"), "utf8"), context);
vm.runInContext(instrumented, context);
function showPanel(name) {
    context.window.location.hash = "#" + name;
    navigation.hashchange();
}
const qa = context.qa;
function take(url, method = "GET") {
    assert.ok(pending.length, "Expected " + method + " " + url);
    const request = pending.shift();
    assert.equal(request.url, "/api/v1" + url);
    assert.equal(request.options.method || "GET", method);
    assert.equal((request.options.headers || {})["X-CSRF-Token"], method === "GET" ? undefined : "schedules-csrf-token");
    if (request.options.body) assert.equal(request.options.headers["Content-Type"], "application/json");
    return request;
}
function reply(request, data, ok = true) {
    request.resolve({ok, json: async () => data});
}
function runPreview() {
    assert.equal(timeouts.size, 1, "Draft changes must leave only one debounced preview");
    const [id, timer] = Array.from(timeouts)[0];
    timeouts.delete(id);
    assert.equal(timer.delay, 200);
    return timer.callback();
}
const catalog = [{id: 'local', name: 'Local', provider: 'local'}, {id: 'work', name: 'Work calendar', provider: 'apple'}];
function scheduleReply(request, schedules, serverTime = '2026-09-30T10:00:00+08:00', calendarSources = catalog, timeFormat = "24h", ringtones) {
    reply(request, {schedules, calendar_sources: calendarSources, ringtones, time_format: timeFormat, server_time: serverTime, day: {date: "2026-09-30", type: "workday"}, holiday_coverage: {start: "2023-01-01", end: "2027-12-31"}});
}
function pauseReply(request, skipped = row.next_occurrence, next = nextDate) {
    reply(request, {skipped_occurrence: skipped, next_occurrence: next, server_time: "2026-09-30T10:00:00+08:00"});
}
function descendants(root) { return root.children.flatMap(child => [child, ...descendants(child)]); }
function calendarInput(id) { return descendants($("schedule-calendar-sources")).find(input => input.name === 'calendar-source' && input.value === id); }
function deviceNameInput(id) { return descendants($("device-page")).find(input => input.tag === "input" && input.getAttribute("data-device-name") === id); }
function deviceGroupInput(id) { return descendants($("device-page")).find(input => input.getAttribute("data-device-group") === id); }
function button(list, label) {
    const result = descendants($(list)).find(child => child.tag === "button" && child.textContent === label);
    assert.ok(result, "Expected button " + label);
    return result;
}
const content = root => [root.textContent, ...root.children.map(content)].join(" ");
const completionTimeout = setTimeout(() => {
    throw new Error("Unfinished mocked requests: " + pending.map(request => request.url).join(", "));
}, 5000);

(async () => {
    scheduleReply(take("/schedules"), [row, {...row, id: "notice", name: "Device reminder", type: "reminder", next_occurrence: "2026-09-30T12:00:00+08:00"}]);
    reply(take("/devices"), {devices: [{id: "desk", online: true, last_seen: "2026-09-30T10:00:00+08:00"}]});
    await flush();
    assert.deepEqual(intervals.map(item => item.delay), [15000, 1000], "Poll server data and update the editor clock independently");
    assert.equal(timeouts.size, 0, "The closed editor must not request previews");
    assert.match($("day-status").textContent, /2026-09-30.*workday/);
    assert.match($("next-event").textContent, /Morning/);
    assert.doesNotMatch(content($("schedule-list")), /Device reminder/);
    showPanel("devices");
    const deviceLink = descendants($("device-list")).find(item => item.tag === "a" && item.href === "#devices/desk");
    assert.ok(deviceLink, "Device list links directly to the device page");
    showPanel("devices/desk");
    assert.equal($("devices-overview").hidden, true);
    assert.match(content($("device-page")), /config_revision.*unknown.*schedule_revision.*unknown.*holiday_revision.*unknown/);
    assert.equal(descendants($("device-page")).filter(item => item.tag === "button").length, 2);
    showPanel("alarms");
    assert.equal(button("schedule-list", "disable").attributes.role, "switch");
    assert.equal(button("schedule-list", "disable").attributes["aria-checked"], "true");
    assert.equal($("next-event").textContent, "Tomorrow 07:30 · Morning");
    assert.match(content($("schedule-list")), /Next ring: Tomorrow 07:30/);
    assert.equal(assignmentLoads, 1, "Successful schedule polls refresh assignment data");
    assert.equal(assignmentSummaries.size, 1, "Alarm rows show assignments");
    const alarmSummary = descendants($("schedule-list")).find(child => child.getAttribute("data-schedule-assignment") === "alarm");
    assert.equal(alarmSummary.textContent, "work");

    qa.edit({...row, rule: {weekdays: [1, 2, 3, 4, 5, 6, 7]}, browser_volume: 0});
    $("schedule-name").value = "Unsent schedule draft";
    $("schedule-name").focus();
    assignmentValues.alarm = {group_ids: ["home", "work"], partial_group_ids: []};
    assignmentOptions.onChange();
    assert.equal(alarmSummary.textContent, "home · work", "Assignment refresh updates the existing badge in place");
    assert.equal(assignmentLoads, 1, "Assignment changes cannot trigger a loading loop");
    assert.equal($("schedule-name").value, "Unsent schedule draft");
    assert.equal(activeElement, $("schedule-name"), "Assignment refresh leaves schedule draft focus untouched");
    assignmentOptions.onSaved({kind: "schedule", id: "alarm"}, assignmentValues.alarm);
    assert.equal(groupRefreshes, 1, "Saving assignments refreshes the group management view");
    assert.equal($("schedule-volume").value, "0", "Saved mute must not fall back to maximum volume");
    await $("add-schedule").trigger("click");
    assert.equal($("schedule-volume").value, "100");
    assert.equal($("schedule-volume-value").textContent, "100%");
    const groupTargetInput = descendants($("schedule-target-groups")).find(input => input.value === "alpha");
    assert.ok(groupTargetInput, "The editor lists groups for direct targeting");
    groupTargetInput.checked = true;
    await groupTargetInput.trigger("change");
    assert.deepEqual(plain(qa.scheduleData().targets), {group_ids: ["alpha"], device_ids: []});
    assert.match($("schedule-target-group-status").textContent, /1 group/);
    groupTargetInput.checked = false;
    await groupTargetInput.trigger("change");
    assert.equal(qa.scheduleData().targets, undefined, "No group selection leaves the alarm on group content assignment");
    const targetInput = descendants($("schedule-target-list")).find(input => input.value === "desk");
    assert.ok(targetInput, "The editor lists authorized devices");
    targetInput.checked = true;
    await targetInput.trigger("change");
    assert.deepEqual(plain(qa.scheduleData().targets), {group_ids: [], device_ids: ["desk"]});
    assert.match($("schedule-target-status").textContent, /1 device/);
    targetInput.checked = false;
    await targetInput.trigger("change");
    assert.equal(qa.scheduleData().targets, undefined, "No device selection leaves the alarm on group assignment");
    assert.equal($("weekday-field").hidden, true, "A new one-time alarm hides weekday controls");
    assert.equal($("repeat-once-field").hidden, false, "The one-time date field is visible");
    assert.equal($("schedule-date-picker").disabled, false, "The one-time date is optional and editable");
    assert.equal($("select-every-day").hidden, false);
    assert.equal($("schedule-name").value, "");
    assert.match($("editor-now").textContent, /2026.*10:00/);
    assert.equal(qa.scheduleData().name, "Alarm", "A blank name uses the selected language's type label");
    for (const [serverTime, time, date] of [
        ["2026-09-30T22:00:00Z", "07:30", "2026-10-01"],
        ["2026-10-01T07:30:00+08:00", "07:30", "2026-10-01"],
        ["2026-10-01T07:30:01+08:00", "07:30", "2026-10-02"],
        ["2026-12-31T23:59:59+08:00", "00:00", "2027-01-01"],
    ]) {
        qa.syncServerTime(serverTime);
        $("schedule-time").value = time;
        assert.deepEqual(plain(qa.scheduleData().rule), {dates: [date]}, "Time-only alarms use the next Taipei occurrence");
    }
    qa.syncServerTime("2026-10-01T07:29:59+08:00");
    $("schedule-time").value = "07:30";
    monotonicTime += 2000;
    assert.deepEqual(plain(qa.scheduleData().rule), {dates: ["2026-10-02"]}, "Elapsed monotonic time advances the server clock despite an incorrect device clock");
    qa.syncServerTime(null);
    assert.throws(() => qa.scheduleData(), /preview_failed/, "Missing server time cannot silently use the device date");
    qa.syncServerTime("2026-09-30T10:00:00+08:00");
    assert.equal(qa.remainingTime("2026-10-01T12:03:00+08:00"), "1 d 2 hr 3 min");
    assert.equal(qa.remainingTime("2026-09-30T10:00:30+08:00"), "Under 1 min");
    for (const [date, message] of [["2026-02-30", "Enter a valid date."],
        ["2026-09-29", "This date has passed. Choose today or a later date."]]) {
        $("schedule-date-picker").value = date;
        await $("schedule-date-picker").trigger("change");
        assert.equal($("repeat-error").textContent, message);
        assert.throws(() => qa.scheduleData(), error => error.message === message && error.field === "repeat",
            "One-time date errors agree in live feedback and saved payload validation");
    }
    $("schedule-date-picker").value = "2026-10-10";
    await $("schedule-date-picker").trigger("change");
    assert.deepEqual(plain(qa.scheduleData().rule), {dates: ["2026-10-10"]}, "A one-time date only changes its own draft");
    assert.equal($("repeat-summary").textContent, "Once · 2026-10-10 · Rings at 07:30");
    assert.equal($("skip-holidays-field").hidden, false, "A dated one-time alarm can skip Taiwan holidays");
    $("schedule-skip-holidays").checked = true;
    assert.equal(qa.scheduleData().skip_holidays, true);
    await $("clear-schedule-date").trigger("click");
    assert.equal($("schedule-date-picker").value, "");
    assert.equal($("skip-holidays-field").hidden, true, "An undated one-time alarm hides the holiday modifier");
    assert.equal(qa.scheduleData().skip_holidays, false, "An undated one-time alarm does not silently keep the modifier");
    $("schedule-skip-holidays").checked = false;
    assert.deepEqual(plain(qa.scheduleData().rule), {dates: ["2026-10-01"]}, "Clearing the optional date returns to the next occurrence");
    $("schedule-repeat-mode").value = "weekdays";
    await $("schedule-repeat-mode").trigger("change");
    assert.equal($("weekday-field").hidden, false);
    assert.equal($("repeat-once-field").hidden, true);
    weekdays[0].checked = true;
    await weekdays[0].trigger("change");
    assert.deepEqual(plain(qa.scheduleData().rule), {weekdays: [1]});
    weekdays[4].checked = true;
    await weekdays[4].trigger("change");
    assert.match($("repeat-summary").textContent, /Weekly Mon \/ Fri/);
    $("schedule-repeat-mode").value = "dates";
    await $("schedule-repeat-mode").trigger("change");
    assert.equal($("multiple-dates-field").hidden, false);
    $("schedule-dates-picker").value = "2026-10-10";
    await $("add-schedule-date").trigger("click");
    assert.deepEqual(plain(qa.scheduleData().rule), {dates: ["2026-10-10"]});
    assert.ok(weekdays[0].checked && weekdays[4].checked, "Switching to dates preserves the weekday draft");
    assert.equal($("repeat-summary").textContent, "2026-10-10 · Rings at 07:30");
    $("schedule-repeat-mode").value = "weekdays";
    await $("schedule-repeat-mode").trigger("change");
    assert.deepEqual(plain(qa.scheduleData().rule), {weekdays: [1, 5]}, "Switching back restores the weekday draft");
    weekdays[0].checked = false;
    weekdays[4].checked = false;
    await weekdays[0].trigger("change");
    assert.equal($("repeat-error").textContent, "Choose at least one weekday.");
    assert.throws(() => qa.scheduleData(), /Choose at least one weekday/);
    await $("select-every-day").trigger("click");
    assert.ok(weekdays.every(input => input.checked));
    assert.deepEqual(plain(qa.scheduleData().rule), {weekdays: [1, 2, 3, 4, 5, 6, 7]});
    assert.match($("repeat-summary").textContent, /Every day/);
    assert.equal($("select-every-day").hidden, false, "Select all remains available");
    $("schedule-repeat-mode").value = "every_day";
    await $("schedule-repeat-mode").trigger("change");
    assert.deepEqual(plain(qa.scheduleData().rule), {});
    assert.equal($("weekday-field").hidden, true);
    assert.equal($("repeat-summary").textContent, "Every day · Rings at 07:30");
    $("schedule-repeat-mode").value = "workday_only";
    await $("schedule-repeat-mode").trigger("change");
    assert.deepEqual(plain(qa.scheduleData().rule), {workday_only: true});
    assert.equal($("skip-holidays-field").hidden, true, "Workdays do not offer the holiday skip modifier");
    $("schedule-repeat-mode").value = "holiday_only";
    await $("schedule-repeat-mode").trigger("change");
    assert.deepEqual(plain(qa.scheduleData().rule), {holiday_only: true});
    assert.equal($("skip-holidays-field").hidden, true, "Holiday-only alarms hide the conflicting skip modifier");
    assert.equal($("schedule-skip-holidays").checked, false);
    $("schedule-repeat-mode").value = "once";
    await $("schedule-repeat-mode").trigger("change");
    assert.equal($("repeat-once-field").hidden, false);

    await $("schedule-form").trigger("change");
    const olderPreview = runPreview(), olderPreviewRequest = take("/schedules/preview", "POST");
    assert.deepEqual(JSON.parse(olderPreviewRequest.options.body).rule, {dates: ["2026-10-01"]});
    $("schedule-time").value = "08:00";
    await $("schedule-form").trigger("input");
    await $("schedule-form").trigger("change");
    const newerPreview = runPreview(), newerPreviewRequest = take("/schedules/preview", "POST");
    reply(newerPreviewRequest, {next_occurrence: "2026-10-01T08:00:00+08:00", server_time: "2026-09-30T10:00:00+08:00"});
    await newerPreview;
    assert.equal($("editor-next").textContent, "Next ring: Tomorrow 08:00");
    assert.equal($("editor-countdown").textContent, "In 22 hr");
    $("schedule-time").value = "09:00";
    await $("schedule-form").trigger("input");
    assert.equal($("editor-next").textContent, "Next ring: Tomorrow 08:00", "Keep the last result while computing a changed time");
    assert.equal($("editor-countdown").textContent, "In 22 hr");
    intervals.find(item => item.delay === 1000).callback();
    assert.equal($("editor-countdown").textContent, "In 22 hr", "The clock tick must not clear a pending preview");
    $("schedule-time").value = "08:00";
    await $("schedule-form").trigger("change");
    const quietPreview = runPreview();
    reply(take("/schedules/preview", "POST"), {next_occurrence: "2026-10-01T08:00:00+08:00", server_time: "2026-09-30T10:00:00+08:00"});
    await quietPreview;
    let liveRegionWrites = 0;
    for (const id of ["editor-next", "editor-countdown"]) {
        let value = $(id).textContent;
        Object.defineProperty($(id), "textContent", {
            get: () => value, set: next => { value = next; ++liveRegionWrites; }
        });
    }
    intervals.find(item => item.delay === 1000).callback();
    assert.equal(liveRegionWrites, 0, "An unchanged countdown must not retrigger live-region announcements every second");
    reply(olderPreviewRequest, {next_occurrence: "2040-01-01T07:30:00+08:00", server_time: "2040-01-01T00:00:00+08:00"});
    await olderPreview;
    assert.equal($("editor-next").textContent, "Next ring: Tomorrow 08:00", "An old preview cannot replace a newer draft or server clock");
    monotonicTime += 60000;
    intervals.find(item => item.delay === 1000).callback();
    assert.match($("editor-now").textContent, /10:01/);
    assert.equal($("editor-countdown").textContent, "In 21 hr 59 min");
    qa.syncServerTime("2026-09-30T23:59:59+08:00");
    monotonicTime += 2000;
    intervals.find(item => item.delay === 1000).callback();
    assert.equal($("editor-next").textContent, "Next ring: Today 08:00", "Relative labels advance across Taipei midnight between server polls");
    qa.syncServerTime("2026-10-01T07:59:59+08:00");
    monotonicTime += 2000;
    intervals.find(item => item.delay === 1000).callback();
    const elapsedPreview = runPreview(), elapsedRequest = take("/schedules/preview", "POST");
    assert.deepEqual(JSON.parse(elapsedRequest.options.body).rule, {dates: ["2026-10-02"]}, "An elapsed time-only preview recalculates the next one-time date");
    reply(elapsedRequest, {next_occurrence: "2026-10-02T08:00:00+08:00", server_time: "2026-10-01T08:00:01+08:00"});
    await elapsedPreview;
    qa.queuePreview();
    const closedPreview = runPreview(), closedPreviewRequest = take("/schedules/preview", "POST");
    await $("cancel-edit").trigger("click");
    const closedText = $("editor-next").textContent;
    reply(closedPreviewRequest, {next_occurrence: "2040-01-01T07:30:00+08:00", server_time: "2040-01-01T00:00:00+08:00"});
    await closedPreview;
    assert.equal($("editor-next").textContent, closedText, "A response received after closing the editor must be ignored");
    assert.equal(timeouts.size, 0);

    for (const [serverTime, target, expected] of [
        ['2026-09-30T10:00:00+08:00', '2026-09-30T22:00:00+08:00', 'Today 22:00'],
        ['2026-09-30T10:00:00+08:00', '2026-10-01T07:30:00+08:00', 'Tomorrow 07:30'],
        ['2026-09-30T10:00:00+08:00', '2026-10-02T07:30:00+08:00', 'This Fri 07:30'],
        ['2026-09-30T10:00:00+08:00', '2026-10-04T07:30:00+08:00', 'This Sun 07:30'],
        ['2026-09-30T10:00:00+08:00', '2026-10-06T07:30:00+08:00', 'Next Tue 07:30'],
        ['2026-09-30T10:00:00+08:00', '2026-10-11T07:30:00+08:00', 'Next Sun 07:30'],
        ['2026-09-30T10:00:00+08:00', '2026-10-12T07:30:00+08:00', '10/12 07:30'],
        ['2026-10-04T10:00:00+08:00', '2026-10-05T07:30:00+08:00', 'Tomorrow 07:30'],
        ['2026-10-04T10:00:00+08:00', '2026-10-06T07:30:00+08:00', 'Next Tue 07:30'],
        ['2026-09-30T17:00:00Z', '2026-10-01T02:00:00Z', 'Today 10:00'],
        ['2026-12-31T23:59:00+08:00', '2027-01-01T07:30:00+08:00', 'Tomorrow 07:30'],
        ['2026-12-31T23:59:00+08:00', '2027-01-11T07:30:00+08:00', '2027/1/11 07:30'],
        [null, '2026-10-01T07:30:00+08:00', '2026/10/1 07:30'],
    ]) {
        const request = qa.loadSchedules();
        scheduleReply(take('/schedules'), [{...row, next_occurrence: target}], serverTime);
        await request;
        assert.equal($("next-event").textContent, expected + ' · Morning');
        assert.ok(content($("schedule-list")).includes('Next ring: ' + expected));
    }
    await button("schedule-list", "edit").trigger("click");
    $("schedule-name").value = "Unsaved time draft";
    $("schedule-time").value = "13:45";
    const beforeFormatChange = inputRefreshes.length;
    for (const [time, expected] of [["00:00", "12:00 AM"], ["12:00", "12:00 PM"], ["13:45", "01:45 PM"]]) {
        const request = qa.loadSchedules();
        scheduleReply(take("/schedules"), [{...row, time, next_occurrence: "2026-10-01T" + time + ":00+08:00"}], '2026-09-30T10:00:00+08:00', catalog, "12h");
        await request;
        assert.equal($("next-event").textContent, "Tomorrow " + expected + " · Morning");
        const displayedTime = $("schedule-list").children.find(el => el.className.startsWith("schedule-row")).children[0];
        assert.equal(displayedTime.attributes["aria-label"], expected);
        assert.deepEqual(displayedTime.children.map(part => part.textContent), expected.split(" "));
        assert.equal(displayedTime.children[1].className, "schedule-time-period", "English places the small AM / PM after the time");
        assert.equal($("schedule-name").value, "Unsaved time draft", "Changing the clock format preserves editor text");
        assert.equal($("schedule-time").value, "13:45", "Changing the clock format preserves canonical time");
        assert.match($("repeat-summary").textContent, /Rings at 01:45 PM/, "The editor summary follows the selected time format without losing its draft");
    }
    assert.equal(body.getAttribute("data-time-format"), "12h");
    assert.equal(inputRefreshes.length, beforeFormatChange + 1, "Unchanged format polls preserve incomplete input drafts");
    assert.match(content($("device-list")), /10:00 AM/, "Format changes redraw previously fetched device timestamps");
    context.document.documentElement.lang = "zh-TW";
    const chinese = qa.loadSchedules();
    scheduleReply(take("/schedules"), [{...row, time: "12:00", next_occurrence: "2026-10-01T00:00:00+08:00"}], '2026-09-30T10:00:00+08:00', catalog, "12h");
    await chinese;
    assert.equal($("next-event").textContent, "Tomorrow 上午 12:00 · Morning");
    assert.equal($("schedule-list").children.find(el => el.className.startsWith("schedule-row")).children[0].attributes["aria-label"], "下午 12:00");
    assert.equal($("schedule-list").children.find(el => el.className.startsWith("schedule-row")).children[0].children[0].className, "schedule-time-period", "Chinese places the small period before the time");
    context.document.documentElement.lang = "en";
    const restored = qa.loadSchedules();
    scheduleReply(take('/schedules'), [row]);
    await restored;
    assert.equal(body.getAttribute("data-time-format"), "24h");
    assert.match($("repeat-summary").textContent, /Rings at 13:45/, "Returning to 24-hour format refreshes the summary");
    assert.doesNotMatch(content($("device-list")), /10:00 AM/);

    const cancellingPause = button("schedule-list", "disable").trigger("click");
    const cancelledPauseRequest = take("/schedules/preview", "POST");
    assert.deepEqual(JSON.parse(cancelledPauseRequest.options.body), {id: row.id, enabled: true, skip_next: true});
    assert.equal($("pause-dialog").open, true);
    assert.equal($("pause-title").textContent, "Disable Morning?");
    assert.equal($("pause-once").disabled, true, "Wait for the server before offering to resume next cycle");
    $("pause-dialog").close();
    await cancellingPause;
    assert.equal(pending.length, 0, "Cancelling must not write schedule changes");
    const cancelledPauseText = $("pause-resume").textContent;
    pauseReply(cancelledPauseRequest);
    await flush();
    assert.equal($("pause-resume").textContent, cancelledPauseText, "A late preview cannot update a closed dialog");
    assert.equal($("pause-once").disabled, true);
    assert.equal(qa.get()[0].enabled, true);

    const unavailablePause = button("schedule-list", "disable").trigger("click");
    pauseReply(take("/schedules/preview", "POST"), row.next_occurrence, null);
    await flush();
    assert.equal($("pause-once").disabled, true, "Do not promise a resume when no following occurrence exists");
    assert.equal($("pause-resume").textContent, "resume_unavailable");
    $("pause-dialog").close();
    await unavailablePause;

    const failedPause = button("schedule-list", "disable").trigger("click");
    reply(take("/schedules/preview", "POST"), {error: "unavailable"}, false);
    await flush();
    assert.equal($("pause-once").disabled, true);
    assert.equal($("pause-resume").textContent, "pause_preview_failed");
    $("pause-dialog").close();
    await failedPause;

    const pausingOnce = button("schedule-list", "disable").trigger("click");
    pauseReply(take("/schedules/preview", "POST"));
    await flush();
    assert.equal($("pause-once").disabled, false);
    assert.match($("pause-skipped").textContent, /Skip .*07:30/);
    assert.match($("pause-resume").textContent, /Resumes .*07:30 \(in 21 hr 30 min\)/);
    $("pause-dialog").close("skip");
    await flush();
    const pauseOnceRequest = take("/schedules/alarm/skip-next", "POST");
    assert.deepEqual(JSON.parse(pauseOnceRequest.options.body), {expected_occurrence: row.next_occurrence}, "Skip exactly the occurrence shown in the dialog");
    reply(pauseOnceRequest, {skipped: {datetime: row.next_occurrence}, next_event: {datetime: nextDate}});
    await flush();
    assert.equal(qa.get()[0].enabled, true, "Keep recurrence scheduled while the UI shows a temporary pause");
    assert.equal(button("schedule-list", "enable").attributes["aria-checked"], "false");
    assert.match($("schedule-list").children.find(el => el.className.startsWith("schedule-row")).className, /disabled/);
    assert.equal(qa.get()[0].next_occurrence, nextDate);
    assert.match($("status").textContent, /Skipped once · Resumes .*07:30 \(in 21 hr 30 min\)/);
    scheduleReply(take("/schedules"), [{...row, next_occurrence: nextDate, skipped_occurrences: [row.next_occurrence]}]);
    await pausingOnce;
    assert.equal(button("schedule-list", "enable").attributes["aria-checked"], "false", "Refresh preserves the temporary off state");
    await button("schedule-list", "edit").trigger("click");
    assert.equal($("schedule-enabled").checked, false, "The editor also displays temporary off");
    assert.equal(descendants($("editor-actions")).some(item => item.tag === "button" && item.textContent === "skip_next"), false, "A pending skip replaces the skip action");
    assert.equal(button("editor-actions", "resume_next").disabled, false, "The editor offers to resume the skipped occurrence");
    $("schedule-name").value = "Renamed while paused";
    const pausedEdit = qa.scheduleData();
    assert.equal(pausedEdit.enabled, true, "Saving an unrelated field must preserve automatic resume");
    assert.equal(pausedEdit.skipped_occurrences, undefined, "Saving must preserve the original skipped date");
    $("schedule-enabled").checked = true;
    assert.deepEqual(plain(qa.scheduleData().skipped_occurrences), [], "Explicitly enabling cancels the pending skip");
    $("schedule-enabled").checked = false;
    const pausedPreview = runPreview();
    reply(take("/schedules/preview", "POST"), {next_occurrence: nextDate, server_time: "2026-09-30T10:00:00+08:00"});
    await pausedPreview;
    qa.syncServerTime(row.next_occurrence);
    intervals.find(item => item.delay === 1000).callback();
    assert.equal(button("schedule-list", "enable").attributes["aria-checked"], "false", "Stay paused through the original timestamp");
    monotonicTime += 1000;
    intervals.find(item => item.delay === 1000).callback();
    assert.equal(button("schedule-list", "disable").attributes["aria-checked"], "true", "Resume after the original skipped time, without waiting for the next ring or server polling");
    assert.equal($("schedule-enabled").checked, true);
    assert.equal(button("editor-actions", "skip_next").disabled, false);
    assert.equal($("schedule-name").value, "Renamed while paused", "The automatic transition preserves the draft");
    assert.deepEqual(plain(qa.get()[0].skipped_occurrences), [row.next_occurrence], "Retain the skip so this minute cannot ring late");
    await $("cancel-edit").trigger("click");

    const reloadPause = qa.loadSchedules();
    scheduleReply(take("/schedules"), [{...row, next_occurrence: nextDate, skipped_occurrences: [row.next_occurrence]}]);
    await reloadPause;
    const enablePaused = button("schedule-list", "enable").trigger("click");
    const resumeRequest = take("/schedules/alarm", "PUT");
    assert.deepEqual(JSON.parse(resumeRequest.options.body), {enabled: true, skipped_occurrences: []}, "Manually enabling cancels the pause instead of opening another skip dialog");
    reply(resumeRequest, row);
    await flush();
    scheduleReply(take("/schedules"), [row]);
    await enablePaused;
    assert.equal(button("schedule-list", "disable").attributes["aria-checked"], "true");
    const restorePause = qa.loadSchedules();
    scheduleReply(take("/schedules"), [row]);
    await restorePause;

    const oldPoll = qa.loadSchedules();
    const oldResponse = take("/schedules");
    const disabling = button("schedule-list", "disable").trigger("click");
    pauseReply(take("/schedules/preview", "POST"));
    await flush();
    $("pause-dialog").close("disable");
    await flush();
    const disableRequest = take("/schedules/alarm", "PUT");
    assert.deepEqual(JSON.parse(disableRequest.options.body), {enabled: false}, "Toggle must not overwrite other edits with stale schedule data");
    const disabled = {...row, name: "Updated elsewhere", enabled: false, next_occurrence: null};
    reply(disableRequest, disabled);
    await flush();
    assert.equal(qa.get().find(item => item.id === row.id).enabled, false, "Confirmed mutation must render before the follow-up GET");
    assert.equal($("next-event").textContent, "none");
    scheduleReply(take("/schedules"), [disabled]);
    await disabling;
    scheduleReply(oldResponse, [row]);
    await oldPoll;
    assert.deepEqual(plain(qa.get()), [disabled], "A stale GET must not undo the confirmed mutation");
    assert.equal(button("schedule-list", "enable").attributes["aria-checked"], "false");
    await button("schedule-list", "edit").trigger("click");
    assert.equal(button("editor-actions", "skip_next").disabled, true);
    const disabledPreview = runPreview();
    reply(take("/schedules/preview", "POST"), {next_occurrence: null, server_time: "2026-09-30T10:00:00+08:00"});
    await disabledPreview;
    $("schedule-enabled").checked = true;
    $("schedule-time").value = "08:15";
    await $("schedule-form").trigger("change");
    assert.equal($("editor-next").textContent, "disabled", "Do not replace the last result with a loading message");
    assert.equal(button("editor-actions", "skip_next").disabled, true, "Wait for the enabled draft's preview, not the stored disabled row");
    const enabledPreview = runPreview(), enabledRequest = take("/schedules/preview", "POST");
    assert.equal(JSON.parse(enabledRequest.options.body).enabled, true);
    const enabledOccurrence = "2026-10-01T08:15:00+08:00";
    reply(enabledRequest, {next_occurrence: enabledOccurrence, server_time: "2026-09-30T10:00:00+08:00"});
    await enabledPreview;
    assert.equal(button("editor-actions", "skip_next").disabled, false, "Enabling in the editor makes skip available without saving first");
    $("schedule-time").value = "";
    await $("schedule-form").trigger("input");
    assert.equal(button("editor-actions", "skip_next").disabled, true, "An invalid draft cannot skip the old occurrence");
    $("schedule-time").value = "08:15";
    await $("schedule-form").trigger("change");
    const correctedPreview = runPreview();
    reply(take("/schedules/preview", "POST"), {next_occurrence: enabledOccurrence, server_time: "2026-09-30T10:00:00+08:00"});
    await correctedPreview;
    const readySkip = button("editor-actions", "skip_next");
    await $("schedule-form").trigger("change");
    assert.equal(button("editor-actions", "skip_next"), readySkip, "A same-value blur/change must not replace the button under the pointer");
    assert.equal(readySkip.disabled, false);
    assert.equal(timeouts.size, 0, "Do not recalculate an identical draft just before its action is clicked");
    const draftSkipping = button("editor-actions", "skip_next").trigger("click");
    const draftSkipRequest = take("/schedules/alarm", "PUT");
    assert.deepEqual(JSON.parse(draftSkipRequest.options.body), {
        rule: {}, enabled: true, skip_holidays: false, name: disabled.name, type: "alarm", time: "08:15", browser_sound: "bell", browser_volume: 100, skip_next: enabledOccurrence
    }, "Skip atomically saves the currently enabled draft and its new time");
    assert.equal(button("editor-actions", "skip_next").disabled, true, "Do not submit another skip while saving");
    const draftSkipped = {...disabled, ...JSON.parse(draftSkipRequest.options.body), skipped_occurrences: [enabledOccurrence]};
    delete draftSkipped.skip_next;
    delete draftSkipped.next_occurrence;
    reply(draftSkipRequest, draftSkipped);
    await flush();
    scheduleReply(take("/schedules"), [{...draftSkipped, next_occurrence: "2026-10-02T08:15:00+08:00"}]);
    await draftSkipping;
    assert.equal($("editor").hidden, false, "Skipping retains the open editor");
    assert.equal($("schedule-enabled").checked, false);
    assert.equal(descendants($("editor-actions")).some(item => item.tag === "button" && item.textContent === "skip_next"), false, "The editor shows a resume action after skipping");
    const editorResuming = button("editor-actions", "resume_next").trigger("click");
    const editorResumeRequest = take("/schedules/alarm", "PUT");
    assert.deepEqual(JSON.parse(editorResumeRequest.options.body), {enabled: true, skipped_occurrences: []});
    const resumedDraft = {...draftSkipped, skipped_occurrences: [], next_occurrence: enabledOccurrence};
    reply(editorResumeRequest, resumedDraft);
    await flush();
    scheduleReply(take("/schedules"), [resumedDraft]);
    await editorResuming;
    assert.equal($("editor").hidden, false);
    assert.equal($("schedule-enabled").checked, true, "Resuming re-enables the editor");
    const resumedPreview = runPreview();
    reply(take("/schedules/preview", "POST"), {next_occurrence: enabledOccurrence, server_time: "2026-09-30T10:00:00+08:00"});
    await resumedPreview;
    assert.equal(button("editor-actions", "skip_next").disabled, false, "Resuming restores the skip action");
    assert.deepEqual(plain(qa.get()[0].skipped_occurrences), []);

    const older = qa.loadSchedules(), olderRequest = take("/schedules");
    const newer = qa.loadSchedules(), newerRequest = take("/schedules");
    scheduleReply(newerRequest, [row]);
    await newer;
    scheduleReply(olderRequest, [disabled]);
    await older;
    assert.equal(qa.get()[0].name, "Morning", "Latest GET must win even if an earlier one arrives last");

    await button("schedule-list", "edit").trigger("click");
    $("schedule-name").value = "Pause draft";
    $("schedule-time").value = "08:15";
    $("schedule-enabled").checked = false;
    const cancelEditorPause = $("schedule-form").trigger("submit");
    const editorPausePreview = take("/schedules/preview", "POST");
    assert.deepEqual(JSON.parse(editorPausePreview.options.body), {
        id: row.id, rule: {}, enabled: true, skip_holidays: false, browser_sound: "bell", browser_volume: 100,
        name: "Pause draft", type: "alarm", time: "08:15", skip_next: true
    }, "Preview uses the edited draft while calculating its enabled recurrence");
    pauseReply(editorPausePreview, "2026-10-01T08:15:00+08:00", "2026-10-02T08:15:00+08:00");
    await flush();
    assert.equal($("pause-title").textContent, "Disable Pause draft?");
    $("pause-dialog").close();
    await cancelEditorPause;
    assert.equal(pending.length, 0);
    assert.equal($("editor").hidden, false);
    assert.equal($("schedule-name").value, "Pause draft");
    assert.equal($("schedule-time").value, "08:15");
    assert.equal($("schedule-enabled").checked, false, "Cancelling the choice preserves the whole draft");
    assert.equal(saveButton.disabled, false);

    const draftOccurrence = "2026-10-01T08:15:00+08:00", draftResume = "2026-10-02T08:15:00+08:00";
    const failedEditorPause = $("schedule-form").trigger("submit");
    pauseReply(take("/schedules/preview", "POST"), draftOccurrence, draftResume);
    await flush();
    $("pause-dialog").close("skip");
    await flush();
    const failedPauseSave = take("/schedules/alarm", "PUT");
    assert.deepEqual(JSON.parse(failedPauseSave.options.body), {
        rule: {}, enabled: true, skip_holidays: false, browser_sound: "bell", browser_volume: 100,
        name: "Pause draft", type: "alarm", time: "08:15", skip_next: draftOccurrence
    }, "Saving edits and skipping the previewed occurrence is one atomic update");
    reply(failedPauseSave, {error: "Occurrence changed; preview again"}, false);
    await failedEditorPause;
    assert.equal($("form-error").textContent, "pause_stale");
    assert.equal($("editor").hidden, false);
    assert.equal($("schedule-name").value, "Pause draft", "A failed pause save must not clear the draft");
    assert.equal($("schedule-time").value, "08:15");
    assert.equal($("schedule-enabled").checked, false);
    assert.equal(saveButton.disabled, false);
    assert.equal(qa.get()[0].name, "Morning");

    $("schedule-time").value = row.time;
    const savedEditorPause = $("schedule-form").trigger("submit");
    pauseReply(take("/schedules/preview", "POST"));
    await flush();
    $("pause-dialog").close("skip");
    await flush();
    const pauseSave = take("/schedules/alarm", "PUT");
    const pausedDraft = {...row, ...JSON.parse(pauseSave.options.body), skipped_occurrences: [row.next_occurrence]};
    delete pausedDraft.next_occurrence;
    delete pausedDraft.skip_next;
    reply(pauseSave, pausedDraft);
    await flush();
    assert.equal(qa.get()[0].next_occurrence, null, "Skipping invalidates the old occurrence even when time and repeat rules are unchanged");
    scheduleReply(take("/schedules"), [{...pausedDraft, next_occurrence: nextDate}]);
    await savedEditorPause;
    assert.equal($("editor").hidden, true);
    assert.equal(qa.get()[0].enabled, true);
    assert.equal(qa.get()[0].next_occurrence, nextDate);
    assert.match($("status").textContent, /Skipped once · Resumes .*07:30/);
    const restoreEditorPause = qa.loadSchedules();
    scheduleReply(take("/schedules"), [row]);
    await restoreEditorPause;

    await button("schedule-list", "edit").trigger("click");
    assert.equal($("editor").parentNode, $("alarms-panel"));
    assert.equal($("alarms-panel").classList.contains("is-editing"), true);
    $("schedule-name").value = "Unsaved draft";
    showPanel("devices");
    assert.equal($("alarms-panel").hidden, true);
    assert.equal($("devices-panel").hidden, false);
    showPanel("alarms");
    assert.equal($("schedule-name").value, "Unsaved draft", "Navigation keeps the editor DOM and draft");
    $("schedule-name").value = row.name;
    assert.equal($("schedule-sound-field").hidden, false);
    assert.equal($("schedule-sound").value, "bell", "Existing alarms default to bell");
    await $("preview-sound").trigger("click");
    assert.equal($("status").textContent, "audio_unavailable");
    const previewed = [];
    assert.equal($("schedule-repeat-mode").value, "every_day", "Seven-day rules open as every day");
    assert.equal($("weekday-field").hidden, true, "Existing daily alarms hide weekday controls");
    context.window.AlarmAudio = {stop() {}, duration: () => 1000, isBuiltInClip: sound => sound === "digital", setBuiltInVolume() {},
        unlock(sound, volume) { previewed.push({sound, volume}); return true; }};
    $("schedule-volume").value = "25";
    await $("schedule-volume").trigger("input");
    assert.equal($("schedule-volume-value").textContent, "25%");
    $("schedule-sound").value = "digital";
    await $("preview-sound").trigger("click");
    assert.deepEqual(previewed, [{sound: "digital", volume: 25}]);
    assert.equal($("status").textContent, "sound_preview_looping");
    assert.equal($("preview-sound").getAttribute("aria-pressed"), "true");
    await $("preview-sound").trigger("click");
    assert.equal($("preview-sound").getAttribute("aria-pressed"), "false");
    $("schedule-sound").value = "silent";
    await $("preview-sound").trigger("click");
    assert.equal(previewed.length, 1, "Silent preview must not play a sound");
    $("schedule-sound").value = "digital";
    $("schedule-volume").value = "0";
    await $("preview-sound").trigger("click");
    assert.equal(previewed.length, 1, "Zero-volume preview stays silent");
    $("schedule-volume").value = "25";
    $("schedule-skip-holidays").checked = true;
    assert.equal($("schedule-id").value, row.id);
    assert.equal($("schedule-name").value, row.name);
    $("schedule-name").value = "Edited";
    const editing = $("schedule-form").trigger("submit");
    const editRequest = take("/schedules/alarm", "PUT");
    assert.deepEqual(JSON.parse(editRequest.options.body), {rule: {}, enabled: true, skip_holidays: true, browser_sound: "digital", browser_volume: 25, name: "Edited", type: "alarm", time: "07:30"});
    const edited = {...row, name: "Edited", browser_sound: "digital", browser_volume: 25, skip_holidays: true};
    reply(editRequest, edited);
    await flush();
    scheduleReply(take("/schedules"), [edited]);
    await editing;
    assert.equal($("editor").hidden, true);
    assert.equal($("alarms-panel").classList.contains("is-editing"), false);
    assert.match(content($("schedule-list")), /skip_holidays.*sound_digital/);
    assert.match(content($("schedule-list")), /Next ring: Tomorrow 07:30/);
    await button("schedule-list", "edit").trigger("click");
    assert.equal($("schedule-sound").value, "digital");
    assert.equal($("schedule-volume").value, "25");
    assert.equal($("schedule-volume-value").textContent, "25%");
    assert.equal($("schedule-skip-holidays").checked, true);

    showPanel("alarms");
    $("schedule-time").value = "23:45";
    await $("add-schedule").trigger("click");
    assert.equal($("schedule-time").value, "07:30", "A new alarm must not inherit a cancelled canonical time");
    assert.equal($("schedule-sound").value, "webclock");
    assert.equal($("schedule-volume").value, "100", "New alarms do not inherit another alarm's volume");
    assert.equal($("schedule-skip-holidays").checked, false);
    $("schedule-repeat-mode").value = "holiday_only";
    await $("schedule-repeat-mode").trigger("change");
    assert.equal($("skip-holidays-field").hidden, true, "Holiday-only hides the conflicting skip modifier");
    assert.equal($("schedule-skip-holidays").checked, false);
    assert.deepEqual(plain(qa.scheduleData().rule), {holiday_only: true});
    $("schedule-repeat-mode").value = "dates";
    await $("schedule-repeat-mode").trigger("change");
    assert.equal($("multiple-dates-field").hidden, false);
    $("schedule-dates-picker").value = "2026-10-10";
    await $("add-schedule-date").trigger("click");
    assert.deepEqual(plain(qa.scheduleData().rule), {dates: ["2026-10-10"]});
    assert.equal($("clear-schedule-dates").hidden, false);
    assert.equal(pending.length, 0, "Picking a date only changes the draft");
    $("schedule-dates-picker").value = "2026-10-03";
    await $("add-schedule-date").trigger("click");
    assert.deepEqual(plain(qa.scheduleData().rule), {dates: ["2026-10-03", "2026-10-10"]});
    for (const invalid of ["", "2026-02-30", "not-a-date"]) {
        $("schedule-dates").value = invalid;
        await $("schedule-repeat-mode").trigger("change");
        assert.equal($("repeat-error").textContent, "Enter a valid date.", "Live validation uses the same rule as saving");
        await $("schedule-form").trigger("submit");
        assert.equal($("repeat-error").textContent, "Enter a valid date.");
        assert.equal(pending.length, 0, "Invalid dates must not send a request");
        assert.equal($("schedule-dates").value, invalid, "Validation preserves the draft for correction");
    }
    $("schedule-dates").value = "2026-10-03, 2026-10-10";
    await $("clear-schedule-dates").trigger("click");
    assert.equal($("schedule-repeat-mode").value, "dates");
    assert.equal($("schedule-dates").value, "");
    await $("cancel-edit").trigger("click");
    assert.equal($("alarms-panel").classList.contains("is-editing"), false);
    assert.equal($("add-schedule").focused, true);

    showPanel("alarms");
    await $("add-schedule").trigger("click");
    $("schedule-name").value = "Weekly alarm";
    $("schedule-repeat-mode").value = "weekdays";
    await $("schedule-repeat-mode").trigger("change");
    weekdays.forEach(input => input.checked = false);
    weekdays[0].checked = true;
    weekdays[4].checked = true;
    await weekdays[0].trigger("change");
    $("schedule-skip-holidays").checked = true;
    const creating = $("schedule-form").trigger("submit");
    const createRequest = take("/schedules", "POST");
    const created = {id: "weekly", ...JSON.parse(createRequest.options.body), skipped_occurrences: [], next_occurrence: nextDate};
    assert.deepEqual(JSON.parse(createRequest.options.body), {rule: {weekdays: [1, 5]}, enabled: true, skip_holidays: true,
        browser_sound: "webclock", browser_volume: 100, name: "Weekly alarm", type: "alarm", time: "07:30"});
    reply(createRequest, created);
    await flush();
    scheduleReply(take("/schedules"), [created]);
    await creating;
    assert.equal($("add-schedule").focused, true, "Saving an alarm returns focus to its add button");
    assert.match(content($("schedule-list")), /Weekly alarm/);
    await button("schedule-list", "edit").trigger("click");
    const skipPreview = runPreview();
    reply(take("/schedules/preview", "POST"), {next_occurrence: created.next_occurrence, server_time: "2026-09-30T10:00:00+08:00"});
    await skipPreview;
    const skipping = button("editor-actions", "skip_next").trigger("click");
    const skipRequest = take("/schedules/weekly", "PUT");
    assert.equal(JSON.parse(skipRequest.options.body).skip_next, created.next_occurrence);
    const skipDate = "2026-10-06T07:30:00+08:00";
    const skipped = {...created, next_occurrence: skipDate, skipped_occurrences: [created.next_occurrence]};
    reply(skipRequest, skipped);
    await flush();
    assert.match($("next-event").textContent, /Weekly alarm/);
    assert.match(content($("schedule-list")), /Next Tue 07:30/);
    scheduleReply(take("/schedules"), [skipped]);
    await skipping;
    assert.match($("status").textContent, /Skipped/);

    const deleting = button("editor-actions", "delete").trigger("click");
    reply(take("/schedules/weekly", "DELETE"), {ok: true});
    await flush();
    assert.equal(qa.get().length, 0);
    scheduleReply(take("/schedules"), []);
    await deleting;
    assert.equal(content($("schedule-list")).trim(), "none");

    showPanel("alarms");
    await $("add-schedule").trigger("click");
    assert.equal($("schedule-date-picker").value, "", "Opening another editor clears the date picker");
    assert.equal($("schedule-date-picker").disabled, false, "The one-time date picker is available in its own mode");
    $("schedule-name").value = "Linked alarm";
    $("schedule-calendar-mode").value = "event";
    await $("schedule-calendar-mode").trigger("change");
    assert.equal($("schedule-time-field").hidden, true);
    assert.equal($("schedule-time").required, false);
    assert.equal($("schedule-time").disabled, true);
    assert.equal(inputRefreshes.at(-1).disabled, true, "Event mode also disables the visible time controls");
    assert.equal($("schedule-offset-field").hidden, false);
    assert.equal($("calendar-source-field").hidden, false);
    assert.equal($("schedule-repeat-section").hidden, true, "Calendar-linked alarms hide repeat settings");
    await $("schedule-form").trigger("submit");
    assert.equal($("calendar-source-error").textContent, "Choose at least one available calendar source.");
    assert.equal(pending.length, 0);
    calendarInput("local").checked = true;
    calendarInput("work").checked = true;
    $("schedule-offset").value = "-1";
    await $("schedule-form").trigger("submit");
    assert.equal($("schedule-offset-error").textContent, "Advance minutes must be an integer from 0 to 1440.");
    $("schedule-offset").value = "15";
    $("schedule-time").value = "";
    const linking = $("schedule-form").trigger("submit");
    const linkedRequest = take("/schedules", "POST");
    const linkedBody = JSON.parse(linkedRequest.options.body);
    assert.equal(linkedBody.time, "07:30", "An event-relative alarm does not require an unused fixed time");
    assert.deepEqual(linkedBody.rule, {}, "Calendar-linked alarms do not store a repeat rule");
    assert.equal(linkedBody.skip_holidays, false, "Calendar-linked alarms do not store holiday exclusions");
    const link = {mode: "event", source_ids: ["local", "work"], offset_minutes: 15};
    assert.deepEqual(linkedBody.calendar_link, link);
    const linked = {...row, name: "Linked alarm", calendar_link: link};
    reply(linkedRequest, linked);
    await flush();
    scheduleReply(take("/schedules"), [linked]);
    await linking;
    assert.match(content($("schedule-list")), /Work calendar.*15 min before events/);
    assert.match(content($("schedule-list")), /calendar_event_time/);
    await button("schedule-list", "edit").trigger("click");
    assert.equal(calendarInput("local").checked, true);
    assert.equal(calendarInput("work").checked, true);
    $("schedule-name").value = "Unsaved calendar draft";
    calendarInput("local").checked = false;
    const linkedPoll = qa.loadSchedules();
    scheduleReply(take("/schedules"), [linked]);
    await linkedPoll;
    assert.equal($("schedule-name").value, "Unsaved calendar draft");
    assert.equal(calendarInput("local").checked, false, "Polling preserves source selections in the draft");
    showPanel("devices"); showPanel("alarms");
    assert.equal(calendarInput("work").checked, true);
    $("schedule-calendar-mode").value = "day";
    await $("schedule-calendar-mode").trigger("change");
    assert.equal($("schedule-time-field").hidden, false);
    assert.equal($("schedule-time").disabled, false);
    assert.equal(inputRefreshes.at(-1).required, true);
    assert.equal($("schedule-offset-field").hidden, true);
    assert.equal($("schedule-repeat-section").hidden, true, "Day-linked alarms hide repeat settings");
    const changingDay = $("schedule-form").trigger("submit");
    const dayRequest = take("/schedules/alarm", "PUT");
    const dayBody = JSON.parse(dayRequest.options.body);
    assert.deepEqual(dayBody.rule, {}, "Day-linked alarms do not store a repeat rule");
    assert.equal(dayBody.skip_holidays, false);
    assert.deepEqual(dayBody.calendar_link, {mode: "day", source_ids: ["work"], offset_minutes: 0});
    const dayLinked = {...linked, calendar_link: {mode: "day", source_ids: ["work"], offset_minutes: 0}};
    const withoutPreview = {...dayLinked}; delete withoutPreview.next_occurrence;
    reply(dayRequest, withoutPreview);
    await flush();
    assert.equal(qa.get()[0].next_occurrence, null, "Changing link semantics invalidates the previous next occurrence");
    scheduleReply(take("/schedules"), [dayLinked]);
    await changingDay;
    await button("schedule-list", "edit").trigger("click");
    const removedSourcePoll = qa.loadSchedules();
    scheduleReply(take("/schedules"), [dayLinked], '2026-09-30T10:00:00+08:00', [catalog[0]]);
    await removedSourcePoll;
    assert.equal(calendarInput("work").checked, true, "Removing a source does not silently erase an existing selection");
    assert.match(content($("schedule-calendar-sources")), /Removed source \(work\)/);
    await $("schedule-form").trigger("submit");
    assert.equal($("calendar-source-error").textContent, "Choose at least one available calendar source.");
    assert.equal(pending.length, 0);
    $("schedule-calendar-mode").value = "none";
    await $("schedule-calendar-mode").trigger("change");
    assert.equal($("schedule-repeat-section").hidden, false, "Returning to fixed time shows repeat settings");
    const unlinking = $("schedule-form").trigger("submit");
    const unlinkRequest = take("/schedules/alarm", "PUT");
    assert.equal(JSON.parse(unlinkRequest.options.body).calendar_link, null, "Returning to fixed time explicitly clears the stored link");
    const unlinked = {...dayLinked, calendar_link: null};
    reply(unlinkRequest, unlinked);
    await flush();
    scheduleReply(take("/schedules"), [unlinked]);
    await unlinking;

    const datedLinked = {...linked, rule: {dates: ["2026-10-01"]}};
    const datedPoll = qa.loadSchedules();
    scheduleReply(take("/schedules"), [datedLinked]);
    await datedPoll;
    assert.doesNotMatch(content($("schedule-list")), /once/, "A linked date may contain multiple events and must not promise one ring");
    await button("schedule-list", "edit").trigger("click");
    assert.equal($("schedule-calendar-mode").value, "event", "Opening an existing linked-date alarm preserves its meaning");
    assert.equal($("schedule-repeat-section").hidden, true, "Calendar-linked alarms hide repeat settings");
    assert.deepEqual(plain(qa.scheduleData().rule), {}, "Calendar-linked alarms ignore and drop stored repeat filters");
    assert.deepEqual(plain(qa.scheduleData().calendar_link), link);
    $("schedule-calendar-mode").value = "none";
    await $("schedule-calendar-mode").trigger("change");
    assert.equal($("schedule-repeat-section").hidden, false, "Fixed-time alarms show repeat settings again");
    assert.equal($("schedule-time").disabled, false);
    assert.equal(qa.scheduleData().calendar_link, null, "Only changing the trigger clears the old link");
    await $("cancel-edit").trigger("click");

    await $("add-schedule").trigger("click");
    $("schedule-calendar-mode").value = "event";
    await $("schedule-calendar-mode").trigger("change");
    assert.equal($("schedule-repeat-section").hidden, true, "Event mode has no repeat settings");
    calendarInput("work").checked = true;
    $("schedule-offset").value = "10";
    const meeting = {source_id: "work", uid: "weekly-meeting", recurring: true, recurrence_id: "2026-10-02T01:00:00+00:00",
        text: "Weekly meeting", starts_at: Date.parse("2026-10-02T09:00:00+08:00"), all_day: false};
    const laterMeeting = {...meeting, recurrence_id: "2026-10-09T01:00:00+00:00", starts_at: meeting.starts_at + 7 * 86400000};
    const calendarEvents = [meeting, laterMeeting, {...meeting, uid: "single", recurring: false, recurrence_id: "", text: "One-off event"},
        {...meeting, uid: "all-day", all_day: true}];
    $("schedule-calendar-scope").value = "series";
    await $("schedule-calendar-scope").trigger("change");
    assert.throws(() => qa.scheduleData(), /Choose a calendar target/, "Choosing a scope must never silently target all events");
    reply(take("/calendar-events?source_id=work"), {events: calendarEvents});
    await flush();
    assert.equal($("schedule-calendar-target").children.length, 2, "Series deduplicate occurrences and exclude single/all-day events in relative-time mode");
    $("schedule-calendar-target").value = $("schedule-calendar-target").children[1].value;
    await $("schedule-calendar-target").trigger("change");
    const seriesTarget = {source_id: "work", uid: meeting.uid, scope: "series", recurrence_id: "", title: meeting.text};
    assert.deepEqual(plain(qa.scheduleData().calendar_link), {mode: "event", source_ids: ["work"], offset_minutes: 10, target: seriesTarget});
    $("schedule-calendar-scope").value = "occurrence";
    await $("schedule-calendar-scope").trigger("change");
    reply(take("/calendar-events?source_id=work"), {events: calendarEvents});
    await flush();
    assert.equal($("schedule-calendar-target").children.length, 4);
    $("schedule-calendar-target").value = $("schedule-calendar-target").children[1].value;
    await $("schedule-calendar-target").trigger("change");
    const occurrenceTarget = {...seriesTarget, scope: "occurrence", recurrence_id: meeting.recurrence_id};
    assert.deepEqual(plain(qa.scheduleData().calendar_link.target), occurrenceTarget, "Occurrence identity uses the original recurrence ID");
    // Changing language must preserve the entire draft, including calendar target identity.
    $("schedule-name").value = "Draft meeting alarm";
    $("schedule-volume").value = "37";
    $("schedule-enabled").checked = false;
    assert.equal($("schedule-repeat-section").hidden, true);
    const languageDraft = plain(qa.scheduleData());
    for (const language of ["zh-TW", "en"]) {
        const languageCalls = assignmentLanguages;
        context.document.documentElement.lang = language;
        context.window.applyManagementLanguage(language);
        assert.equal(assignmentLanguages, languageCalls + 1, "The assignment editor uses the active management language");
        assert.equal(assignmentSummaries.size, 1, "Rebuilt lists release old assignment badges");
        assert.equal($("editor").hidden, false);
        assert.equal($("schedule-repeat-section").hidden, true);
        assert.deepEqual(plain(qa.scheduleData()), languageDraft);
        reply(take("/calendar-events?source_id=work"), {events: calendarEvents});
        await flush();
        assert.deepEqual(plain(qa.scheduleData()), languageDraft);
        assert.equal(inputRefreshes.at(-1).language, language);
    }
    const saveTarget = $("schedule-form").trigger("submit");
    const targetRequest = take("/schedules", "POST");
    const targeted = {...row, calendar_link: JSON.parse(targetRequest.options.body).calendar_link};
    assert.deepEqual(targeted.calendar_link.target, occurrenceTarget);
    reply(targetRequest, targeted);
    await flush();
    scheduleReply(take("/schedules"), [targeted]);
    await saveTarget;
    assert.match(content($("schedule-list")), /Weekly meeting.*calendar_scope_occurrence/);
    await button("schedule-list", "edit").trigger("click");
    assert.equal($("calendar-target-status").textContent, "", "Do not report a missing target before the catalog responds");
    reply(take("/calendar-events?source_id=work"), {events: []});
    await flush();
    assert.deepEqual(plain(qa.scheduleData().calendar_link.target), occurrenceTarget, "A cancelled/missing event keeps its target rather than switching to all events");
    assert.equal($("calendar-target-status").textContent, "calendar_target_missing");
    const staleCatalog = $("refresh-calendar-targets").trigger("click");
    const staleCatalogRequest = take("/calendar-events?source_id=work");
    $("schedule-calendar-scope").value = "all";
    await $("schedule-calendar-scope").trigger("change");
    reply(staleCatalogRequest, {events: calendarEvents});
    await staleCatalog;
    assert.equal(qa.scheduleData().calendar_link.target, undefined, "Late catalog results cannot restore a removed target");
    assert.equal($("calendar-target-field").hidden, true);
    await $("cancel-edit").trigger("click");

    const quickSkip = button("schedule-list", "skip_next");
    assert.equal(quickSkip.disabled, false);
    const quickSkipping = quickSkip.trigger("click");
    const quickSkipRequest = take("/schedules/" + targeted.id + "/skip-next", "POST");
    assert.deepEqual(JSON.parse(quickSkipRequest.options.body), {expected_occurrence: targeted.next_occurrence});
    reply(quickSkipRequest, {skipped: {datetime: targeted.next_occurrence}, next_event: {datetime: nextDate}});
    await flush();
    scheduleReply(take("/schedules"), [{...targeted, next_occurrence: nextDate, skipped_occurrences: [targeted.next_occurrence]}]);
    await quickSkipping;
    assert.equal(descendants($("schedule-list")).some(item => item.tag === "button" && item.textContent === "skip_next"), false, "The skip action becomes a resume action");
    const resume = button("schedule-list", "resume_next");
    assert.equal(resume.disabled, false);
    const resuming = resume.trigger("click");
    const resumeQuickRequest = take("/schedules/" + targeted.id, "PUT");
    assert.deepEqual(JSON.parse(resumeQuickRequest.options.body), {enabled: true, skipped_occurrences: []});
    reply(resumeQuickRequest, targeted);
    await flush();
    scheduleReply(take("/schedules"), [targeted]);
    await resuming;
    assert.equal(button("schedule-list", "skip_next").disabled, false, "Resuming restores the skip action");

    const quickDeleting = button("schedule-list", "delete").trigger("click");
    reply(take("/schedules/" + targeted.id, "DELETE"), {ok: true});
    await flush();
    scheduleReply(take("/schedules"), []);
    await quickDeleting;
    assert.equal(content($("schedule-list")).trim(), "none");
    const resetAfterDelete = qa.loadSchedules();
    scheduleReply(take("/schedules"), [targeted]);
    await resetAfterDelete;

    const refreshedDevice = {
        id: "desk", name: "Desk", reported_name: "Firmware desk", admin_name: null,
        device_type: "browser", registered_at: "2026-09-29T09:00:00+08:00",
        last_seen: "2026-09-30T10:00:00+08:00", online: true, firmware: "1.0",
        capabilities: {display: true, audio: false}, capabilities_reported_at: "2026-09-30T09:59:00+08:00",
        sync_status: {state: "confirmed", command_id: "old-command", requested_at: "2026-09-30T09:55:00+08:00", acknowledged_at: "2026-09-30T09:56:00+08:00"},
        commands: []
    };
    showPanel("devices/desk");
    let nameInput = deviceNameInput("desk");
    nameInput.value = "Unsaved device name";
    nameInput.focus();
    await nameInput.trigger("input");
    const polling = intervals.find(item => item.delay === 15000).callback();
    scheduleReply(take("/schedules"), []);
    reply(take("/devices"), {devices: [refreshedDevice]});
    await polling;
    nameInput = deviceNameInput("desk");
    assert.equal(nameInput.value, "Unsaved device name", "15-second refresh preserves the rename draft");
    assert.equal(activeElement, nameInput, "15-second refresh restores focus to the rename field");
    assert.match(content($("device-page")), /Firmware desk.*browser.*Display: Supported.*Audio: Not supported.*Notifications: unknown/);
    assert.match(content($("device-page")), /Sync confirmation: Confirmed.*Requested.*Confirmed at/);

    const failedRefresh = qa.loadDevices(), failedRefreshRequest = take("/devices");
    reply(failedRefreshRequest, {error: "offline"}, false);
    await assert.rejects(failedRefresh, /offline/);
    assert.match(content($("device-page")), /Firmware desk/, "A failed refresh retains the last successful list");
    assert.equal($("device-refresh-status").textContent, "Device data stale");
    assert.equal(deviceNameInput("desk").value, "Unsaved device name");

    const failedRename = button("device-page", "Save name").trigger("click");
    const failedRenameRequest = take("/devices/desk", "PATCH");
    assert.deepEqual(JSON.parse(failedRenameRequest.options.body), {name: "Unsaved device name"});
    reply(failedRenameRequest, {error: "disk full"}, false);
    await failedRename;
    assert.equal(deviceNameInput("desk").value, "Unsaved device name", "A failed save retains the rename draft");
    assert.equal(button("device-page", "Save name").disabled, false, "A failed save enables the current retry button");
    const savedDevice = {...refreshedDevice, name: "Managed desk", admin_name: "Managed desk"};
    const savingName = button("device-page", "Save name").trigger("click");
    reply(take("/devices/desk", "PATCH"), {device: savedDevice});
    await savingName;
    assert.match(content($("device-page")), /Managed desk/);
    assert.equal(deviceNameInput("desk").value, "Managed desk", "The rendered result matches the saved server value");

    nameInput = deviceNameInput("desk");
    nameInput.value = "Language-safe draft";
    nameInput.focus();
    await nameInput.trigger("input");
    const staleTranslations = {"zh-TW": "裝置資料未更新", en: "Device data stale", ja: "端末データを更新できませんでした"};
    for (const language of ["zh-TW", "en", "ja"]) {
        context.document.documentElement.lang = language;
        context.window.applyManagementLanguage(language);
        nameInput = deviceNameInput("desk");
        assert.equal(nameInput.value, "Language-safe draft", "Language changes preserve device rename drafts");
        assert.equal(activeElement, nameInput, "Language changes preserve device rename focus");
        assert.equal($("device-refresh-status").textContent, staleTranslations[language], "Language changes translate the stale-data notice");
    }
    context.document.documentElement.lang = "en";
    context.window.applyManagementLanguage("en");

    const beforeRename = qa.loadDevices(), beforeRenameRequest = take("/devices");
    nameInput = deviceNameInput("desk");
    nameInput.value = "First submitted name";
    await nameInput.trigger("input");
    const concurrentSave = button("device-page", "Save name").trigger("click");
    const concurrentSaveRequest = take("/devices/desk", "PATCH");
    assert.deepEqual(JSON.parse(concurrentSaveRequest.options.body), {name: "First submitted name"});
    reply(beforeRenameRequest, {devices: [{...refreshedDevice, name: "Before-save stale name"}]});
    await beforeRename;
    assert.doesNotMatch(content($("device-page")), /Before-save stale name/, "Starting a rename invalidates earlier list requests");
    nameInput.value = "Newer unsaved name";
    await nameInput.trigger("input");

    const refreshDuringSave = qa.loadDevices(), refreshDuringSaveRequest = take("/devices");
    const latestReportedDevice = {...savedDevice, firmware: "2.0", reported_name: "New firmware self-name",
        capabilities: {background: true}, capabilities_reported_at: "2026-09-30T10:01:00+08:00"};
    reply(refreshDuringSaveRequest, {devices: [latestReportedDevice]});
    await refreshDuringSave;
    assert.equal(deviceNameInput("desk").value, "Newer unsaved name");
    assert.equal($("device-refresh-status").textContent, "", "A successful refresh clears the stale-data notice");
    assert.equal(button("device-page", "Save name").disabled, true, "Polling cannot enable a pending rename button");
    context.document.documentElement.lang = "ja";
    context.window.applyManagementLanguage("ja");
    assert.equal(button("device-page", "Save name").disabled, true, "Language changes cannot enable a pending rename button");
    const requestsBeforeDuplicate = requests.length;
    await button("device-page", "Save name").trigger("click");
    assert.equal(requests.length, requestsBeforeDuplicate, "The handler also rejects a duplicate rename while saving");
    context.document.documentElement.lang = "en";
    context.window.applyManagementLanguage("en");

    const delayedRefresh = qa.loadDevices(), delayedRefreshRequest = take("/devices");
    const firstSavedDevice = {...savedDevice, name: "First submitted name", admin_name: "First submitted name", sync_status: {state: "pending"}};
    reply(concurrentSaveRequest, {device: firstSavedDevice});
    await concurrentSave;
    assert.match(content($("device-page")), /First submitted name/);
    assert.equal(deviceNameInput("desk").value, "Newer unsaved name", "A successful save preserves edits made after submission");
    assert.equal(button("device-page", "Save name").disabled, false, "Success enables the currently rendered save button");
    assert.match(content($("device-page")), /New firmware self-name.*firmware 2\.0.*Background: Supported/,
        "A delayed rename response preserves newer device reports");
    assert.match(content($("device-page")), /Sync confirmation: Confirmed/,
        "A delayed rename response cannot roll back newer sync confirmation");
    reply(delayedRefreshRequest, {devices: [refreshedDevice]});
    await delayedRefresh;
    assert.match(content($("device-page")), /First submitted name/, "A delayed list response cannot roll back a completed rename");
    assert.equal(deviceNameInput("desk").value, "Newer unsaved name");

    const saveNewerDraft = button("device-page", "Save name").trigger("click");
    const saveNewerDraftRequest = take("/devices/desk", "PATCH");
    assert.deepEqual(JSON.parse(saveNewerDraftRequest.options.body), {name: "Newer unsaved name"});
    reply(saveNewerDraftRequest, {device: {...firstSavedDevice, name: "Newer unsaved name", admin_name: "Newer unsaved name"}});
    await saveNewerDraft;
    const externalRename = qa.loadDevices(), externalRenameRequest = take("/devices");
    reply(externalRenameRequest, {devices: [savedDevice]});
    await externalRename;
    assert.equal(deviceNameInput("desk").value, "Managed desk", "A successfully submitted draft is cleared so later server updates appear");

    const syncing = button("device-page", "sync").trigger("click");
    const commandRequest = take("/devices/desk/commands", "POST");
    assert.deepEqual(JSON.parse(commandRequest.options.body), {action: "sync"});
    reply(commandRequest, {id: "command", action: "sync", status: "pending"});
    await flush();
    reply(take("/devices"), {devices: [{id: "desk", online: false, status: {firmware: "1.0", config_revision: "config123", schedule_revision: "schedule123", holiday_revision: "holiday123"}, commands: [{action: "sync", status: "pending"}]}]});
    await syncing;
    assert.match(content($("device-page")), /offline.*1.0.*config123.*schedule123.*holiday123.*Sync confirmation: Awaiting confirmation.*sync/);

    const notice = Array.from(timeouts).find(([, timer]) => timer.delay === 4500);
    assert.ok(notice, "Queued sync notice is temporary");
    timeouts.delete(notice[0]); notice[1].callback();
    assert.equal($("status").textContent, "");
    showPanel("devices");
    const oldDevices = qa.loadDevices(), oldDevicesRequest = take("/devices");
    const newDevices = qa.loadDevices(), newDevicesRequest = take("/devices");
    reply(newDevicesRequest, {devices: []});
    await newDevices;
    reply(oldDevicesRequest, {devices: [{id: "stale"}]});
    await oldDevices;
    assert.equal(content($("device-list")).trim(), "no_devices");
    const member = {...savedDevice, can_revoke: true};
    const waitingMember = {id: "waiting", name: "Not yet reported", can_revoke: true, reported: false, online: null};
    const legacyDevice = {id: "legacy", name: "Legacy observation", can_revoke: false};
    const sharedDevice = {id: "shared", name: "Shared-key clock", can_revoke: false, used_shared_key: true, online: false};
    const noKeyDevice = {id: "no-key", name: "No-key clock", can_revoke: false, used_shared_key: false, online: true};
    const deviceRows = [member, waitingMember, legacyDevice, sharedDevice, noKeyDevice];
    const memberLoad = qa.loadDevices(); reply(take("/devices"), {devices: deviceRows}); await memberLoad;
    const deviceButton = (id, label) => deviceNameInput(id) && descendants($("device-page"))
        .find(item => item.tag === "button" && item.textContent === label);
    for (const id of ["legacy", "shared"]) {
        showPanel("devices/" + id);
        assert.equal(deviceButton(id, "Revoke access"), undefined);
    }
    showPanel("devices");
    assert.doesNotMatch(content($("device-list")), /Legacy observation/);
    assert.match(content($("legacy-device-list")), /Legacy observation.*Connection method unconfirmed.*No-key clock.*Shared key not required for report/);
    assert.match(content($("shared-key-device-list")), /Shared-key clock.*offline/);
    assert.doesNotMatch(content($("legacy-device-list")), /Shared-key clock/);
    assert.equal($("legacy-devices").hidden, false);
    assert.equal($("legacy-devices").open, false, "Historical device details start collapsed");
    assert.equal($("legacy-devices-count").textContent, "2");
    assert.equal($("shared-key-devices-count").textContent, "1");
    assert.equal($("shared-key-devices").open, false);
    $("legacy-devices").open = true;
    showPanel("devices/waiting");
    assert.ok(deviceNameInput("waiting").disabled && deviceButton("waiting", "Save name").disabled &&
        deviceButton("waiting", "sync").disabled && !deviceButton("waiting", "Revoke access").disabled,
        "Unreported authorizations can be revoked but cannot rename or sync before a device report");
    const beforeUnreportedAction = requests.length;
    await deviceButton("waiting", "Save name").trigger("click"); await deviceButton("waiting", "sync").trigger("click");
    assert.equal(requests.length, beforeUnreportedAction, "Handlers also reject unreported-device actions");
    showPanel("devices/legacy");
    nameInput = deviceNameInput("legacy"); nameInput.value = "Other device draft"; nameInput.focus(); await nameInput.trigger("input");
    showPanel("devices/desk");
    let confirmation = "";
    context.window.confirm = text => { confirmation = text; return false; };
    const beforeCancel = requests.length;
    await deviceButton("desk", "Revoke access").trigger("click");
    assert.equal(requests.length, beforeCancel, "Canceling never sends a revoke request");
    assert.equal(confirmation, "Revoke Managed desk? A new join code is required.");
    context.window.confirm = () => true;
    const failedRevoke = deviceButton("desk", "Revoke access").trigger("click");
    reply(take("/devices/desk/unpair", "POST"), {error: "storage failed"}, false); await failedRevoke;
    assert.ok(deviceNameInput("desk"), "A failed revoke retains its card");
    assert.equal(deviceButton("desk", "Revoke access").disabled, false);
    assert.match($("status").textContent, /storage failed/);

    const memberRemovals = [];
    context.window.WebClockGroups = {memberRemoved(id) { memberRemovals.push(id); }};
    const preRevokeRead = qa.loadDevices(), preRevokeRequest = take("/devices");
    const revoke = deviceButton("desk", "Revoke access").trigger("click");
    const revokeRequest = take("/devices/desk/unpair", "POST");
    assert.equal(deviceButton("desk", "Revoke access").disabled, true);
    assert.equal(deviceButton("desk", "Save name").disabled, true);
    assert.equal(deviceButton("desk", "sync").disabled, true);
    const beforeDuplicate = requests.length;
    await deviceButton("desk", "Revoke access").trigger("click");
    assert.equal(requests.length, beforeDuplicate, "A duplicate handler cannot send another revoke");
    const duringRevokeRead = qa.loadDevices(), duringRevokeRequest = take("/devices");
    context.document.documentElement.lang = "ja"; context.window.applyManagementLanguage("ja");
    assert.equal(deviceButton("desk", "Revoke access").disabled, true, "Language redraw retains pending state");
    assert.equal($("legacy-devices").open, true, "Language redraw preserves expanded device history");
    context.document.documentElement.lang = "en"; context.window.applyManagementLanguage("en");
    reply(revokeRequest, {status: "unpaired"}); await flush();
    assert.equal(deviceNameInput("desk"), undefined, "Success immediately removes the authorized device");
    assert.deepEqual(memberRemovals, ["desk"], "Group membership is updated without replacing group drafts");
    reply(preRevokeRequest, {devices: deviceRows}); await preRevokeRead;
    reply(duringRevokeRequest, {devices: deviceRows}); await duringRevokeRead;
    assert.equal(deviceNameInput("desk"), undefined, "Older reads cannot restore a revoked member");
    reply(take("/devices"), {devices: [waitingMember, legacyDevice],
        unpaired: [{id: "desk", name: "Managed desk", group_name: "Home", source: "server", acknowledged: false, at: "2026-09-30T10:00:00+08:00"}]}); await revoke;
    assert.equal(context.window.location.hash, "#device-history");
    assert.match(content($("device-history-list")), /Managed desk.*Home.*device_history_waiting/);
    showPanel("devices/legacy");
    assert.equal(deviceNameInput("legacy").value, "Other device draft");
    showPanel("devices");
    assert.equal($("legacy-devices").open, true, "Successful refresh preserves expanded history and its draft");

    showPanel("devices/waiting");
    const revokeWaiting = deviceButton("waiting", "Revoke access").trigger("click");
    reply(take("/devices/waiting/unpair", "POST"), {status: "unpaired"}); await flush();
    reply(take("/devices"), {error: "offline"}, false); await revokeWaiting;
    assert.equal(deviceNameInput("waiting"), undefined, "Refresh failure does not undo a successful revoke");
    assert.match($("status").textContent, /Device access revoked.*Device data stale/);
    assert.equal(content($("device-list")).trim(), "No individually paired devices; expand the lists below");
    assert.equal($("legacy-devices").hidden, false, "History remains available when no independent authorizations remain");
    $("legacy-devices").open = false;
    const historyRefresh = qa.loadDevices(); reply(take("/devices"), {devices: [legacyDevice]}); await historyRefresh;
    assert.equal($("legacy-devices").open, false, "Polling also preserves a collapsed history section");
    $("legacy-devices").open = true;
    showPanel("devices/legacy");
    deviceNameInput("legacy").focus();
    const verifiedRefresh = qa.loadDevices();
    reply(take("/devices"), {devices: [{...legacyDevice, used_shared_key: true, online: true}]}); await verifiedRefresh;
    assert.equal(activeElement, deviceNameInput("legacy"), "Changing record category retains detail focus");
    assert.equal(deviceNameInput("legacy").value, "Other device draft");
    showPanel("devices");
    assert.equal($("legacy-devices").hidden, true);
    const selfLeave = qa.loadDevices(); reply(take("/devices"), {devices: []}); await selfLeave;
    assert.equal(content($("device-list")).trim(), "no_devices", "Polling removes devices that left elsewhere");
    assert.equal($("legacy-devices").hidden, true, "An empty historical section is hidden");

    {
    assignmentGroups = [{id: "a", name: "Alpha", enabled: true}, {id: "b", name: "Beta", enabled: true},
        {id: "c", name: "Gamma", enabled: true}, {id: "closed", name: "Closed", enabled: false}];
    const authorized = {...savedDevice, can_revoke: true, group_id: "a", group_name: "Alpha", group_enabled: true,
        enabled: true, authorization_status: "active", assignment_revision: 1, rejoin_required: false};
    const authFields = (changes = {}) => {
        const fields = {};
        ["id", "group_id", "group_name", "group_enabled", "enabled", "authorization_status", "assignment_revision", "rejoin_required"].forEach(key => { fields[key] = authorized[key]; });
        return {...fields, ...changes};
    };
    let deviceLoad = qa.loadDevices(); reply(take("/devices"), {devices: [authorized, legacyDevice]}); await deviceLoad;
    showPanel("devices/desk");
    assert.deepEqual(deviceGroupInput("desk").children.map(option => option.value), ["", "a", "b", "c"], "Move choices allow no group and enabled owner groups");
    assert.equal(deviceGroupInput("legacy"), undefined);
    assert.ok(deviceButton("desk", "Move group").disabled, "An unchanged group is not resubmitted");
    let groupSelect = deviceGroupInput("desk"); groupSelect.focus(); groupSelect.value = "b"; await groupSelect.trigger("change");
    assert.equal(deviceGroupInput("desk").value, "b"); assert.equal(activeElement, deviceGroupInput("desk"));
    nameInput = deviceNameInput("desk"); nameInput.value = "Unsent while moving"; await nameInput.trigger("input");
    const beforeMove = qa.loadDevices(), beforeMoveRequest = take("/devices");
    const moving = deviceButton("desk", "Move group").trigger("click"), moveRequest = take("/devices/desk/authorization", "PATCH");
    assert.deepEqual(JSON.parse(moveRequest.options.body), {group_id: "b"});
    assert.ok(deviceButton("desk", "Move group").disabled && deviceButton("desk", "Disable device").disabled &&
        deviceButton("desk", "Save name").disabled && deviceButton("desk", "Revoke access").disabled);
    const beforeDuplicateMove = requests.length;
    await deviceButton("desk", "Move group").trigger("click"); await deviceButton("desk", "Disable device").trigger("click");
    assert.equal(requests.length, beforeDuplicateMove, "Handlers reject duplicate authorization mutations");
    reply(beforeMoveRequest, {devices: [{...authorized, name: "Old before move"}]}); await beforeMove;
    assert.doesNotMatch(content($("device-page")), /Old before move/);
    groupSelect = deviceGroupInput("desk"); groupSelect.value = "c"; groupSelect.focus(); await groupSelect.trigger("change");
    const duringMove = qa.loadDevices(), duringMoveRequest = take("/devices");
    const newerReport = {...authorized, reported_name: "Newest report", capabilities: {display: true, background: true},
        status: {firmware: "fresh-4", config_revision: "fresh-config"}, sync_status: {state: "confirmed"}};
    reply(duringMoveRequest, {devices: [newerReport, legacyDevice]}); await duringMove;
    assert.equal(deviceGroupInput("desk").value, "c"); assert.equal(activeElement, deviceGroupInput("desk"));
    assert.equal(deviceButton("desk", "Move group").disabled, true, "Polling cannot enable pending authorization actions");
    const lateMoveRead = qa.loadDevices(), lateMoveRequest = take("/devices");
    reply(moveRequest, {device: authFields({group_id: "b", group_name: "Beta", assignment_revision: 2})}); await moving;
    assert.match(content($("device-page")), /Group: Beta/);
    assert.match(content($("device-page")), /Newest report.*fresh-4.*fresh-config/);
    assert.match(content($("device-page")), /Sync confirmation: Confirmed/, "A slow authorization response preserves newer ACK data");
    assert.equal(deviceGroupInput("desk").value, "c", "A successful move keeps a newer unsaved group choice");
    assert.equal(deviceNameInput("desk").value, "Unsent while moving");
    reply(lateMoveRequest, {devices: [authorized]}); await lateMoveRead;
    assert.match(content($("device-page")), /Group: Beta/, "Pre-completion reads cannot roll back a completed move");
    for (const language of ["zh-TW", "ja", "en"]) {
        groupSelect = deviceGroupInput("desk"); groupSelect.focus();
        context.document.documentElement.lang = language; context.window.applyManagementLanguage(language);
        assert.equal(deviceGroupInput("desk").value, "c"); assert.equal(activeElement, deviceGroupInput("desk"));
        assert.equal(deviceNameInput("desk").value, "Unsent while moving");
    }
    const failedMove = deviceButton("desk", "Move group").trigger("click");
    reply(take("/devices/desk/authorization", "PATCH"), {code: "group_disabled", error: "Group disabled"}, false); await failedMove;
    assert.equal(deviceGroupInput("desk").value, "c"); assert.match(content($("device-page")), /Device authorization failed/);
    assert.equal(deviceButton("desk", "Move group").disabled, false);
    const newerMove = deviceButton("desk", "Move group").trigger("click");
    const newerMoveRequest = take("/devices/desk/authorization", "PATCH");
    deviceLoad = qa.loadDevices();
    reply(take("/devices"), {devices: [{...newerReport, ...authFields({group_id: "a", group_name: "Alpha", assignment_revision: 9})}]}); await deviceLoad;
    reply(newerMoveRequest, {device: authFields({group_id: "c", group_name: "Gamma", assignment_revision: 3})}); await newerMove;
    assert.match(content($("device-page")), /Group: Alpha/, "A lower assignment revision cannot overwrite a newer observed authorization");
    assert.equal(deviceGroupInput("desk").value, "a", "Saved group drafts clear when the request completes");
    const disabling = deviceButton("desk", "Disable device").trigger("click");
    let authRequest = take("/devices/desk/authorization", "PATCH"); assert.deepEqual(JSON.parse(authRequest.options.body), {enabled: false});
    reply(authRequest, {device: authFields({enabled: false, authorization_status: "disabled", assignment_revision: 10})}); await disabling;
    assert.equal(deviceButton("desk", "Disable device"), undefined); assert.ok(deviceButton("desk", "Resume device"));
    const resuming = deviceButton("desk", "Resume device").trigger("click");
    authRequest = take("/devices/desk/authorization", "PATCH"); assert.deepEqual(JSON.parse(authRequest.options.body), {enabled: true});
    reply(authRequest, {device: authFields({assignment_revision: 11})}); await resuming;
    assert.ok(deviceButton("desk", "Disable device"));
    groupSelect = deviceGroupInput("desk"); groupSelect.value = ""; await groupSelect.trigger("change");
    const detach = deviceButton("desk", "Move group").trigger("click");
    authRequest = take("/devices/desk/authorization", "PATCH");
    assert.deepEqual(JSON.parse(authRequest.options.body), {group_id: null});
    reply(authRequest, {device: authFields({group_id: null, group_name: null, assignment_revision: 12})}); await detach;
    assert.equal(deviceGroupInput("desk").value, "");
    assert.ok(deviceButton("desk", "Move group").disabled);
    deviceLoad = qa.loadDevices(); reply(take("/devices"), {devices: [{...authorized, enabled: false, authorization_status: "revoked", rejoin_required: true}]}); await deviceLoad;
    assert.equal(deviceGroupInput("desk"), undefined); assert.equal(deviceButton("desk", "Resume device"), undefined);
    assert.ok(deviceButton("desk", "Revoke access")); assert.match(content($("device-page")), /Rejoin with a new code/);
    deviceLoad = qa.loadDevices(); reply(take("/devices"), {devices: [{...authorized, enabled: false, authorization_status: "disabled", rejoin_required: true}]}); await deviceLoad;
    assert.equal(deviceButton("desk", "Resume device"), undefined, "A historical missing credential is not resumable even if its old state says disabled");
    }

    const emptyPost = qa.api("/schedules/alarm/skip-next", {method: "POST"});
    const emptyPostRequest = take("/schedules/alarm/skip-next", "POST");
    assert.equal(emptyPostRequest.options.body, undefined);
    reply(emptyPostRequest, {ok: true});
    await emptyPost;
    assert.equal(pending.length, 0);
    showPanel('devices');
    for (const [route, name] of [['devices', 'devices'], ['device-add', 'add'], ['device-groups', 'groups'], ['device-history', 'history']]) {
        showPanel(route);
        for (const other of deviceSections) {
            assert.equal($('devices-panel-' + other).hidden, name !== other);
            assert.equal($('devices-tab-' + other).getAttribute('aria-current'), name === other ? 'page' : undefined);
        }
    }
    operatingIdentity = {device_id: 'target-one', group_id: 'target-group'};
    const targets = qa.loadDevices();
    reply(take('/devices'), {devices: [{id: 'target-one', name: 'First target'}, {id: 'target-two', name: 'Second target'}]});
    await targets;
    showPanel('devices/target-one');
    assert.equal($('devices-overview').hidden, true);
    assert.match(content($('device-page')), /device_target_same/);
    const draft = deviceNameInput('target-one'); draft.value = 'Kept while switching'; await draft.trigger('input');
    showPanel('devices/target-two');
    assert.match(content($('device-page')), /device_target_other/);
    showPanel('device-groups');
    showPanel('devices/target-one');
    assert.equal(deviceNameInput('target-one').value, 'Kept while switching');
    const missingTarget = qa.loadDevices();
    reply(take('/devices'), {devices: [{id: 'target-two', name: 'Second target'}]}); await missingTarget;
    assert.equal(context.window.location.hash, '#devices/target-one');
    assert.match(content($('device-page')), /device_target_unavailable/);
    assert.equal(deviceNameInput('target-two'), undefined, 'A removed target never silently switches to another device');
    operatingIdentityFailed = true;
    const unknownIdentity = qa.loadDevices();
    reply(take('/devices'), {devices: [{id: 'target-two', name: 'Second target'}]}); await unknownIdentity;
    showPanel('devices/target-two');
    assert.doesNotMatch(content($('device-page')), /device_target_other|device_target_same/);
    operatingIdentityPending = {};
    const delayedIdentity = qa.loadDevices();
    reply(take('/devices'), {devices: [{id: 'target-two', name: 'Latest target'}]}); await delayedIdentity;
    assert.match(content($('device-page')), /Latest target/, 'Slow identity reads do not block device updates');
    assert.doesNotMatch(content($('device-page')), /device_target_other|device_target_same/);
    operatingIdentityPending.resolve({ok: false}); operatingIdentityPending = null; await flush();
    showPanel('devices');
    assert.equal($('devices-panel-devices').hidden, false);
    context.document.documentElement.lang = "en";
    context.window.applyManagementLanguage("en");
    showPanel("alarms");
    const ringtone = {id: "a".repeat(32), name: "<Morning birds>"};
    const customSchedule = {...row, custom_sound: ringtone.id};
    const loadCustom = qa.loadSchedules();
    scheduleReply(take("/schedules"), [customSchedule], undefined, undefined, undefined, [ringtone]);
    await loadCustom;
    assert.match(content($("schedule-list")), /<Morning birds>/);
    await button("schedule-list", "edit").trigger("click");
    assert.equal(soundField.value, ringtone.id);
    assert.equal(qa.scheduleData().browser_sound, "bell");
    assert.equal(qa.scheduleData().custom_sound, ringtone.id);
    let resolveAudio, playing, canceled = 0;
    Object.assign(context.window.AlarmAudio, {
        loadRingtone(id, audience, loaded, allowed) {
            assert.equal(id, ringtone.id);
            assert.equal(audience, "management");
            resolveAudio = buffer => { if (allowed()) loaded(buffer); };
            return () => { canceled++; };
        },
        playRingtone(buffer, volume) { playing = {buffer, volume}; return true; }
    });
    await $("preview-sound").trigger("click");
    assert.equal($("preview-sound").getAttribute("aria-pressed"), "true");
    resolveAudio("track");
    assert.deepEqual(playing, {buffer: "track", volume: 100});
    showPanel("devices");
    assert.equal($("preview-sound").getAttribute("aria-pressed"), "false");
    assert.equal(canceled, 1);
    resolveAudio("late result");
    assert.equal(playing.buffer, "track");
    const loadMissing = qa.loadSchedules();
    scheduleReply(take("/schedules"), [customSchedule], undefined, undefined, undefined, []);
    await loadMissing;
    assert.match(content($("schedule-list")), /Unavailable custom ringtone/);
    assert.equal(soundField.value, ringtone.id, "Refreshing the catalog must preserve an existing selection");
    assert.equal(qa.scheduleData().custom_sound, ringtone.id);
    soundField.value = "digital";
    assert.equal(qa.scheduleData().custom_sound, null, "Choosing a built-in tone explicitly clears the custom ID");
    assert.equal(qa.scheduleData().browser_sound, "digital");
    assert.ok(requests.every(request => !/sound|audio|snooze|restart/.test(request.url)));
    const grouped = qa.loadSchedules();
    reply(take("/schedules"), {schedules: [row, {...row, id: "desk1", name: "Desk A"}, {...row, id: "desk2", name: "Desk B"}],
        origins: {[row.id]: {created: "server", modified: "server"}, desk1: {created: "clock", modified: "server"},
            desk2: {created: "clock", modified: "clock"}}, calendar_sources: [], server_time: "2026-09-30T10:00:00+08:00"});
    await grouped;
    const rows = $("schedule-list").children;
    assert.deepEqual(rows.map(el => el.className.split(" ")[0]), [
        "alarm-origin-heading", "schedule-row", "schedule-row", "alarm-origin-heading", "schedule-row"]);
    assert.match(content(rows[1]), /Desk A/);
    assert.match(content(rows[2]), /Desk B/);
    console.log("Schedule management forms, commands and freshness checks passed");
})().catch(error => { console.error(error); process.exitCode = 1; }).finally(() => clearTimeout(completionTimeout));
