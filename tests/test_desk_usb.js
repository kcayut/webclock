"use strict";

const assert = require("node:assert/strict");
const {test} = require("node:test");
const {deskUsbReader, waitForDeskPairing} = require("../static/desk-usb.js");

test("USB pairing reads only known protocol lines across serial chunks", async () => {
    const stream = new ReadableStream({
        start(controller) {
            for (const chunk of ["[ESP] log\nWCD1 DESK_", "PAIR_READY\r\nWCD1 PAIR_REVIEW\n",
                "[ESP] joined\nWCD1 PAIRED\n"]) {
                controller.enqueue(new TextEncoder().encode(chunk));
            }
            controller.close();
        },
    });
    const reader = stream.getReader();
    const receive = deskUsbReader(reader);
    const {signal} = new AbortController();
    for (const expected of ["DESK_PAIR_READY", "PAIR_REVIEW", "PAIRED"]) {
        assert.equal(await receive(new Set([expected]), 100, signal), expected);
    }
});

test("Closing or disconnecting does not report a paired clock", async () => {
    const reader = new ReadableStream().getReader();
    const receive = deskUsbReader(reader);
    const controller = new AbortController();
    const pending = receive(new Set(["PAIRED"]), 100, controller.signal);
    controller.abort();
    await assert.rejects(pending, /desk_usb_disconnected/);

    const empty = new ReadableStream({start(stream) { stream.close(); }}).getReader();
    await assert.rejects(deskUsbReader(empty)(new Set(["PAIRED"]), 100, new AbortController().signal),
        /desk_usb_disconnected/);
});

test("USB enrollment requires a live reply to the desk clock's physical confirmation", async () => {
    const signals = [];
    const next = ["PAIR_CONFIRM?", "PAIRED"];
    const receive = async accepted => {
        const reply = next.shift();
        assert(accepted.has(reply));
        return reply;
    };
    const send = async message => signals.push(message);
    const controller = new AbortController();
    assert.equal(await waitForDeskPairing(receive, send, controller.signal), "PAIRED");
    assert.deepEqual(signals, ["PAIR_CONFIRM"]);
    signals.length = 0;
    await assert.rejects(waitForDeskPairing(async () => "PAIR_CONFIRM?", async () => {
        throw new Error("serial write failed");
    }, controller.signal), /serial write failed/);
    await assert.rejects(waitForDeskPairing(async () => "PAIRED", send, controller.signal),
        /desk_usb_disconnected/);
    await assert.rejects(waitForDeskPairing(async () => {
        controller.abort();
        return "PAIR_CONFIRM?";
    }, send, controller.signal), {name: "AbortError"});
    assert.deepEqual(signals, []);
});
