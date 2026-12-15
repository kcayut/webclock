"""Personal voice profiles and device-scoped training takes."""
from base64 import b64encode
from datetime import datetime, timezone
from array import array
import io
import json
import os
import re
import subprocess
import sys
import wave

from . import voice_actions as actions, voice_learner, voice_phrases, voice_time
from .storage import load_json, revision, save_json

DIRECTORY = 'voice-training'
WORDS = ('wake', 'stop')
# Full-utterance guards are independent of the learned scores. Never fill a missing number from training.
LESSONS = {
    'wake': ('小時鐘', ''), 'stop': ('停止響鈴', ''),
    'clock.speak_time': ('請問現在幾點', r'(?:請問|请问|告訴我|告诉我)?現在(?:是)?幾點(?:了)?'),
    'display.next': ('請幫我翻到下一頁', r'(?:翻到|切到|切換到|翻)?下一頁'),
    'display.show_page': ('我要看日曆', r'(?:我要看|我想看|給我看|打開|顯示)(月曆|日曆|行事曆)'),
    'timer.start': ('幫我倒數個三分鐘', r'(?:倒數|到數|計時)(?:個)?([0-9零一二兩三四五六七八九十百]+(?:分鐘|分半|秒))'),
    'timer.status': ('倒數還剩多久', r'(?:倒數|計時器)(?:還)?剩(?:下)?(?:多久|多少時間|幾分鐘)'),
    'timer.pause': ('先把倒數暫停一下', r'(?:先)?(?:把)?(?:倒數|計時器)暫停(?:一下)?'),
    'timer.resume': ('幫我繼續倒數', r'繼續(?:倒數|計時)'),
    'pomodoro.start': ('幫我開始番茄鐘', r'開始(?:一輪)?(?:番茄鐘|蕃茄鐘)'),
    'pomodoro.pause': ('幫我暫停番茄鐘', r'暫停番茄鐘'),
    'pomodoro.resume': ('幫我繼續番茄鐘', r'繼續番茄鐘'),
    'pomodoro.status': ('番茄鐘剩多少時間', r'番茄鐘(?:還)?剩(?:多久|多少時間)'),
    'stopwatch.start': ('幫我開始碼表', r'開始(?:碼表|秒錶)'),
    'stopwatch.pause': ('幫我暫停碼表', r'暫停(?:碼表|秒錶)'),
    'stopwatch.resume': ('幫我繼續碼表', r'繼續(?:碼表|秒錶)'),
    'stopwatch.status': ('碼表跑了多久', r'碼表(?:已經)?跑了多久'),
    'alarm.create': ('幫我定個明早七點半的鬧鐘', r'(?:定個|設個|設定)(明早[0-9一二兩三四五六七八九十]+點半?)的鬧鐘'),
    'reminder.create': ('十分鐘後提醒我喝水', r'([0-9一二兩三四五六七八九十]+)分鐘後提醒我(喝水|休息|吃藥)'),
    'calendar.create': ('新增明天早上九點的會議行程', r'新增(明天早上[0-9一二兩三四五六七八九十]+點半?)的(會議|上課|運動)行程'),
}
EXTRA = {'display.confirm': '確認', 'sound.stop': '停止鬧鐘', 'timer.reset': '重設倒數',
         'pomodoro.reset': '重設番茄鐘', 'stopwatch.reset': '重設碼表'}
TRADITIONAL = str.maketrans('请问帮现几点数个钟计时页历显开换还有继暂停闹码会议后药动设马续订两么间课轮给诉经', '請問幫現幾點數個鐘計時頁曆顯開換還有繼暫停鬧碼會議後藥動設馬續訂兩麼間課輪給訴經')


