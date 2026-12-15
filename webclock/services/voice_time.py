"""Resolve spoken schedule parameters in Taipei using the WebClock schedule rule."""

from datetime import date, datetime, timedelta
import re
import unicodedata

from .schedule_service import TAIPEI


class VoiceTimeError(ValueError):
    """The schedule needs a different or more precise time or recurrence."""


_DAY_OFFSETS = {'today': 0, 'tomorrow': 1, 'day_after_tomorrow': 2}
_TIME_FIELDS = {'hour', 'minute', 'period', 'day', 'date', 'weekday', 'week', 'offset_minutes'}
_DATE_FIELDS = {'day', 'date', 'weekday'}
_ZH_WEEKDAY_PREFIX = re.compile(r'星期|週|周')
_ZH_WEEKDAY_DIGITS = '一二三四五六日'
_WEEKDAYS = tuple(re.compile(pattern) for pattern in (
    r'\bmon(?:day)?s?\b|(?:星期|週|周)一|月曜(?:日)?',
    r'\btue(?:sday)?s?\b|(?:星期|週|周)二|火曜(?:日)?',
    r'\bwed(?:nesday)?s?\b|(?:星期|週|周)三|水曜(?:日)?',
    r'\bthu(?:rsday)?s?\b|(?:星期|週|周)四|木曜(?:日)?',
    r'\bfri(?:day)?s?\b|(?:星期|週|周)五|金曜(?:日)?',
    r'\bsat(?:urday)?s?\b|(?:星期|週|周)六|土曜(?:日)?',
    r'\bsun(?:day)?s?\b|(?:星期|週|周)[日天](?!曜)|日曜(?:日)?',
))
_WEEKDAY_JOIN = re.compile(
    r'\s*(?:(?:[,、&]\s*)?(?:and\b|以及|及|和|與|与|跟|と)|[,、&])\s*'
    r'(?:(?:every|each) |[每毎](?:個|个|逢)?(?:週(?:の)?)?)?'
)
_ZH_WEEKDAY_TAIL = re.compile(r'\s*(?:[,、]|以及|及|和|與|与|跟)\s*([一二三四五六日天])(?![年月日點点時时分秒])')
_ZH_WEEKDAY_RANGE = re.compile(r'\s*(?:到|至|或|[-~〜～–—])\s*[一二三四五六日天](?![點点時时分秒])')
_CADENCES = {
    'daily': re.compile(
        r'\b(?:every|each) (?:single )?day\b|\bdaily(?=\s*(?:[.,!?]|$|at\b|alarm\b|reminder\b))|'
        r'[每毎](?:一)?[天日](?:(?!的)|的(?:[鬧闹][鐘钟]|提醒|行程))'
    ),
    'weekdays': re.compile(r'\bweekdays\b|\b(?:every|each) weekday\b|每(?:個|个)?工作日|平日|平常上班日'),
    'weekends': re.compile(r'\bweekends\b|\b(?:every|each) weekend\b|[每毎](?:個|个)?(?:[週周]末|週(?:の)?土日)'),
    'weekly': re.compile(
        r'\b(?:every|each) (?:week\b|mon(?:day)?\b|tue(?:sday)?\b|wed(?:nesday)?\b|'
        r'thu(?:rsday)?\b|fri(?:day)?\b|sat(?:urday)?\b|sun(?:day)?\b)|'
        r'\bweekly(?=\s*(?:[.,!?]|$|at\b|on\b|alarm\b|reminder\b))|'
        r'\b(?:mondays|tuesdays|wednesdays|thursdays|fridays|saturdays|sundays)\b|'
        r'(?:[每毎](?:個|个|逢)?|逢)(?:週(?!末|(?:の)?土日)|周(?!末)|星期)'
    ),
}
_REPEATED_DAYS = {'daily': range(1, 8), 'weekdays': range(1, 6), 'weekends': (6, 7)}
_UNRECOGNIZED_REPEAT = re.compile(
    r'\b(?:every|each|monthly|yearly|annually|biweekly|fortnightly)\b|'
    r'[每毎](?:隔|逢|月|個|个|年|季|小時|小时|分鐘|分钟|時|时|分|秒|[0-9一二三四五六七八九十兩两半])|隔[日天週周]'
)
_VAGUE_REPEAT = re.compile(r'\b(?:recurring|repeat(?:s|ed)?)\b|[繰く]り返|重[複复]|土日')
_REPEAT_LIMIT = re.compile(
    r'\b(?:except|excluding|until|throughout|twice|three times|every other)\b|\bfor \d+ (?:days?|weeks?|months?)\b|'
    r'不含|除外|以外|為止|为止|まで|每隔|隔[日天週周]|(?:[2-9二兩两三四五六七八九十]+|[0-9]{2,})\s*[次回]'
)
_NO_REPEAT = re.compile(
    r"\b(?:one[ -]time|once only|only once|(?:do not|don't|never) repeat|without repeating)\b|"
    r'單次|单次|只(?:要|設|设|響|响)?一次|不(?:要|用)?(?:重[複复]|[繰く]り返)|(?:1|一)回(?:だけ|限り)|'
    r'[繰く]り返(?:さない|しない)'
)
_NEGATION = re.compile(r"\b(?:do not|don't|never|not)\b|不要|不用|不必|別設|别设|設定しない|セットしない")
_QUOTED = re.compile(r'"[^"\n]*"|“[^”\n]*”|「[^」\n]*」|『[^』\n]*』|(?<!\w)\'[^\'\n]+\'(?!\w)')
_TITLE_AFTER = re.compile(
    r'\b(?:named|called|with the name)\b|(?:名字|名稱|名称)\s*(?:叫[做作]?|為|为|是)|命名[為为]|'
    r'取名(?:叫[做作]?|為|为)?|叫[做作]|[鬧闹][鐘钟]叫[做作]?'
)
_TITLE_BEFORE = re.compile(r'(?:という|って)(?:名前|名称|アラーム)(?:で|の|に)?')
_TITLE_CLAUSE = re.compile(
    r'[,、。;!?]|\b(?:at|around|starting)\s+(?:\d|noon|midnight)|\d{1,2}:\d{2}|'
    r'[0-9一二三四五六七八九十]+[點点時]|午前|午後|夕方|アラーム|目覚まし'
)
_REPEAT_HINT = re.compile('|'.join(pattern.pattern for pattern in (*_CADENCES.values(), _UNRECOGNIZED_REPEAT, _VAGUE_REPEAT)))


