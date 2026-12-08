/* The desk clock joins WebClock itself after confirming the HTTPS server on its screen. */
"use strict";

function deskUsbReader(reader) {
    const decoder = new TextDecoder();
    let buffer = "";
    return async function receive(accepted, timeout, signal) {
        let timer;
        const cancel = () => { void reader.cancel().catch(() => {}); };
        signal.addEventListener("abort", cancel, {once: true});
        try {
            return await Promise.race([
                new Promise((_, reject) => {
                    timer = setTimeout(() => reject(new Error("desk_usb_timeout")), timeout);
                }),
                (async () => {
                    while (!signal.aborted) {
                        const end = buffer.indexOf("\n");
                        if (end !== -1) {
                            const line = buffer.slice(0, end).trimEnd();
                            buffer = buffer.slice(end + 1);
                            if (line.startsWith("WCD1 ") && accepted.has(line.slice(5))) return line.slice(5);
                            continue;
                        }
                        const {value, done} = await reader.read();
                        if (done) break;
                        buffer += decoder.decode(value, {stream: true});
                        if (buffer.length > 8192) buffer = buffer.slice(-8192);
                    }
                    throw new Error("desk_usb_disconnected");
                })(),
            ]);
        } finally {
            clearTimeout(timer);
            signal.removeEventListener("abort", cancel);
        }
    };
}

async function waitForDeskPairing(receive, confirm, signal) {
    const replies = new Set([
        "PAIRED", "PAIR_CANCELLED", "PAIR_CLOCK", "PAIR_INVITATION", "PAIR_EXISTING",
        "PAIR_NETWORK", "PAIR_STORAGE", "PAIR_PENDING", "PAIR_SERVER", "INVALID",
    ]);
    const result = await receive(new Set([...replies, "PAIR_CONFIRM?"]), 310000, signal);
    if (result === "PAIRED") throw new Error("desk_usb_disconnected");
    if (result !== "PAIR_CONFIRM?") return result;
    signal.throwIfAborted();
    await confirm("PAIR_CONFIRM");
    return receive(replies, 310000, signal);
}

if (typeof module !== "undefined") module.exports = {deskUsbReader, waitForDeskPairing};

