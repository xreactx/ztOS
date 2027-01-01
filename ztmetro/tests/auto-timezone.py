"""ztos-auto-timezone's choice of a zone, without a modem, a network or a change to the clock."""
import datetime
from pathlib import Path
import runpy
import unittest

ROOT = Path(__file__).resolve().parents[2]
finder = runpy.run_path(str(ROOT / 'os/overlay/usr/local/libexec/ztos-auto-timezone'), run_name='finder')
choose, parse, zone_ok = finder['choose'], finder['parse_network_time'], finder['zone_ok']
UTC = datetime.timezone.utc
WINTER = datetime.datetime(2027, 1, 1, 2, tzinfo=UTC)
SUMMER = datetime.datetime(2027, 7, 1, 2, tzinfo=UTC)
MCC = {'310': ['US'], '234': ['GB'], '999': []}
choose.__globals__['countries'] = lambda mcc: MCC[mcc]


class AutoTimezoneTests(unittest.TestCase):
    def test_choices(self):
        for address, sent, now, want in [
            ('America/New_York', None, 'UTC', 'America/New_York'),				# Wi-Fi alone
            ('America/New_York', (WINTER, -300, 0, '310'), 'UTC', 'America/New_York'),	# both agree
            ('America/Detroit', (WINTER, -300, 0, '310'), 'UTC', 'America/Detroit'),
            (None, (WINTER, -300, 0, '310'), 'UTC', 'America/New_York'),			# the cell network alone
            (None, (WINTER, -360, 0, '310'), 'UTC', 'America/Chicago'),
            (None, (WINTER, -420, 0, '310'), 'UTC', 'America/Denver'),
            (None, (SUMMER, -420, 60, '310'), 'UTC', 'America/Los_Angeles'),
            (None, (SUMMER, -420, 0, '310'), 'UTC', 'America/Phoenix'),
            (None, (SUMMER, -240, None, '310'), 'UTC', 'America/New_York'),
            (None, (WINTER, -300, 0, '310'), 'America/Detroit', 'America/Detroit'),	# fits already
            ('America/New_York', (WINTER, -360, 0, '310'), 'America/New_York', 'America/Chicago'),	# a far gateway
            ('America/New_York', (WINTER, 0, 0, '234'), 'America/New_York', 'Europe/London'),
            ('America/New_York', (WINTER, 345, 0, '999'), 'UTC', 'America/New_York'),	# a country not known
            (None, None, 'America/Chicago', None),					# nothing known: left alone
        ]:
            with self.subTest(address=address, sent=sent, now=now):
                self.assertEqual(choose(address, sent, now), want)

    def test_network_time(self):
        text = ("3GPP Date: '2027-01-01'\n3GPP Time: '01:55:59'\n3GPP Timezone Offset: '-300' minutes\n"
                "3GPP Daylight Saving Time Adjustment: '0' hours\n")
        self.assertEqual(parse(text), (datetime.datetime(2027, 1, 1, 1, 55, 59, tzinfo=UTC), -300, 0))
        self.assertIsNone(parse(''))
        self.assertIsNone(parse("error: couldn't get network time"))

    def test_answers_from_outside(self):
        for bad in (None, 5, '', 'UTC;id', '../../etc/passwd', 'America/../../x', 'not/a/zone', '/etc/passwd', '-h/x'):
            with self.subTest(bad=bad):
                self.assertFalse(zone_ok(bad))
        self.assertTrue(zone_ok('America/Argentina/Buenos_Aires'))


if __name__ == '__main__':
    unittest.main()