def without_quoted_text(transcript, replacement=' '):
    return _QUOTED.sub(replacement, unicodedata.normalize('NFKC', transcript))


def _schedule_phrase(transcript):
    text = ' '.join(without_quoted_text(transcript, '""').casefold().split())
    if title := _TITLE_AFTER.search(text):
        rest = text[title.end():].lstrip(' :')
        if rest.startswith('""'):
            return text[:title.start()] + ' ' + rest[2:]
        hint = _REPEAT_HINT.search(rest)
        if hint and (hint.start() != 0 or _TITLE_CLAUSE.search(rest)):
            raise VoiceTimeError('Distinguish the alarm name from the recurrence')
        return text[:title.start()]
    if title := _TITLE_BEFORE.search(text):
        before = text[:title.start()].rstrip()
        if before.endswith('""'):
            return before[:-2] + ' ' + text[title.end():]
        clauses = list(re.finditer(r'[,、。;!?]', before))
        boundary = clauses[-1].end() if clauses else 0
        name = before[boundary:]
        if _REPEAT_HINT.search(name) and _TITLE_CLAUSE.search(name):
            raise VoiceTimeError('Distinguish the alarm name from the recurrence')
        return before[:boundary] + ' ' + text[title.end():]
    return text


def _weekly_days(text):
    mentions = [(match.start(), match.end(), day)
                for day, pattern in enumerate(_WEEKDAYS, start=1) for match in pattern.finditer(text)]
    for start, end, _ in mentions.copy():
        if _ZH_WEEKDAY_PREFIX.match(text, start):
            while tail := _ZH_WEEKDAY_TAIL.match(text, end):
                day = _ZH_WEEKDAY_DIGITS.index(tail[1].replace('天', '日')) + 1
                mentions.append((tail.start(1), tail.end(), day))
                end = tail.end()
            if _ZH_WEEKDAY_RANGE.match(text, end):
                raise VoiceTimeError('List the repeat weekdays explicitly')
    mentions.sort()
    if not mentions or any(not _WEEKDAY_JOIN.fullmatch(text[previous[1]:current[0]])
                           for previous, current in zip(mentions, mentions[1:])):
        raise VoiceTimeError('List the repeat weekdays together at one time')
    return sorted({day for _, _, day in mentions})


