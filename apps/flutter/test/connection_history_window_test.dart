import 'package:farlink_app/main.dart' show resolveMainViewId;
import 'package:flutter_test/flutter_test.dart';

void main() {
  test(
    'history is never chosen as main even if the previous main view closed',
    () {
      expect(
        resolveMainViewId(
          views: [(viewId: 37, hasSize: true), (viewId: 42, hasSize: true)],
          implicitViewId: null,
          sessionViewId: null,
          stickyMainViewId: 37,
          historyViewId: 37,
          preferExplicitView: false,
        ),
        42,
      );
    },
  );
}
