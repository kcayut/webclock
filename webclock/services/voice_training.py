"""Personal voice profiles. Raw command audio is transient, word templates contain one replay."""
from base64 import b64encode
from datetime import datetime, timezone
import io
import json
import os
import re
import subprocess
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


def pcm_wave(pcm):
    if not 3840 <= len(pcm) <= 256000 or len(pcm) % 2:
        raise ValueError
    out = io.BytesIO()
    with wave.open(out, 'wb') as stream:
        stream.setparams((1, 2, 16000, 0, 'NONE', 'not compressed'))
        stream.writeframes(pcm)
    return out.getvalue()


def word_model(key, takes, repeat):
    last = takes[-1]
    voice_phrases.validate_take(last, key)
    if len(takes) < repeat:
        return
    data = voice_phrases.TAGS[key] + b'T' + b''.join(t[:993] for t in takes) + b''.join(t[993:] for t in takes)
    return b64encode(voice_phrases.train(data, key, count=repeat)).decode('ascii')


def path(directory, identity):
    return directory / DIRECTORY / (revision([identity['owner_id'], identity['device_id'],
                                              identity['credential_generation']]) + '.json')


def load(file):
    data = load_json(file, {'active': '', 'profiles': []})
    if not isinstance(data, dict) or not isinstance(data.get('profiles'), list) or not isinstance(data.get('active'), str):
        raise ValueError
    return data


def selected(file):
    data = load(file)
    return next((p['model'] for p in data['profiles'] if p['id'] == data['active']), {})


def store(file, session, model):
    data = load(file)
    if len(data['profiles']) >= 12:
        raise ValueError
    data['profiles'].insert(0, dict(id=session['id'], name=session['name'], created=datetime.now(timezone.utc).isoformat(),
                                    lessons=session['lessons'], words=session['words'], model=model,
                                    word_engine='MLP' if session['words'] else '',
                                    engine=session['engine'] if model else '', remote=bool(model and os.getenv('WEBCLOCK_VOICE_TRAIN_HOST')),
                                    total=session['total']))
    save_json(file, data)