if (typeof document !== "undefined") (() => {
    const $ = id => document.getElementById(id);
    const dialog = $("desk-usb-dialog");
    if (!dialog) return;
    const packs = JSON.parse($("schedule-i18n").textContent);
    const t = key => (packs[document.documentElement.lang] || packs["zh-TW"])[key] || key;
    const form = $("desk-usb-form");
    const group = $("desk-usb-group");
    const connect = $("desk-usb-connect");
    const invite = $("desk-usb-invite");
    const inviteField = $("desk-usb-invite-field");
    const base = (window.webclockBase || location.origin).replace(/\/$/, "");
    const eligible = location.protocol === "https:" && window.isSecureContext && Boolean(navigator.serial);
    const opener = $("desk-usb-open");
    if (!eligible) {
        const reason = $("pairing-browser-status");
        const key = location.protocol === "https:" ? "desk_usb_browser" : "desk_usb_https";
        opener.disabled = true;
        reason.setAttribute("data-schedule-i18n", key);
        reason.textContent = t(key);
        reason.hidden = false;
        $("pairing-browser").before($("pairing-desktop"));
    }
    let run = null;
    let invitation = null;
    let confirmationPending = false;
    const status = key => { $("desk-usb-status").textContent = key ? t(key) : ""; };

    async function request(path, signal, data) {
        const url = window.webclockUrl ? window.webclockUrl(path) : path;
        const options = {credentials: "same-origin", cache: "no-store", signal};
        if (data !== undefined) {
            options.method = "POST";
            options.headers = {"Content-Type": "application/json", "X-CSRF-Token": $("csrf-token").content,
                "If-None-Match": "*"};
            options.body = JSON.stringify(data);
        }
        const response = await fetch(url, options);
        const result = await response.json();
        if (!response.ok) throw new Error(result.code === "invite_is_active" ? "invite_is_active" : "desk_usb_request_failed");
        return result;
    }

    function resetInviteField() {
        inviteField.hidden = true;
        invite.value = "";
    }

    function loadDialog() {
        dialog.showModal();
        form.hidden = !eligible;
        resetInviteField();
        connect.disabled = true;
        group.replaceChildren();
        if (!eligible) {
            status(location.protocol === "https:" ? "desk_usb_browser" : "desk_usb_https");
            return;
        }
        const controller = new AbortController();
        run = controller;
        status("desk_usb_loading");
        request("/api/v1/groups", controller.signal).then(data => {
            if (controller.signal.aborted) return;
            for (const row of data.groups.filter(item => item.enabled && /^[a-f0-9]{32}$/.test(item.id))) {
                const option = document.createElement("option");
                option.value = row.id;
                option.textContent = row.name;
                group.append(option);
            }
            status(group.options.length ? "" : "desk_usb_no_group");
        }).catch(() => {
            if (!controller.signal.aborted) status("desk_usb_request_failed");
        }).finally(() => {
            if (run === controller) {
                run = null;
                connect.disabled = group.options.length === 0;
            }
        });
    }

    async function getCode(id, entered) {
        const path = "/api/v1/groups/" + encodeURIComponent(id) + "/invite";
        if (entered) return entered;
        if (invitation?.group === id && invitation.expires > Date.now()) return invitation.code;
        // Read the response even if the dialog closes, so cleanup has the invitation revision.
        const data = await request(path, AbortSignal.timeout(10000), {capacity: 1});
        const expires = Date.parse(data.expires_at);
        if (!/^[A-HJKM-NP-Z2-9]{6}$/.test(data.code) || !(expires > Date.now())) throw new Error("desk_usb_request_failed");
        invitation = {group: id, code: data.code, expires, revision: data.revision};
        return invitation.code;
    }

    function releaseInvitation() {
        if (confirmationPending) return;
        const issued = invitation;
        invitation = null;
        if (!issued?.revision) return;
        const path = "/api/v1/groups/" + encodeURIComponent(issued.group) + "/invite";
        const url = window.webclockUrl ? window.webclockUrl(path) : path;
        void fetch(url, {
            method: "DELETE", credentials: "same-origin", keepalive: true,
            headers: {"If-Match": '"' + issued.revision + '"', "X-CSRF-Token": $("csrf-token").content},
        }).catch(() => {});
    }

    form.addEventListener("submit", async event => {
        event.preventDefault();
        if (!eligible || run || !group.value) return;
        const id = group.value;
        const entered = invite.value.trim().toUpperCase();
        if (!inviteField.hidden && !/^[A-HJKM-NP-Z2-9]{6}$/.test(entered)) {
            status("desk_usb_invalid_code");
            return;
        }
        const controller = new AbortController();
        const {signal} = controller;
        run = controller;
        group.disabled = connect.disabled = true;
        let port, opened = false, reader, writer, submitted = false, paired = false;
        try {
            status("desk_usb_select");
            // The picker must be called directly from the form's user gesture.
            port = await navigator.serial.requestPort({filters: [{usbVendorId: 0x303a, usbProductId: 0x1001}]});
            signal.throwIfAborted();
            await port.open({baudRate: 115200});
            opened = true;
            await port.setSignals({dataTerminalReady: false, requestToSend: false});
            reader = port.readable.getReader();
            writer = port.writable.getWriter();
            const receive = deskUsbReader(reader);
            const send = line => writer.write(new TextEncoder().encode("\nWCD1 " + line + "\n"));
            await send("DESK_PAIR?");
            await receive(new Set(["DESK_PAIR_READY"]), 6000, signal);
            const code = await getCode(id, entered);
            signal.throwIfAborted();
            submitted = true;
            await send("PAIR " + JSON.stringify({url: base, group: id, code}));
            if (await receive(new Set(["PAIR_REVIEW", "PAIR_BUSY", "INVALID"]), 6000, signal) !== "PAIR_REVIEW") {
                submitted = false;
                throw new Error("desk_usb_disconnected");
            }
            status("desk_usb_confirm");
            const result = await waitForDeskPairing(receive, async message => {
                confirmationPending = true;
                try {
                    await send(message);
                    invitation = null;
                } finally {
                    confirmationPending = false;
                }
            }, signal);
            if (result !== "PAIRED") {
                if (result === "PAIR_INVITATION") {
                    resetInviteField();
                }
                throw new Error("desk_usb_" + result.toLowerCase());
            }
            paired = true;
            invitation = null;
            resetInviteField();
            status("desk_usb_paired");
            document.dispatchEvent(new Event("desk-usb-paired"));
        } catch (error) {
            if (!signal.aborted) {
                if (error.message === "invite_is_active") {
                    inviteField.hidden = false;
                    invite.focus();
                }
                status(error.name === "NotFoundError" ? "desk_usb_cancelled" :
                    error.message === "invite_is_active" ? "desk_usb_invite_active" :
                        error.message?.startsWith("desk_usb_") ? error.message : "desk_usb_disconnected");
            }
        } finally {
            if (!paired) releaseInvitation();
            if (writer && submitted && !paired)
                await writer.write(new TextEncoder().encode("\nWCD1 PAIR_CANCEL\n")).catch(() => {});
            if (reader) {
                await reader.cancel().catch(() => {});
                reader.releaseLock();
            }
            if (writer) writer.releaseLock();
            if (opened) await port.close().catch(() => {});
            if (run === controller) {
                run = null;
                group.disabled = false;
                connect.disabled = paired || !group.value;
            }
        }
    });
    dialog.addEventListener("close", () => {
        run?.abort();
        resetInviteField();
    });
    window.addEventListener("pagehide", () => {
        run?.abort();
        releaseInvitation();
    });
    group.addEventListener("change", resetInviteField);
    opener.addEventListener("click", () => { if (!run) loadDialog(); });
})();