def repeat_rule(spec, transcript):
    """Return a rule backed by the words spoken, with ISO weekdays 1 through 7."""
    if not isinstance(spec, dict) or not isinstance(transcript, str):
        raise VoiceTimeError('Invalid recurrence parameters')
    requested = spec.get('repeat')
    if requested is not None and (not isinstance(requested, str) or requested not in _CADENCES):
        raise VoiceTimeError('Unsupported recurrence')
    text = _schedule_phrase(transcript)
    cadence = [name for name, pattern in _CADENCES.items() if pattern.search(text)]
    if _NO_REPEAT.search(text):
        if not cadence and requested is None:
            return None
        raise VoiceTimeError('Conflicting recurrence')
    if not cadence and requested is None:
        if _UNRECOGNIZED_REPEAT.search(text) or _VAGUE_REPEAT.search(text):
            raise VoiceTimeError('Specify one supported recurrence')
        return None
    if (len(cadence) != 1 or requested not in (None, cadence[0]) or _REPEAT_LIMIT.search(text)
            or _NEGATION.search(text) or _UNRECOGNIZED_REPEAT.search(_CADENCES[cadence[0]].sub(' ', text))):
        raise VoiceTimeError('Specify one supported recurrence')
    if cadence[0] != 'weekly':
        return {'weekdays': list(_REPEATED_DAYS[cadence[0]])}
    weekdays = _weekly_days(text)
    time_spec = spec.get('time')
    if isinstance(time_spec, dict) and 'weekday' in time_spec:
        weekday = time_spec['weekday']
        if type(weekday) is not int or weekday + 1 not in weekdays:
            raise VoiceTimeError('The weekday does not match the spoken recurrence')
    return {'weekdays': weekdays}


def resolve_time(spec, now, *, repeat=None):
    """Return the first future, minute-aligned time in Taipei."""
    if not isinstance(spec, dict) or set(spec) - _TIME_FIELDS:
        raise VoiceTimeError('Invalid voice time')
    if repeat is not None and (not isinstance(repeat, dict) or set(repeat) != {'weekdays'}
            or not isinstance(repeat['weekdays'], list) or not repeat['weekdays']
            or any(type(day) is not int or not 1 <= day <= 7 for day in repeat['weekdays'])):
        raise VoiceTimeError('Invalid repeat weekdays')
    try:
        return _resolve_time(spec, _taipei(now), repeat)
    except OverflowError as error:
        raise VoiceTimeError('Time is outside the supported date range') from error


def resolve_date(spec, now):
    """Resolve an all-day schedule date, defaulting to today in Taipei."""
    if not isinstance(spec, dict) or set(spec) - (_DATE_FIELDS | {'week'}):
        raise VoiceTimeError('Invalid voice date')
    try:
        now = _taipei(now)
        day = _explicit_date(spec, now) or now.date()
    except OverflowError as error:
        raise VoiceTimeError('Date is outside the supported range') from error
    if day < now.date():
        raise VoiceTimeError('The requested date has passed')
    return day


def _taipei(now):
    if not isinstance(now, datetime) or now.utcoffset() is None:
        raise VoiceTimeError('Reference time needs a timezone')
    return now.astimezone(TAIPEI)


