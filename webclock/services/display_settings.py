"""Pure display validation shared by the web app, groups and cold restore."""
from datetime import datetime

from webclock.translations.common import SUPPORTED_LANGUAGES
from . import ringtones
from .schedule_service import BROWSER_SOUNDS, unknown_tone


DEFAULT_NIGHT = {'enabled': False, 'start': '22:00', 'end': '07:00', 'brightness': 15, 'black': False}
CLOCK_STYLES = ('classic', 'flip', 'segment')
RETIRED_CLOCK_STYLES = ('glass', 'orbit', 'paper')
CLOCK_THEMES = ('auto', 'dark', 'light')


def migrate_clock_style(settings):
    """Map clock styles retired from the product while preserving every other value."""
    if not isinstance(settings, dict):
        return settings
    if settings.get('clock_style') in RETIRED_CLOCK_STYLES:
        migrated = dict(settings)
        migrated['clock_style'] = 'classic'
        return migrated
    return settings


def migrate_display_overrides(overrides):
    """Keep explicit overrides explicit, but map a retired clock style to classic."""
    if not isinstance(overrides, dict) or overrides.get('clock_style') not in RETIRED_CLOCK_STYLES:
        return overrides
    migrated = dict(overrides)
    migrated['clock_style'] = 'classic'
    return migrated


def effective_clock_theme(settings):
    """Resolve auto to the surviving styles' dark default; explicit values win."""
    theme = settings.get('clock_theme', 'auto')
    return theme if theme in ('dark', 'light') else 'dark'


SETTING_FIELDS = {'mode', 'brightness', 'timezone_offset', 'language', 'time_format', 'night',
                  'show_seconds', 'show_date', 'date_format', 'show_weekday',
                  'message_duration', 'message_transition', 'clock_style', 'clock_theme',
                  'alarm_flash', 'alarm_vibration'}


def validate_time(value):
    if not isinstance(value, str) or datetime.strptime(value, '%H:%M').strftime('%H:%M') != value:
        raise ValueError('Invalid time')
    return value


def validate_owner_settings(data, *, stored=False):
    if not isinstance(data, dict) or 'default_alarm_sound' not in data:
        return validate_settings(data)
    display = dict(data)
    sound = display.pop('default_alarm_sound')
    if not isinstance(sound, str) or not (sound in BROWSER_SOUNDS or ringtones.ID.fullmatch(sound)
                                          or (stored and unknown_tone(sound))):
        raise ValueError('Invalid default alarm sound')
    return dict(validate_settings(display), default_alarm_sound=sound)


def validate_settings(data):
    if not isinstance(data, dict) or set(data) - SETTING_FIELDS:
        raise ValueError('Invalid settings object')
    result = dict(data)
    for key, low, high in (('brightness', 0, 100), ('timezone_offset', -12, 14)):
        if key in result:
            value = result[key]
            if type(value) not in (int, str):
                raise ValueError('Invalid ' + key)
            result[key] = int(value)
            if not low <= result[key] <= high:
                raise ValueError('Invalid ' + key)
    if 'mode' in result and result['mode'] not in ('normal', 'black'):
        raise ValueError('Invalid display mode')
    if 'language' in result and (not isinstance(result['language'], str) or result['language'] not in SUPPORTED_LANGUAGES):
        raise ValueError('Invalid language')
    if 'time_format' in result and result['time_format'] not in ('24h', '12h'):
        raise ValueError('Invalid time format')
    if 'clock_style' in result and (not isinstance(result['clock_style'], str)
                                    or result['clock_style'] not in CLOCK_STYLES):
        raise ValueError('Invalid clock style')
    if 'clock_theme' in result and (not isinstance(result['clock_theme'], str)
                                    or result['clock_theme'] not in CLOCK_THEMES):
        raise ValueError('Invalid clock theme')
    if 'alarm_flash' in result and result['alarm_flash'] not in ('pulse', 'steady', 'off'):
        raise ValueError('Invalid alarm flash')
    for key in ('show_seconds', 'show_date', 'show_weekday', 'alarm_vibration'):
        if key in result and type(result[key]) is not bool:
            raise ValueError('Invalid ' + key)
    if 'date_format' in result and result['date_format'] not in ('m/d', 'd/m', 'yyyy/m/d', 'yyyy-mm-dd'):
        raise ValueError('Invalid date format')
    if 'message_duration' in result and (type(result['message_duration']) is not int
                                       or not 1 <= result['message_duration'] <= 300):
        raise ValueError('Invalid message duration')
    if 'message_transition' in result and result['message_transition'] not in ('fade', 'left', 'up'):
        raise ValueError('Invalid message transition')
    if 'night' in result:
        night = result['night']
        if not isinstance(night, dict) or set(night) != set(DEFAULT_NIGHT):
            raise ValueError('Invalid night settings')
        if type(night['enabled']) is not bool or type(night['black']) is not bool:
            raise ValueError('Invalid night switch')
        if type(night['brightness']) is not int or not 0 <= night['brightness'] <= 100:
            raise ValueError('Invalid night brightness')
        for key in ('start', 'end'):
            validate_time(night[key])
        if night['start'] == night['end']:
            raise ValueError('Night times must differ')
    return result
