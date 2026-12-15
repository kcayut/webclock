// Run on /admin/voice with a disposable, enabled transcription service. Never open a real microphone.
async page => {
    const find = id => page.locator('#voice-' + id);
    const check = (ok, message) => { if (!ok) throw new Error(message); };
    const submissions = [];
    const inspect = request => {
        if (request.method() === 'POST' && request.url().includes('/api/voice/test')) submissions.push(request);
    };
    page.on('request', inspect);
    await find('tab-test').click();
    await page.evaluate(() => {
        const context = new AudioContext();
        const oscillator = context.createOscillator();
        oscillator.start();
        window.testMic = {context, tracks: []};
        navigator.mediaDevices.getUserMedia = async () => {
            if (testMic.deny) throw new Error('Denied');
            await context.resume();
            const destination = context.createMediaStreamDestination();
            oscillator.connect(destination);
            testMic.tracks.push(destination.stream.getTracks()[0]);
            if (testMic.delay) await new Promise(resolve => { testMic.release = resolve; });
            return destination.stream;
        };
        if (!String(navigator.mediaDevices.getUserMedia).includes('testMic')) throw new Error('Mock unavailable');
    });
    const released = () => page.waitForFunction(() => testMic.tracks.every(track => track.readyState === 'ended'));
    const start = async () => {
        await find('record').click();
        await page.waitForFunction(() => document.querySelector('#voice-record').getAttribute('aria-pressed') === 'true');
    };
    try {
        await page.evaluate(() => { testMic.deny = true; });
        await find('record').click();
        await find('test-error').waitFor({state: 'visible'});
        await page.evaluate(() => { testMic.deny = false; testMic.delay = true; });
        await find('record').click();
        await page.waitForFunction(() => testMic.release);
        await find('clear').click();
        await page.evaluate(() => { testMic.delay = false; testMic.release(); });
        await released();
        await start();
        await find('tab-models').click();
        await released();
        await find('tab-test').click();
        await start();
        await page.waitForFunction(() => document.querySelector('#voice-record-time').textContent.startsWith('1 /'));
        await find('record').click();
        await released();
        await find('preview').waitFor();
        check(!submissions.length, 'Previewing must not upload audio');
        await find('language').selectOption('ja');
        await find('transcribe').click();
        await find('result').waitFor();
        check(submissions.length === 1 && submissions[0].url().endsWith('language=ja'), 'One explicit transcription');
        const wav = Buffer.from(await find('preview').evaluate(async player =>
            Array.from(new Uint8Array(await (await fetch(player.src)).arrayBuffer()))));
        check(wav.toString('ascii', 0, 4) === 'RIFF' && wav.readUInt16LE(22) === 1 &&
            wav.readUInt32LE(24) === 16000 && wav.readUInt16LE(34) === 16 && wav.length > 16000,
            'Expected a 16 kHz mono PCM16 recording');
        const src = await find('preview').getAttribute('src');
        const file = data => find('audio').setInputFiles({name: 'test.wav', mimeType: 'audio/wav', buffer: data});
        await file(Buffer.from('invalid'));
        await find('test-error').waitFor({state: 'visible'});
        check(await find('preview').getAttribute('src') === src, 'Keep the previous recording on a failed import');
        await start();
        check(await find('preview').isHidden(), 'Hide previous playback while recording');
        await find('clear').click();
        await released();
        check(await find('preview').isVisible() && await find('preview').getAttribute('src') === src,
            'Restore the previous recording on cancel');
        await find('clear').click();
        check(await find('preview').isHidden() && await find('transcribe').isDisabled(), 'Clear the previous clip');
        await file(wav);
        await find('preview').waitFor();
        await find('transcribe').click();
        await find('result').waitFor();
        check(submissions.length === 2 && await find('history').locator('li').count() === 0, 'Tests never enter device history');
        await find('use-text').click();
        const text = await find('input').inputValue();
        check(text && (await find('transcript').textContent()).startsWith(text), 'Import the transcript without its timing');
        check(!await find('use-model').isChecked(), 'A recording must not opt into a model');
        await find('simulate').click();
        await find('sim-result').waitFor();
        check((await find('sim-result').textContent()).includes('ms') && submissions.length === 2,
            'Simulate the text without submitting any more audio');
    } finally {
        page.off('request', inspect);
        await page.evaluate(() => testMic.context.close());
        await page.reload();
    }
}
