// Run on /admin/voice with a disposable admin and at least one paired RLCD.
async page => {
    const find = id => page.locator('#voice-' + id);
    const check = (ok, message) => { if (!ok) throw new Error(message); };
    const posts = [];
    const record = request => {
        if (request.method() === 'POST' && request.url().includes('/api/voice/')) posts.push(request);
    };
    const result = find('sim-result');
    const run = async () => {
        await find('simulate').click();
        await result.waitFor();
        const text = await result.textContent();
        check(!text.includes('undefined') && text.includes('ms'), text);
        return text;
    };
    const examples = find('simulator').locator('.voice-examples button');
    const initial = page.viewportSize();
    page.on('request', record);
    try {
        await find('tab-test').click();
        await find('target').locator('option').nth(1).waitFor({state: 'attached'});
        check(await find('simulate').isDisabled(), 'Require a nonempty command');
        await find('target').selectOption({index: 1});
        await find('input').fill('Hey Jebus,倒數計時三秒');
        check((await run()).includes('timer.start'), 'Paired device preview');
        check(posts[0].postDataJSON().device_id && !posts[0].postDataJSON().use_model, 'Use only the selected device');
        await result.locator('summary').click();
        check(JSON.parse(await result.locator('pre').textContent()).duration_seconds === 3, 'Exact duration');
        await find('target').selectOption('');
        check(await result.isHidden(), 'Do not keep results after changing the target');
        for (const width of [1440, 375, 320]) {
            await page.setViewportSize({width, height: 800});
            for (const [index, action] of ['timer.start', 'timer.start', 'display.show_page', 'sound.stop'].entries()) {
                await examples.nth(index).click();
                check((await run()).includes(action), action);
                check(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth),
                    'Content extends beyond the viewport at ' + width);
            }
        }
        await find('sound').selectOption('');
        check(!(await run()).includes('sound.stop'), 'Cannot stop a silent device');
        await find('input').fill('<img src=x onerror=alert(1)>');
        await run();
        check(!await result.locator('img').count(), 'Render untrusted transcripts as text');
        check(posts.length === 15 && posts.every(p => p.url().endsWith('/api/voice/simulate') &&
            p.postDataJSON().use_model === false), 'Only explicit, model-free previews');
    } finally {
        page.off('request', record);
        if (initial) await page.setViewportSize(initial);
        await page.reload();
    }
}