def parse(key, text):
    phrase = actions.command_text(text).strip()
    if actions.has_question_mark(phrase) and not (key.endswith('.status') or key == 'clock.speak_time'):
        return None
    phrase = actions.normalized_phrase(phrase)
    if re.search(r'\d\s+\d', phrase):
        return None
    phrase = re.sub(r'\s+', '', phrase).translate(TRADITIONAL)
    phrase = re.sub(r'^(?:請)?(?:幫我|麻煩你)', '', phrase)
    # Canonicalize within this command grammar only, before comparing held-out takes.
    phrase = phrase.replace('訂個明早', '定個明早').replace('番茄中', '番茄鐘').replace('馬表', '碼表')
    match = re.fullmatch(LESSONS[key][1], phrase)
    if not match:
        return None
    args = {}
    if key == 'display.show_page':
        args['page'] = 'calendar'
    if key == 'timer.start':
        seconds = voice_time.literal_timer('倒數' + match[1])
        if not seconds:
            return None
        args['duration_seconds'] = seconds
    if key == 'reminder.create':
        seconds = voice_time.literal_timer('倒數' + match[1] + '分鐘')
        if not seconds:
            return None
        args = {'time': {'offset_minutes': seconds // 60}, 'title': match[2]}
    if key in ('alarm.create', 'calendar.create'):
        alarm = voice_time.literal_alarm(match[1] + '叫我起床')
        if not alarm or alarm['time']['hour'] not in range(1, 13):
            return None
        args = {'time': alarm['time']}
        if key == 'calendar.create':
            args['title'] = match[2]
    if args and not actions.matches_request(phrase, dict(kind='call', action=key, arguments=args)):
        return None
    # Replace only verified slots. Always construct the arguments from this utterance.
    for slot in match.groups():
        phrase = phrase.replace(slot, '#', 1)
    return phrase, args


def classify(models, text, catalogue):
    for key, model in models.items():
        if key not in catalogue or key not in LESSONS or key in WORDS:
            continue
        try:
            result = parse(key, text)
        except voice_time.VoiceTimeError:
            continue
        if not result or voice_learner.score(model, result[0]) < 0.78:
            continue
        schema = catalogue[key]
        if actions.valid_parameters(result[1], schema['parameters'], schema.get('required', ())):
            return dict(kind='call', action=key, arguments=result[1])


def valid_lesson(kind, takes):
    model = voice_learner.fit({kind: takes})
    return voice_learner.score(model[kind], takes[-1]) >= 0.78


def fit(samples):
    host = os.getenv('WEBCLOCK_VOICE_TRAIN_HOST')
    if host:
        if not re.fullmatch('[a-zA-Z0-9][a-zA-Z0-9_.-]{0,62}', host):
            raise ValueError
        raw = subprocess.run(['ssh', '-T', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes',
                              '-oConnectTimeout=3', '-oClearAllForwardings=yes', host,
                              'python3 -IB /opt/webclock/voice_learner.py'],
                             input=json.dumps(samples, ensure_ascii=False).encode(), capture_output=True,
                             timeout=8, check=True).stdout
        model = json.loads(raw)
        if model != voice_learner.fit(samples):
            raise ValueError
    else:
        model = voice_learner.fit(samples)
    if any(voice_learner.score(model[key], takes[-1]) < 0.78 for key, takes in samples.items()):
        raise ValueError
    return model


def pcm_wave(pcm, *, rate=16000, maximum=256000):
    if not rate * 120 * 2 // 1000 <= len(pcm) <= maximum or len(pcm) % 2:
        raise ValueError
    out = io.BytesIO()
    with wave.open(out, 'wb') as stream:
        stream.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
        stream.writeframes(pcm)
    return out.getvalue()


MAX_WORD_TAKES = 32
MAX_PCM = 8 * 1024 * 1024  # Maximum buffered audio on the RLCD.


def word_model(key, takes, repeat):
    if not 2 <= len(takes) == repeat <= MAX_WORD_TAKES:
        raise ValueError
    packet, report = voice_phrases.fit_recordings(key, takes)
    return b64encode(packet).decode('ascii'), report


def clip_path(file, clip_id):
    if not re.fullmatch('[a-f0-9]{32}', clip_id):
        raise ValueError
    return file.with_suffix('') / (clip_id + '.take')


def save_progress(file, state, recording=None):
    data = load(file)
    if recording is None:
        data['practice'] = state
        save_json(file, data)
        return
    # Commit the intended index first. The atomic rename of the take commits this step.
    clip_id, raw = recording
    data['adding'] = dict(id=clip_id, practice=state)
    save_json(file, data)
    path = clip_path(file, clip_id)
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    temp = path.with_suffix('.part')
    with open(temp, 'xb', opener=lambda name, flags: os.open(name, flags, 0o600)) as out:
        out.write(raw)
        out.flush()
        os.fsync(out.fileno())
    os.replace(temp, path)


def read_clip(file, clip):
    return clip_path(file, clip['id']).read_bytes()


def retire_clips(file, data, clips):
    # Commit the removal and cleanup list together. Interrupted cleanup resumes on next load.
    # Derived versions share immutable takes. Unlink only after the last reference is gone.
    retained = {c['id'] for record in [data.get('practice', {}), *data['profiles']]
                for group in record.get('clips', {}).values() for c in group}
    data['removing'] = [c['id'] for group in clips.values() for c in group if c['id'] not in retained]
    save_json(file, data)
    finish_removal(file, data)


def finish_removal(file, data):
    for clip_id in data['removing']:
        clip_path(file, clip_id).unlink(missing_ok=True)
    del data['removing']
    save_json(file, data)


def word_wave(clip):
    # Match the clock's square-root companding decoder, at the original 8 kHz replay rate.
    samples = array('h', (2 * x * abs(x) for x in memoryview(clip).cast('b')))
    if sys.byteorder != 'little':
        samples.byteswap()
    return pcm_wave(samples.tobytes(), rate=8000)


def path(directory, identity):
    return directory / DIRECTORY / (revision([identity['owner_id'], identity['device_id'],
                                              identity['credential_generation']]) + '.json')


def load(file):
    data = load_json(file, {'active': '', 'profiles': []})
    if not isinstance(data, dict) or not isinstance(data.get('profiles'), list) or not isinstance(data.get('active'), str):
        raise ValueError
    # Older files list newest first. Persist their numbering on the next ordinary write.
    data.setdefault('last_version', len(data['profiles']))
    for n, profile in enumerate(reversed(data['profiles']), 1):
        profile.setdefault('version', n)
    addition = data.pop('adding', None)
    if addition:
        path = clip_path(file, addition['id'])
        if path.is_file():
            data['practice'] = addition['practice']
        else:
            path.with_suffix('.part').unlink(missing_ok=True)
    if 'removing' in data:
        finish_removal(file, data)
    return data


def selected(file):
    data = load(file)
    return next((p['model'] for p in data['profiles'] if p['id'] == data['active']), {})


def accepted(clips, kind):
    return [c for c in clips.get(kind, []) if not c.get('issue')]


def next_step(lessons, clips, index, extra=False):
    # A deletion can reopen an earlier lesson. Finish the current prompt before switching.
    counts = [len(accepted(clips, lesson['id'])) for lesson in lessons]
    goals = [max(n, lesson['repeat']) for n, lesson in zip(counts, lessons)]
    if extra:
        goals[index] = max(goals[index], counts[index] + 1)
    pending = [i for i, n in enumerate(counts) if n < goals[i]]
    if pending and index not in pending:
        index = pending[0]
    kind = lessons[index]['id']
    takes = [] if kind in WORDS else [parse(kind, c['text'])[0] for c in accepted(clips, kind)]
    return dict(index=index, count=counts[index], done=sum(counts), total=sum(goals), takes=takes,
                phase='record' if pending else 'review', error='')


def finish_draft(data):
    draft = data['draft']
    if draft.pop('parent', None):
        for lesson in draft['lessons']:
            lesson['repeat'] = min(8, max(4 if lesson['id'] in WORDS else 2, lesson['repeat']))


def store(file, session, model):
    data = load(file)
    if len(data['profiles']) >= 12:
        raise ValueError
    parent = data['draft'].get('parent')
    previous = data.pop('practice')
    remaining = {k: rows for k, rows in previous['clips'].items() if rows and k not in session['clips']}
    if remaining:
        lessons = [l for l in data['draft']['lessons'] if l['id'] not in session['clips']]
        data['draft']['lessons'] = lessons
        data['practice'] = dict(next_step(lessons, remaining, 0), stamp=previous['stamp'], clips=remaining,
                                words={}, samples={}, checks={}, hashes=session['remaining_hashes'])
    else:
        finish_draft(data)
    data['last_version'] += 1
    data['profiles'].insert(0, dict(id=session['id'], version=data['last_version'], parent=parent,
                                    name=session['name'], created=datetime.now(timezone.utc).isoformat(),
                                    lessons=session['lessons'], words=session['words'], model=model,
                                    clips=session['clips'], checks=session['checks'],
                                    word_engine='MLP' if session['words'] else '',
                                    engine=session['engine'] if model else '', remote=bool(model and os.getenv('WEBCLOCK_VOICE_TRAIN_HOST')),
                                    total=session['total']))
    save_json(file, data)
