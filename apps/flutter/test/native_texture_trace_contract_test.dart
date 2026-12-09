// Reference fixture for the opt-in offline contract in
// docs/farlink/FLUTTER_TEXTURE_TRACE.md. It doesn't load or instrument a runner.
import 'package:flutter_test/flutter_test.dart';

enum _Stage { decoded, arrival, publication, acquisition }

typedef _FrameKey = ({int producer, int registration, int frame});
typedef _Clock = ({int domain, int ticksPerSecond});
typedef _Event = ({_Stage stage, _FrameKey? key, _Clock clock, int tick});

const _period = (domain: 1, ticksPerSecond: 1000000);
const _largeTick = 1 << 55;

_Event _at(
  _Stage stage,
  _FrameKey? key,
  int offset, {
  _Clock clock = _period,
}) => (stage: stage, key: key, clock: clock, tick: _largeTick + offset);

final class _ReferenceTrace {
  _ReferenceTrace(Iterable<_Event> input) {
    for (final event in input) {
      counts[event.stage] = counts[event.stage]! + 1;
      final key = event.key;
      if (key == null) continue; // Count unknown lineage; don't guess it.
      (frames[key] ??= {}).putIfAbsent(event.stage, () => []).add(event);
    }
  }

  final counts = {for (final stage in _Stage.values) stage: 0};
  final frames = <_FrameKey, Map<_Stage, List<_Event>>>{};

  _Event? _unique(_FrameKey key, _Stage stage) {
    final events = frames[key]?[stage];
    // Duplicates in identity-bearing stages are ambiguous, not a clock choice.
    return events?.length == 1 ? events!.single : null;
  }

  double? _sameClockMs(_Event? earlier, _Event? later) {
    if (earlier == null ||
        later == null ||
        earlier.clock != later.clock ||
        earlier.clock.ticksPerSecond <= 0 ||
        earlier.tick < 0 ||
        later.tick < earlier.tick) {
      return null;
    }
    // Subtract integer ticks before converting, preserving short spans even
    // at large uptimes. A valid zero span differs from a missing sample.
    return (later.tick - earlier.tick) * 1000 / earlier.clock.ticksPerSecond;
  }

  _Event? firstAcquisition(_FrameKey key) {
    final publication = _unique(key, _Stage.publication);
    _Event? earliest;
    for (final read in frames[key]?[_Stage.acquisition] ?? <_Event>[]) {
      if (_sameClockMs(publication, read) == null) continue;
      if (earliest == null || read.tick < earliest.tick) earliest = read;
    }
    return earliest;
  }

  double? decodedToArrival(_FrameKey key) =>
      _sameClockMs(_unique(key, _Stage.decoded), _unique(key, _Stage.arrival));

  double? arrivalToPublication(_FrameKey key) => _sameClockMs(
    _unique(key, _Stage.arrival),
    _unique(key, _Stage.publication),
  );

  double? publicationToAcquisition(_FrameKey key) =>
      _sameClockMs(_unique(key, _Stage.publication), firstAcquisition(key));

  double? decodedToAcquisition(_FrameKey key) {
    // Do not turn a partial/non-causal route into a full-path sample.
    if (decodedToArrival(key) == null || arrivalToPublication(key) == null) {
      return null;
    }
    return _sameClockMs(_unique(key, _Stage.decoded), firstAcquisition(key));
  }
}

void main() {
  const frame = (producer: 1, registration: 7, frame: 1);

  test(
    'shuffled events join by exact frame; first valid lease is not a present',
    () {
      final trace = _ReferenceTrace([
        _at(_Stage.acquisition, frame, 7000),
        _at(_Stage.decoded, frame, 0),
        _at(_Stage.publication, frame, 1600),
        _at(_Stage.acquisition, frame, 3100),
        _at(_Stage.arrival, frame, 1200),
      ]);
      expect(trace.counts[_Stage.acquisition], 2);
      expect(trace.decodedToArrival(frame), 1.2);
      expect(trace.arrivalToPublication(frame), 0.4);
      expect(trace.publicationToAcquisition(frame), 1.5);
      expect(trace.decodedToAcquisition(frame), 3.1);
    },
  );

  test(
    'sequence reused after reconnect never borrows an old or unknown read',
    () {
      const replacement = (producer: 2, registration: 8, frame: 1);
      const otherRegistration = (producer: 1, registration: 8, frame: 1);
      final trace = _ReferenceTrace([
        _at(_Stage.decoded, frame, 1000),
        _at(_Stage.arrival, frame, 1100),
        _at(_Stage.publication, frame, 2000),
        _at(_Stage.decoded, replacement, 2100),
        _at(_Stage.arrival, replacement, 2100),
        _at(_Stage.publication, replacement, 2200),
        _at(_Stage.acquisition, frame, 2400),
        _at(_Stage.acquisition, otherRegistration, 2500),
        _at(_Stage.acquisition, null, 2600),
      ]);
      expect(trace.counts[_Stage.acquisition], 3);
      expect(trace.decodedToAcquisition(frame), 1.4);
      expect(trace.decodedToArrival(replacement), 0);
      expect(trace.publicationToAcquisition(replacement), isNull);
      expect(trace.decodedToAcquisition(replacement), isNull);
    },
  );

  test(
    'backwards, cross-domain and different-rate events never make spans',
    () {
      const otherClock = (domain: 2, ticksPerSecond: 1000000);
      const otherRate = (domain: 1, ticksPerSecond: 1000000000);
      final trace = _ReferenceTrace([
        _at(_Stage.decoded, frame, 400),
        _at(_Stage.arrival, frame, 300),
        _at(_Stage.publication, frame, 1400),
        _at(_Stage.acquisition, frame, 1300),
        _at(_Stage.acquisition, frame, 1500, clock: otherClock),
        _at(_Stage.acquisition, frame, 1600, clock: otherRate),
        _at(_Stage.acquisition, frame, 2600),
      ]);
      expect(trace.decodedToArrival(frame), isNull);
      expect(trace.arrivalToPublication(frame), 1.1);
      expect(trace.publicationToAcquisition(frame), 1.2);
      expect(trace.decodedToAcquisition(frame), isNull);
    },
  );

  test(
    'trace without a unique publication cannot manufacture a read sample',
    () {
      const hidden = (producer: 1, registration: 7, frame: 2);
      final trace = _ReferenceTrace([
        _at(_Stage.arrival, frame, 500),
        _at(_Stage.publication, frame, 600),
        _at(_Stage.publication, frame, 650),
        _at(_Stage.acquisition, frame, 700),
        _at(_Stage.arrival, hidden, 700),
        _at(_Stage.publication, hidden, 800),
      ]);
      expect(trace.counts[_Stage.publication], 3);
      expect(trace.arrivalToPublication(frame), isNull);
      expect(trace.publicationToAcquisition(frame), isNull);
      expect(trace.arrivalToPublication(hidden), 0.1);
      expect(
        trace.publicationToAcquisition(hidden),
        isNull,
      ); // Hidden is unknown.
    },
  );
}
