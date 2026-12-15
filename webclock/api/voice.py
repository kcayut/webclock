"""Manage speech recognition and inspect recent device recordings in memory."""
from base64 import b64decode, b64encode
from collections import OrderedDict, deque
from dataclasses import dataclass
from datetime import datetime, timezone
import json
import os
import re
import subprocess
from threading import BoundedSemaphore, Lock, Thread, Timer
import time
from uuid import uuid4
from urllib.parse import urlsplit

from flask import Blueprint, Response, abort, g, jsonify, render_template, request
from requests import RequestException

from webclock.api.voice_training import register_training
from webclock.services import voice_training
from webclock.csrf import same_origin
from webclock.services import voice, voice_actions, voice_items, voice_phrases, voice_providers, voice_tts
from webclock.services.device_access_service import AccessError
from webclock.services.schedule_service import TAIPEI
from webclock.services.storage import load_json, revision, save_json, storage_lock
from webclock.translations.voice import VOICE_TEXT


class VoiceSettingsChanged(Exception):
    pass


@dataclass
class FeedbackReceipt:
    revision: str
    language: str
    stamp: tuple | None
    expires: float
    time_text: str = ''
    generating: bool = False
    response: dict | None = None


@dataclass(eq=False)
class Recording:
    scope: tuple
    metadata: dict
    wav: bytes
    identity_revision: str
    receipt: FeedbackReceipt | None
    manifest: str | None


_FEEDBACK_LABELS = {
    'alarm.create': ('Alarm set.', '已設定鬧鐘。', 'アラームを設定しました。'),
    'calendar.create': ('Event saved.', '已新增行事曆。', '予定を追加しました。'),
    'reminder.create': ('Memo saved.', '已新增備忘。', 'メモを追加しました。'),
    'sound.snooze': ('Alarm snoozed.', '已稍後提醒。', 'スヌーズしました。'),
    'sound.stop': ('Sound stopped.', '已停止聲響。', '音を止めました。'),
    'timer.start': ('Timer started.', '倒數已開始。', 'タイマーを開始しました。'),
}
_FEEDBACK_DEFAULT = ('Done.', '已執行。', '完了しました。')


def display_origin(url):
    """Return only the transport and host for a paired clock."""
    try:
        parts = urlsplit(url)
        host = parts.hostname
        if parts.scheme not in ('http', 'https', 'tcp') or not host or parts.username is not None:
            return ''
        if not host.isascii():
            host = host.encode('idna').decode('ascii')
        if not re.fullmatch(r'[a-zA-Z0-9.:-]+', host):
            return ''
        authority = f'[{host}]' if ':' in host else host
        port = f':{parts.port}' if parts.port else ''
        result = f'{parts.scheme}://{authority}{port}'
        return result if len(result) <= 272 else ''
    except ValueError:
        return ''