def _resolve_time(spec, now, repeat):
    if 'offset_minutes' in spec:
        offset = spec['offset_minutes']
        if type(offset) is not int or offset <= 0 or len(spec) != 1 or repeat:
            raise VoiceTimeError('Specify one positive relative time for a single occurrence')
        # The alarm and reminder stores accept whole minutes. Never round a delay down.
        minute = now.replace(second=0, microsecond=0)
        return minute + timedelta(minutes=offset + (now > minute))

    hour, minute = spec.get('hour'), spec.get('minute')
    period = spec.get('period')
    if type(hour) is not int or not 0 <= hour <= 23 or type(minute) is not int or not 0 <= minute <= 59:
        raise VoiceTimeError('Specify a valid hour and minute')
    if 'period' in spec and period not in ('am', 'pm', '24h'):
        raise VoiceTimeError('Specify AM, PM or 24-hour time')
    if period in ('am', 'pm'):
        if not 1 <= hour <= 12:
            raise VoiceTimeError('AM and PM require an hour from 1 through 12')
        hour = hour % 12 + (12 if period == 'pm' else 0)

    day = _explicit_date(spec, now, repeat)
    if day is not None:
        first = now.replace(year=day.year, month=day.month, day=day.day,
                            hour=hour, minute=minute, second=0, microsecond=0)
        if first <= now:
            raise VoiceTimeError('The requested time has passed')
        if repeat and first.isoweekday() not in repeat['weekdays']:
            raise VoiceTimeError('The first date does not match the repeat days')
        # A weekday-only schedule cannot defer the first occurrence beyond its next matching day.
        if repeat and first != _next_time(now, (hour,), minute, repeat):
            raise VoiceTimeError('The first date is later than the first repeat day')
        return first

    if period is None and 1 <= hour <= 12:
        if repeat:
            raise VoiceTimeError('Specify AM or PM for the repeating time')
        hours = (hour % 12, hour % 12 + 12)
    else:
        hours = (hour,)
    return _next_time(now, hours, minute, repeat)


def _explicit_date(spec, now, repeat=None):
    if len(_DATE_FIELDS & spec.keys()) > 1 or ('week' in spec and 'weekday' not in spec):
        raise VoiceTimeError('Specify at most one date')
    if 'day' in spec:
        day = spec['day']
        if not isinstance(day, str) or day not in _DAY_OFFSETS:
            raise VoiceTimeError('Unsupported relative day')
        return now.date() + timedelta(days=_DAY_OFFSETS[day])
    if 'date' in spec:
        day = spec['date']
        if not isinstance(day, str) or not re.fullmatch(r'[0-9]{4}-[0-9]{2}-[0-9]{2}', day):
            raise VoiceTimeError('Dates must use YYYY-MM-DD')
        try:
            return date.fromisoformat(day)
        except ValueError as error:
            raise VoiceTimeError('Invalid date') from error
    if 'weekday' not in spec:
        return None
    weekday, week = spec['weekday'], spec.get('week')
    if type(weekday) is not int or not 0 <= weekday <= 6 or ('week' in spec and week not in ('this', 'next')):
        raise VoiceTimeError('Invalid weekday')
    if week is None and repeat and repeat['weekdays'] == [weekday + 1]:
        return None
    delta = weekday - now.weekday()
    if week == 'next':
        delta += 7
    elif week is None:
        delta %= 7
    return now.date() + timedelta(days=delta)


def _next_time(now, hours, minute, repeat):
    first_day = now.replace(minute=minute, second=0, microsecond=0)
    for offset in range(8 if repeat else 2):
        day = first_day + timedelta(days=offset)
        if not repeat or day.isoweekday() in repeat['weekdays']:
            for hour in hours:
                candidate = day.replace(hour=hour)
                if candidate > now:
                    return candidate


# Adjacent spoken digits such as 三五 do not specify one duration.
_DIGIT = '一二三四五六七八九'
_NUMBER = rf'(?:[0-9]{{1,4}}|[{_DIGIT}]?十[{_DIGIT}]?|[零〇]?[{_DIGIT}]|[零〇兩两])'
_DIGITS = str.maketrans('零〇一二三四五六七八九兩两', '0012345678922')


