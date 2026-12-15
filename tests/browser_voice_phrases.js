// Run on a disposable HTTPS /admin/voice with one simulated, paired RLCD.
async page => {
    const find = id => page.locator('#voice-' + id);
    const check = (ok, message) => { if (!ok) throw Error(message); };
    const sent = [];
    const inspect = req => {
        if (req.method() === 'POST' && req.url().includes('/api/voice')) sent.push(req);
    };
    const use = async (kind, take, rejected = false) => {
        const data = await page.evaluate(({kind, take}) => {
            const buf = new AudioBuffer({numberOfChannels: 1, length: 24 * 512, sampleRate: 16000});
            const samples = buf.getChannelData(0);
            for (let i = 0; i < samples.length; i++) {
                const k = Math.floor(i / (6 * 512));
                const n = kind === 'stop' ? 3 - k : k;
                const t = (i % 512) * 2 * Math.PI / 128;
                samples[i] = (0.12 + take * 0.006) * Math.sin((3 + n * 2) * t) + 0.08 * Math.sin((10 + n * 4) * t);
            }
            return Array.from(new Uint8Array(window.encodeMonoWave(buf)));
        }, {kind, take});
        await find('audio').setInputFiles({name: 'phrase.wav', mimeType: 'audio/wav', buffer: Buffer.from(data)});
        await find('preview').waitFor();
        await find('wake-accept').click();
        await find(rejected ? 'test-error' : 'preview').waitFor({state: rejected ? 'visible' : 'hidden', timeout: 3000});
        if (rejected) await find('clear').click();
    };
    page.on('request', inspect);
    try {
        await page.evaluate(() => {
            const send = window.fetch;
            window.fetch = (url, init) => {
                if (init?.body instanceof Blob) window.lastPacket = init.body;
                return send(url, init);
            };
        });
        await find('tab-wake').click();
        await find('wake-device').locator('option').nth(1).waitFor({state: 'attached'});
        check(await find('wake-device').locator('option').count() === 2, 'Only the paired RLCD is available');
        check(await find('wake-send').isDisabled(), 'A blank draft cannot be sent');
        await use('wake', 1);
        await use('wake', 1, true);
        await use('stop', 2, true);
        for (const kind of ['stop', 'wake']) {
            await find('phrase-kind').locator('[value="' + kind + '"]').click();
            const start = kind === 'stop' ? 1 : 2;
            check(await find('wake-steps').locator('.done').count() === start - 1, 'Keep drafts separate');
            for (let take = start; take <= 4; take++) await use(kind, take);
            check(await find('wake-steps').locator('.done').count() === 4, 'Require all takes and one test');
            check(sent.length === (kind === 'stop' ? 0 : 1), 'No uploads or transcription before sending');
            await find('wake-device').selectOption({index: 1});
            const ack = page.waitForResponse(r => r.request().method() === 'POST' && r.url().includes('/phrases/' + kind + '/'));
            await find('wake-send').click();
            check((await ack).status() === 202, 'Queued for the intended kind');
            const [size, tag] = await page.evaluate(async () => [lastPacket.size, await lastPacket.slice(0, 4).text()]);
            check(size === 2983 + 24 * 256 + 3109 && tag === (kind === 'stop' ? 'WKS2' : 'WKW2'),
                'Send the neural model, reference features and the first replay clip');
            await page.waitForFunction(() => !document.querySelector('#voice-wake-refresh').disabled);
        }
        await find('wake-reset').click();
        check(await find('wake-send').isDisabled() && sent.length === 2, 'Reset clears the local draft');
        await find('tab-test').click();
        check(await find('preview').isHidden() && await find('transcribe').isDisabled(), 'Do not reuse private audio');
    } finally {
        page.off('request', inspect);
        await page.reload();
    }
}
