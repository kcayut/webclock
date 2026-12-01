(() => {
    const cities = [
        ['Asia/Taipei', '臺北', 'Taipei 台北'],
        ['Asia/Tokyo', '東京', 'Tokyo'],
        ['America/New_York', '紐約', 'New York'],
        ['Asia/Seoul', '首爾', 'Seoul'],
        ['Asia/Hong_Kong', '香港', 'Hong Kong'],
        ['Asia/Shanghai', '上海', 'Shanghai'],
        ['Asia/Singapore', '新加坡', 'Singapore'],
        ['Asia/Kuala_Lumpur', '吉隆坡', 'Kuala Lumpur'],
        ['Asia/Bangkok', '曼谷', 'Bangkok'],
        ['Asia/Ho_Chi_Minh', '胡志明市', 'Ho Chi Minh City'],
        ['Asia/Jakarta', '雅加達', 'Jakarta'],
        ['Asia/Manila', '馬尼拉', 'Manila'],
        ['Asia/Dhaka', '達卡', 'Dhaka'],
        ['Asia/Kathmandu', '加德滿都', 'Kathmandu'],
        ['Asia/Kolkata', '加爾各答', 'Kolkata New Delhi 新德里'],
        ['Asia/Dubai', '杜拜', 'Dubai'],
        ['Asia/Riyadh', '利雅德', 'Riyadh'],
        ['Europe/Istanbul', '伊斯坦堡', 'Istanbul'],
        ['Europe/London', '倫敦', 'London'],
        ['Europe/Paris', '巴黎', 'Paris'],
        ['Europe/Berlin', '柏林', 'Berlin'],
        ['Europe/Rome', '羅馬', 'Rome'],
        ['Europe/Madrid', '馬德里', 'Madrid'],
        ['Europe/Amsterdam', '阿姆斯特丹', 'Amsterdam'],
        ['Europe/Moscow', '莫斯科', 'Moscow'],
        ['Africa/Cairo', '開羅', 'Cairo'],
        ['Africa/Johannesburg', '約翰尼斯堡', 'Johannesburg'],
        ['America/Los_Angeles', '洛杉磯', 'Los Angeles'],
        ['America/Chicago', '芝加哥', 'Chicago'],
        ['America/Denver', '丹佛', 'Denver'],
        ['America/Toronto', '多倫多', 'Toronto'],
        ['America/Vancouver', '溫哥華', 'Vancouver'],
        ['America/Mexico_City', '墨西哥城', 'Mexico City'],
        ['America/Lima', '利馬', 'Lima'],
        ['America/Sao_Paulo', '聖保羅', 'São Paulo Sao Paulo'],
        ['America/Argentina/Buenos_Aires', '布宜諾斯艾利斯', 'Buenos Aires'],
        ['Pacific/Honolulu', '檀香山', 'Honolulu Honolulu Hawaii 夏威夷'],
        ['Australia/Perth', '伯斯', 'Perth 珀斯'],
        ['Australia/Adelaide', '阿德雷德', 'Adelaide'],
        ['Australia/Sydney', '雪梨', 'Sydney 悉尼'],
        ['Pacific/Auckland', '奧克蘭', 'Auckland'],
        ['UTC', '協調世界時', 'UTC GMT']
    ];
    const cityNames = new Map(cities.map(([zone, name]) => [zone, name]));
    const formatters = new Map();

    function cityTime(zone, date = new Date()) {
        if (!formatters.has(zone)) {
            formatters.set(zone, new Intl.DateTimeFormat('en-CA', { timeZone: zone, year: 'numeric', month: '2-digit',
                day: '2-digit', hour: '2-digit', minute: '2-digit', hourCycle: 'h23' }));
        }
        const parts = Object.fromEntries(formatters.get(zone).formatToParts(date).map(part => [part.type, part.value]));
        const localDay = Date.UTC(date.getFullYear(), date.getMonth(), date.getDate());
        const cityDay = Date.UTC(+parts.year, +parts.month - 1, +parts.day);
        const offset = (cityDay - localDay) / 86400000;
        return { time: parts.hour + ':' + parts.minute, day: ({ '-2': '前天', '-1': '昨天', 0: '今天', 1: '明天', 2: '後天' })[offset],
            date: Number(parts.month) + '/' + Number(parts.day) };
    }

    function findCities(query, selected) {
        const term = query.trim().toLowerCase();
        return cities.filter(([zone, label, words]) =>
            !selected.includes(zone) && [zone, label, words].some(text => text.toLowerCase().includes(term)));
    }

    const pad = value => String(value).padStart(2, '0');
    function digits(seconds, alwaysHours) {
        const hours = Math.floor(seconds / 3600);
        const minutes = Math.floor(seconds / 60) % 60;
        return (hours || alwaysHours ? pad(hours) + ':' : '') + pad(minutes) + ':' + pad(seconds % 60);
    }

    function formatWatch(ms) {
        const centiseconds = Math.floor(ms / 10);
        return digits(Math.floor(centiseconds / 100), false) + '.' + pad(centiseconds % 100);
    }

    const formatTimer = ms => digits(Math.ceil(ms / 1000), true);
    const elapsed = (start, now) => Math.max(0, start.boot && now.boot === start.boot && now.mono >= start.mono
        ? now.mono - start.mono : now.wall - start.wall);
    const newWatch = () => ({ spent: 0, start: null, laps: [] });
    const watchTime = (watch, now) => watch.spent + (watch.start ? elapsed(watch.start, now) : 0);
    const newRun = (durationMs, start, id) => ({ id, durationMs, start });
    const timerLeft = (timer, now) => timer.run ? Math.max(0, timer.run.durationMs - elapsed(timer.run.start, now)) : timer.left;

    function timerDuration(hours, minutes, seconds) {
        return [hours, minutes, seconds].every((value, index) => Number.isInteger(value) &&
            value >= 0 && value <= (index === 0 ? 99 : 59)) ? ((hours * 60 + minutes) * 60 + seconds) * 1000 : 0;
    }

    const defaultPresets = [1, 5, 10, 30].map(minutes => ({ id: 'default-' + minutes, name: '', durationMs: minutes * 60000 }));
    const timerPresets = saved => saved ?? defaultPresets;

    function saveTimerPreset(saved, preset) {
        const rows = timerPresets(saved);
        if (rows.some(item => item.id === preset.id)) return rows.map(item => item.id === preset.id ? preset : item);
        return [preset, ...rows];
    }

    function moveTimerPreset(saved, id, position) {
        const rows = timerPresets(saved);
        const start = rows.findIndex(item => item.id === id);
        if (start < 0 || start === position || !Number.isInteger(position) || position < 0 || position >= rows.length) return rows;
        const reordered = [...rows];
        const [item] = reordered.splice(start, 1);
        reordered.splice(position, 0, item);
        return reordered;
    }

    const tools = { cityNames, cityTime, findCities, initialCities: cities.slice(0, 3).map(([zone]) => zone),
        formatWatch, formatTimer, elapsed, newWatch, watchTime, newRun, timerLeft, timerDuration, timerPresets, saveTimerPreset, moveTimerPreset };
    if (typeof module !== 'undefined') module.exports = tools;
    else globalThis.ClockTools = tools;
})();