def _number(text):
    if '十' in text:
        tens, ones = text.translate(_DIGITS).split('十')
        return int(tens or 1) * 10 + int(ones or 0)
    return int(text.translate(_DIGITS))


_PREFACE = r'(?:請|请)?(?:幫我|帮我|給我|给我)?'
_MINUTES = rf'(?P<minutes>{_NUMBER})分(?:鐘|钟)?'
_SECONDS = rf'(?P<seconds>{_NUMBER})秒(?:鐘|钟)?'
_DURATION = (rf'(?:(?P<hour_prefix>[一1][個个]?小[時时])?{_MINUTES}(?:(?P<half>半)|{_SECONDS})?|(?P<only_seconds>{_NUMBER})秒(?:鐘|钟)?|'
             r'(?P<half_minute>半分[鐘钟]?)|(?P<hours>(?:[一1][個个]?半?|半[個个]?)小[時时]))')
_TIMER_VERB = r'(?:開始|开始|設定|设定|設置|设置|設|设)'
_COUNTDOWN = r'(?:倒[數数]|(?:倒[數数]?|到[數数])[計计][時时])'
_TIMER_PHRASES = tuple(re.compile(pattern) for pattern in (
    rf'{_PREFACE}{_TIMER_VERB}?(?:一[個个])?(?:{_COUNTDOWN}|倒熟|計時|计时){_DURATION}',
    # Keep 一個半小時 intact when parsing the duration.
    rf'{_PREFACE}{_TIMER_VERB}(?:一[個个](?!半))?{_DURATION}的?(?:{_COUNTDOWN}|計時器|计时器)',
    rf'{_DURATION}のタイマーを(?:セット|開始)(?:して(?:ください)?)?',
    r'(?:please )?(?:start|set) (?:a )?(?:timer|countdown) for '
    r'(?:(?P<hour_prefix>(?:one|1) hour (?:and )?)?(?P<minutes>[0-9]{1,2}) minutes?(?: (?:and )?(?P<seconds>[0-9]{1,2}) seconds?)?|(?P<only_seconds>[0-9]{1,4}) seconds?)',
))


def _compact(text):
    if text.isascii():
        return text
    if re.search(r'[0-9]\s+[0-9]', text):
        return text
    return ''.join(text.split())


def literal_timer(text):
    text = _compact(text)
    # Whisper can merge 時三 into 十三. Never infer a duration from the incomplete 計時 prefix.
    if (re.search(rf'倒[數数]?[計计](?={_DURATION}|$)', text)
            or re.fullmatch(rf'{_PREFACE}{_TIMER_VERB}?{_COUNTDOWN}[{_DIGIT}]?[百千][{_DIGIT}零〇十百]*分[鐘钟]?', text)
            or re.match(rf'{_PREFACE}{_TIMER_VERB}一[個个]半分', text)):
        raise VoiceTimeError('Ambiguous countdown duration')
    if '倒數' in text or '倒数' in text:
        text = re.sub(r'分[板班]$', '分半', text)
    # Whisper can hear 計時 as 即時. Only accept an entire, explicit seconds request.
    if re.fullmatch(rf'即[時时]{_NUMBER}秒[鐘钟]?', text):
        text = '計時' + text[2:]
    for phrase in _TIMER_PHRASES:
        match = phrase.fullmatch(text)
        if not match:
            continue
        fields = match.groupdict()
        minutes = _number(fields['minutes'] or '0')
        seconds = _number(fields['seconds'] or fields.get('only_seconds') or '0')
        if fields.get('half') or fields.get('half_minute'):
            seconds = 30
        if fields['minutes'] and seconds >= 60:
            raise VoiceTimeError('Invalid timer seconds')
        if hours := fields.get('hours'):
            if hours.startswith('半'):
                return 1800
            return 5400 if '半' in hours else 3600
        if fields.get('hour_prefix'):
            if minutes >= 60:
                raise VoiceTimeError('Invalid timer minutes')
            minutes += 60
        return minutes * 60 + seconds
    return None


