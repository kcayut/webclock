/* Self-hosted schedule management; deliberately excluded from the public offline shell. */
"use strict";

(function () {
    const languages = JSON.parse(document.getElementById("schedule-i18n").textContent);
    let labels = languages[document.documentElement.lang];
    const $ = id => document.getElementById(id);
    const t = key => labels[key] || key;
    const soundField = $("schedule-sound");
    let soundEdited = false;
    let defaultAlarmSound = soundField.getAttribute("data-default-sound") || "webclock";
    const isRingtone = value => typeof value === "string" && value.length === 32 && /^[a-f0-9]+$/.test(value);
    let ringtoneNames = new Map(Array.from(soundField.querySelectorAll("[data-ringtone]"), option => [option.value, option.textContent]));
    let soundPreview = null;
    const format = (key, values) => t(key).replace(/\{(\w+)\}/g, (_, name) => values[name]);
    const validDate = value => /^\d{4}-\d{2}-\d{2}$/.test(value) && Number.isFinite(Date.parse(value + "T00:00:00Z")) && new Date(value + "T00:00:00Z").toISOString().slice(0, 10) === value;
    let schedules = [], devices = [], calendarSources = [], refreshing = false, scheduleRequest = 0, deviceRequest = 0, editorPanel = "alarms", serverTime = null;
    const deviceNameDrafts = new Map();
    const deviceNamesSaving = new Set();
    const deviceRevoking = new Set();
    const deviceGroupDrafts = new Map(), deviceAuthorizationSaving = new Set(), deviceAuthorizationMessages = new Map();
    let deviceHistory = [], noticeTimer;
    const deviceHistoryDeleting = new Set();
    let deviceDataStale = false;
    let operatingDevice = null;
    const deviceSettings = window.WebClockDeviceSettings ? window.WebClockDeviceSettings.create({
        t, onBusy: () => renderDevices(),
        async request(id, method, data) {
            ++deviceRequest;
            try {
                const result = await api('/devices/' + encodeURIComponent(id) + '/display-settings',
                    data === undefined ? {method} : json(method, data));
                ++deviceRequest;
                devices = devices.map(row => row.id === id ? Object.assign({}, row, {display_settings: result}) : row);
                return result;
            } finally { ++deviceRequest; }
        }
    }) : null;
    const deviceContent = window.WebClockDeviceContent ? window.WebClockDeviceContent.create({
        t, onBusy: () => renderDevices(),
        loadCatalog: () => api('/groups/catalog'),
        loadEvents: id => api('/calendar-events?source_id=' + encodeURIComponent(id)),
        async request(id, method, data) {
            ++deviceRequest;
            try {
                const result = await api('/devices/' + encodeURIComponent(id) + '/content-settings',
                    data === undefined ? {method} : json(method, data));
                ++deviceRequest;
                devices = devices.map(row => row.id === id ? Object.assign({}, row, {content_settings: result}) : row);
                return result;
            } finally { ++deviceRequest; }
        }
    }) : null;
    let scheduleOrigins = {};
    const originOrder = ["clock", "ble", "mobile", "server", "api", "unknown", "empty"];
    function originGroup(origin) {
        return originOrder.includes(origin?.created) ? origin.created : "unknown";
    }
    function originTitle(source) {
        if (source === "empty" || source === "unknown") return t("alarm_origin_" + source);
        return format("alarm_origin_created", {source: t("alarm_origin_" + source)});
    }
    function lastEdit(origin) {
        return format("alarm_origin_modified", {source: t("alarm_origin_" + (origin?.modified || "unknown"))});
    }
    const deviceLocalAlarms = window.WebClockDeviceLocalAlarms?.create({
        t, originOrder, originGroup, originTitle, lastEdit,
        request(id, method, data) {
            return api('/devices/' + encodeURIComponent(id) + '/local-alarms',
                data === undefined ? {method} : json(method, data));
        }
    });
    const capabilityFields = ["display", "audio", "vibration", "light", "notifications", "background", "calendar"];
    let serverSynced = 0, previewTimer, previewRequest = 0, previewTime = null, previewDraft = null;
    let pauseRequest = 0, nextPauseEnd = null, editorPausedUntil = null, saving = false;
    let calendarEvents = [], calendarTarget = null, calendarRequest = 0, day = {}, holidayCoverage = null;
    let scheduleTargetIds = new Set(), scheduleTargetGroupIds = new Set(), scheduleTargetDeviceSignature = "";
    let timeFormat = document.body.getAttribute("data-time-format") === "12h" ? "12h" : "24h";
    const assignmentSummaries = new Map();
    const assignments = window.WebClockAssignments ? window.WebClockAssignments.create({
        t, onChange: renderAssignments,
        onSaved() { if (window.WebClockGroups && window.WebClockGroups.refresh) window.WebClockGroups.refresh(); }
    }) : null;
    function renderAssignments() {
        if (!assignments) return;
        assignmentSummaries.forEach((element, id) => assignments.summary(element, assignments.get("schedule", id)));
        if (!$("editor").hidden) renderScheduleTargets();
        renderDevices();
    }
    const displayTime = value => window.WebClockTime.format(value, timeFormat, document.documentElement.lang);
    const refreshTimeInputs = () => window.WebClockTimeInputs.refresh($("schedule-form"), timeFormat, document.documentElement.lang);
    const serverNow = () => serverTime === null ? null : serverTime + performance.now() - serverSynced;
    function syncServerTime(value) {
        serverTime = Number.isFinite(Date.parse(value)) ? Date.parse(value) : null;
        serverSynced = performance.now();
    }
    function remainingTime(value) {
        const now = serverNow(), target = Date.parse(value);
        if (now === null || !Number.isFinite(target)) return t("unknown");
        const minutes = Math.floor(Math.max(0, target - now) / 60000);
        if (!minutes) return t("under_minute");
        return [["duration_days", Math.floor(minutes / 1440)], ["duration_hours", Math.floor(minutes % 1440 / 60)], ["duration_minutes", minutes % 60]]
            .filter(([, count]) => count).map(([key, count]) => format(key, {count})).join(" ");
    }
    function renderEditorTime() {
        if ($("editor").hidden) return;
        const now = serverNow();
        const datetime = now === null ? t("unknown") : new Date(now).toLocaleDateString(document.documentElement.lang, {
            timeZone: "Asia/Taipei", year: "numeric", month: "numeric", day: "numeric", weekday: "short"
        }) + " " + displayTime(new Date(now + 8 * 3600000).toISOString().slice(11, 16));
        $("editor-now").textContent = format("current_datetime", {datetime});
        if (!previewTime) return;
        if (now !== null && Date.parse(previewTime) < now) { queuePreview(); return; }
        const next = format("next_ring", {datetime: nextTime(previewTime)});
        const countdown = format("ring_in", {duration: remainingTime(previewTime)});
        if ($("editor-next").textContent !== next) $("editor-next").textContent = next;
        if ($("editor-countdown").textContent !== countdown) $("editor-countdown").textContent = countdown;
    }
    function queuePreview(event) {
        // Input and blur/change can report the same value; keep a ready action clickable.
        if (event && previewDraft !== null) {
            try { if (JSON.stringify(scheduleData()) === previewDraft) return; }
            catch (error) {}
        }
        clearTimeout(previewTimer);
        const request = ++previewRequest;
        previewTime = null;
        previewDraft = null;
        if ($("editor").hidden) return;
        renderEditorActions();
        let data;
        try { data = scheduleData(); }
        catch (error) {
            if (error.field) showFormError(error);
            $("editor-next").textContent = error.field ? t("preview_waiting") : error.message;
            $("editor-countdown").textContent = "";
            return;
        }
        clearFormErrors();
        previewDraft = JSON.stringify(data);
        if ($("schedule-id").value) data.id = $("schedule-id").value;
        previewTimer = setTimeout(async () => {
            try {
                const result = await api("/schedules/preview", json("POST", data));
                if (request !== previewRequest || $("editor").hidden) return;
                syncServerTime(result.server_time);
                previewTime = result.next_occurrence;
                const empty = data.calendar_link ? "no_calendar_occurrence" : data.rule.dates ? "no_future_date" : "none";
                $("editor-next").textContent = previewTime ? format("next_ring", {datetime: nextTime(previewTime)}) : t(data.enabled ? empty : "disabled");
                if (!previewTime) $("editor-countdown").textContent = "";
                renderEditorTime();
                renderEditorActions();
            } catch (error) {
                if (request === previewRequest) {
                    previewDraft = null;
                    $("editor-next").textContent = t("preview_failed");
                    $("editor-countdown").textContent = "";
                }
            }
        }, 200);
    }
    function eventTime(value) {
        if (!value) return t("none");
        const instant = Date.parse(value);
        if (!Number.isFinite(instant)) return t("unknown");
        const date = new Date(instant).toLocaleDateString(document.documentElement.lang, {timeZone: "Asia/Taipei", month: "numeric", day: "numeric", weekday: "short"});
        return date + " " + displayTime(new Date(instant + 8 * 3600000).toISOString().slice(11, 16));
    }
    function nextTime(value) {
        if (!value) return t("none");
        const instant = Date.parse(value);
        if (!Number.isFinite(instant)) return t("unknown");
        const offset = 8 * 3600000, dayLength = 86400000;
        const date = new Date(instant + offset);
        const now = serverNow();
        const current = now === null ? null : new Date(now + offset);
        const targetDay = Math.floor((instant + offset) / dayLength);
        const currentDay = current ? Math.floor((now + offset) / dayLength) : null;
        const weekStart = current ? currentDay - (current.getUTCDay() + 6) % 7 : null;
        let label = (date.getUTCMonth() + 1) + "/" + date.getUTCDate();
        if (!current || date.getUTCFullYear() !== current.getUTCFullYear()) label = date.getUTCFullYear() + "/" + label;
        if (current) {
            const weekday = t("weekdays")[(date.getUTCDay() + 6) % 7];
            if (targetDay === currentDay) label = t("today");
            else if (targetDay === currentDay + 1) label = t("tomorrow");
            else if (targetDay > currentDay && targetDay < weekStart + 7) label = format("this_week", {weekday});
            else if (targetDay >= weekStart + 7 && targetDay < weekStart + 14) label = format("next_week", {weekday});
        }
        return label + " " + displayTime(date.toISOString().slice(11, 16));
    }
    function node(tag, text, className) {
        const element = document.createElement(tag);
        if (text !== undefined) element.textContent = text;
        if (className) element.className = className;
        return element;
    }
    function notice(text, error, duration) {
        clearTimeout(noticeTimer);
        $("status").textContent = text;
        $("status").classList.toggle("error", !!error);
        if (duration) noticeTimer = setTimeout(() => notice(""), duration);
    }
    async function api(path, options) {
        options = Object.assign({cache: "no-store"}, options);
        if (!["GET", "HEAD", "OPTIONS"].includes((options.method || "GET").toUpperCase())) {
            options.headers = Object.assign({}, options.headers, {"X-CSRF-Token": $("csrf-token").content});
        }
        const url = window.webclockUrl ? window.webclockUrl("/api/v1" + path) : "/api/v1" + path;
        const response = await fetch(url, options);
        const data = await response.json();
        if (!response.ok) {
            const error = new Error(data.error === "Occurrence already skipped; wait for resume" ? t("pause_pending") : data.error || t("request_failed"));
            error.code = data.code;
            throw error;
        }
        return data;
    }
    const json = (method, body) => ({method: method, headers: {"Content-Type": "application/json"}, body: JSON.stringify(body)});
    function action(label, handler, className) {
        const button = node("button", label, className);
        button.type = "button";
        button.addEventListener("click", async function () {
            button.disabled = true;
            try { await handler(); }
            catch (error) { notice(error.message || t("request_failed"), true); }
            finally { button.disabled = false; }
        });
        return button;
    }
    function ruleText(rule, skipHolidays) {
        let text = t("every_day");
        if (rule.workday_only) text = t("workday_only");
        else if (rule.holiday_only) text = t("holiday_only");
        else if (rule.weekdays) text = format("weekly_summary", {days: rule.weekdays.map(day => t("weekdays")[day - 1]).join(" / ")});
        else if (rule.dates) text = (rule.dates.length === 1 ? t("once") + " · " : "") + rule.dates.join(", ");
        return text + (skipHolidays ? " · " + t("skip_holidays") : "");
    }
    function renderNextEvent() {
        const next = schedules.filter(schedule => schedule.type === "alarm" && schedule.enabled && schedule.next_occurrence)
            .sort((a, b) => Date.parse(a.next_occurrence) - Date.parse(b.next_occurrence))[0];
        $("next-event").textContent = next ? nextTime(next.next_occurrence) + " · " + next.name : t("none");
    }
    function sourceName(id) {
        const source = calendarSources.find(item => item.id === id);
        return source ? (id === "local" ? t("calendar_local") : source.name) : format("calendar_missing", {id});
    }
    function calendarText(link) {
        const summary = format(link.mode === "event" ? "calendar_event_summary" : "calendar_day_summary", {
            sources: link.source_ids.map(sourceName).join(" / "), minutes: link.offset_minutes || 0
        });
        return summary + (link.target ? " · " + format("calendar_target_summary", {
            title: link.target.title || t("calendar_untitled"), scope: t("calendar_scope_" + link.target.scope)
        }) : "");
    }
    const isRecurringAlarm = schedule => schedule.type === "alarm" && !schedule.rule.dates && !schedule.calendar_link;
    const pendingSkip = schedule => schedule.enabled && serverNow() !== null &&
        (schedule.skipped_occurrences || []).find(value => Date.parse(value) >= serverNow());
    function resumeMessage(value, key = "resume_saved") {
        return format(key, {datetime: eventTime(value), duration: remainingTime(value)});
    }
    function choosePause(schedule, draft = {}) {
        const dialog = $("pause-dialog"), request = ++pauseRequest;
        let occurrence = null;
        $("pause-title").textContent = format("pause_title", {name: draft.name || schedule.name});
        $("pause-skipped").textContent = "";
        $("pause-resume").textContent = t("loading");
        $("pause-once").disabled = true;
        dialog.returnValue = "";
        const choice = new Promise(resolve => {
            dialog.onclose = () => {
                ++pauseRequest;
                resolve(dialog.returnValue === "skip" && occurrence ? {skip: occurrence} : dialog.returnValue === "disable" ? {disable: true} : null);
            };
        });
        dialog.showModal();
        api("/schedules/preview", json("POST", Object.assign({id: schedule.id}, draft, {enabled: true, skip_next: true}))).then(result => {
            if (request !== pauseRequest || !dialog.open) return;
            syncServerTime(result.server_time);
            occurrence = result.skipped_occurrence;
            $("pause-skipped").textContent = occurrence ? format("pause_skip", {datetime: eventTime(occurrence)}) : "";
            $("pause-resume").textContent = result.next_occurrence && occurrence ? resumeMessage(occurrence, "resume_at") : t("resume_unavailable");
            $("pause-once").disabled = !occurrence || !result.next_occurrence;
        }).catch(error => {
            if (request === pauseRequest) $("pause-resume").textContent = error.message === t("pause_pending") ? error.message : t("pause_preview_failed");
        });
        return choice;
    }
    async function skipSchedule(schedule, expected) {
        if (pendingSkip(schedule)) throw new Error(t("pause_pending"));
        let result;
        try {
            result = await api("/schedules/" + encodeURIComponent(schedule.id) + "/skip-next", expected ? json("POST", {expected_occurrence: expected}) : {method: "POST"});
        } catch (error) {
            if (error.message === "Occurrence changed; preview again") throw new Error(t("pause_stale"));
            throw error;
        }
        const latest = schedules.find(item => item.id === schedule.id);
        acceptScheduleChange(schedule.id, latest ? Object.assign({}, latest, {
            next_occurrence: result.next_event ? result.next_event.datetime : null,
            skipped_occurrences: (latest.skipped_occurrences || []).concat(result.skipped.datetime)
        }) : null);
        notice(result.next_event && isRecurringAlarm(schedule) ? resumeMessage(result.skipped.datetime) : format("skipped", {datetime: eventTime(result.skipped.datetime)}));
        await loadSchedules();
    }
    async function resumeSchedule(schedule) {
        const now = serverNow();
        const skipped = now === null ? [] :
            (schedule.skipped_occurrences || []).filter(value => Date.parse(value) < now);
        const updated = await api("/schedules/" + encodeURIComponent(schedule.id),
            json("PUT", {enabled: true, skipped_occurrences: skipped}));
        acceptScheduleChange(schedule.id, updated);
        notice(t("resume_next_saved"));
        await loadSchedules();
    }
    async function deleteSchedule(schedule, afterDelete) {
        if (!window.confirm(format("delete_confirm", {name: schedule.name}))) return false;
        await api("/schedules/" + encodeURIComponent(schedule.id), {method: "DELETE"});
        acceptScheduleChange(schedule.id, null);
        if (afterDelete) afterDelete();
        notice(t("deleted"));
        await loadSchedules();
        return true;
    }
    function acceptScheduleChange(id, updated) {
        ++scheduleRequest;
        const previous = schedules.find(schedule => schedule.id === id);
        if (updated && updated.next_occurrence === undefined) {
            const sameTime = previous && previous.time === updated.time && !!previous.skip_holidays === !!updated.skip_holidays && JSON.stringify(previous.rule) === JSON.stringify(updated.rule) && JSON.stringify(previous.calendar_link || null) === JSON.stringify(updated.calendar_link || null) && JSON.stringify(previous.skipped_occurrences || []) === JSON.stringify(updated.skipped_occurrences || []);
            updated = Object.assign({}, updated, {next_occurrence: updated.enabled && sameTime ? previous.next_occurrence : null});
        }
        schedules = schedules.filter(schedule => schedule.id !== id);
        if (updated) schedules.push(updated);
        renderSchedules();
        renderNextEvent();
    }
    function renderSchedules() {
        const list = $("schedule-list");
        list.replaceChildren();
        assignmentSummaries.forEach(element => assignments.removeSummary(element));
        assignmentSummaries.clear();
        nextPauseEnd = null;
        const groups = new Map(originOrder.map(source => [source, []]));
        for (const schedule of schedules) {
            if (schedule.type === "alarm") groups.get(originGroup(scheduleOrigins[schedule.id])).push(schedule);
        }
        for (const [source, rows] of groups) {
            if (!rows.length) continue;
            const header = node("li", undefined, "alarm-origin-heading");
            header.append(node("h2", originTitle(source)));
            list.append(header);
            rows.forEach(renderRow);
        }
        function renderRow(schedule) {
            const skip = pendingSkip(schedule), paused = isRecurringAlarm(schedule) && skip;
            const enabled = schedule.enabled && !paused;
            if (skip) nextPauseEnd = nextPauseEnd === null ? Date.parse(skip) : Math.min(nextPauseEnd, Date.parse(skip));
            const row = node("li", undefined, "schedule-row" + (enabled ? "" : " disabled"));
            const details = node("div", undefined, "schedule-details");
            const repeat = schedule.calendar_link ? calendarText(schedule.calendar_link) : ruleText(schedule.rule, schedule.skip_holidays);
            const soundName = schedule.custom_sound ? ringtoneNames.get(schedule.custom_sound) || t("custom_sound_missing") :
                t("sound_" + (schedule.browser_sound || "bell"));
            const description = repeat + " · " + soundName + " · " + (schedule.browser_volume == null ? 100 : schedule.browser_volume) + "%";
            details.append(node("h3", schedule.name), node("p", description),
                node("p", lastEdit(scheduleOrigins[schedule.id]), "schedule-next"));
            if (schedule.targets) {
                const groups = assignments ? assignments.groups() || [] : [];
                if (schedule.targets.group_ids && schedule.targets.group_ids.length) {
                    const names = schedule.targets.group_ids.map(id => {
                        const group = groups.find(item => item.id === id);
                        return group && (group.name || group.id) || id;
                    });
                    details.append(node("p", format("target_groups_summary", {groups: names.join(" / ")}), "schedule-next"));
                }
                if (schedule.targets.device_ids && schedule.targets.device_ids.length) {
                    const names = schedule.targets.device_ids.map(id => {
                        const device = devices.find(item => item.id === id);
                        return device && (device.name || device.id) || id;
                    });
                    details.append(node("p", format("target_devices_summary", {devices: names.join(" / ")}), "schedule-next"));
                }
            }
            const next = nextTime(schedule.next_occurrence);
            if (paused) details.append(node("p", resumeMessage(paused, "resume_at"), "schedule-next"));
            details.append(node("p", format("next_ring", {datetime: next}), "schedule-next"));
            const actions = node("div", undefined, "schedule-row-actions");
            if (assignments && !schedule.targets) {
                const summary = node("span", undefined, "content-group-summary");
                summary.setAttribute("data-schedule-assignment", schedule.id);
                assignmentSummaries.set(schedule.id, summary);
                actions.append(summary);
            }
            const toggle = action(t(enabled ? "disable" : "enable"), async () => {
                if (enabled && isRecurringAlarm(schedule)) {
                    const choice = await choosePause(schedule);
                    if (!choice) return;
                    if (choice.skip) { await skipSchedule(schedule, choice.skip); return; }
                }
                const data = {enabled: !enabled};
                if (paused) data.skipped_occurrences = schedule.skipped_occurrences.filter(value => Date.parse(value) < serverNow());
                const updated = await api("/schedules/" + encodeURIComponent(schedule.id), json("PUT", data));
                acceptScheduleChange(schedule.id, updated);
                await loadSchedules();
            }, "schedule-toggle");
            toggle.setAttribute("role", "switch");
            toggle.setAttribute("aria-checked", String(enabled));
            toggle.setAttribute("aria-label", t("enabled") + " · " + schedule.name);
            toggle.title = t(enabled ? "disable" : "enable");
            const primary = node("div", undefined, "schedule-row-primary");
            const secondary = node("div", undefined, "schedule-row-secondary");
            const quick = skip ?
                action(t("resume_next"), () => resumeSchedule(schedule), "resume") :
                action(t("skip_next"), () => skipSchedule(schedule, schedule.next_occurrence));
            quick.title = t(skip ? "resume_next" : "skip_next");
            if (!skip) quick.disabled = !enabled || !schedule.next_occurrence;
            primary.append(toggle, quick);
            secondary.append(action(t("edit"), () => edit(schedule)),
                action(t("delete"), () => deleteSchedule(schedule), "danger"));
            actions.append(primary, secondary);
            const byEvent = schedule.calendar_link && schedule.calendar_link.mode === "event";
            const shownTime = byEvent ? t("calendar_event_time") : displayTime(schedule.time);
            const time = node("p", undefined, "schedule-time" + (byEvent ? " calendar-time" : ""));
            if (!byEvent && timeFormat === "12h") {
                time.setAttribute("aria-label", shownTime);
                shownTime.split(" ").forEach(part => {
                    const piece = node("span", part, part.includes(":") ? "schedule-time-value" : "schedule-time-period");
                    piece.setAttribute("aria-hidden", "true");
                    time.append(piece);
                });
            } else time.textContent = shownTime;
            row.append(time, details, actions);
            list.append(row);
        }
        if (!schedules.some(schedule => schedule.type === "alarm")) list.append(node("li", t("none"), "empty"));
        renderAssignments();
        renderEditorActions();
    }
    function closeEditor() {
        stopSoundPreview();
        clearTimeout(previewTimer);
        ++previewRequest;
        ++calendarRequest;
        previewTime = null;
        $("editor").hidden = true;
        renderAssignments();
        $(editorPanel + "-panel").classList.toggle("is-editing", false);
        if (!$(editorPanel + "-panel").hidden) $("add-schedule").focus();
    }
    function renderEditorActions() {
        const actions = $("editor-actions");
        actions.replaceChildren();
        const schedule = schedules.find(item => item.id === $("schedule-id").value);
        actions.hidden = !schedule;
        if (!schedule) return;
        const paused = isRecurringAlarm(schedule) && pendingSkip(schedule) || null;
        if (editorPausedUntil !== paused) {
            $("schedule-enabled").checked = schedule.enabled && !paused;
            editorPausedUntil = paused;
        }
        const skipped = pendingSkip(schedule);
        const skip = skipped ?
            action(t("resume_next"), () => resumeSchedule(schedule), "resume") :
            action(t("skip_next"), () => saveEditor(true));
        if (!skipped) {
            skip.disabled = saving || !$("schedule-enabled").checked || !previewTime;
            try { skip.disabled = skip.disabled || !!pendingSkip(Object.assign({}, schedule, scheduleData())); }
            catch (error) { skip.disabled = true; }
        }
        actions.append(skip, action(t("delete"), () => deleteSchedule(schedule, closeEditor), "danger"));
    }
    async function loadSchedules() {
        const request = ++scheduleRequest;
        const data = await api("/schedules");
        if (request !== scheduleRequest) return;
        if ((data.time_format === "12h" || data.time_format === "24h") && data.time_format !== timeFormat) {
            timeFormat = data.time_format;
            document.body.setAttribute("data-time-format", timeFormat);
            refreshTimeInputs();
            if (!$("editor").hidden) renderRepeat();
            renderDevices();
        }
        syncServerTime(data.server_time);
        updateRingtoneOptions(data.ringtones);
        if (data.default_alarm_sound) defaultAlarmSound = data.default_alarm_sound;
        calendarSources = data.calendar_sources || [];
        if (!$("editor").hidden) renderCalendarSources(selectedCalendarSources());
        scheduleOrigins = data.origins || {};
        schedules = data.schedules;
        renderSchedules();
        renderNextEvent();
        day = data.day || {};
        holidayCoverage = data.holiday_coverage;
        renderDayStatus();
        renderEditorTime();
        queuePreview();
        if (assignments) assignments.load();
    }
    function renderDayStatus() {
        $("day-status").textContent = (day.date || "") + " · " + t(day.type || "unknown");
        $("day-source").textContent = (day.known === false ? t("unknown_calendar") + " " : "") + t("official") + (holidayCoverage ? " · " + format("coverage", holidayCoverage) : "");
    }
    window.applyManagementLanguage = language => {
        labels = languages[language];
        document.title = t("title") + " · WebClock";
        document.querySelectorAll('[data-schedule-i18n]').forEach(element => {
            element.textContent = t(element.getAttribute('data-schedule-i18n'));
        });
        document.querySelectorAll('[data-schedule-weekday]').forEach(element => {
            element.textContent = t("weekdays")[Number(element.getAttribute('data-schedule-weekday'))];
        });
        ["placeholder", "aria-label"].forEach(attribute => {
            document.querySelectorAll('[data-schedule-' + attribute + ']').forEach(element => {
                element.setAttribute(attribute, t(element.getAttribute('data-schedule-' + attribute)));
            });
        });
        renderSchedules();
        renderDevices();
        renderNextEvent();
        renderDayStatus();
        if (assignments) assignments.applyLanguage();
        if (!$("editor").hidden) {
            $("editor-title").textContent = t($("schedule-id").value ? "edit_alarm" : "add_alarm");
            renderCalendarSources(selectedCalendarSources());
            renderDateList();
            renderScheduleTargets(true);
            setCalendarMode();
            queuePreview();
            renderEditorTime();
        }
    };
    const repeatMode = () => $("schedule-repeat-mode").value;
    const selectedWeekdays = () => Array.from(document.querySelectorAll('[name="weekday"]:checked'), input => Number(input.value));
    const dateValues = () => ($("schedule-dates").value || "").split(",").map(value => value.trim()).filter(Boolean);
    const skipHolidaysVisible = () => ["every_day", "weekdays", "dates"].includes(repeatMode()) ||
        (repeatMode() === "once" && !!$("schedule-date-picker").value);
    function setDateValues(values) {
        $("schedule-dates").value = Array.from(new Set(values)).sort().join(", ");
        renderDateList();
    }
    function renderDateList() {
        const list = $("schedule-date-list"), values = dateValues();
        list.replaceChildren();
        values.forEach(value => {
            const item = node("li", undefined, "date-chip");
            item.append(node("span", value));
            const remove = node("button", "×", "date-chip-remove");
            remove.type = "button";
            remove.setAttribute("aria-label", t("clear_date") + " " + value);
            remove.addEventListener("click", () => {
                setDateValues(values.filter(date => date !== value));
                $("repeat-error").textContent = "";
                renderRepeat();
                queuePreview();
            });
            item.append(remove);
            list.append(item);
        });
        $("clear-schedule-dates").hidden = !values.length;
    }
    function onceDateIsPast(value) {
        const now = serverNow(), time = $("schedule-time").value;
        return now !== null && validDate(value) && /^([01]\d|2[0-3]):[0-5]\d$/.test(time) &&
            Date.parse(value + "T" + time + ":00+08:00") < now;
    }
    function originalOnceDate() {
        const schedule = schedules.find(item => item.id === $("schedule-id").value);
        return schedule && !schedule.calendar_link && schedule.rule.dates && schedule.rule.dates.length === 1 ?
            schedule.rule.dates[0] : null;
    }
    function repeatErrorKey() {
        const mode = repeatMode();
        if (mode === "weekdays" && !selectedWeekdays().length) return "select_weekday";
        if (mode === "dates" && (!dateValues().length || dateValues().some(value => !validDate(value)))) return "select_date";
        if (mode === "once" && $("schedule-date-picker").value) {
            if (!validDate($("schedule-date-picker").value)) return "select_date";
            if (onceDateIsPast($("schedule-date-picker").value) && $("schedule-date-picker").value !== originalOnceDate()) return "once_date_past";
        }
        return "";
    }
    function repeatSummary() {
        const mode = repeatMode(), days = selectedWeekdays(), dates = dateValues();
        let repeat;
        if (mode === "once") repeat = $("schedule-date-picker").value ? format("once_on", {date: $("schedule-date-picker").value}) : t("once");
        else if (mode === "every_day") repeat = t("every_day");
        else if (mode === "weekdays") repeat = !days.length ? t("select_weekday") :
            days.length === 7 ? t("every_day") : format("weekly_summary", {days: days.map(day => t("weekdays")[day - 1]).join(" / ")});
        else if (mode === "dates") repeat = dates.length ? dates.join(" / ") : t("dates");
        else repeat = t(mode);
        const trigger = $("schedule-calendar-mode").value, time = displayTime($("schedule-time").value) || "--:--";
        const when = trigger === "event" ? format("repeat_when_event", {minutes: $("schedule-offset").value || "0"}) :
            trigger === "day" ? format("repeat_when_day", {time}) : format("repeat_when_at", {time});
        return format("repeat_summary_pair", {repeat, when}) +
            (skipHolidaysVisible() && $("schedule-skip-holidays").checked ? t("repeat_summary_skip") : "");
    }
    function renderRepeat() {
        const mode = repeatMode();
        $("repeat-once-field").hidden = mode !== "once";
        $("weekday-field").hidden = mode !== "weekdays";
        $("multiple-dates-field").hidden = mode !== "dates";
        $("schedule-date-picker").disabled = mode !== "once";
        document.querySelectorAll('[name="weekday"]').forEach(input => input.disabled = mode !== "weekdays");
        $("schedule-dates-picker").disabled = mode !== "dates";
        $("add-schedule-date").disabled = mode !== "dates";
        $("clear-schedule-dates").disabled = mode !== "dates";
        const skip = skipHolidaysVisible();
        $("skip-holidays-field").hidden = !skip;
        $("skip-holidays-hint").hidden = !skip;
        $("schedule-skip-holidays").disabled = !skip;
        $("clear-schedule-date").hidden = !$("schedule-date-picker").value;
        const hint = {every_day: "repeat_every_day_hint", workday_only: "repeat_workday_hint", holiday_only: "repeat_holiday_hint"}[mode];
        $("repeat-mode-hint").textContent = hint ? t(hint) : "";
        const errorKey = repeatErrorKey();
        $("repeat-error").textContent = errorKey ? t(errorKey) : "";
        $("repeat-summary").textContent = repeatSummary();
    }
    function renderScheduleTargetGroupStatus() {
        $("schedule-target-group-status").textContent = scheduleTargetGroupIds.size ?
            format("target_groups_selected", {count: scheduleTargetGroupIds.size}) : "";
    }
    function renderScheduleTargetStatus() {
        $("schedule-target-status").textContent = scheduleTargetIds.size ?
            format("target_devices_selected", {count: scheduleTargetIds.size}) : "";
    }
    function renderScheduleTargets(force = false) {
        const list = $("schedule-target-list"), groupList = $("schedule-target-groups");
        if (!list || !groupList) return;
        const groups = assignments ? assignments.groups() || [] : [];
        const authorized = devices.filter(device => device.can_revoke !== false);
        const signature = groups.map(group => group.id + ":" + (group.name || "")).join("|") + "||" +
            authorized.map(device => device.id + ":" + (device.name || "") + ":" + (device.group_name || "")).join("|");
        if (!force && signature === scheduleTargetDeviceSignature && list.children.length && groupList.children.length) {
            renderScheduleTargetGroupStatus();
            renderScheduleTargetStatus();
            return;
        }
        scheduleTargetDeviceSignature = signature;

        groupList.replaceChildren();
        const knownGroups = new Set(groups.map(group => group.id));
        groups.forEach(group => {
            const label = node("label", undefined, "check group-choice");
            const input = node("input");
            input.type = "checkbox";
            input.value = group.id;
            input.checked = scheduleTargetGroupIds.has(group.id);
            input.addEventListener("change", () => {
                if (input.checked) scheduleTargetGroupIds.add(group.id);
                else scheduleTargetGroupIds.delete(group.id);
                renderScheduleTargetGroupStatus();
            });
            label.append(input, node("span", group.name || group.id));
            groupList.append(label);
        });
        scheduleTargetGroupIds.forEach(id => {
            if (knownGroups.has(id)) return;
            const label = node("label", undefined, "check group-choice");
            const input = node("input");
            input.type = "checkbox";
            input.value = id;
            input.checked = true;
            input.addEventListener("change", () => {
                if (!input.checked) scheduleTargetGroupIds.delete(id);
                renderScheduleTargetGroupStatus();
            });
            label.append(input, node("span", format("target_groups_missing", {id})));
            groupList.append(label);
        });
        if (!groupList.children.length) groupList.append(node("p", t("target_groups_empty"), "help"));

        list.replaceChildren();
        const known = new Set(authorized.map(device => device.id));
        authorized.forEach(device => {
            const label = node("label", undefined, "check group-choice");
            const input = node("input");
            input.type = "checkbox";
            input.value = device.id;
            input.checked = scheduleTargetIds.has(device.id);
            input.addEventListener("change", () => {
                if (input.checked) scheduleTargetIds.add(device.id);
                else scheduleTargetIds.delete(device.id);
                renderScheduleTargetStatus();
            });
            label.append(input, node("span", (device.name || device.id) +
                (device.group_name ? " · " + device.group_name : "")));
            list.append(label);
        });
        scheduleTargetIds.forEach(id => {
            if (known.has(id)) return;
            const label = node("label", undefined, "check group-choice");
            const input = node("input");
            input.type = "checkbox";
            input.value = id;
            input.checked = true;
            input.addEventListener("change", () => {
                if (!input.checked) scheduleTargetIds.delete(id);
                renderScheduleTargetStatus();
            });
            label.append(input, node("span", format("target_devices_missing", {id})));
            list.append(label);
        });
        if (!list.children.length) list.append(node("p", t("target_devices_empty"), "help"));
        renderScheduleTargetGroupStatus();
        renderScheduleTargetStatus();
    }
    function fail(key, field) {
        const error = new Error(t(key));
        error.field = field;
        return error;
    }
    function clearFormErrors() {
        ["form-error", "repeat-error", "calendar-source-error", "schedule-offset-error", "schedule-time-error"]
            .forEach(id => { $(id).textContent = ""; });
    }
    function showFormError(error) {
        clearFormErrors();
        const message = error.message === "Occurrence changed; preview again" ? t("pause_stale") : error.message || t("request_failed");
        const target = error.field === "repeat" ? "repeat-error" : error.field === "calendar" ? "calendar-source-error" :
            error.field === "offset" ? "schedule-offset-error" : error.field === "time" ? "schedule-time-error" : "form-error";
        $(target).textContent = message;
    }
    function selectedCalendarSources() {
        return Array.from(document.querySelectorAll('[name="calendar-source"]:checked'), input => input.value);
    }
    function renderCalendarSources(selected) {
        const choices = calendarSources.map(source => source.id);
        selected.forEach(id => { if (!choices.includes(id)) choices.push(id); });
        const list = $("schedule-calendar-sources");
        list.replaceChildren();
        choices.forEach(id => {
            const label = node("label", undefined, "check");
            const input = node("input");
            input.type = "checkbox";
            input.name = "calendar-source";
            input.value = id;
            input.checked = selected.includes(id);
            input.addEventListener("change", () => {
                $("calendar-source-error").textContent = "";
                loadCalendarTargets();
            });
            label.append(input, node("span", sourceName(id)));
            list.append(label);
        });
    }
    const calendarKey = item => JSON.stringify([item.source_id, item.uid, item.recurrence_id || ""]);
    function renderCalendarTargets(failed = false, ready = true) {
        const scope = $("schedule-calendar-scope").value, select = $("schedule-calendar-target");
        const choose = node("option", t("calendar_target_choose"));
        choose.value = "";
        select.replaceChildren(choose);
        const seen = new Set();
        let found = false, allDayTarget = false, selectedTime = "";
        calendarEvents.forEach(event => {
            if (calendarTarget && event.all_day && $("schedule-calendar-mode").value === "event" &&
                calendarKey(Object.assign({}, event, {recurrence_id: scope === "series" ? "" : event.recurrence_id})) === calendarKey(calendarTarget)) allDayTarget = true;
            if (scope === "series" && !event.recurring || $("schedule-calendar-mode").value === "event" && event.all_day) return;
            const target = {source_id: event.source_id, uid: event.uid, scope,
                recurrence_id: scope === "series" ? "" : event.recurrence_id || "", title: (event.text || t("calendar_untitled")).slice(0, 500)};
            const key = calendarKey(target);
            if (seen.has(key)) return;
            seen.add(key);
            const time = event.all_day ? new Date(event.starts_at).toLocaleDateString(document.documentElement.lang, {timeZone: "Asia/Taipei"}) + " " + t("calendar_all_day") : eventTime(new Date(event.starts_at).toISOString());
            const option = node("option", target.title + " · " + sourceName(event.source_id) + " · " + time);
            option.value = key;
            select.append(option);
            if (calendarTarget && calendarKey(calendarTarget) === key) { calendarTarget = target; found = true; selectedTime = time; }
        });
        const missingText = t(allDayTarget ? "calendar_target_all_day" : "calendar_target_missing");
        if (calendarTarget && !found) {
            const missing = node("option", (calendarTarget.title || t("calendar_untitled")) + (ready ? " · " + missingText : ""));
            missing.value = calendarKey(calendarTarget);
            select.append(missing);
        }
        select.value = calendarTarget ? calendarKey(calendarTarget) : "";
        $("calendar-target-status").textContent = failed ? t("calendar_target_failed") : !ready ? "" :
            calendarTarget && !found ? missingText : !seen.size ? t("calendar_target_empty") : selectedTime;
    }
    async function loadCalendarTargets() {
        const request = ++calendarRequest, sources = selectedCalendarSources();
        const linked = $("schedule-calendar-mode").value !== "none";
        const active = linked && $("schedule-calendar-scope").value !== "all";
        $("calendar-target-field").hidden = !active;
        $("schedule-calendar-target").disabled = !active;
        $("schedule-calendar-target").required = active;
        if (!linked) { $("calendar-source-error").textContent = ""; return; }
        if (!sources.length) {
            $("calendar-source-error").textContent = t("select_calendar_source");
            return;
        }
        $("calendar-source-error").textContent = "";
        if (!active) return;
        if (calendarTarget && !sources.includes(calendarTarget.source_id)) calendarTarget = null;
        calendarEvents = calendarEvents.filter(event => sources.includes(event.source_id));
        renderCalendarTargets(false, false);
        try {
            const data = await api("/calendar-events?" + sources.map(id => "source_id=" + encodeURIComponent(id)).join("&"));
            if (request !== calendarRequest || $("editor").hidden) return;
            calendarEvents = data.events;
            renderCalendarTargets();
            queuePreview();
        } catch (error) {
            if (request === calendarRequest && !$("editor").hidden) renderCalendarTargets(true, false);
        }
    }
    function setCalendarMode() {
        const mode = $("schedule-calendar-mode").value;
        $("calendar-source-field").hidden = mode === "none";
        $("schedule-offset-field").hidden = mode !== "event";
        $("schedule-offset").disabled = mode !== "event";
        $("schedule-offset").required = mode === "event";
        $("schedule-time-field").hidden = mode === "event";
        $("schedule-time").required = mode !== "event";
        $("schedule-time").disabled = mode === "event";
        $("calendar-mode-hint").textContent = mode === "event" ? t("calendar_event_hint") :
            mode === "day" ? t("calendar_day_hint") : t("calendar_none_hint");
        $("schedule-offset-error").textContent = "";
        $("schedule-time-error").textContent = "";
        $("schedule-repeat-section").hidden = mode !== "none";
        $("repeat-error").textContent = "";
        if (mode === "none") $("calendar-source-error").textContent = "";
        renderRepeat();
        loadCalendarTargets();
        refreshTimeInputs();
    }
    function selectScheduleSound(sound) {
        const missing = soundField.querySelector("[data-ringtone-missing]");
        if (missing) missing.remove();
        if (isRingtone(sound) && !ringtoneNames.has(sound)) {
            const option = node("option", t("custom_sound_missing"));
            option.value = sound;
            option.setAttribute("data-ringtone-missing", "");
            option.setAttribute("data-schedule-i18n", "custom_sound_missing");
            soundField.append(option);
        }
        soundField.value = sound;
    }
    function updateRingtoneOptions(rows) {
        if (!Array.isArray(rows)) return;
        const entries = rows.filter(row => row && isRingtone(row.id) && typeof row.name === "string")
            .map(row => [row.id, row.name]);
        if (JSON.stringify(entries) === JSON.stringify(Array.from(ringtoneNames))) return;
        ringtoneNames = new Map(entries);
        const current = soundField.value;
        soundField.querySelectorAll("[data-ringtone]").forEach(option => option.remove());
        ringtoneNames.forEach((name, id) => {
            const option = node("option", name);
            option.value = id;
            option.setAttribute("data-ringtone", "");
            soundField.append(option);
        });
        selectScheduleSound(current);
    }
    function edit(schedule) {
        stopSoundPreview();
        $("schedule-form").reset();
        editorPausedUntil = null;
        previewTime = null;
        previewDraft = null;
        $("editor-next").textContent = "";
        $("editor-countdown").textContent = "";
        if (!schedule) $("schedule-time").value = "07:30";
        ["form-error", "repeat-error", "calendar-source-error", "schedule-offset-error", "schedule-time-error"]
            .forEach(id => { $(id).textContent = ""; });
        $("schedule-date-picker").value = "";
        $("schedule-dates").value = "";
        document.querySelectorAll('[name="weekday"]').forEach(input => input.checked = false);
        $("schedule-repeat-mode").value = "once";
        renderDateList();
        scheduleTargetIds = new Set(schedule && schedule.targets ? schedule.targets.device_ids : []);
        scheduleTargetGroupIds = new Set(schedule && schedule.targets ? schedule.targets.group_ids : []);
        scheduleTargetDeviceSignature = "";
        renderScheduleTargets(true);
        $("schedule-id").value = schedule ? schedule.id : "";
        soundEdited = false;
        selectScheduleSound(schedule ? (schedule.custom_sound || schedule.browser_sound || "bell") : defaultAlarmSound);
        $("schedule-volume").value = String(schedule && schedule.browser_volume != null ? schedule.browser_volume : 100);
        $("schedule-volume-value").textContent = $("schedule-volume").value + "%";
        $("schedule-advanced").open = false;
        $("schedule-ring-duration").value = String(schedule?.ring_duration_minutes ?? $("schedule-ring-duration").defaultValue);
        const link = schedule && schedule.calendar_link;
        $("schedule-skip-holidays").checked = !!(schedule && !link && schedule.skip_holidays);
        calendarEvents = [];
        calendarTarget = link && link.target ? Object.assign({}, link.target) : null;
        $("schedule-calendar-scope").value = calendarTarget ? calendarTarget.scope : "all";
        $("schedule-calendar-mode").value = link ? link.mode : "none";
        $("schedule-offset").value = link ? String(link.offset_minutes || 0) : "0";
        renderCalendarSources(link ? link.source_ids : []);
        $(editorPanel + "-panel").classList.toggle("is-editing", false);
        editorPanel = "alarms";
        $(editorPanel + "-panel").append($("editor"));
        $(editorPanel + "-panel").classList.toggle("is-editing", true);
        $("editor-title").textContent = t(schedule ? "edit_alarm" : "add_alarm");
        if (schedule) {
            ["name", "time"].forEach(key => $("schedule-" + key).value = schedule[key]);
            $("schedule-enabled").checked = schedule.enabled;
            if (!link) {
                const rule = schedule.rule;
                let mode = "every_day";
                if (rule.weekdays) {
                    document.querySelectorAll('[name="weekday"]').forEach(input => input.checked = rule.weekdays.includes(Number(input.value)));
                    mode = rule.weekdays.length === 7 ? "every_day" : "weekdays";
                } else if (rule.workday_only) mode = "workday_only";
                else if (rule.holiday_only) mode = "holiday_only";
                else if (rule.dates) {
                    if (rule.dates.length === 1) {
                        mode = "once";
                        $("schedule-date-picker").value = rule.dates[0];
                    } else {
                        mode = "dates";
                        setDateValues(rule.dates);
                    }
                }
                $("schedule-repeat-mode").value = mode;
            }
        }
        if (!link && repeatMode() === "every_day") document.querySelectorAll('[name="weekday"]').forEach(input => input.checked = true);
        $("editor").hidden = false;
        renderAssignments();
        setCalendarMode();
        renderEditorActions();
        renderEditorTime();
        queuePreview();
        $("editor").scrollIntoView({block: "start"});
        const focusTarget = $("schedule-time-field").hidden ? $("schedule-calendar-mode") : ($("schedule-time-hour") || $("schedule-name"));
        focusTarget.focus({preventScroll: true});
    }
    $("add-schedule").addEventListener("click", () => edit(null));
    $("schedule-ring-duration").addEventListener("invalid", () => { $("schedule-advanced").open = true; });
    $("schedule-advanced").addEventListener("toggle", function () {
        if (this.open && this.getBoundingClientRect().bottom > document.querySelector(".schedule-editor-footer").getBoundingClientRect().top) {
            this.scrollIntoView({block: "center"});
        }
    });
    $("cancel-edit").addEventListener("click", closeEditor);
    $("schedule-repeat-mode").addEventListener("change", () => {
        $("repeat-error").textContent = "";
        renderRepeat();
        queuePreview();
    });
    function setWeekdays() {
        $("repeat-error").textContent = "";
        renderRepeat();
        queuePreview();
    }
    document.querySelectorAll('[name="weekday"]').forEach(input => input.addEventListener("change", setWeekdays));
    $("select-every-day").addEventListener("click", () => {
        document.querySelectorAll('[name="weekday"]').forEach(input => input.checked = true);
        setWeekdays();
        document.querySelectorAll('[name="weekday"]')[0].focus();
    });
    $("clear-weekdays").addEventListener("click", () => {
        document.querySelectorAll('[name="weekday"]').forEach(input => input.checked = false);
        setWeekdays();
        document.querySelectorAll('[name="weekday"]')[0].focus();
    });
    $("schedule-date-picker").addEventListener("change", () => {
        $("repeat-error").textContent = "";
        renderRepeat();
        queuePreview();
    });
    $("clear-schedule-date").addEventListener("click", () => {
        $("schedule-date-picker").value = "";
        $("repeat-error").textContent = "";
        renderRepeat();
        queuePreview();
    });
    $("schedule-dates-picker").addEventListener("change", () => { $("repeat-error").textContent = ""; });
    $("add-schedule-date").addEventListener("click", () => {
        const value = $("schedule-dates-picker").value;
        if (!validDate(value)) { $("repeat-error").textContent = t("select_date"); return; }
        setDateValues([...dateValues(), value]);
        $("schedule-dates-picker").value = "";
        $("repeat-error").textContent = "";
        renderRepeat();
        queuePreview();
    });
    $("clear-schedule-dates").addEventListener("click", () => {
        setDateValues([]);
        $("repeat-error").textContent = "";
        renderRepeat();
        queuePreview();
    });
    $("schedule-skip-holidays").addEventListener("change", () => {
        renderRepeat();
        queuePreview();
    });
    ["input", "change"].forEach(event => $("schedule-time").addEventListener(event, () => {
        $("schedule-time-error").textContent = "";
        renderRepeat();
    }));
    $("schedule-offset").addEventListener("input", () => {
        $("schedule-offset-error").textContent = "";
        renderRepeat();
    });
    $("schedule-calendar-mode").addEventListener("change", () => {
        $("calendar-source-error").textContent = "";
        setCalendarMode();
        queuePreview();
    });
    $("schedule-calendar-scope").addEventListener("change", () => {
        calendarTarget = null;
        $("calendar-source-error").textContent = "";
        loadCalendarTargets();
    });
    $("schedule-calendar-target").addEventListener("change", function () {
        const scope = $("schedule-calendar-scope").value;
        const event = calendarEvents.find(item => calendarKey(Object.assign({}, item, {recurrence_id: scope === "series" ? "" : item.recurrence_id})) === this.value);
        if (event) calendarTarget = {source_id: event.source_id, uid: event.uid, scope,
            recurrence_id: scope === "series" ? "" : event.recurrence_id || "", title: (event.text || t("calendar_untitled")).slice(0, 500)};
        else if (!this.value) calendarTarget = null;
        $("calendar-source-error").textContent = "";
        renderCalendarTargets();
    });
    $("refresh-calendar-targets").addEventListener("click", () => {
        $("calendar-source-error").textContent = "";
        loadCalendarTargets();
    });
    ["input", "change"].forEach(event => $("schedule-form").addEventListener(event, queuePreview));
    $("schedule-volume").addEventListener("input", function () {
        $("schedule-volume-value").textContent = this.value + "%";
        if (Number(this.value) === 0) stopSoundPreview();
        else if (soundPreview && window.AlarmAudio) window.AlarmAudio.setBuiltInVolume(Number(this.value));
    });
    function stopSoundPreview() {
        const previous = soundPreview;
        soundPreview = null;
        if (previous && previous.cancel) previous.cancel();
        if (window.AlarmAudio) window.AlarmAudio.stop();
        $("preview-sound").setAttribute("aria-pressed", "false");
    }
    soundField.addEventListener("change", () => { soundEdited = true; stopSoundPreview(); });
    window.addEventListener("hashchange", stopSoundPreview);
    window.addEventListener("pagehide", stopSoundPreview);
    document.addEventListener("visibilitychange", () => { if (document.hidden) stopSoundPreview(); });
    $("preview-sound").addEventListener("click", function () {
        const wasPlaying = !!soundPreview;
        stopSoundPreview();
        if (wasPlaying) return;
        const sound = soundField.value;
        const volume = Number($("schedule-volume").value);
        if (sound === "silent" || volume === 0) { notice(t("sound_silent")); return; }
        const audio = window.AlarmAudio, custom = isRingtone(sound);
        const loop = audio && audio.isBuiltInClip(sound);
        const unlocked = audio && audio.unlock(custom ? "silent" : sound, volume, () => {
            stopSoundPreview();
            notice(t("audio_unavailable"), true);
        });
        if (!custom || !unlocked) {
            if (unlocked) {
                this.setAttribute("aria-pressed", "true");
                soundPreview = {};
                if (!loop) {
                    const timer = setTimeout(stopSoundPreview, audio.duration(sound));
                    soundPreview.cancel = () => clearTimeout(timer);
                }
            }
            notice(t(unlocked ? (loop ? "sound_preview_looping" : "sound_previewed") :
                custom ? "ringtone_preview_unavailable" : "audio_unavailable"), !unlocked);
            return;
        }
        this.setAttribute("aria-pressed", "true");
        const preview = {};
        soundPreview = preview;
        notice(t("loading"));
        preview.cancel = audio.loadRingtone(sound, "management", buffer => {
            const played = audio.playRingtone(buffer, Number($("schedule-volume").value), stopSoundPreview);
            if (!played) stopSoundPreview();
            notice(t(played ? "sound_previewed" : "ringtone_preview_unavailable"), !played);
        }, () => soundPreview === preview);
    });
    function scheduleData() {
        const id = $("schedule-id").value, mode = repeatMode();
        const calendarMode = $("schedule-calendar-mode").value, linked = calendarMode !== "none";
        let rule = {};
        if (!linked) {
            const errorKey = repeatErrorKey();
            if (errorKey) throw fail(errorKey, "repeat");
            if (mode === "weekdays") {
                rule = {weekdays: selectedWeekdays().sort((a, b) => a - b)};
            } else if (mode === "workday_only") {
                rule = {workday_only: true};
            } else if (mode === "holiday_only") {
                rule = {holiday_only: true};
            } else if (mode === "dates") {
                rule = {dates: dateValues().sort()};
            }
        }
        const data = {
            rule: rule,
            enabled: $("schedule-enabled").checked || !!editorPausedUntil,
            skip_holidays: !linked && skipHolidaysVisible() && $("schedule-skip-holidays").checked
        };
        if (editorPausedUntil && $("schedule-enabled").checked) {
            const schedule = schedules.find(item => item.id === id);
            data.skipped_occurrences = schedule.skipped_occurrences.filter(value => Date.parse(value) < serverNow());
        }
        ["name", "time"].forEach(key => data[key] = $("schedule-" + key).value);
        data.type = "alarm";
        data.name = data.name.trim() || t("alarm");
        const customSound = isRingtone(soundField.value) ? soundField.value : null;
        if (customSound || schedules.some(schedule => schedule.id === id && schedule.custom_sound)) data.custom_sound = customSound;
        data.browser_sound = customSound ? "bell" : soundField.value;
        data.browser_volume = Number($("schedule-volume").value);
        if ($("schedule-ring-duration").value !== $("schedule-ring-duration").defaultValue ||
                schedules.some(schedule => schedule.id === id && schedule.ring_duration_minutes !== undefined)) {
            data.ring_duration_minutes = Number($("schedule-ring-duration").value);
        }
        const targetDeviceIds = Array.from(scheduleTargetIds).sort();
        const targetGroupIds = Array.from(scheduleTargetGroupIds).sort();
        if (targetDeviceIds.length || targetGroupIds.length) {
            data.targets = {group_ids: targetGroupIds, device_ids: targetDeviceIds};
        } else if (schedules.some(schedule => schedule.id === id && schedule.targets)) {
            data.targets = null;
        }
        if (calendarMode === "event" && !data.time) data.time = "07:30";
        if (calendarMode !== "event" && (!/^([01]\d|2[0-3]):[0-5]\d$/.test(data.time) || ($("schedule-time")._clockTimeControl || {}).invalid)) throw fail("select_time", "time");
        if (!linked && mode === "once") {
            const chosen = $("schedule-date-picker").value;
            if (chosen) {
                data.rule = {dates: [chosen]};
            } else {
                const now = serverNow();
                if (now === null) throw fail("preview_failed", "repeat");
                const today = new Date(now + 8 * 3600000).toISOString().slice(0, 10);
                const target = Date.parse(today + "T" + data.time + ":00+08:00");
                data.rule = {dates: [new Date(target + 8 * 3600000 + (target < now ? 86400000 : 0)).toISOString().slice(0, 10)]};
            }
        }
        if (linked) {
            data.rule = {};
            data.skip_holidays = false;
            const sourceIds = selectedCalendarSources();
            if (!sourceIds.length || sourceIds.some(id => !calendarSources.some(source => source.id === id))) throw fail("select_calendar_source", "calendar");
            if (calendarMode === "event" && !/^\d+$/.test($("schedule-offset").value)) throw fail("calendar_offset_error", "offset");
            const offset = calendarMode === "event" ? Number($("schedule-offset").value) : 0;
            if (!Number.isInteger(offset) || offset < 0 || offset > 1440) throw fail("calendar_offset_error", "offset");
            data.calendar_link = {mode: calendarMode, source_ids: sourceIds, offset_minutes: offset};
            if ($("schedule-calendar-scope").value !== "all") {
                if (!calendarTarget || !sourceIds.includes(calendarTarget.source_id)) throw fail("calendar_target_required", "calendar");
                data.calendar_link.target = Object.assign({}, calendarTarget);
            }
        } else if (id && schedules.some(schedule => schedule.id === id && schedule.calendar_link)) {
            data.calendar_link = null;
        }
        return data;
    }
    async function saveEditor(skipNext = false) {
        if (saving) return;
        const button = $("schedule-form").querySelector('[type="submit"]');
        clearFormErrors();
        saving = true;
        button.disabled = true;
        try {
            const id = $("schedule-id").value, data = scheduleData();
            const previous = schedules.find(schedule => schedule.id === id);
            if (skipNext) {
                if (previous && pendingSkip(Object.assign({}, previous, data))) throw new Error(t("pause_pending"));
                if (!id || !$("schedule-enabled").checked || !previewTime) return;
                data.skip_next = previewTime;
            }
            renderEditorActions();
            if (previous && previous.enabled && !data.enabled && isRecurringAlarm(data)) {
                const choice = await choosePause(previous, data);
                if (!choice) return;
                if (choice.skip) { data.enabled = true; data.skip_next = choice.skip; }
            }
            // The effective bell may be a temporary fallback for a newer sound.
            if (!soundEdited && previous && previous.browser_sound === data.browser_sound &&
                    !previous.custom_sound && !data.custom_sound) delete data.browser_sound;
            const saved = await api("/schedules" + (id ? "/" + encodeURIComponent(id) : ""), json(id ? "PUT" : "POST", data));
            if (skipNext) editorPausedUntil = null;
            acceptScheduleChange(saved.id, saved);
            if (skipNext) queuePreview();
            else closeEditor();
            notice(t("saved"));
            try {
                await loadSchedules();
                const latest = schedules.find(schedule => schedule.id === saved.id);
                if (data.skip_next) notice(latest && latest.next_occurrence && isRecurringAlarm(data) ? resumeMessage(data.skip_next) : format("skipped", {datetime: eventTime(data.skip_next)}));
                else notice(latest && latest.next_occurrence ? format("saved_next", {duration: remainingTime(latest.next_occurrence)}) : t("saved") + " · " + t(data.enabled ? "none" : "disabled"));
            } catch (error) { notice(t("saved") + " · " + t("preview_failed")); }
        } catch (error) { showFormError(error); }
        finally { saving = false; button.disabled = false; renderEditorActions(); }
    }
    $("schedule-form").addEventListener("submit", function (event) {
        event.preventDefault();
        return saveEditor();
    });
    async function loadDevices() {
        const request = ++deviceRequest;
        const identity = loadOperatingDevice();
        let data;
        try { data = await api("/devices"); }
        catch (error) {
            if (request === deviceRequest) {
                deviceDataStale = true;
                renderDevices();
            }
            throw error;
        }
        if (request !== deviceRequest) return;
        devices = data.devices;
        deviceHistory = data.unpaired || [];
        deviceDataStale = false;
        renderDevices();
        if (!$("editor").hidden) renderScheduleTargets();
        identity.then(result => {
            if (request !== deviceRequest) return;
            const changed = operatingDevice?.device_id !== result?.device_id || operatingDevice?.group_id !== result?.group_id;
            operatingDevice = result;
            if (changed && deviceRoute()) renderDevices();
        });
        if (deviceContent && devices.some(device => device.content_settings)) deviceContent.refreshCatalog();
    }
    function renderDeviceRefreshStatus() {
        $("device-refresh-status").textContent = deviceDataStale ? t("device_data_stale") : "";
        $("device-refresh-status").className = deviceDataStale ? "error" : "help";
    }
    async function loadOperatingDevice() {
        try {
            const route = '/api/v2/device/identity';
            const response = await fetch(window.webclockUrl ? window.webclockUrl(route) : route,
                {cache: 'no-store', credentials: 'same-origin'});
            if (!response.ok) return null;
            const result = await response.json();
            return result.status === 'active' && result.identity &&
                typeof result.identity.device_id === 'string' && result.identity.device_id &&
                (result.identity.group_id === null || typeof result.identity.group_id === 'string' && result.identity.group_id)
                ? result.identity : null;
        } catch (error) { return null; }
    }
    function deviceRoute() {
        return window.location.hash.match(/^#devices\/([A-Za-z0-9_-]{1,64})(?:\/(display|content|local-alarms))?$/);
    }
    function capabilityText(capabilities) {
        if (!capabilities) return t("unknown");
        return capabilityFields.map(key => t("capability_" + key) + ": " +
            (Object.prototype.hasOwnProperty.call(capabilities, key) ? t(capabilities[key] ? "yes" : "no") : t("unknown"))).join(" · ");
    }
    function manageableDevice(device) {
        return device.can_revoke === true && !device.rejoin_required &&
            ["active", "disabled"].includes(device.authorization_status);
    }
    function deviceBusy(id) {
        return deviceAuthorizationSaving.has(id) || !!(deviceSettings && deviceSettings.busy(id)) || !!(deviceContent && deviceContent.busy(id));
    }
    async function updateDeviceAuthorization(device, change) {
        const current = devices.find(item => item.id === device.id);
        if (!current || !manageableDevice(current) || deviceBusy(device.id) ||
                deviceNamesSaving.has(device.id) || deviceRevoking.has(device.id)) return;
        if (change.group_id !== undefined) {
            const groups = assignments && assignments.groups ? assignments.groups() : null;
            if (current.group_id === change.group_id ||
                    (change.group_id !== null && !groups?.some(group => group.id === change.group_id && group.enabled === true))) return;
        }
        deviceAuthorizationSaving.add(device.id); deviceAuthorizationMessages.set(device.id, "loading");
        ++deviceRequest; renderDevices();
        try {
            const result = await api("/devices/" + encodeURIComponent(device.id) + "/authorization", json("PATCH", change));
            const updated = result.device;
            if (!updated || updated.id !== device.id || !Number.isInteger(updated.assignment_revision)) throw new Error("Invalid authorization response");
            ++deviceRequest;
            devices = devices.map(item => {
                if (item.id !== device.id || item.assignment_revision > updated.assignment_revision) return item;
                const next = Object.assign({}, item);
                ["group_id", "group_name", "group_enabled", "enabled", "authorization_status", "assignment_revision", "rejoin_required"].forEach(key => { next[key] = updated[key]; });
                if (result.display_settings) next.display_settings = result.display_settings;
                if (result.content_settings) next.content_settings = result.content_settings;
                return next;
            });
            if (change.group_id !== undefined && deviceGroupDrafts.get(device.id) === change.group_id) deviceGroupDrafts.delete(device.id);
            deviceAuthorizationMessages.set(device.id, "saved");
            if (window.WebClockGroups && window.WebClockGroups.refresh) window.WebClockGroups.refresh();
        } catch (error) {
            deviceAuthorizationMessages.set(device.id, "device_authorization_failed");
        } finally {
            ++deviceRequest; deviceAuthorizationSaving.delete(device.id); renderDevices();
        }
    }
    async function revokeDevice(device) {
        if (deviceRevoking.has(device.id) || deviceNamesSaving.has(device.id) || deviceBusy(device.id) ||
                !devices.some(item => item.id === device.id && item.can_revoke === true) ||
                !window.confirm(format("device_revoke_confirm", {name: device.name || device.id}))) return;
        deviceRevoking.add(device.id);
        ++deviceRequest;
        renderDevices();
        try {
            const result = await api("/devices/" + encodeURIComponent(device.id) + "/unpair", {method: "POST"});
            if (result.status !== "unpaired") throw new Error(t("request_failed"));
            ++deviceRequest;
            devices = devices.filter(item => item.id !== device.id);
            deviceNameDrafts.delete(device.id);
            if (deviceSettings) deviceSettings.forget(device.id);
            if (deviceContent) deviceContent.forget(device.id);
            deviceGroupDrafts.delete(device.id); deviceAuthorizationMessages.delete(device.id);
            renderDevices();
            if (window.WebClockGroups) window.WebClockGroups.memberRemoved(device.id);
            if (deviceRoute()?.[1] === device.id) window.location.hash = "device-history";
            notice(t("device_revoked"), false, 5000);
            try { await loadDevices(); }
            catch (error) { notice(t("device_revoked") + " · " + t("device_data_stale"), true); }
        } finally {
            deviceRevoking.delete(device.id);
            renderDevices();
        }
    }
    function renderDevices() {
        renderDeviceRefreshStatus();
        const list = $("device-list"), sharedList = $("shared-key-device-list"), recordsList = $("legacy-device-list");
        const active = document.activeElement;
        const activeDevice = active && active.getAttribute ? active.getAttribute("data-device-name") : null;
        const activeControl = active && active.getAttribute ? active.getAttribute("data-device-control") : null;
        const selectionStart = active && typeof active.selectionStart === "number" ? active.selectionStart : null;
        const selectionEnd = active && typeof active.selectionEnd === "number" ? active.selectionEnd : null;
        let refocus = null, sharedCount = 0, recordsCount = 0;
        function control(element, key) {
            element.setAttribute("data-device-control", key);
            if (activeControl === key) refocus = element;
            return element;
        }
        const route = deviceRoute();
        const page = $("device-page"), overview = $("devices-overview");
        page.hidden = !route;
        overview.hidden = !!route;
        const history = $("device-history-list");
        if (!route) {
            list.replaceChildren(); sharedList.replaceChildren(); recordsList.replaceChildren(); history.replaceChildren();
            deviceHistory.forEach(device => {
                const row = node("li", undefined, "panel device-row");
                const receipt = device.acknowledged ? "device_history_acknowledged" :
                    device.notification_available === false ? "device_history_unavailable" : "device_history_waiting";
                const erase = control(action(t("device_history_delete"), async () => {
                    if (deviceHistoryDeleting.has(device.id) || !window.confirm(format("device_history_delete_confirm", {name: device.name}))) return;
                    deviceHistoryDeleting.add(device.id);
                    erase.disabled = true;
                    try {
                        const result = await api("/devices/unpaired/" + encodeURIComponent(device.id), {method: "DELETE"});
                        if (result.status !== "deleted") throw new Error(t("request_failed"));
                        ++deviceRequest;
                        deviceHistory = deviceHistory.filter(item => item.id !== device.id);
                        renderDevices();
                        $("devices-tab-history").focus();
                        notice(t("device_history_deleted"), false, 4500);
                    } finally {
                        deviceHistoryDeleting.delete(device.id);
                        renderDevices();
                    }
                }, "danger"), "delete-history-" + device.id);
                erase.disabled = deviceHistoryDeleting.has(device.id);
                const actions = node("div", undefined, "device-history-actions");
                actions.append(node("span", t(receipt), "badge"), erase);
                row.append(node("strong", device.name), node("span", device.group_name),
                    node("span", eventTime(device.at), "help"),
                    node("span", t(device.source === "server" ? "device_history_server" : "device_history_device"), "help"),
                    actions);
                history.append(row);
            });
            if (!deviceHistory.length) history.append(node("li", t("device_history_empty"), "empty"));
        }
        const shown = route ? devices.filter(device => device.id === route[1]) : devices;
        const section = route && (route[2] || "info");
        const showLocalAlarms = device => !!(deviceLocalAlarms && manageableDevice(device) && device.local_alarms_available);
        const alarmDevice = section === "local-alarms" && shown.find(showLocalAlarms);
        if (!alarmDevice || !alarmDevice.enabled || !alarmDevice.group_enabled || deviceDataStale) deviceLocalAlarms?.leave();
        const body = node("div", undefined, "device-page-body");
        const back = node("a", t("device_back"), "device-back");
        back.href = "#devices";
        const title = node("h1", shown[0]?.name || (route ? t("device_target_unavailable") : ""));
        title.id = "device-page-title";
        title.tabIndex = -1;
        if (route && !shown.length) page.replaceChildren(back, title);
        shown.forEach(device => {
            const status = device.status || device;
            const connection = typeof device.online === "boolean" ? (device.online ? "online" : "offline") : "unknown";
            const badge = node("span", t(connection), "badge" + (device.online ? "" : " offline"));
            const seen = device.last_seen ? eventTime(device.last_seen) : t("unknown");
            const destination = "#devices/" + encodeURIComponent(device.id);
            if (!route) {
                const row = node("li", undefined, "panel device-row");
                const name = node("strong", device.name || device.id);
                const link = control(node("a", t("device_manage"), "button"), "open-" + device.id);
                link.href = destination;
                link.setAttribute("aria-label", t("device_manage") + " · " + (device.name || device.id));
                const summary = node("span", device.reported === false ? t("device_not_reported") : t("last_seen") + " · " + seen, "help");
                if (device.can_revoke === false && !device.used_shared_key)
                    summary.append(node("small", t(device.used_shared_key === false ? "device_key_not_required" : "device_connection_unconfirmed")));
                const sync = device.sync_status?.state;
                if (sync && sync !== "idle") summary.append(node("small", t("sync_" + sync)));
                const groupName = device.group_name || (device.group_id === null ? t("device_no_group") : "—");
                row.append(name, badge, node("span", groupName, "device-row-group"), summary, link);
                if (device.can_revoke === false && device.used_shared_key === true) { sharedList.append(row); sharedCount++; }
                else if (device.can_revoke === false) { recordsList.append(row); recordsCount++; }
                else list.append(row);
                return;
            }
            title.textContent = device.name || device.id;
            const heading = node("div", undefined, "page-heading");
            const titleLine = node("div", undefined, "device-page-title-line");
            titleLine.append(title, badge);
            heading.append(titleLine);
            if (deviceDataStale) heading.append(node("p", t("device_data_stale"), "help"));
            if (operatingDevice && !deviceDataStale) {
                heading.append(node("p", t(operatingDevice.device_id === device.id ? "device_target_same" : "device_target_other"), "help"));
            }
            const nav = node("nav", undefined, "management-tabs device-page-nav");
            nav.setAttribute("aria-label", t("device_manage"));
            const sections = [["info", "device_info"], ["display", "device_display_title"], ["content", "device_content_title"]];
            if (showLocalAlarms(device)) sections.push(["local-alarms", "device_local_alarms_title"]);
            for (const [key, label] of sections.slice(0, manageableDevice(device) ? sections.length : 1)) {
                const link = control(node("a", t(label)), "section-" + key);
                link.href = destination + (key === "info" ? "" : "/" + key);
                if (key === section) link.setAttribute("aria-current", "page");
                nav.append(link);
            }
            if (section === "local-alarms") {
                const editor = alarmDevice && alarmDevice.enabled && alarmDevice.group_enabled && !deviceDataStale
                    ? deviceLocalAlarms.render(device) : node("p", t("local_alarm_unavailable"), "help");
                if (active && editor.contains(active)) refocus = active;
                body.append(editor);
                page.replaceChildren(back, heading, nav, body);
                return;
            }
            if (section !== "info" && manageableDevice(device)) {
                const component = section === "display" ? deviceSettings : deviceContent;
                const other = section === "display" ? deviceContent : deviceSettings;
                const editor = component && component.render(device, deviceAuthorizationSaving.has(device.id) ||
                    deviceRevoking.has(device.id) || !!(other && other.busy(device.id)));
                if (editor) {
                    if (active && editor.contains(active)) refocus = active;
                    body.append(editor);
                }
                page.replaceChildren(back, heading, nav, body);
                return;
            }
            const info = node("section", undefined, "panel device-info");
            info.append(node("h2", t("device_info")));
            body.append(info);
            page.replaceChildren(back, heading, nav, body);
            const facts = node("dl");
            const values = {
                reported_name: device.reported_name, device_type: device.device_type,
                registered_at: device.registered_at ? eventTime(device.registered_at) : null,
                last_seen: device.last_seen ? eventTime(device.last_seen) : null, firmware: status.firmware || device.firmware,
                config_revision: status.config_revision, schedule_revision: status.schedule_revision, holiday_revision: status.holiday_revision
            };
            Object.entries(values).forEach(([key, value]) => {
                const text = value == null ? t("unknown") : String(value);
                const detail = node("dd", key.endsWith("_revision") ? text.slice(0, 12) : text);
                if (key.endsWith("_revision")) detail.title = text;
                facts.append(node("dt", t(key)), detail);
            });
            facts.append(node("dt", t("capabilities")), node("dd", capabilityText(device.capabilities)),
                         node("dt", t("capabilities_reported_at")),
                         node("dd", device.capabilities_reported_at ? eventTime(device.capabilities_reported_at) : t("unknown")));
            info.append(facts);
            const sync = device.sync_status || {state: (device.commands || []).length ? "pending" : "idle"};
            let syncText = t("sync_" + sync.state);
            if (sync.requested_at) syncText += " · " + t("sync_requested_at") + ": " + eventTime(sync.requested_at);
            if (sync.acknowledged_at) syncText += " · " + t("sync_acknowledged_at") + ": " + eventTime(sync.acknowledged_at);
            info.append(node("p", t("sync_status") + ": " + syncText, "meta device-sync-status"));
            if (device.can_revoke === true && device.authorization_status) {
                const authorization = node("div", undefined, "device-authorization-editor");
                authorization.append(node("p", t("device_group") + ": " + (device.group_name || device.group_id || t("device_no_group")), "help"));
                authorization.append(node("p", t("device_access_state") + ": " + t(device.enabled ? "enabled" : "disabled"), "help"));
                if (!manageableDevice(device)) authorization.append(node("p", t("device_rejoin_required"), "help"));
                else {
                    const groups = assignments && assignments.groups ? assignments.groups() : null;
                    const available = (groups || []).filter(group => group.enabled === true);
                    const draftGroup = deviceGroupDrafts.has(device.id) ? deviceGroupDrafts.get(device.id) : device.group_id;
                    const field = node("div", undefined, "device-group-editor"), label = node("label", t("device_group"));
                    const select = control(node("select"), "group:" + device.id);
                    select.setAttribute("data-device-group", device.id); select.setAttribute("aria-label", t("device_group"));
                    const unassigned = node("option", t("device_no_group")); unassigned.value = ""; select.append(unassigned);
                    available.forEach(group => { const option = node("option", group.name); option.value = group.id; select.append(option); });
                    if (draftGroup !== null && !available.some(group => group.id === draftGroup)) {
                        const unavailable = node("option", (draftGroup === device.group_id ? device.group_name || device.group_id : draftGroup) + " · " + t("device_group_unavailable"));
                        unavailable.value = draftGroup; unavailable.disabled = true; select.append(unavailable);
                    }
                    select.value = draftGroup ?? ""; select.disabled = deviceRevoking.has(device.id);
                    select.addEventListener("change", () => { deviceGroupDrafts.set(device.id, select.value || null); deviceAuthorizationMessages.delete(device.id); renderDevices(); });
                    label.append(select);
                    const blocked = deviceBusy(device.id) || deviceNamesSaving.has(device.id) || deviceRevoking.has(device.id);
                    const move = control(action(t("device_move_group"), () => updateDeviceAuthorization(device, {group_id: select.value || null})), "move:" + device.id);
                    move.disabled = blocked || draftGroup === device.group_id || (draftGroup !== null && !available.some(group => group.id === draftGroup));
                    field.append(label, move); authorization.append(field);
                    const toggle = control(action(t(device.enabled ? "device_disable" : "device_resume"), () => updateDeviceAuthorization(device, {enabled: !device.enabled})), "access:" + device.id);
                    toggle.disabled = blocked; authorization.append(toggle);
                    const message = deviceAuthorizationMessages.get(device.id);
                    const pending = deviceGroupDrafts.has(device.id) && deviceGroupDrafts.get(device.id) !== device.group_id;
                    authorization.append(node("p", t(message === "device_authorization_failed" || deviceAuthorizationSaving.has(device.id) ? message : pending ? "device_group_pending" : message || ""),
                        message === "device_authorization_failed" ? "form-error" : "help"));
                }
                info.append(authorization);
            }
            const rename = node("div", undefined, "device-name-editor");
            const label = node("label", t("admin_name"));
            const input = node("input");
            input.value = deviceNameDrafts.has(device.id) ? deviceNameDrafts.get(device.id) : (device.admin_name || device.name || device.id);
            input.maxLength = 100;
            input.disabled = device.reported === false || deviceRevoking.has(device.id);
            input.setAttribute("data-device-name", device.id);
            input.setAttribute("aria-label", t("admin_name"));
            input.addEventListener("input", () => deviceNameDrafts.set(device.id, input.value));
            label.append(input);
            const saveName = action(t("save_name"), async () => {
                if (device.reported === false || deviceNamesSaving.has(device.id) || deviceRevoking.has(device.id) || deviceBusy(device.id)) return;
                const submittedName = input.value;
                deviceNamesSaving.add(device.id);
                ++deviceRequest;
                try {
                    const data = await api("/devices/" + encodeURIComponent(device.id), json("PATCH", {name: submittedName}));
                    ++deviceRequest;
                    devices = devices.map(item => item.id === device.id ? Object.assign({}, item, {
                        name: data.device.name, admin_name: data.device.admin_name
                    }) : item);
                    if (deviceNameDrafts.get(device.id) === submittedName) deviceNameDrafts.delete(device.id);
                    notice(t("saved"));
                } finally {
                    deviceNamesSaving.delete(device.id);
                    renderDevices();
                }
            }, "primary");
            saveName.disabled = device.reported === false || deviceNamesSaving.has(device.id) || deviceRevoking.has(device.id) || deviceBusy(device.id);
            rename.append(label, saveName);
            info.append(rename);
            if (activeDevice === device.id) refocus = input;
            const actions = node("div", undefined, "actions");
            const syncButton = action(t("sync"), async () => {
                if (device.reported === false || deviceRevoking.has(device.id) || deviceBusy(device.id)) return;
                await api("/devices/" + encodeURIComponent(device.id) + "/commands", json("POST", {action: "sync"}));
                notice(t("pending"), false, 4500);
                await loadDevices();
            });
            syncButton.disabled = device.reported === false || deviceRevoking.has(device.id) || deviceBusy(device.id);
            actions.append(syncButton);
            if (device.can_revoke === true) {
                const revoke = action(t("device_revoke"), () => revokeDevice(device), "danger");
                revoke.disabled = deviceRevoking.has(device.id) || deviceNamesSaving.has(device.id) || deviceBusy(device.id);
                actions.append(revoke);
            }
            info.append(actions);
        });
        if (!route) {
            for (const [key, count] of [["shared-key", sharedCount], ["legacy", recordsCount]]) {
                $(key + "-devices").hidden = count === 0;
                $(key + "-devices-count").textContent = String(count);
            }
            if (devices.length === sharedCount + recordsCount) {
                list.append(node("li", t(devices.length ? "no_authorized_devices" : "no_devices"), "empty"));
            }
        }
        if (refocus) {
            refocus.focus({preventScroll: true});
            if (selectionStart !== null && refocus.setSelectionRange) refocus.setSelectionRange(selectionStart, selectionEnd);
        }
    }
    async function refresh() {
        if (refreshing || $("pause-dialog").open) return;
        refreshing = true;
        try { await Promise.all([loadSchedules(), loadDevices()]); }
        catch (error) { notice(error.message || t("request_failed"), true); }
        finally { refreshing = false; }
    }
    window.addEventListener("hashchange", event => {
        renderDevices();
        if (window.location.hash.startsWith("#devices/")) $("device-page-title")?.focus({preventScroll: true});
        else if (window.location.hash === "#device-history") $("devices-tab-history").focus();
        else if (event?.oldURL?.includes("#devices/") && window.location.hash === "#devices") $("devices-tab-devices").focus();
    });
    refresh();
    setInterval(refresh, 15000);
    setInterval(() => {
        if (nextPauseEnd !== null && serverNow() > nextPauseEnd) renderSchedules();
        renderEditorTime();
    }, 1000);
    document.addEventListener("visibilitychange", () => { if (!document.hidden) refresh(); });
    document.addEventListener("desk-usb-paired", () => { void loadDevices().catch(() => {}); });
}());
