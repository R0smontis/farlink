import 'package:farlink_app/ui/split_home/partner_target.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test('Partner input preserves IDs and routes explicit endpoints', () {
    expect(parsePartnerTarget(' 123 456 789 '), (
      address: '123456789',
      port: null,
    ));
    expect(parsePartnerTarget(' 123\t456 789 '), (
      address: '123456789',
      port: null,
    ));
    expect(parsePartnerTarget(partnerEndpoint('2001:db8::5', 5123)), (
      address: '2001:db8::5',
      port: 5123,
    ));
    expect(parsePartnerTarget('192.168.1.100'), (
      address: '192.168.1.100',
      port: 52888,
    ));
    expect(parsePartnerTarget('192.168.1.100：5123'), (
      address: '192.168.1.100',
      port: 5123,
    ));
    expect(parsePartnerTarget('pc.local:65535'), (
      address: 'pc.local',
      port: 65535,
    ));
    expect(parsePartnerTarget('2001:db8::1'), (
      address: '2001:db8::1',
      port: 52888,
    ));
    expect(parsePartnerTarget('[fe80::4%14]:5000'), (
      address: 'fe80::4%14',
      port: 5000,
    ));
    expect(parsePartnerTarget('[2001:db8::1]：1'), (
      address: '2001:db8::1',
      port: 1,
    ));
  });

  test(
    'Malformed addresses and invalid ports cannot silently use the default',
    () {
      for (final bad in [
        '',
        '10.0.0.300',
        '10.0. 0.1',
        '192.168.0.1:52 888',
        '10.0.0.1:',
        '1.2.3.4:0',
        '1.2.3.4:+9',
        '1.2.3.4:65536',
        '1.2.3.4:abc',
        'host:1:2',
        '[::1',
        '[host]:1',
        '[fe80::4%]:5000',
        '[fe80::4%en 1]:5000',
        'https://a.b',
      ]) {
        expect(
          () => parsePartnerTarget(bad),
          throwsFormatException,
          reason: bad,
        );
      }
    },
  );
}