_CLOCK = r'(?P<hour>[01]?[0-9]|2[0-3]):(?P<minute>[0-5][0-9])'
_ASIAN_DAY = r'(?P<day>今天|今日|明天|明日|後天|后天|明後日|あさって)?'
_ASIAN_PERIOD = r'(?P<period>早上|上午|凌晨|中午|下午|晚上|晚間|晚间|午前|午後)?'
_SPOKEN_CLOCK = rf'(?P<spoken_hour>{_NUMBER})[點点時时](?:(?P<half>半)|(?P<spoken_minute>{_NUMBER})分(?:鐘|钟)?|整)?'
_WHEN = (rf'(?P<day>今天|今日|明天|明日|後天|后天|每天|每日|每(?:個|个)?工作日|每[週周]末|平日|'
         rf'(?P<week>下|這|这|本|每)?(?:星期|週|周)(?P<weekday>[一二三四五六日天]))?'
         rf'{_ASIAN_PERIOD}(?:{_CLOCK}|{_SPOKEN_CLOCK})')
_ALARM_PHRASES = tuple(re.compile(pattern) for pattern in (
    rf'{_PREFACE}(?:設定|设定|設置|设置|設|设|訂|订)(?:一[個个])?{_WHEN}的?[鬧闹][鐘钟]',
    rf'{_PREFACE}在?{_WHEN}(?:[設设][定置]?|訂)(?:一[個个])?[鬧闹][鐘钟]',
    rf'{_PREFACE}{_WHEN}(?:叫我(?:起床)?|叫醒我|喊我起床)',
    rf'{_ASIAN_DAY}(?:の)?{_ASIAN_PERIOD}(?:{_CLOCK}|{_SPOKEN_CLOCK})(?:に|の)'
    r'(?:アラーム|目覚まし)を(?:セット|設定)(?:して(?:ください)?)?',
    rf'(?:please )?set (?:me )?(?:an? |the )?alarm (?:for|at) '
    rf'(?:(?P<day>the day after tomorrow|today|tomorrow)(?: at)? )?{_CLOCK}'
    r'(?:\s*(?P<period>a\.?m\.?|p\.?m\.?))?(?: (?P<after>the day after tomorrow|today|tomorrow))?(?: please)?',
))
_SPOKEN_DAYS = {
    'today': 'today', '今天': 'today', '今日': 'today',
    'tomorrow': 'tomorrow', '明天': 'tomorrow', '明日': 'tomorrow',
    'the day after tomorrow': 'day_after_tomorrow', '後天': 'day_after_tomorrow',
    '后天': 'day_after_tomorrow', '明後日': 'day_after_tomorrow', 'あさって': 'day_after_tomorrow',
}
_SPOKEN_PERIODS = {
    'am': 'am', '早上': 'am', '上午': 'am', '凌晨': 'am', '午前': 'am',
    'pm': 'pm', '下午': 'pm', '晚上': 'pm', '晚間': 'pm', '晚间': 'pm', '午後': 'pm',
}


def literal_alarm(transcript):
    """Extract only spoken fields. Resolve dates and repetition against the original utterance."""
    text = ' '.join(unicodedata.normalize('NFKC', transcript).casefold().strip(' \t\n。.!！').split())
    text = _compact(text).replace('明早', '明天早上').replace('明晚', '明天晚上').replace('今晚', '今天晚上')
    for phrase in _ALARM_PHRASES:
        match = phrase.fullmatch(text)
        if not match:
            continue
        return _alarm_parameters(match.groupdict(), transcript)
    return None


