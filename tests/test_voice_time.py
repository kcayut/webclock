from datetime import date, datetime
import unittest

from webclock.services.voice_time import (VoiceTimeError, check_item_time, literal_alarm, literal_timer, repeat_rule,
                                           resolve_date, resolve_time, spoken_duration)


class VoiceTimeTest(unittest.TestCase):
    def setUp(self):
        self.now = datetime.fromisoformat('2026-12-08T16:00:00+08:00')  # Tuesday

    def test_undated_and_explicit_day_use_different_clock_conventions(self):
        for text, expected in (
            ('幫我設定10:30的鬧鐘', '2026-12-08T22:30:00+08:00'),
            ('幫我設定明天10:30的鬧鐘', '2026-12-09T10:30:00+08:00'),
            ('帮我设置明天上午１０：３０的闹钟。', '2026-12-09T10:30:00+08:00'),
            ('請幫我設一個明天上午七點零五分的鬧鐘。', '2026-12-09T07:05:00+08:00'),
            ('設定明天 18 點 30 分的鬧鐘', '2026-12-09T18:30:00+08:00'),
            ('明早七點叫我', '2026-12-09T07:00:00+08:00'),
            ('明天晚上十點半叫醒我', '2026-12-09T22:30:00+08:00'),
            ('設定下週一下午兩點的鬧鐘', '2026-12-14T14:00:00+08:00'),
            ('明日の午前七時半にアラームを設定して', '2026-12-09T07:30:00+08:00'),
            ('Please set an alarm at 10:30.', '2026-12-08T22:30:00+08:00'),
            ('Set an alarm for tomorrow at 10:30 AM.', '2026-12-09T10:30:00+08:00'),
            ('Set an alarm for 10:30 p.m. tomorrow.', '2026-12-09T22:30:00+08:00'),
            ('明日の10:30にアラームをセットしてください。', '2026-12-09T10:30:00+08:00'),
            ('午前10:30にアラームを設定して', '2026-12-09T10:30:00+08:00'),
            ('幫我設定今天中午12:30的鬧鐘', None),
        ):
            with self.subTest(text=text):
                params = literal_alarm(text)
                self.assertIsNotNone(params)
                if expected is None:
                    with self.assertRaises(VoiceTimeError):
                        resolve_time(params['time'], self.now)
                else:
                    self.assertEqual(resolve_time(params['time'], self.now).isoformat(), expected)

    def test_literal_alarm_requires_a_complete_unambiguous_command(self):
        for text in (
            '明天10:30的鬧鐘', '設定明天1 2點的鬧鐘', '取消明早七點的鬧鐘', '幫我設定明天七點和八點的鬧鐘', '七點叫醒我嗎',
            '不要幫我設定10:30的鬧鐘', '幫我設定10:30的鬧鐘和11:30的鬧鐘',
            '幫我設定每天10:30的鬧鐘', '幫我設定明天10:30的鬧鐘叫做上班',
            'Set an alarm for today at 10:30 tomorrow', 'Set an alarm for 24:30',
            'Is there an alarm for 10:30?', '10:30にアラームをセットしないで',
        ):
            with self.subTest(text=text):
                self.assertIsNone(literal_alarm(text))

    def test_model_times_preserve_start_end_and_duration(self):
        tomorrow = {'day': 'tomorrow', 'hour': 9, 'minute': 0, 'period': 'am'}
        check_item_time('安排明天上午九點到上午十點的會議', {
            'time': tomorrow, 'end': {'hour': 10, 'minute': 0, 'period': 'am'}})
        check_item_time('安排明天上午九點的會議，長度三十分鐘', {'time': tomorrow, 'duration_minutes': 30})
        check_item_time('五分鐘後提醒我喝水', {'time': {'offset_minutes': 5}})
        check_item_time('安排下週一的全天會議', {'time': {'weekday': 0, 'week': 'next'}, 'all_day': True})
        check_item_time('add an event tomorrow at 9 am', {'time': tomorrow})
        check_item_time('remind me to drink in five minutes', {'time': {'offset_minutes': 5}})
        for text in ('倒數一小時五分鐘', 'start a timer for 1 hour and 5 minutes'):
            self.assertEqual(literal_timer(text), 3900)
            self.assertEqual(spoken_duration(text), 3900)
        for text in ('one hour and five minutes and twenty minutes', '兩小時五分鐘', '3 days 5 minutes'):
            with self.subTest(text=text), self.assertRaises(VoiceTimeError):
                spoken_duration(text)

    def test_spoken_alarm_preserves_explicit_repeat_only(self):
        with self.assertRaises(VoiceTimeError):
            literal_alarm('幫我設每 週三上午七點的鬧鐘')
        for text, expected in [('幫我設定每天上午七點半的鬧鐘', list(range(1, 8))),
                               ('設每週三晚上七點半的鬧鐘', [3]),
                               ('每天早上七點半叫我起床', list(range(1, 8))),
                               ('每個工作日早上七點半叫我', list(range(1, 6)))]:
            with self.subTest(text=text):
                args = literal_alarm(text)
                self.assertEqual(repeat_rule(args, text), {'weekdays': expected})
                self.assertEqual(args['time']['minute'], 30)

    def test_closest_future_time_including_noon_and_midnight(self):
        for clock, fields, expected in (
            ('08:00', {'hour': 10, 'minute': 30}, '2026-12-08T10:30:00+08:00'),
            ('23:55', {'hour': 10, 'minute': 30}, '2026-12-09T10:30:00+08:00'),
            ('23:55', {'hour': 12, 'minute': 0}, '2026-12-09T00:00:00+08:00'),
            ('00:05', {'hour': 12, 'minute': 0}, '2026-12-08T12:00:00+08:00'),
            ('23:55', {'hour': 12, 'minute': 0, 'period': 'am'}, '2026-12-09T00:00:00+08:00'),
            ('23:55', {'hour': 12, 'minute': 0, 'period': 'pm'}, '2026-12-09T12:00:00+08:00'),
            ('16:00', {'hour': 10, 'minute': 30, 'period': '24h'}, '2026-12-09T10:30:00+08:00'),
            ('16:00', {'hour': 16, 'minute': 0}, '2026-12-09T16:00:00+08:00'),
            ('16:00', {'hour': 12, 'minute': 0, 'day': 'tomorrow'}, '2026-12-09T12:00:00+08:00'),
        ):
            with self.subTest(clock=clock, fields=fields):
                now = datetime.fromisoformat(f'2026-12-08T{clock}:00+08:00')
                self.assertEqual(resolve_time(fields, now).isoformat(), expected)

    def test_dates_weekdays_and_offsets_follow_taipei_calendar(self):
        for fields, expected in (
            ({'date': '2027-01-01', 'hour': 7, 'minute': 0}, '2027-01-01T07:00:00+08:00'),
            ({'weekday': 0, 'hour': 7, 'minute': 0}, '2026-12-14T07:00:00+08:00'),
            ({'weekday': 2, 'week': 'this', 'hour': 7, 'minute': 0}, '2026-12-09T07:00:00+08:00'),
            ({'weekday': 2, 'week': 'next', 'hour': 7, 'minute': 0}, '2026-12-16T07:00:00+08:00'),
            ({'offset_minutes': 8 * 60 + 15}, '2026-12-09T00:15:00+08:00'),
        ):
            with self.subTest(fields=fields):
                self.assertEqual(resolve_time(fields, self.now).isoformat(), expected)
        near_midnight_utc = datetime.fromisoformat('2026-12-08T15:59:20+00:00')
        self.assertEqual(resolve_time({'offset_minutes': 1}, near_midnight_utc).isoformat(),
                         '2026-12-09T00:01:00+08:00')
        another_timezone = datetime.fromisoformat('2026-12-08T16:30:00+00:00')
        self.assertEqual(resolve_time({'hour': 7, 'minute': 0, 'day': 'tomorrow'}, another_timezone).isoformat(),
                         '2026-12-10T07:00:00+08:00')

    def test_all_day_dates_share_the_same_timezone_and_relative_days(self):
        another_timezone = datetime.fromisoformat('2026-12-07T18:00:00+00:00')
        self.assertEqual(resolve_date({}, another_timezone), date(2026, 12, 8))
        self.assertEqual(resolve_date({'day': 'tomorrow'}, another_timezone), date(2026, 12, 9))
        self.assertEqual(resolve_date({'weekday': 1, 'week': 'next'}, another_timezone), date(2026, 12, 15))
        for fields in ({'date': '2026-12-07'}, {'weekday': 0, 'week': 'this'}, {'hour': 7}):
            with self.subTest(fields=fields), self.assertRaises(VoiceTimeError):
                resolve_date(fields, another_timezone)

    def test_elapsed_conflicting_or_invalid_parameters_fail(self):
        for fields in (
            {'day': 'today', 'hour': 10, 'minute': 30},
            {'date': '2026-12-07', 'hour': 23, 'minute': 0},
            {'weekday': 0, 'week': 'this', 'hour': 23, 'minute': 0},
            {'hour': 13, 'minute': 0, 'period': 'pm'}, {'hour': 24, 'minute': 0},
            {'hour': 7, 'minute': 60}, {'hour': 7, 'minute': False}, {'hour': 7},
            {'hour': 7, 'minute': 0, 'day': 'yesterday'}, {'hour': 7, 'minute': 0, 'day': []},
            {'hour': 7, 'minute': 0, 'weekday': 7}, {'hour': 7, 'minute': 0, 'week': 'next'},
            {'hour': 7, 'minute': 0, 'date': '2026-02-29'}, {'hour': 7, 'minute': 0, 'date': '20261208'},
            {'hour': 7, 'minute': 0, 'day': 'tomorrow', 'date': '2026-12-09'},
            {'hour': 7, 'minute': 0, 'offset_minutes': 20}, {'offset_minutes': -1},
            {'offset_minutes': True}, {'offset_minutes': 10**100}, {'offset_minutes': 0},
        ):
            with self.subTest(fields=fields), self.assertRaises(VoiceTimeError):
                resolve_time(fields, self.now)
        with self.assertRaises(VoiceTimeError):
            resolve_time({'hour': 5, 'minute': 0}, datetime(2026, 12, 8, 16))

    def test_recurrence_is_derived_from_spoken_words(self):
        for text, repeat, weekdays in (
            ('每天早上7:30叫我', None, list(range(1, 8))),
            ('毎日午前7:30にアラーム', 'daily', list(range(1, 8))),
            ('Set an alarm at 7:30 AM on weekdays', 'weekdays', [1, 2, 3, 4, 5]),
            ('每個周末上午7:30設鬧鐘', 'weekends', [6, 7]),
            ('毎週末の午前7:30にアラーム', 'weekends', [6, 7]),
            ('毎週土日の午前7:30にアラーム', None, [6, 7]),
            ('每週三早上7:30設鬧鐘', 'weekly', [3]),
            ('毎週月曜日の午前7:30にアラーム', 'weekly', [1]),
            ('Set an alarm for 7:30 AM on Tuesdays', 'weekly', [2]),
        ):
            with self.subTest(text=text):
                self.assertEqual(repeat_rule({'repeat': repeat} if repeat else {}, text), {'weekdays': weekdays})
        self.assertIsNone(repeat_rule({}, '幫我設定下週一7:30的鬧鐘'))
        self.assertIsNone(repeat_rule({}, 'Set a one-time alarm at 7:30'))
        self.assertIsNone(repeat_rule({}, 'Set a 7:30 alarm called "every Monday"'))

    def test_recurrence_rejects_model_invention_conflicts_and_unsupported_patterns(self):
        for text, spec in (
            ('幫我設定明天10:30的鬧鐘', {'repeat': 'daily'}),
            ('幫我設定下週一的鬧鐘', {'repeat': 'weekly', 'time': {'weekday': 0}}),
            ('每週早上7:30的鬧鐘', {'repeat': 'weekly', 'time': {'weekday': 0}}),
            ('每週一早上7:30設鬧鐘', {'repeat': 'weekly', 'time': {'weekday': 1}}),
            ('每天早上7:30叫我', {'repeat': 'weekdays'}),
            ('Every other Monday at 7:30 AM', {}),
            ('每個月一號早上7:30叫我', {}), ('隔週一早上7:30叫我', {}),
            ('每天響兩次', {}), ('Every day at 7:30 for 3 weeks', {}),
            ('每天7:30並每隔二小時叫我', {}), ('Every day at 7:30 and every two hours', {}),
            ('明日まで毎日午前7:30にアラーム', {}),
            ('今週の土日の午前7:30にアラーム', {}),
            ('不要每天設7:30的鬧鐘', {'repeat': 'daily'}),
            ("Don't set an alarm for every weekday", {}), ('每天只響一次就好', {}),
            ('Set an alarm at 7:30', {'repeat': []}),
        ):
            with self.subTest(text=text), self.assertRaises(VoiceTimeError):
                repeat_rule(spec, text)

    def test_alarm_title_is_not_evidence_of_recurrence(self):
        for text in (
            '幫我設晚上七點的鬧鐘，名字叫做每天運動',
            '幫我設晚上七點的鬧鐘叫作每天運動',
            '幫我設晚上七點的鬧鐘，命名為每週一運動',
            'Set an alarm at 7 PM named every Monday workout',
            'Set an alarm at 7 PM called every day workout',
            '午後7時にアラームを、毎日運動という名前で設定して',
            '毎週月曜の運動という名前のアラームを午後7時に設定して',
            '毎週月曜の運動って名前のアラームを午後7時に設定して',
        ):
            with self.subTest(text=text):
                self.assertIsNone(repeat_rule({}, text))
                with self.assertRaises(VoiceTimeError):
                    repeat_rule({'repeat': 'weekly'}, text)
        for text in (
            'Set an alarm named Gym every Monday at 7 PM',
            '午後7時に毎日運動という名前のアラームを設定して',
        ):
            with self.subTest(text=text), self.assertRaises(VoiceTimeError):
                repeat_rule({}, text)
        self.assertEqual(repeat_rule({}, 'Set an alarm every Monday at 7 PM named Every Day Workout'),
                         {'weekdays': [1]})
        self.assertEqual(repeat_rule({}, 'Set an alarm named "every day workout" every Monday at 7 PM'),
                         {'weekdays': [1]})

    def test_weekly_recurrence_keeps_all_explicit_days_at_one_time(self):
        for text, days in (
            ('Set an alarm at 7 PM every Monday and Wednesday', [1, 3]),
            ('Set a 7 PM alarm on Mondays, Wednesdays, and Fridays', [1, 3, 5]),
            ('Set an alarm every Monday and every Wednesday at 7 PM', [1, 3]),
            ('每週一、三、五晚上7:00設鬧鐘', [1, 3, 5]),
            ('每週一和每週三晚上7:00設鬧鐘', [1, 3]),
            ('每週二、四和星期天晚上7:00設鬧鐘', [2, 4, 7]),
            ('毎週月曜と水曜の午後7:00にアラーム', [1, 3]),
            ('毎週日曜日と月曜日の午後7:00にアラーム', [1, 7]),
        ):
            with self.subTest(text=text):
                rule = repeat_rule({'repeat': 'weekly'}, text)
                self.assertEqual(rule, {'weekdays': days})
                expected = '2026-12-08' if 2 in days else '2026-12-09' if 3 in days else '2026-12-13'
                self.assertEqual(resolve_time({'hour': 7, 'minute': 0, 'period': 'pm'}, self.now, repeat=rule).isoformat(),
                                 f'{expected}T19:00:00+08:00')
        for text in (
            'Every Monday at 7 PM and Wednesday at 8 PM',
            'Every Monday or Wednesday at 7 PM',
            '每週一到五晚上7:00設鬧鐘',
            '每週一、三或五晚上7:00設鬧鐘',
            '毎週月曜の午後7:00と水曜の午後8:00にアラーム',
        ):
            with self.subTest(text=text), self.assertRaises(VoiceTimeError):
                repeat_rule({}, text)

    def test_recurring_first_occurrence_matches_the_schedule_and_clock_period(self):
        for rule, fields, expected in (
            ({'weekdays': [2]}, {'weekday': 1, 'hour': 10, 'minute': 30, 'period': 'am'},
             '2026-12-15T10:30:00+08:00'),
            ({'weekdays': [2]}, {'weekday': 1, 'hour': 10, 'minute': 30, 'period': 'pm'},
             '2026-12-08T22:30:00+08:00'),
            ({'weekdays': [6, 7]}, {'hour': 18, 'minute': 0}, '2026-12-12T18:00:00+08:00'),
            ({'weekdays': list(range(1, 8))}, {'day': 'tomorrow', 'hour': 7, 'minute': 0},
             '2026-12-09T07:00:00+08:00'),
        ):
            with self.subTest(rule=rule, fields=fields):
                self.assertEqual(resolve_time(fields, self.now, repeat=rule).isoformat(), expected)
        for fields in (
            {'hour': 10, 'minute': 30}, {'offset_minutes': 15},
            {'day': 'day_after_tomorrow', 'hour': 7, 'minute': 0},
        ):
            with self.subTest(fields=fields), self.assertRaises(VoiceTimeError):
                resolve_time(fields, self.now, repeat={'weekdays': list(range(1, 8))})
        with self.assertRaises(VoiceTimeError):
            resolve_time({'day': 'tomorrow', 'hour': 18, 'minute': 0}, self.now, repeat={'weekdays': [6, 7]})
