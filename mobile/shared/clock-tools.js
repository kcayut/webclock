(() => {
    const cities = [
        ['Asia/Taipei', '臺北', 'Taipei 台北', '台北'],
        ['Asia/Tokyo', '東京', 'Tokyo', '東京'],
        ['America/New_York', '紐約', 'New York', 'ニューヨーク'],
        ['Asia/Seoul', '首爾', 'Seoul', 'ソウル'],
        ['Asia/Hong_Kong', '香港', 'Hong Kong', '香港'],
        ['Asia/Shanghai', '上海', 'Shanghai', '上海'],
        ['Asia/Singapore', '新加坡', 'Singapore', 'シンガポール'],
        ['Asia/Kuala_Lumpur', '吉隆坡', 'Kuala Lumpur', 'クアラルンプール'],
        ['Asia/Bangkok', '曼谷', 'Bangkok', 'バンコク'],
        ['Asia/Ho_Chi_Minh', '胡志明市', 'Ho Chi Minh City', 'ホーチミン'],
        ['Asia/Jakarta', '雅加達', 'Jakarta', 'ジャカルタ'],
        ['Asia/Manila', '馬尼拉', 'Manila', 'マニラ'],
        ['Asia/Dhaka', '達卡', 'Dhaka', 'ダッカ'],
        ['Asia/Kathmandu', '加德滿都', 'Kathmandu', 'カトマンズ'],
        ['Asia/Kolkata', '加爾各答', 'Kolkata New Delhi 新德里', 'コルカタ'],
        ['Asia/Dubai', '杜拜', 'Dubai', 'ドバイ'],
        ['Asia/Riyadh', '利雅德', 'Riyadh', 'リヤド'],
        ['Europe/Istanbul', '伊斯坦堡', 'Istanbul', 'イスタンブール'],
        ['Europe/London', '倫敦', 'London', 'ロンドン'],
        ['Europe/Paris', '巴黎', 'Paris', 'パリ'],
        ['Europe/Berlin', '柏林', 'Berlin', 'ベルリン'],
        ['Europe/Rome', '羅馬', 'Rome', 'ローマ'],
        ['Europe/Madrid', '馬德里', 'Madrid', 'マドリード'],
        ['Europe/Amsterdam', '阿姆斯特丹', 'Amsterdam', 'アムステルダム'],
        ['Europe/Moscow', '莫斯科', 'Moscow', 'モスクワ'],
        ['Africa/Cairo', '開羅', 'Cairo', 'カイロ'],
        ['Africa/Johannesburg', '約翰尼斯堡', 'Johannesburg', 'ヨハネスブルク'],
        ['America/Los_Angeles', '洛杉磯', 'Los Angeles', 'ロサンゼルス'],
        ['America/Chicago', '芝加哥', 'Chicago', 'シカゴ'],
        ['America/Denver', '丹佛', 'Denver', 'デンバー'],
        ['America/Toronto', '多倫多', 'Toronto', 'トロント'],
        ['America/Vancouver', '溫哥華', 'Vancouver', 'バンクーバー'],
        ['America/Mexico_City', '墨西哥城', 'Mexico City', 'メキシコシティ'],
        ['America/Lima', '利馬', 'Lima', 'リマ'],
        ['America/Sao_Paulo', '聖保羅', 'São Paulo Sao Paulo', 'サンパウロ'],
        ['America/Argentina/Buenos_Aires', '布宜諾斯艾利斯', 'Buenos Aires', 'ブエノスアイレス'],
        ['Pacific/Honolulu', '檀香山', 'Honolulu Honolulu Hawaii 夏威夷', 'ホノルル'],
        ['Australia/Perth', '伯斯', 'Perth 珀斯', 'パース'],
        ['Australia/Adelaide', '阿德雷德', 'Adelaide', 'アデレード'],
        ['Australia/Sydney', '雪梨', 'Sydney 悉尼', 'シドニー'],
        ['Pacific/Auckland', '奧克蘭', 'Auckland', 'オークランド'],
        ['UTC', '協調世界時', 'UTC GMT', '協定世界時']
    ];
    const cityNames = new Map(cities.map(([zone, name]) => [zone, name]));
    const cityLabels = new Map(cities.map(([zone, zh, aliases, ja]) => [zone, {
        'zh-Hant': zh, ja, en: ({
            'Asia/Kolkata': 'Kolkata', 'America/Sao_Paulo': 'São Paulo', 'Pacific/Honolulu': 'Honolulu', UTC: 'Coordinated Universal Time'
        })[zone] || aliases.replace(/ [^\u0000-\u024f]+$/g, '')
    }]));
    const cityName = (zone, locale) => cityLabels.get(zone)?.[locale];
    const formatters = new Map();
    const calendarFormats = new Map();

    function cityTime(zone, date = new Date(), locale = 'zh-Hant') {
        if (!formatters.has(zone)) {
            formatters.set(zone, new Intl.DateTimeFormat('en-CA', { timeZone: zone, year: 'numeric', month: '2-digit',
                day: '2-digit', hour: '2-digit', minute: '2-digit', hourCycle: 'h23' }));
        }
        const parts = Object.fromEntries(formatters.get(zone).formatToParts(date).map(part => [part.type, part.value]));
        const localDay = Date.UTC(date.getFullYear(), date.getMonth(), date.getDate());
        const cityDay = Date.UTC(+parts.year, +parts.month - 1, +parts.day);
        const offset = (cityDay - localDay) / 86400000;
        const key = locale + ':' + zone;
        if (!calendarFormats.has(key)) {
            calendarFormats.set(key, new Intl.DateTimeFormat(locale, { timeZone: zone, month: 'numeric', day: 'numeric' }));
        }
        return { time: parts.hour + ':' + parts.minute,
            day: new Intl.RelativeTimeFormat(locale, { numeric: 'auto' }).format(offset, 'day'),
            date: calendarFormats.get(key).format(date) };
    }

    function findCities(query, selected, locale) {
        const term = query.trim().toLowerCase();
        return cities.filter(([zone, label, words]) =>
            !selected.includes(zone) && [zone, label, words, cityName(zone, locale)].some(text => text?.toLowerCase().includes(term)));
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

    const tools = { cityNames, cityName, cityTime, findCities, initialCities: cities.slice(0, 3).map(([zone]) => zone),
        formatWatch, formatTimer, elapsed, newWatch, watchTime, newRun, timerLeft, timerDuration, timerPresets, saveTimerPreset, moveTimerPreset };
    if (typeof module !== 'undefined') module.exports = tools;
    else globalThis.ClockTools = tools;
})();