def register_voice(app, auth, context, upload_window, owner_directory, providers_path, *,
                   groups, item_execute=None, other_names=None):
    api = Blueprint('voice', __name__)
    test_lock = Lock()
    feedback_slots = BoundedSemaphore(2)
    preparations = {}
    recordings = deque(maxlen=8)
    phrase_transfers = {}
    phrase_training = Lock()
    turns = OrderedDict()
    backend_errors = (OSError, ValueError, RecursionError, subprocess.SubprocessError)

    def owner():
        return g.owner_id or auth().owner_id()

    def settings_path():
        return owner_directory(owner()) / voice.SETTINGS_FILENAME

    def cache_path():
        return voice.local_cache(settings_path().parent)

    def settings():
        value = load_json(settings_path(), {'provider': 'off'})
        if isinstance(value, dict):
            base = value.copy()
            voice_providers.web_models(base.pop('selection', {}))
            if base in ({'provider': 'off'}, {'provider': 'local'}, {'provider': 'configured'}):
                return value
            if set(base) == {'provider', 'url'} and base['provider'] == 'external':
                voice.external_address(base['url'])
                return value
        raise ValueError('invalid_voice_settings')

    def file_stamp(path):
        try:
            info = path.stat()
        except FileNotFoundError:
            return None
        return info.st_ino, info.st_mtime_ns, info.st_ctime_ns, info.st_size

    def settings_stamp():
        return file_stamp(settings_path()), file_stamp(providers_path())

    def settings_revision(config, stamp):
        return revision(config) if stamp is None else revision([config, stamp])

    def server_models():
        try:
            return voice_providers.load(providers_path()), False
        except (OSError, ValueError, RecursionError):
            # Never fall through to legacy credentials when the operator file is broken.
            return dict.fromkeys(voice_providers.PATHS, voice_providers.OFF), True

    def model_settings(config):
        models, _ = server_models()
        return models | voice_providers.web_models(config.get('selection', {}))

    def error(code, status):
        return jsonify(code=code), status

    def recording_scope():
        return (settings_path(), g.diagnostic_scope, owner())

    def dispatch_action(decision, device, text, turn_id, spoken_at, language, deferred_feedback,
                        verify_current, tts):
        action = decision['action']
        arguments = decision['arguments']

        def run_local():
            return {'intent': 'call', 'command': {'action': action, 'arguments': arguments}}

        def save_item():
            if item_execute is None:
                return {'intent': 'unsupported'}
            try:
                item = item_execute(action, arguments, text, device, turn_id, spoken_at, language)
            except ValueError as exc:
                return {'intent': getattr(exc, 'code', 'clarify')}
            except OSError:
                return {'intent': 'save_failed'}
            return {'intent': 'saved', 'item': item}

        def speak_time():
            time_text = voice_tts.time_text(datetime.now(TAIPEI), language)
            if deferred_feedback:
                return {'intent': 'answered', 'time_text': time_text}
            verify_current()
            with upload_window():
                try:
                    speech = voice_tts.synthesize(time_text, language, backend=tts)
                except (RequestException, OSError, ValueError) as exc:
                    app.logger.warning('Voice time synthesis failed (%s)', type(exc).__name__)
                    speech = None
            verify_current()
            if not speech:
                return {'intent': 'tts_unavailable'}
            return {'intent': 'call', 'command': {'action': action, 'arguments': {'pcm_b64': b64encode(speech).decode('ascii')}}}

        handlers = dict.fromkeys(voice_actions.ITEM_ACTIONS, save_item)
        handlers['clock.speak_time'] = speak_time
        return handlers.get(action, run_local)()

    def personalized(device):
        if device:
            try:
                return voice_training.selected(voice_training.path(settings_path().parent, device))
            except (OSError, ValueError, TypeError, KeyError, AttributeError):
                pass
        return {}

    def resolve_action(text, actions, sources, can_stop, started, spoken_at, verify_current, llm, device,
                       *, allow_model=True, can_snooze=False):
        if can_snooze:
            minutes = voice_actions.snooze_minutes(text)
            if minutes:
                command = dict(action='sound.snooze', arguments=dict(source='alarm', minutes=minutes))
                return {'kind': 'stop', 'command': command if 'alarm' in sources else None}, 'fixed'
        if can_stop:
            matched, command = voice_actions.stop_phrase(text, sources)
            if matched:
                return {'kind': 'stop', 'command': command}, 'fixed'
        if sources or not actions:
            return None, None
        try:
            personal = voice_training.classify(personalized(device), text, actions)
        except (ValueError, TypeError, KeyError, AttributeError):
            personal = None
        if personal:
            return personal, 'personal'
        decision = voice_actions.basic_decision(text, actions)
        if decision is not None:
            return decision, 'fixed'
        if time.monotonic() - started >= 8:
            return {'kind': 'expired'}, None
        names = other_names(device) if device is not None and other_names else ()
        model_actions = voice_actions.model_catalogue(text, actions, names)
        if not model_actions:
            return {'kind': 'unsupported'}, None
        if not allow_model:
            return {'kind': 'needs_model'}, None
        verify_current()
        with upload_window():
            try:
                decision = voice_actions.model_decision(text, model_actions, spoken_at, backend=llm)
            except (RequestException, OSError, ValueError, RecursionError) as exc:
                app.logger.warning('Voice command parsing failed (%s)', type(exc).__name__)
                decision = {'kind': 'model_unavailable'}
        verify_current()
        if decision is None:
            return {'kind': 'clarify'}, None
        if not voice_actions.matches_request(text, decision):
            decision = {'kind': 'clarify'}
        return decision, 'ollama' if llm and llm.provider == 'ollama' else 'llm'

    def recent_recordings():
        scope = recording_scope()
        return [clip for clip in reversed(recordings) if clip.scope == scope]

    def authorize_owner():
        if g.deployment_mode == 'managed' and not auth().is_admin(owner()):
            abort(403)

    @api.before_request
    def authorize():
        if not same_origin():
            abort(403)
        authorize_owner()

    @api.after_request
    def private(response):
        response.headers['Cache-Control'] = 'no-store'
        return response

    @api.app_errorhandler(VoiceSettingsChanged)
    def changed_settings(_error):
        return error('settings_changed', 409)

    @api.errorhandler(OSError)
    @api.errorhandler(ValueError)
    def storage_error(_error):
        return error('voice_settings_unavailable', 503)

    def describe_model(role, backend):
        if backend:
            return {'provider': backend.provider, 'model': backend.model, 'status': backend.status()}
        prefix = 'WEBCLOCK_VOICE_' + role.upper()
        model = os.getenv(prefix + '_MODEL') if role != 'stt' and os.getenv(prefix + '_URL') else None
        return {'provider': 'legacy', 'model': model, 'status': 'configured'} if model else {'status': 'unset'}

    def snapshot():
        stamp = settings_stamp()
        config = settings()
        models, invalid = server_models()
        selection = voice_providers.web_models(config.get('selection', {}))
        if settings_stamp() != stamp:
            raise VoiceSettingsChanged
        provider = config['provider']
        status = provider
        if provider == 'local':
            cache = cache_path()
            status = preparations.get(cache) or ('ready' if voice.local_ready(cache) else 'not_ready')
        # A draft can switch back to a server default without saving or exposing backend URLs and keys.
        defaults = {role: {'status': 'invalid'} if invalid else describe_model(role, models.get(role))
                    for role in voice_providers.PATHS}
        details = defaults | {role: describe_model(role, backend) for role, backend in selection.items()}
        if provider == 'configured':
            status = 'configured_ready' if details['stt']['status'] == 'configured' else 'configured_unavailable'
        return dict(config, status=status, revision=settings_revision(config, stamp[1]), models=details, defaults=defaults,
                    model_config_invalid=invalid)

    def prepare(cache):
        status = None
        try:
            voice.prepare_local(cache)
        except backend_errors as exc:
            status = 'prepare_failed'
            app.logger.warning('Voice model preparation failed (%s)', type(exc).__name__)
        with storage_lock:
            preparations[cache] = status

    @api.get('/admin/voice')
    def page():
        view = context()
        return render_template('voice.html', **view, voice_text=VOICE_TEXT[view['language']], voice_languages=VOICE_TEXT)

    @api.get('/admin/voice/training')
    def training_page():
        view = context()
        return render_template('voice_training.html', **view, voice_text=VOICE_TEXT[view['language']], voice_languages=VOICE_TEXT)

    @api.get('/api/voice/config-example/<example>')
    def config_example(example):
        if example not in voice_providers.EXAMPLES:
            abort(404)
        response = jsonify(voice_providers.EXAMPLES[example])
        response.headers['Content-Disposition'] = f'attachment; filename="{voice_providers.FILENAME}"'
        return response

    @api.get('/api/voice')
    def status():
        return jsonify(snapshot())

    def paired_devices(device_id=None):
        access = groups()
        for row in access.list_devices(owner()):
            if row.get('device_type') != 'rlcd' or (device_id and row['id'] != device_id):
                continue
            try:
                identity = access.management_identity(owner(), row['id'])
            except AccessError:
                continue
            yield row, identity

    @api.get('/api/voice/simulate')
    def simulation_devices():
        return jsonify(devices=[dict(id=row['id'], name=row['name'] or row['id'], online=row['online'])
                                for row, _ in paired_devices()])

    @api.post('/api/voice/simulate')
    def simulate():
        """Resolve a transcript without dispatch, synthesis, receipts or device history."""
        if not request.is_json or not request.content_length or request.content_length > 16384:
            return error('invalid_request', 400)
        data = request.get_json(silent=True)
        if not isinstance(data, dict) or set(data) - {'text', 'device_id', 'sound', 'use_model'}:
            return error('invalid_request', 400)
        text, device_id = data.get('text'), data.get('device_id', '')
        use_model, sound = data.get('use_model', False), data.get('sound', '')
        if (not isinstance(text, str) or not text.strip() or len(text) > 2000
                or not isinstance(device_id, str) or len(device_id) > 128 or not isinstance(use_model, bool)
                or sound not in ('', 'alarm', 'timer', 'pomodoro', 'preview')
                or any(0xd800 <= ord(c) <= 0xdfff or c == '\0' for c in text)):
            return error('invalid_request', 400)
        stamp = settings_stamp()
        config = settings()
        if request.headers.get('X-Voice-Revision') != settings_revision(config, stamp[1]):
            return error('settings_changed', 409)
        identity = report = None
        if device_id:
            target = next(paired_devices(device_id), None)
            if not target:
                return error('command_target_unavailable', 409)
            _, identity = target
            # Use only the most recent report from this pairing and owner, never a browser-supplied manifest.
            report = next((clip for clip in recent_recordings() if clip.metadata['device_id'] == device_id
                           and clip.identity_revision == identity['identity_revision']), None)

        def verify():
            authorize()
            if settings_stamp() != stamp or settings() != config:
                raise VoiceSettingsChanged
            if device_id and not any(current == identity for _, current in paired_devices(device_id)):
                abort(403)

        if report and report.manifest is None:
            verify()
            return jsonify(intent='transcript_only', capabilities='reported', text=text, parser=None,
                           normalized=voice_actions.normalized_phrase(voice_actions.command_text(text)), elapsed_ms=0)
        actions, can_stop = voice_actions.catalogue(report.manifest) if report else voice_actions.rlcd_catalogue()
        llm = model_settings(config).get('llm') if use_model else None
        verify()
        started = time.monotonic()
        now = datetime.now(TAIPEI)
        decision, parser = resolve_action(text, actions, {sound} if sound else set(), can_stop, started, now,
                                          verify, llm, identity, allow_model=use_model,
                                          can_snooze=not report or 'sound.snooze@1' in report.manifest[2:].split(','))
        verify()
        kind = decision['kind'] if decision else 'ringing' if sound else 'unsupported'
        if report and kind in ('unsupported', 'ringing'):
            if not can_stop and voice_actions.stop_phrase(text, {sound} if sound else set())[0]:
                kind = 'not_advertised'
            elif not sound:
                known = voice_actions.basic_decision(text, voice_actions.rlcd_catalogue()[0])
                if known and known['kind'] == 'call' and (known['action'] not in actions or
                        known['arguments'].keys() - actions[known['action']]['parameters'].keys()):
                    kind = 'not_advertised'
        if kind == 'stop':
            decision = decision['command']
            kind = 'call' if decision else 'no_sound'
        result = dict(text=text, normalized=voice_actions.normalized_phrase(voice_actions.command_text(text)),
                      parser=parser, capabilities='reported' if report else 'example',
                      elapsed_ms=round((time.monotonic() - started) * 1000))
        if kind == 'call':
            result.update(action=decision['action'], arguments=decision['arguments'])
            if decision['action'] in voice_actions.ITEM_ACTIONS:
                try:
                    result['schedule'] = voice_items.preview_schedule(decision['action'], decision['arguments'], text, now)
                except ValueError:
                    kind = 'clarify'
            if result['elapsed_ms'] >= (6000 if sound else 12000):
                kind = 'expired'
        return jsonify(intent=kind, **result)

    def phrase_targets(kind, device_id=None):
        if kind not in voice_phrases.TAGS:
            abort(404)
        for row, identity in paired_devices(device_id):
            yield dict(id=row['id'], name=row['name'] or row['id'], online=row['online'],
                       revision=revision([g.diagnostic_scope, identity, kind]))

    def phrase_transfer(target, kind):
        key = (*recording_scope(), target['id'], kind)
        item = phrase_transfers.get(key)
        if item and (item['revision'] != target['revision'] or time.monotonic() >= item['until']):
            phrase_transfers.pop(key)['timer'].cancel()
            item = None
        return key, item

    @api.get('/api/voice/phrases')
    def phrase_devices():
        if not request.is_secure:
            return error('wake_https', 403)
        kind = request.args.get('kind')
        devices = list(phrase_targets(kind))
        for target in devices:
            _, item = phrase_transfer(target, kind)
            if item:
                target.update(transfer=item['id'], fetched=item['data'] is None)
        return jsonify(devices=devices)

    @api.post('/api/voice/phrases/<kind>/<device_id>')
    def send_phrase(kind, device_id):
        if not request.is_secure:
            return error('wake_https', 403)
        if (request.mimetype != 'application/octet-stream' or not request.content_length
                or request.content_length > voice_phrases.MAX_SAMPLE):
            return error('wake_invalid', 400)
        target = next(phrase_targets(kind, device_id), None)
        if not target or target['revision'] != request.headers.get('X-Phrase-Revision'):
            return error('wake_target', 409)
        with upload_window():
            data = request.stream.read(voice_phrases.MAX_SAMPLE + 1)
        authorize()
        if not any(t['revision'] == target['revision'] for t in phrase_targets(kind, device_id)):
            return error('wake_target', 409)
        if not voice_phrases.valid_sample(data, kind):
            return error('wake_invalid', 400)
        key, previous = phrase_transfer(target, kind)
        if not previous and len(phrase_transfers) >= 8:
            for old, entry in phrase_transfers.items():
                if entry['data'] is None or time.monotonic() >= entry['until']:
                    phrase_transfers.pop(old)['timer'].cancel()
                    break
            else:
                return error('busy', 409)
        return jsonify(transfer=queue_phrase(key, previous, target, data)), 202

    def queue_phrase(key, previous, target, data, *, manual=False):
        # A clock may still be reporting a save for this activation. A manual
        # retry renews its receipt, older clients also keep the background offer.
        ticket = previous['id'] if manual and previous else uuid4().hex

        def expire():
            with storage_lock:
                if phrase_transfers.get(key, {}).get('timer') is timer:
                    phrase_transfers.pop(key)

        timer = Timer(300, expire)
        timer.daemon = True
        timer.start()
        if previous:
            previous['timer'].cancel()
        phrase_transfers[key] = dict(id=ticket, data=data, revision=target['revision'], manual=manual,
                                   until=time.monotonic() + 300, timer=timer)
        return ticket

    def word_status(identity, profile):
        status = {}
        for kind in voice_phrases.TAGS:
            target = dict(id=identity['device_id'], revision=revision([g.diagnostic_scope, identity, kind]))
            _, item = phrase_transfer(target, kind)
            if item and item.get('profile') == profile:
                status[kind] = 'saved' if item.get('saved') else 'fetched' if item['data'] is None or item['manual'] else 'queued'
        return status

    def queue_words(identity, words, profile, persist):
        targets = {kind: next(phrase_targets(kind, identity['device_id'])) for kind in voice_phrases.TAGS}
        keys = {kind: phrase_transfer(target, kind)[0] for kind, target in targets.items()}
        if len(set(phrase_transfers) - set(keys.values())) + len(words) > 8:
            return False
        persist()
        for kind, key in keys.items():
            if kind not in words and not phrase_transfers.get(key, {}).get('profile'):
                continue
            previous = phrase_transfers.pop(key, None)
            if previous:
                previous['timer'].cancel()
            if kind in words:
                queue_phrase(key, None, targets[kind], words[kind])
                phrase_transfers[key]['profile'] = profile
        return True

    def current_phrase_target(identity, kind):
        authorize_owner()
        target = next(phrase_targets(kind, identity['device_id']), None)
        if (target and g.device_identity == identity and
                target['revision'] == revision([g.diagnostic_scope, identity, kind])):
            return target

    def phrase_response(identity, kind, payload, item, profile=None, confirmed=False):
        response = Response(payload, mimetype='application/octet-stream')
        if not item.get('profile'):
            return response
        response.set_etag(item['id'])
        if request.headers.get('X-WebClock-Training') == 'review':
            if profile is None:
                data = voice_training.load(voice_training.path(settings_path().parent, identity))
                profile = next((p for p in data['profiles'] if p['id'] == data['active'] == item['profile']), None)
            if profile:
                kinds = [k for k in voice_phrases.TAGS if k in profile['words']]
                text = next((l['text'] for l in profile['lessons'] if l['id'] == kind), '')
                if kind in kinds and text:
                    label = f"v{profile['version']} - {profile['name']}"
                    if len(label) > 48:
                        label = label[:47] + '…'
                    response.headers['X-WebClock-Phrase'] = json.dumps(
                        [label, text, kinds.index(kind) + 1, len(kinds), confirmed], ensure_ascii=True)
        return response

    def compatible_phrase(payload):
        return payload[3:4] != b'2' or request.headers.get('X-WebClock-Phrase-Format') == '2'

    def active_phrase(identity):
        # A physical request can outlive the one-shot background offer. A second
        # word must follow the first download from the same activation.
        wake = current_phrase_target(identity, 'wake')
        if not wake:
            return error('wake_target', 403)
        data = voice_training.load(voice_training.path(settings_path().parent, identity))
        profile = next((p for p in data['profiles'] if p['id'] == data['active']), None)
        words = profile['words'] if profile else {}
        previous = request.headers.get('X-WebClock-Voice-Id')
        if previous is not None:
            first = phrase_transfer(wake, 'wake')[1]
            if (not first or first.get('profile') != data['active'] or not first['manual']
                    or first['id'] != previous or 'stop' not in words):
                return error('settings_changed', 409)
        if not words:
            return '', 204
        kind = 'wake' if previous is None and 'wake' in words else 'stop'
        target = wake if kind == 'wake' else current_phrase_target(identity, kind)
        if not target:
            return error('wake_target', 403)
        key, item = phrase_transfer(target, kind)
        if (not item and len(phrase_transfers) >= 8) or (item and not item.get('profile') and item['data'] is not None):
            return error('busy', 409)
        try:
            payload = b64decode(words[kind], validate=True)
        except (TypeError, ValueError, KeyError):
            return error('wake_invalid', 409)
        if not voice_phrases.valid_sample(payload, kind):
            return error('wake_invalid', 409)
        if not compatible_phrase(payload):
            return error('wake_invalid', 409)
        same = item if item and item.get('profile') == data['active'] else None
        review = request.headers.get('X-WebClock-Training') == 'review'
        receipt = queue_phrase(key, same, target, None if review else same and same['data'], manual=True)
        phrase_transfers[key]['profile'] = data['active']
        response = phrase_response(identity, kind, payload, phrase_transfers[key], profile,
                                   kind in data.get('confirmed', {}))
        if kind == 'wake' and 'stop' in words:
            response.headers['X-WebClock-Next-Ticket'] = receipt
            if review:
                # The manual review owns this pair, even when dismissed before the second preview.
                other_key = (*key[:-1], 'stop')
                other = phrase_transfers.get(other_key)
                if other and other.get('profile') == data['active'] and not other['manual'] and other['data'] is not None:
                    phrase_transfers.pop(other_key)['timer'].cancel()
        return response

    def receive_phrase(kind):
        identity = g.device_identity
        if kind == 'active' and request.method == 'GET':
            return active_phrase(identity)
        target = current_phrase_target(identity, kind)
        if request.method == 'HEAD':
            return '', 204
        if not target:
            return ('', 204) if request.method == 'GET' else error('wake_target', 403)
        if request.method == 'POST':
            if (request.mimetype != 'application/octet-stream' or not request.content_length
                    or request.content_length > voice_phrases.MAX_TRAINING):
                return error('wake_invalid', 400)
            with upload_window():
                training = request.stream.read(voice_phrases.MAX_TRAINING + 1)
            if not current_phrase_target(identity, kind):
                return error('wake_target', 403)
            if not phrase_training.acquire(blocking=False):
                return error('busy', 409)
            try:
                with upload_window():
                    try:
                        train = (voice_phrases.train if request.headers.get('X-WebClock-Phrase-Format') == '2'
                                 else voice_phrases.legacy_train)
                        data = train(training, kind)
                    except ValueError:
                        return error('wake_mismatch', 422)
            finally:
                phrase_training.release()
            if not current_phrase_target(identity, kind):
                return error('wake_target', 403)
            return Response(data, mimetype='application/octet-stream')
        _, item = phrase_transfer(target, kind)
        if not item or item['data'] is None:
            return '', 204
        if not compatible_phrase(item['data']):
            return error('wake_invalid', 409)
        data, item['data'] = item['data'], None
        return phrase_response(identity, kind, data, item)

    @api.post('/api/voice/models')
    def select_models():
        if not request.is_json or request.content_length is None or request.content_length > 8192:
            return error('invalid_models', 400)
        try:
            selection = voice_providers.parse_selection(request.get_data())
        except (ValueError, RecursionError):
            return error('invalid_models', 400)
        if preparations.get(cache_path()) == 'preparing' or test_lock.locked():
            return error('busy', 409)
        stamp = settings_stamp()
        config = settings()
        if (request.headers.get('X-Voice-Revision') != settings_revision(config, stamp[1])
                or settings_stamp() != stamp):
            return error('settings_changed', 409)
        if selection:
            config['selection'] = selection
        else:
            config.pop('selection', None)
        save_json(settings_path(), config)
        return jsonify(snapshot())

    def visible_recordings():
        revisions = {}
        for clip in recent_recordings():
            device_id = clip.metadata['device_id']
            if device_id not in revisions:
                try:
                    revisions[device_id] = groups().management_identity(owner(), device_id)['identity_revision']
                except AccessError:
                    revisions[device_id] = None
            if revisions[device_id] == clip.identity_revision:
                yield clip

    @api.get('/api/voice/recordings')
    def history():
        return jsonify(recordings=[clip.metadata for clip in visible_recordings()])

    @api.get('/api/voice/recordings/<clip_id>')
    def playback(clip_id):
        for clip in visible_recordings():
            if clip.metadata['id'] == clip_id:
                response = Response(clip.wav, mimetype='audio/wav', headers={'X-Content-Type-Options': 'nosniff'})
                return response.make_conditional(request, accept_ranges=True, complete_length=len(clip.wav))
        abort(404)

    @api.post('/api/voice')
    def configure():
        config = request.get_json(silent=True)
        if not isinstance(config, dict):
            return error('invalid_request', 400)
        cache = cache_path()
        if preparations.get(cache) == 'preparing' or (config != {'provider': 'off'} and test_lock.locked()):
            return error('busy', 409)

        def save_source():
            selection = settings().get('selection')
            save_json(settings_path(), dict(config, selection=selection) if selection else config)

        if config.get('provider') == 'external' and set(config) == {'provider', 'url'}:
            previous = settings()
            try:
                voice.external_address(config['url'])
            except ValueError:
                return error('invalid_address', 400)
            with test_lock:
                try:
                    with upload_window():
                        voice.wyoming(config['url'])
                except backend_errors:
                    return error('recognizer_unavailable', 502)
                authorize()
                if settings() != previous:
                    return error('settings_changed', 409)
                save_source()
        elif config in ({'provider': 'off'}, {'provider': 'local'}, {'provider': 'configured'}):
            if config['provider'] == 'configured':
                stamp = settings_stamp()
                state = snapshot()
                if request.headers.get('X-Voice-Revision') != state['revision'] or settings_stamp() != stamp:
                    return error('settings_changed', 409)
                if state['models']['stt']['status'] != 'configured':
                    return error('configured_unavailable', 400)
            save_source()
            if config['provider'] == 'off':
                for clip in recent_recordings():
                    recordings.remove(clip)
            if config['provider'] == 'local' and not voice.local_ready(cache):
                preparations[cache] = 'preparing'
                Thread(target=prepare, args=(cache,), daemon=True).start()
        else:
            return error('invalid_request', 400)
        return jsonify(snapshot())

    def receive_recording(device_name=None):
        device = getattr(g, 'device_identity', None) if device_name is not None else None
        authorize_owner()
        initial_settings_stamp = settings_stamp()
        config = settings()
        provider = config['provider']
        models = model_settings(config)
        if settings_stamp() != initial_settings_stamp:
            raise VoiceSettingsChanged
        stt = models.get('stt') if provider == 'configured' else None
        if device is not None and request.method == 'GET' and request.args.get('info') == '1':
            # Credentials and request paths stay on the server.
            def label(role):
                if provider == 'off':
                    return 'off'
                if role == 'stt' and provider == 'external':
                    return 'Wyoming'
                if role == 'stt' and provider == 'local':
                    return 'Whisper small' if voice.local_ready(cache_path()) else 'unavailable'
                detail = describe_model(role, models.get(role))
                if detail['status'] in ('off', 'unset'):
                    return {'llm': 'rules', 'tts': 'off'}.get(role, 'unavailable')
                if detail['status'] != 'configured':
                    return 'unavailable'
                name = detail['provider'].capitalize()
                model = detail.get('model') or ''
                return name + ' ' + model if re.fullmatch(r'[a-zA-Z0-9][a-zA-Z0-9_.:-]{0,39}', model) else name

            labels = {role: label(role) for role in ('stt', 'llm', 'tts')}
            origins = {}
            for role, name in labels.items():
                if name in ('off', 'rules', 'unavailable') or (role == 'stt' and provider == 'local'):
                    continue
                backend = models.get(role)
                if role == 'stt' and provider == 'external':
                    url = config['url']
                else:
                    url = backend.url if backend else os.getenv('WEBCLOCK_VOICE_' + role.upper() + '_URL', '')
                if origin := display_origin(url):
                    origins[role + '_url'] = origin
            return jsonify(**labels, **origins,
                           language=stt.language if stt and stt.language else 'auto'), 200, {'Cache-Control': 'no-store'}
        cache = cache_path()
        if provider == 'off':
            return error('not_ready', 409)
        if provider == 'local' and not voice.local_ready(cache):
            return error('not_ready', 409)
        if provider == 'configured' and (stt is None or stt.status() != 'configured'):
            return error('not_ready', 409)
        turn_id = request.headers.get('X-WebClock-Voice-Id') if device is not None else None
        manifest = request.headers.get('X-WebClock-Actions') if device is not None else None
        sources, actions, can_stop = set(), {}, False
        language_out = request.headers.get('X-WebClock-Voice-Language', 'zh') if device is not None else 'zh'
        if language_out not in voice.LANGUAGES:
            return error('invalid_language', 400)
        if manifest is not None:
            try:
                actions, can_stop = voice_actions.catalogue(manifest)
                sources = voice_actions.sound_context(request.headers.get('X-WebClock-Sound'))
            except ValueError:
                return error('invalid_actions', 400)
        deferred_feedback = manifest is not None and 'feedback.show@1' in manifest[2:].split(',')
        if device is not None and request.method == 'GET':
            return jsonify(status='ready', action_protocol=1) if manifest is not None else jsonify(status='ready')
        if manifest is not None and not voice_actions.VOICE_ID.fullmatch(turn_id or ''):
            return error('invalid_actions', 400)
        if device is None and request.headers.get('X-Voice-Revision') != settings_revision(config, initial_settings_stamp[1]):
            return error('settings_changed', 409)
        language = request.args.get('language')
        if (request.mimetype != 'audio/wav'
                or (language not in voice.LANGUAGES and (device is None or language is not None))):
            return error('invalid_request', 400)
        if test_lock.locked():
            return error('busy', 409)

        def verify_current():
            if device is None:
                authorize()
            elif g.device_identity != device:
                abort(403)
            else:
                authorize_owner()
            if settings_stamp() != initial_settings_stamp or settings() != config:
                raise VoiceSettingsChanged

        with upload_window():
            recording = request.stream.read(voice.MAX_WAV_BYTES + 1)
        verify_current()
        try:
            pcm = voice.wav_pcm(recording)
        except ValueError:
            return error('invalid_audio', 400)
        turn = None
        started = time.monotonic()
        spoken_at = datetime.now(TAIPEI)
        if manifest is not None:
            while turns and next(iter(turns.values())) <= started:
                turns.popitem(last=False)
            turn = (recording_scope(), device['identity_revision'], turn_id)
            if turn in turns:
                return error('voice_request_replayed', 409)
            if len(turns) >= 256:
                return error('busy', 409)
        if test_lock.locked():
            return error('busy', 409)
        if (manifest and not sources and language is None and language_out == 'zh' and
                (not stt or stt.language in (None, 'zh', 'device')) and personalized(device)):
            language = 'zh'
        with test_lock:
            if turn is not None:
                turns[turn] = started + 75
            received = datetime.now(timezone.utc).isoformat(timespec='seconds')
            text, failure = '', None
            with upload_window():
                try:
                    if provider == 'external':
                        text = voice.wyoming(config['url'], pcm, language)
                    elif stt is not None:
                        if stt.provider == 'wyoming':
                            hint = language or (request.headers.get('X-WebClock-Voice-Language')
                                                if stt.language == 'device' else stt.language)
                            text = wyoming_transcript(stt.url, pcm, hint)
                        else:
                            text = voice_providers.transcribe(stt, pcm, language)
                    else:
                        text = voice.transcribe_local(cache, recording, language)
                except backend_errors:
                    failure = 'recognizer_unavailable'
            verify_current()

        command = intent = result_item = feedback_id = answer = None
        if device is not None:
            too_long = len(text) > 2000
            text = text[:2000]
            clip_id = uuid4().hex
            outcome = {}
            parser = decision = None
            parsed_at = time.monotonic()
            timings = {'stt_ms': round((parsed_at - started) * 1000)}
            if manifest is not None and too_long:
                outcome = {'intent': 'unsupported'}
            elif manifest is not None and text and not failure:
                decision, parser = resolve_action(text, actions, sources, can_stop, started, spoken_at,
                                                  verify_current, models.get('llm'), device,
                                                  can_snooze='sound.snooze@1' in manifest[2:].split(','))
                timings['parse_ms'] = round((time.monotonic() - parsed_at) * 1000)
                if decision is not None:
                    kind = decision['kind']
                    if kind == 'stop':
                        command = decision['command']
                        outcome = {'intent': 'call' if command else 'no_sound', 'command': command}
                    elif kind != 'call':
                        outcome = {'intent': kind}
                    elif time.monotonic() - started >= 12:
                        outcome = {'intent': 'expired'}
                    else:
                        outcome = dispatch_action(decision, device, text, turn_id, spoken_at, language_out,
                                                  deferred_feedback, verify_current, models.get('tts'))
            command, intent = outcome.get('command'), outcome.get('intent')
            result_item = outcome.get('item')
            if command and time.monotonic() - started >= (6 if sources else 12):
                command, intent = None, 'expired'
            metadata = dict(id=clip_id, device_id=device['device_id'], device_name=device_name,
                            received_at=received, duration_ms=len(pcm) // 32, text=text, code=failure, timings=timings)
            if decision and decision['kind'] == 'call':
                metadata['action'] = decision['action']
                metadata['arguments'] = decision['arguments']
            if sources:
                metadata['sounds'] = sorted(sources)
            if command:
                command.update(id=clip_id, voice_id=turn_id, version=1)
                metadata['command'] = {'action': command['action'], 'status': 'pending'}
            if parser:
                metadata['parser'] = parser
            if result_item:
                metadata['item'] = result_item
            if intent:
                metadata['intent'] = intent
            answer = outcome.get('time_text')
            receipt = None
            if deferred_feedback and (command or result_item or answer):
                receipt = FeedbackReceipt(device['identity_revision'], language_out, initial_settings_stamp,
                                          time.monotonic() + 30, answer or '')
                feedback_id = clip_id
            recordings.append(Recording(recording_scope(), metadata, recording, device['identity_revision'], receipt, manifest))
        if failure:
            return error(failure, 502)
        result = dict(text=text, elapsed_ms=round((time.monotonic() - started) * 1000), provider=provider)
        if command:
            result['command'] = command
        if intent:
            result['intent'] = intent
        if result_item:
            result['item'] = result_item
        if feedback_id:
            result['feedback_id'] = feedback_id
        if answer:
            result['answer'] = answer
        return jsonify(result)

    def pending():
        authorize_owner()
        if request.method != 'GET':
            return '', 204
        if request.args.get('phrases') == '1':
            # Advertise the kind only. The separately authenticated download consumes it once.
            if not phrase_transfers:
                return '', 204
            identity = g.device_identity
            scope = recording_scope()
            receipts = request.headers.get('X-WebClock-Voice-Id', '')[:65].split(',')
            offer = None
            for kind in voice_phrases.TAGS:
                if (*scope, identity['device_id'], kind) not in phrase_transfers:
                    continue
                target = current_phrase_target(identity, kind)
                item = phrase_transfer(target, kind)[1] if target else None
                if not item:
                    continue
                if (item.get('profile') and item['id'] in receipts and not item.get('saved')
                        and (item['data'] is None or item['manual'])):
                    file = voice_training.path(settings_path().parent, identity)
                    data = voice_training.load(file)
                    if data['active'] == item['profile']:
                        data.setdefault('confirmed', {})[kind] = datetime.now(timezone.utc).isoformat()
                        save_json(file, data)
                        item['saved'] = True
                        item['data'] = None
                if item['data'] is not None and compatible_phrase(item['data']):
                    offer = offer or kind
            return jsonify(phrase=offer) if offer else ('', 204)
        # Older clocks back off for a minute on not_ready instead of polling an empty queue every second.
        return error('not_ready', 409)

    def receive_result():
        authorize_owner()
        if request.content_length is None or request.content_length > 512:
            return error('invalid_result', 400)
        value = request.get_json(silent=True)
        if (not isinstance(value, dict) or set(value) - {'id', 'status', 'seconds', 'phase', 'stage', 'round'}
                or not isinstance(value.get('id'), str) or not voice_actions.VOICE_ID.fullmatch(value['id'])
                or value.get('status') not in ('applied', 'invalid_state', 'expired')):
            return error('invalid_result', 400)
        if ('seconds' in value and (type(value['seconds']) is not int or not 0 <= value['seconds'] <= 2**32 - 1)
                or 'round' in value and (type(value['round']) is not int or not 1 <= value['round'] <= 4)
                or 'stage' in value and value['stage'] not in ('focus', 'short_break', 'long_break')
                or 'phase' in value and value['phase'] not in ('ready', 'running', 'paused', 'finished')):
            return error('invalid_result', 400)
        device = g.device_identity
        for clip in recent_recordings():
            metadata = clip.metadata
            command = metadata.get('command')
            if (metadata['id'] == value['id'] and command and clip.identity_revision == device['identity_revision']
                    and metadata['device_id'] == device['device_id']):
                result = {key: val for key, val in value.items() if key != 'id'}
                if command['status'] == 'pending':
                    command.update(result)
                elif any(command.get(key) != val for key, val in result.items()):
                    return error('result_changed', 409)
                return jsonify(status='received')
        return error('not_found', 404)

    def receive_feedback(clip_id):
        authorize_owner()
        if request.method == 'HEAD':
            return '', 204
        if not voice_actions.VOICE_ID.fullmatch(clip_id):
            return error('not_found', 404)
        record = next((clip for clip in recent_recordings() if clip.metadata['id'] == clip_id), None)
        if record is None:
            return error('not_found', 404)
        metadata, receipt = record.metadata, record.receipt
        device = g.device_identity
        if (receipt is None or metadata['device_id'] != device['device_id']
                or receipt.revision != device['identity_revision']):
            return error('not_found', 404)

        def current():
            authorize_owner()
            return (g.device_identity == device and settings_stamp() == receipt.stamp
                    and time.monotonic() < receipt.expires and record in recordings)

        models = model_settings(settings())
        if not current():
            return error('not_found', 404)
        command, item = metadata.get('command'), metadata.get('item')
        if command and command['status'] == 'pending':
            return '', 202
        if command and command['status'] != 'applied':
            return error('not_found', 404)
        if receipt.response is not None:
            return jsonify(receipt.response)
        if receipt.generating:
            return '', 202

        facts = {key: value for key, value in (command or item or {}).items()
                 if key in ('action', 'phase', 'stage', 'round', 'seconds', 'starts_at', 'ends_at', 'due_date', 'repeat')}
        fallback = receipt.time_text or _FEEDBACK_LABELS.get(facts['action'], _FEEDBACK_DEFAULT)[
            ('en', 'zh', 'ja').index(receipt.language)]
        phrase, pcm = fallback, None
        if not feedback_slots.acquire(blocking=False):
            return '', 202
        receipt.generating = True
        try:
            if not receipt.time_text and metadata.get('parser') == 'llm':
                with upload_window():
                    try:
                        phrase = voice_actions.model_feedback(facts, receipt.language, fallback, backend=models.get('llm'))
                    except (RequestException, OSError, ValueError, RecursionError) as exc:
                        app.logger.warning('Voice feedback text unavailable (%s)', type(exc).__name__)
                if not current():
                    return error('not_found', 404)
            with upload_window():
                try:
                    pcm = voice_tts.synthesize(phrase, receipt.language, backend=models.get('tts'))
                except (RequestException, OSError, ValueError) as exc:
                    app.logger.warning('Voice feedback audio unavailable (%s)', type(exc).__name__)
            if not current():
                return error('not_found', 404)
            receipt.response = {'text': phrase}
            if pcm:
                receipt.response['pcm_b64'] = b64encode(pcm).decode('ascii')
            return jsonify(receipt.response)
        finally:
            receipt.generating = False
            feedback_slots.release()

    @api.post('/api/voice/test')
    def transcribe():
        return receive_recording()

    def wyoming_transcript(url, pcm, hint):
        # Short Mandarin words need context at both edges. Preserve the original recording.
        if hint == 'zh' and len(pcm) < 2 * voice.SAMPLE_RATE:
            pcm = bytes(voice.SAMPLE_RATE // 5) + pcm + bytes(voice.SAMPLE_RATE)
        return voice.wyoming(url, pcm, hint)

    def training_source():
        config = settings()
        provider = config['provider']
        engine = ''
        if provider == 'local' and voice.local_ready(cache_path()):
            engine = 'Whisper small'
        elif provider == 'external':
            engine = 'Wyoming'
        elif provider == 'configured':
            backend = model_settings(config).get('stt')
            if backend and backend.status() == 'configured':
                engine = (backend.provider + ' ' + backend.model).strip()
        return engine, revision([settings_stamp(), config, engine, os.getenv('WEBCLOCK_VOICE_TRAIN_HOST')])

    def training_transcribe(raw):
        wav = voice_training.pcm_wave(raw)
        config = settings()
        backend = model_settings(config).get('stt')
        cache = cache_path()
        if not test_lock.acquire(blocking=False):
            return None
        try:
            with upload_window():
                try:
                    if config['provider'] == 'local':
                        return voice.transcribe_local(cache, wav, 'zh')
                    if config['provider'] == 'external':
                        return voice.wyoming(config['url'], raw, 'zh')
                    if config['provider'] != 'configured' or not backend:
                        raise ValueError
                    if backend.provider == 'wyoming':
                        return wyoming_transcript(backend.url, raw, 'zh')
                    return voice_providers.transcribe(backend, raw, 'zh')
                except backend_errors:
                    return None
        finally:
            test_lock.release()

    cancel_training = register_training(app, api, paired_devices, recent_recordings, recording_scope, authorize_owner,
                                        upload_window, training_source, training_transcribe, queue_words, word_status)

    def forget_training(identity):
        directory = owner_directory(identity['owner_id'])
        file = voice_training.path(directory, identity)
        cancel_training(file)
        for key in list(phrase_transfers):
            if key[0].parent == directory and key[2:4] == (identity['owner_id'], identity['device_id']):
                phrase_transfers.pop(key)['timer'].cancel()
        for pattern in ('*.take', '*.part'):
            for clip in file.with_suffix('').glob(pattern):
                clip.unlink(missing_ok=True)
        file.unlink(missing_ok=True)

    app.extensions['webclock_forget_training'] = forget_training
    app.register_blueprint(api)
    app.extensions['webclock_device_voice'] = receive_recording
    app.extensions['webclock_device_phrase'] = receive_phrase
    app.extensions['webclock_device_voice_result'] = receive_result
    app.extensions['webclock_device_voice_pending'] = pending
    app.extensions['webclock_device_voice_feedback'] = receive_feedback
