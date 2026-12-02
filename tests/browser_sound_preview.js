// Run on /admin#sounds with playwright-cli run-code --filename tests/browser_sound_preview.js
async page => {
    const assert = (value, message) => { if (!value) throw new Error(message); };
    const button = sound => page.locator('[data-preview-tone="' + sound + '"]');
    const stop = page.locator('#stop-tone');
    const defaultTone = page.locator('#default-tone');
    const defaultPreview = page.locator('[data-preview-select="default-tone"]');
    await page.evaluate(() => {
        window.previewNotes = 0;
        window.previewClips = [];
        const start = OscillatorNode.prototype.start;
        const startClip = AudioBufferSourceNode.prototype.start;
        OscillatorNode.prototype.start = function (...args) {
            window.previewNotes++;
            return start.apply(this, args);
        };
        AudioBufferSourceNode.prototype.start = function (...args) {
            const clip = {loop: this.loop, duration: this.buffer.duration, ended: false};
            window.previewClips.push(clip);
            this.addEventListener('ended', () => { clip.ended = true; });
            return startClip.apply(this, args);
        };
    });
    try {
        assert(await defaultTone.locator('option').first().getAttribute('value') === 'silent', 'Silent should be the first default option');
        assert(await button('silent').count() === 0, 'Silent has no library preview');
        await button('beep').click();
        await page.waitForFunction(() => window.previewNotes >= 3, null, {timeout: 7000});
        assert(await button('beep').getAttribute('aria-pressed') === 'true', 'Beep should repeat');
        await button('chime').click();
        assert(await button('beep').getAttribute('aria-pressed') === 'false', 'Only one tone may be active');
        await stop.click();
        const stoppedCount = await page.evaluate(() => window.previewNotes);
        await page.waitForTimeout(2200);
        assert(await page.evaluate(() => window.previewNotes) === stoppedCount, 'Stop must cancel future notes');
        assert(await stop.isDisabled(), 'Stop should be disabled while idle');
        await button('metal').click();
        await page.waitForFunction(() => window.previewClips.length === 1);
        const phrase = await page.evaluate(() => window.previewClips[0]);
        assert(phrase.loop, 'Metal must use a native gapless loop');
        await page.waitForTimeout(phrase.duration * 1000 + 450);
        assert(await page.evaluate(() => window.previewClips.length === 1 && !window.previewClips[0].ended),
            'A loop must cross the phrase boundary with the same playing audio source');
        await stop.click();
        await page.waitForFunction(() => window.previewClips[0].ended);
        await defaultTone.selectOption('bell');
        await defaultPreview.click();
        assert(await defaultPreview.getAttribute('aria-pressed') === 'true', 'An audible default can be previewed');
        await defaultTone.selectOption('silent');
        assert(await defaultPreview.isDisabled() && await stop.isDisabled(), 'Selecting Silent should stop the default preview');
        await defaultTone.selectOption('bell');
        assert(await defaultPreview.isEnabled(), 'Selecting an audible tone should restore preview');
        await button('bell').click();
        await button('bell').click();
        assert(await stop.isDisabled(), 'An active tone should toggle off');
        await button('sonar').click();
        await page.locator('#preview-volume').fill('0');
        assert(await stop.isDisabled(), 'Muting should stop playback');
        await page.locator('#preview-volume').fill('70');
        const voices = page.locator('#voice-tone');
        const previewVoice = page.locator('#preview-voice');
        assert(await voices.inputValue() === 'wake_zh', 'Chinese should be selected initially');
        for (const language of ['zh', 'en', 'ja']) {
            await voices.selectOption('wake_' + language);
            assert(await stop.isDisabled(), 'Changing voice should end the previous preview');
            const count = await page.evaluate(() => window.previewClips.length);
            const response = page.waitForResponse(result => result.url().includes('/wake-' + language + '.wav') && result.ok());
            await previewVoice.click();
            await response;
            await page.waitForFunction(n => window.previewClips.length === n + 1, count);
            assert(await previewVoice.getAttribute('aria-pressed') === 'true', 'Selected voice should play');
        }
        await button('pulse').click();
        assert(await previewVoice.getAttribute('aria-pressed') === 'false', 'Other categories should stop the voice');
        const effectsLink = page.locator('[data-management-link="effects"]');
        if (!await effectsLink.isVisible()) await page.locator('#management-menu-toggle').click();
        await effectsLink.click();
        await page.locator('#alarm-effects').waitFor({state: 'visible'});
        assert(await button('pulse').isHidden(), 'Sound library belongs on its own page');
        await page.locator('#preview-effects').click();
        await page.locator('#effects-sample').waitFor({state: 'visible'});
        await page.waitForFunction(() => document.getElementById('stop-tone').disabled);
    } finally {
        await page.reload();
    }
}