def _alarm_parameters(fields, transcript):
    day, after = fields['day'], fields.get('after')
    if day and after:
        return None
    if fields.get('spoken_hour'):
        hour = _number(fields['spoken_hour'])
        minute = 30 if fields['half'] else _number(fields['spoken_minute'] or '0')
        if hour > 23 or minute > 59:
            raise VoiceTimeError('Invalid clock time')
    else:
        hour, minute = int(fields['hour']), int(fields['minute'])
    result = {'hour': hour, 'minute': minute}
    if fields.get('weekday'):
        result['weekday'] = _ZH_WEEKDAY_DIGITS.index(fields['weekday'].replace('天', '日'))
        if fields['week'] in ('下', '這', '这', '本'):
            result['week'] = 'next' if fields['week'] == '下' else 'this'
    elif (day or after) in _SPOKEN_DAYS:
        result['day'] = _SPOKEN_DAYS[day or after]
    elif day and not fields['period'] and 1 <= hour <= 12:
        return None
    period = (fields['period'] or '').replace('.', '')
    if (period == '中午' and hour != 12) or (period in ('晚上', '晚間', '晚间', '早上') and hour == 12):
        raise VoiceTimeError('Specify an unambiguous time near noon or midnight')
    if period:
        result['period'] = 'pm' if period == '中午' else _SPOKEN_PERIODS[period]
    params = {'time': result}
    if day and day not in _SPOKEN_DAYS and (not fields.get('weekday') or fields['week'] == '每'):
        # A split transcription like 每 週三 must never silently become a one-off alarm.
        if not repeat_rule(params, transcript):
            raise VoiceTimeError('Unclear repeat rule')
    return params


_CLOCK_SLOT = re.compile(rf'(?<![0-9零〇一二三四五六七八九十:]){_WHEN}(?![0-9零〇一二三四五六七八九十:])')
_DAY_SLOT = re.compile('|'.join(sorted(_SPOKEN_DAYS, key=len, reverse=True)))
_EN_NUMBERS = 'zero one two three four five six seven eight nine ten eleven twelve'.split()


def _spoken_text(text):
    text = ' '.join(without_quoted_text(text).casefold().split())
    text = _compact(text).replace('明早', '明天早上').replace('明晚', '明天晚上').replace('今晚', '今天晚上')
    return re.sub(r'\b(?:' + '|'.join(_EN_NUMBERS) + r')\b', lambda m: str(_EN_NUMBERS.index(m[0])), text)


_DURATION_HINT = re.compile(r'小[時时]|[零〇一二三四五六七八九十兩两半0-9]分|分[鐘钟]|秒|時間|'
                            r'\b(?:seconds?|minutes?|hours?)\b')


def _duration_text(transcript):
    text = _spoken_text(transcript)
    text = re.sub(r'([0-9]+) and a half minutes?\b', r'\1 minutes 30 seconds', text)
    text = re.sub(r'(\d+) hours?(?: and)?\b', r'\1小時', text)
    text = re.sub(r'(\d+) minutes?(?: and)?\b', r'\1分', text)
    text = re.sub(r'(\d+) seconds?\b', r'\1秒', text)
    return re.sub(r'(?<=[時分])\s+(?=\d)', '', text)


def unnamed_timer_request(text):
    """A model can parse a duration, but cannot decide which timer a word refers to."""
    if without_quoted_text(text) != text:
        return False
    # Leave only the words around any spoken duration. Its value is checked separately.
    words = re.sub(_DURATION + r'[鐘钟]?', ' ', _duration_text(text))
    words = ' '.join(words.split())
    return bool(re.fullmatch(
        r'(?:please )?(?:i (?:want|need) to )?(?:start|set|begin|pause|hold|resume|continue|check|show)'
        r' (?:a |the |my )?(?:timer|countdown)(?: for| status)?(?: please)?', words)
        or re.fullmatch(rf'{_PREFACE}(?:我)?(?:想要|需要|開始|开始|[啟启][動动]|[設设][定置]|[暫暂]停|'
                        rf'[繼继][續续]|[恢回][復复]|查[詢询])(?:一下)?(?:一[個个])?的?'
                        rf'(?:{_COUNTDOWN}|[計计][時时]器?)(?:一下|的?[狀状][態态])?', words.replace(' ', ''))
        or re.fullmatch(r'の?タイマー(?:を|の)(?:セット|スタート|一時停止|再開|状況を教えて)(?:して)?(?:ください)?',
                        words.replace(' ', '')))


