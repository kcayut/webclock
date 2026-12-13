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
    const connect = $("desk-usb-connect");
    const invite = $("desk-usb-invite");
    const inviteField = $("desk-usb-invite-field");
    const base = (window.webclockBase || location.origin).replace(/\/$/, "");
    const profile = JSON.parse($("desk-connection").textContent);
    const trusted = profile && profile.url === base && !base.includes("/api/hassio_ingress/");
    const eligible = trusted && location.protocol === "https:" && window.isSecureContext && Boolean(navigator.serial);
    const opener = $("desk-usb-open");
    const path = "/api/v1/devices/pairing-code";
    const canCopyManual = trusted && !profile.ca;
    const createCode = $("pairing-create"), closeCode = $("pairing-close");
    const validCode = value => /^[A-HJKM-NP-Z2-9]{6}$/.test(value);
    const fmt = (key, values) => t(key).replace(/\{(\w+)\}/g, (_, key) => values[key]);
    let issued = null, activeCode = null, codeBusy = false, readVersion = 0;

    if (!eligible) {
        const reason = $("pairing-browser-status");
        const key = location.protocol !== "https:" ? "desk_usb_https" : !trusted ? "desk_usb_profile" : "desk_usb_browser";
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

    async function request(path, signal, data, method = "GET", precondition = {}) {
        const url = window.webclockUrl ? window.webclockUrl(path) : path;
        const options = {method, credentials: "same-origin", cache: "no-store", signal};
        if (data !== undefined) {
            options.headers = {"Content-Type": "application/json", "X-CSRF-Token": $("csrf-token").content, ...precondition};
            options.body = JSON.stringify(data);
        }
        if (method === "DELETE") options.headers = {"X-CSRF-Token": $("csrf-token").content, ...precondition};
        const response = await fetch(url, options);
        const result = await response.json();
        if (!response.ok) throw new Error(result.code === "invite_is_active" ? "invite_is_active" : "desk_usb_request_failed");
        return result;
    }

    function drawQr(text, container = $('pairing-qr')) {
        if (!container) return;
        container.replaceChildren();
        if (!window.qrcode || !text) return;
        try {
            const qr = window.qrcode(0, 'M');
            qr.addData(text);
            qr.make();
            const count = qr.getModuleCount(), quiet = 4, size = count + quiet * 2;
            const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
            svg.setAttribute('viewBox', '0 0 ' + size + ' ' + size);
            svg.setAttribute('role', 'img');
            svg.setAttribute('aria-label', t('group_code_qr_label'));
            svg.setAttribute('shape-rendering', 'crispEdges');
            const background = document.createElementNS('http://www.w3.org/2000/svg', 'rect');
            background.setAttribute('width', String(size));
            background.setAttribute('height', String(size));
            background.setAttribute('fill', '#fff');
            svg.append(background);
            let path = '';
            for (let row = 0; row < count; row += 1) {
                for (let column = 0; column < count; column += 1) {
                    if (qr.isDark(row, column)) path += 'M' + (column + quiet) + ' ' + (row + quiet) + 'h1v1h-1z';
                }
            }
            const modules = document.createElementNS('http://www.w3.org/2000/svg', 'path');
            modules.setAttribute('d', path);
            modules.setAttribute('fill', '#000');
            svg.append(modules);
            container.append(svg);
        } catch (error) {
            container.replaceChildren();
            $('pairing-copy-status').textContent = t('group_code_qr_failed');
        }
    }

    if (trusted) $("pairing-phone").addEventListener("toggle", event => {
        if (event.target.open) drawQr("WEBCLOCK-SERVER:" + JSON.stringify(profile), $("pairing-phone-qr"));
    });

    function renderPairingCode() {
        const live = activeCode?.status === "active" && Date.parse(activeCode.expires_at) > Date.now();
        const code = live && issued?.id === activeCode.id ? issued.code : "";
        createCode.disabled = codeBusy;
        closeCode.disabled = codeBusy || !live;
        $("pairing-status").textContent = activeCode ? fmt("group_invite_details", {
            state: t("group_invite_" + (live ? "active" : activeCode.status === "active" ? "expired" : activeCode.status)),
            remaining: activeCode.remaining, capacity: activeCode.capacity,
            expires: new Date(activeCode.expires_at).toLocaleString(document.documentElement.lang),
        }) : t("group_invite_none");
        $("pairing-result").hidden = !code;
        $("pairing-code").textContent = code;
        const link = code ? base + "/#join=" + encodeURIComponent(code) : "";
        $("pairing-url").value = link;
        $("pairing-manual").hidden = !canCopyManual;
        $("pairing-manual-https").hidden = canCopyManual;
        $("pairing-data").value = code && canCopyManual ? JSON.stringify({url: base, group: "", code}) : "";
        if ($("pairing-qr").getAttribute("data-code") !== code) {
            $("pairing-qr").setAttribute("data-code", code);
            drawQr(link);
        }
    }

    async function refreshPairingCode() {
        if (location.hash !== "#device-add" || codeBusy) return;
        const current = ++readVersion;
        try {
            const result = await request(path, AbortSignal.timeout(8000));
            if (current !== readVersion) return;
            activeCode = result.invite;
            renderPairingCode();
        } catch (error) {
            if (current === readVersion) $("pairing-status").textContent = t("desk_usb_request_failed");
        }
    }

    async function editPairingCode(close) {
        if (codeBusy) return;
        const capacity = Number($("pairing-capacity").value);
        if (!close && (!Number.isInteger(capacity) || capacity < 1 || capacity > 100)) {
            $("pairing-status").textContent = t("group_capacity_error");
            return;
        }
        codeBusy = true;
        ++readVersion;
        renderPairingCode();
        $("pairing-copy-status").textContent = "";
        let failed = false;
        try {
            const condition = close && activeCode?.revision ? {"If-Match": '"' + activeCode.revision + '"'} : {};
            const result = await request(path, AbortSignal.timeout(10000), close ? undefined : {capacity},
                close ? "DELETE" : "POST", condition);
            if (!close && !validCode(result.code)) throw new Error("desk_usb_request_failed");
            activeCode = close ? result.invite : result;
            issued = close ? null : result;
            if (!close) window.setTimeout(refreshPairingCode, Math.max(0, Date.parse(result.expires_at) - Date.now()) + 100);
        } catch (error) {
            failed = true;
        } finally {
            codeBusy = false;
            renderPairingCode();
            if (failed) {
                if (close) await refreshPairingCode();
                $("pairing-status").textContent = t("desk_usb_request_failed");
            }
        }
    }

    async function copyPairingValue(input) {
        const value = input.value;
        if (!value) return;
        try {
            if (navigator.clipboard && window.isSecureContext) await navigator.clipboard.writeText(value);
            else {
                input.focus(); input.select();
                if (!document.execCommand("copy")) throw new Error("copy unavailable");
            }
            $("pairing-copy-status").textContent = t("device_pairing_copied");
        } catch (error) {
            input.focus(); input.select();
            $("pairing-copy-status").textContent = t("group_code_copy_failed");
        }
    }
    createCode.addEventListener("click", () => editPairingCode(false));
    closeCode.addEventListener("click", () => editPairingCode(true));
    $("pairing-link-copy").addEventListener("click", () => copyPairingValue($("pairing-url")));
    $("pairing-data-copy").addEventListener("click", () => copyPairingValue($("pairing-data")));
    window.addEventListener("hashchange", refreshPairingCode);
    document.addEventListener("desk-usb-paired", refreshPairingCode);
    refreshPairingCode();

    function resetInviteField() {
        inviteField.hidden = true;
        invite.value = "";
    }

    function loadDialog() {
        dialog.showModal();
        form.hidden = !eligible;
        resetInviteField();
        connect.disabled = !eligible;
        status(eligible ? "" : location.protocol === "https:" ? "desk_usb_browser" : "desk_usb_https");
    }

    async function getCode(entered) {
        if (entered) return entered;
        if (activeCode?.status === "active" && issued?.id === activeCode.id &&
                Date.parse(issued.expires_at) > Date.now()) return issued.code;
        // Receive the revision even after cancellation so cleanup only closes this code.
        const data = await request(path, AbortSignal.timeout(10000), {capacity: 1}, "POST", {"If-None-Match": "*"});
        if (!validCode(data.code) || !(Date.parse(data.expires_at) > Date.now())) throw new Error("desk_usb_request_failed");
        invitation = data;
        return data.code;
    }

    function releaseInvitation() {
        if (confirmationPending) return;
        const issued = invitation;
        invitation = null;
        if (!issued?.revision) return;
        const url = window.webclockUrl ? window.webclockUrl(path) : path;
        void fetch(url, {
            method: "DELETE", credentials: "same-origin", keepalive: true,
            headers: {"If-Match": '"' + issued.revision + '"', "X-CSRF-Token": $("csrf-token").content},
        }).catch(() => {});
    }

    form.addEventListener("submit", async event => {
        event.preventDefault();
        if (!eligible || run) return;
        const entered = invite.value.trim().toUpperCase();
        if (!inviteField.hidden && !validCode(entered)) {
            status("desk_usb_invalid_code");
            return;
        }
        const controller = new AbortController();
        const {signal} = controller;
        run = controller;
        connect.disabled = true;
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
            const code = await getCode(entered);
            signal.throwIfAborted();
            submitted = true;
            await send("PAIR " + JSON.stringify({...profile, group: "", code}));
            const review = await receive(new Set(["PAIR_REVIEW", "PAIR_BUSY", "INVALID"]), 6000, signal);
            if (review !== "PAIR_REVIEW") {
                submitted = false;
                throw new Error(review === "INVALID" ? "desk_usb_firmware_update" : "desk_usb_disconnected");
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
                connect.disabled = paired;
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
    opener.addEventListener("click", () => { if (!run) loadDialog(); });
})();