def spoken_duration(transcript):
    """Verify a single duration in a non-literal request."""
    text = _duration_text(transcript)
    matches = list(re.finditer(_DURATION, text))
    if not matches and not _DURATION_HINT.search(text) and not re.search(r'\d|半', text):
        return None
    if len(matches) != 1:
        raise VoiceTimeError('Specify a single duration')
    match = matches[0]
    before, after = text[:match.start()], text[match.end():]
    if (re.search(r'[百千萬万.,點点0-9一二三四五六七八九十]$', before) or _DURATION_HINT.search(before + after)
            or re.search(r'\d', before + after)):
        raise VoiceTimeError('Unresolved duration')
    return literal_timer('倒數' + match[0])


def _spoken_dates(text):
    dates = [(m.start(), {'day': _SPOKEN_DAYS[m[0]]}) for m in _DAY_SLOT.finditer(text)]
    dates.extend((m.start(), {'date': m[0]}) for m in re.finditer(r'\d{4}-\d{2}-\d{2}', text))
    if not _CADENCES['weekly'].search(text):
        for day, pattern in enumerate(_WEEKDAYS):
            for match in pattern.finditer(text):
                when = {'weekday': day}
                before = text[:match.start()].rstrip()
                if before.endswith(('下', 'next', '来週')):
                    when['week'] = 'next'
                elif before.endswith(('本', '這', '这', 'this', '今週')):
                    when['week'] = 'this'
                dates.append((match.start(), when))
    return [fields for _, fields in sorted(dates, key=lambda pair: pair[0])]


def check_item_time(transcript, arguments):
    """Check each spoken slot against its role, including fields omitted by a model."""
    text = _spoken_text(transcript)
    start = arguments.get('time', {})
    specs = [start] + ([arguments['end']] if 'end' in arguments else [])
    if 'end' in arguments and (not arguments['end'] or 'offset_minutes' in arguments['end']):
        raise VoiceTimeError('Use an explicit end time or a duration')
    if bool(arguments.get('all_day')) != bool(re.search(r'全天|整天|終日|\ball[ -]day\b', text)):
        raise VoiceTimeError('Check the event type')
    # A single stated date belongs to the start. An undated end is relative to that start.
    dates = _spoken_dates(text)
    fields = {'day', 'date'} if _CADENCES['weekly'].search(text) else _DATE_FIELDS | {'week'}
    if len(dates) > len(specs):
        raise VoiceTimeError('Too many dates')
    for index, spec in enumerate(specs):
        spoken = dates[index] if index < len(dates) else {}
        if spoken != {key: spec[key] for key in fields & spec.keys()}:
            raise VoiceTimeError('Date differs from speech')
    # Normalize English spoken hours to the same slots as 07:00.
    text = re.sub(r'\b(?:at|for) (\d{1,2})(?=\s*(?:[ap]\.?m\.?\b|tomorrow\b|today\b|$))', r'\1:00', text)
    text = re.sub(r'(\d{1,2}:\d\d)\s*([ap])\.?m\.?\b', lambda m: ('上午' if m[2] == 'a' else '下午') + m[1], text)
    clocks = list(_CLOCK_SLOT.finditer(text))
    if len(clocks) != sum('hour' in spec for spec in specs):
        raise VoiceTimeError('Specify all requested clock times')
    if 'offset_minutes' in start and ('duration_minutes' in arguments or 'end' in arguments):
        raise VoiceTimeError('Specify a single delay')
    for match, spec in zip(clocks, specs):
        params = _alarm_parameters(match.groupdict(), transcript)
        if not params or any(params['time'].get(key) != spec.get(key) for key in ('hour', 'minute', 'period')):
            raise VoiceTimeError('Time differs from speech')
    remaining = _CLOCK_SLOT.sub(' ', text)
    minutes = arguments.get('duration_minutes', start.get('offset_minutes'))
    if minutes is not None or _DURATION_HINT.search(remaining):
        delay = bool(re.search(r'[後后]|あと|\bin\b|\bfrom now\b', remaining))
        if (minutes is None or delay != ('offset_minutes' in start) or
                minutes * 60 != spoken_duration(remaining)):
            raise VoiceTimeError('Duration differs from speech')
