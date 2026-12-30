"""Run the Foundation-only display state from the Runner without launching iOS."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires Apple Foundation")
class SessionDisplaysTest(unittest.TestCase):
    def test_invited_display_never_follows_a_hotplug(self):
        plugin = Path(__file__).resolve().parents[2] / "flutter/ios/Runner/FarlinkMobilePlugin.mm"
        source = plugin.read_text()
        helpers = source[source.index("static NSNumber *Number("):source.index("static NSString *const Skip")]
        state = source[source.index("static BOOL IsBoolean("):source.index("@interface FarlinkMobilePlugin ()")]
        start = source.index("- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveDisplayResolutions:")
        callback = source[start:source.index("- (void)rtcBridge:", start + 1)]
        program = "#import <Foundation/Foundation.h>\n#include <cassert>\n" + helpers + state + r'''
@class CrossDeskRTCBridge;
@interface Viewer : NSObject {
 @public
  CrossDeskRTCBridge *_bridge;
  NSNumber *_attempt;
  NSMutableDictionary *_previewDevice;
  uint64_t _padTicket;
  FarlinkSessionDisplays *_displays;
  BOOL _accountTrustOnly, _awaitingDisplay, _watchOnly, _viewOnlyLocked, closed;
  NSInteger switched;
}
@end
@implementation Viewer
- (void)stopGamepads {}
- (void)syncGamepads {}
- (void)emitSession:(NSDictionary *)event {}
- (void)selectDisplay:(NSInteger)slot { switched = slot; }
- (void)endSession:(BOOL)notify { assert(notify); closed = YES; }
''' + callback + r'''
@end

static void update(Viewer *v, NSDictionary *payload) {
  NSData *bytes = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
  [v rtcBridge:nil didReceiveDisplayResolutions:bytes];
}
int main() {
  @autoreleasepool {
    NSDictionary *panel = @{@"left": @0, @"right": @800, @"top": @0, @"bottom": @600};
    NSDictionary *screen = @{@"display_id": @1, @"display_key": @"owned", @"is_virtual": @YES,
                             @"width": @1920, @"height": @1080};
    NSDictionary *info = @{@"displays": @[panel, panel], @"display_resolutions": @[screen],
                           @"supports_session_virtual_display": @YES};
    NSMutableDictionary *reused = [screen mutableCopy], *physical = [screen mutableCopy];
    reused[@"display_key"] = @"replacement";
    physical[@"is_virtual"] = @NO;
    for (NSDictionary *change in @[
        @{@"host_info": @{@"displays": @[panel]}},
        @{@"display_resolutions": @[]},
        @{@"display_resolutions": @[reused]},
        @{@"host_info": @{@"displays": @[panel, panel], @"display_resolutions": @[physical]}}]) {
      Viewer *v = [Viewer new];
      v->_attempt = @1;
      v->switched = -1;
      v->_displays = [FarlinkSessionDisplays new];
      v->_accountTrustOnly = v->_awaitingDisplay = YES;
      update(v, @{@"host_info": info});
      assert(!v->closed && v->switched == -1);
      assert([v->_displays begin:@{@"create": @YES} requestID:1]);
      assert(([v->_displays acceptStatus:@{@"request_id": @1, @"create": @YES,
                                            @"accepted": @YES, @"display_key": @"owned"}]));
      v->_displays.selected = 1;
      v->_awaitingDisplay = NO;
      update(v, @{@"host_info": @{@"displays": @[panel, panel, panel], @"display_resolutions": @[screen]}});
      update(v, @{@"display_resolutions": @[screen]});
      assert(!v->closed && v->switched == -1);
      update(v, change);
      assert(v->closed && v->switched == -1);
    }
    Viewer *ordinary = [Viewer new];
    ordinary->_attempt = @1;
    ordinary->switched = -1;
    ordinary->_displays = [FarlinkSessionDisplays new];
    ordinary->_displays.selected = 1;
    update(ordinary, @{@"host_info": @{@"displays": @[panel]}});
    assert(!ordinary->closed && ordinary->switched == 0);
  }
}
'''
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "display_hotplug"
            subprocess.run(["xcrun", "--sdk", "macosx", "clang++", "-std=c++17", "-fobjc-arc",
                            "-framework", "Foundation", "-x", "objective-c++", "-", "-o", str(exe)],
                           input=program, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_trusted_target_and_display_lifecycle(self):
        plugin = Path(__file__).resolve().parents[2] / "flutter/ios/Runner/FarlinkMobilePlugin.mm"
        source = plugin.read_text()
        # Compile the production helpers without UIKit, Flutter, the network or Keychain.
        text = source[source.index("static NSString *Text("):source.index("static NSString *const Skip")]
        state = source[source.index("static BOOL IsBoolean("):source.index("@interface FarlinkMobilePlugin ()")]
        program = "#import <Foundation/Foundation.h>\n#include <cassert>\n" + text + state + r'''
static NSDictionary *reply(unsigned request, BOOL create, BOOL accepted, NSString *key, BOOL restored = NO) {
  return @{@"request_id": @(request), @"create": @(create), @"accepted": @(accepted),
           @"display_key": key, @"restored": @(restored)};
}

int main() {
  @autoreleasepool {
    NSString *local = @"123456789", *remote = @"987654321";
    assert(IsTrustedDisplayTarget(@"", @"auto", remote, local));
    assert(!IsTrustedDisplayTarget(@"", @"auto", local, local));
    assert(!IsTrustedDisplayTarget(@"", @"auto", @"12:345678", local));
    assert(!IsTrustedDisplayTarget(@"", @"auto", @"1234@5678", local));
    assert(!IsTrustedDisplayTarget(@"", @"direct", remote, local));
    assert(!IsTrustedDisplayTarget(@"10.0.0.2", @"auto", remote, local));
    assert(!IsTrustedDisplayTarget(@"", @"auto", remote, @""));

    FarlinkSessionDisplays *s = [FarlinkSessionDisplays new];
    NSDictionary *panel = @{@"left": @-800, @"right": @0, @"top": @0, @"bottom": @600, @"name": @"panel"};
    NSDictionary *hole = @{@"left": @0, @"right": @0, @"top": @0, @"bottom": @0};
    NSDictionary *screen = @{@"display_id": @7, @"display_key": @"fresh", @"is_virtual": @YES,
                             @"scale_percent": @125, @"width": @1920, @"height": @1080};
    FarlinkSessionDisplays *native = [FarlinkSessionDisplays new];
    [native updateHost:@{@"displays": @[panel], @"supports_session_virtual_display": @YES,
                         @"supports_native_virtual_mode": @YES}];
    assert([native.snapshot[@"supports_native_virtual_mode"] boolValue]);
    assert((![native begin:@{@"create": @YES, @"mode": @[@2556, @1179, @120]} requestID:1]));
    assert((![native begin:@{@"create": @YES, @"mode": @[@10240, @4320, @120]} requestID:1]));
    assert(([native begin:@{@"create": @YES, @"mode": @[@2556, @1178, @120]} requestID:1]));
    NSArray *mode = @[@1920, @1080, @60];
    NSDictionary *create = @{@"create": @YES, @"mode": mode};
    assert(![s begin:create requestID:1]);
    [s updateHost:@{@"displays": @[panel, hole], @"supports_session_virtual_display": @YES,
                    @"virtual_display_modes": @[mode, mode], @"virtual_display_limit": @2}];
    [s updateResolutions:@[screen]];
    assert([s.snapshot[@"displayCount"] intValue] == 8);
    assert([s.snapshot[@"display_sources"] count] == 2);
    assert([s sourceAt:0] && ![s sourceAt:1] && ![s sourceAt:6] && ![s sourceAt:8]);
    assert([[s sourceAt:7][@"mode_key"] isEqual:@"fresh"]);
    assert([[s sourceAt:7][@"scale_percent"] intValue] == 125);
    assert([s.snapshot[@"virtual_display_modes"] count] == 1);
    assert((![s begin:@{@"create": @YES, @"mode": @[@1920, @1080, @30]} requestID:1]));
    assert((![s begin:@{@"create": @YES, @"mode": @[@1920.0, @1080, @60]} requestID:1]));
    assert(![s begin:@{@"create": @1} requestID:1]);
    assert([s begin:create requestID:1]);
    assert(![s begin:create requestID:2]);
    assert(![s acceptStatus:reply(2, YES, YES, @"stale")]);
    assert(![s acceptStatus:reply(1, NO, YES, @"wrong")]);
    assert(![s acceptStatus:reply(1, YES, YES, @"wrong", YES)]);
    NSDictionary *restore = [s acceptStatus:reply(0, YES, YES, @"prior", YES)];
    assert(!restore[@"created_virtual_key"] && [restore[@"virtual_display_pending"] boolValue]);
    assert(![s acceptStatus:reply(0, YES, YES, @"prior", YES)]);
    NSDictionary *created = [s acceptStatus:reply(1, YES, YES, @"fresh")];
    assert([created[@"created_virtual_key"] isEqual:@"fresh"]);
    assert(!s.snapshot[@"created_virtual_key"] && ![s.snapshot[@"virtual_display_pending"] boolValue]);
    assert([restore[@"owned_virtual_keys"] count] == 1 && [created[@"owned_virtual_keys"] count] == 2);
    assert(![s acceptStatus:reply(1, YES, YES, @"duplicate")]);
    assert(![s begin:create requestID:2]);
    s.selected = 7;
    assert(s.selectedIsVirtual);
    assert((![s begin:@{@"create": @NO, @"display_key": @"foreign"} requestID:2]));
    assert([s begin:@{@"create": @NO} requestID:2]);
    assert([s.releaseKey isEqual:@"fresh"]);
    assert(![s acceptStatus:reply(2, NO, YES, @"prior")]);
    assert(![s fail:1 error:@"virtual_unconfirmed"]);
    assert([[s fail:2 error:@"virtual_unconfirmed"][@"virtual_display_error"] isEqual:@"virtual_unconfirmed"]);
    assert(![s acceptStatus:reply(2, NO, YES, @"fresh")]);
    assert([s begin:@{@"create": @NO} requestID:3]);
    NSDictionary *release = [s acceptStatus:reply(3, NO, YES, @"fresh")];
    assert(!release[@"created_virtual_key"] && [release[@"owned_virtual_key"] isEqual:@"prior"]);
    [s updateResolutions:@[]];
    assert(![s sourceAt:7] && s.firstSlot == 0);
    assert([s begin:create requestID:4]);
    assert([[s acceptStatus:reply(4, YES, NO, @"")][@"virtual_display_error"] isEqual:@"virtual_rejected"]);
    assert([s begin:create requestID:5]);
    assert([s fail:5 error:@"virtual_unconfirmed"]);
    assert(![s acceptStatus:reply(5, YES, YES, @"late")]);
    s = [FarlinkSessionDisplays new];
    [s updateHost:@{@"displays": @[hole, panel], @"platform": @"macos"}];
    assert([s.snapshot[@"virtual_display_limit"] intValue] == 1 && s.firstSlot == 1);
    assert(![s acceptStatus:reply(5, YES, YES, @"previous")]);
    assert([s.snapshot[@"owned_virtual_keys"] count] == 0);
  }
}
'''
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "session_displays"
            subprocess.run(["xcrun", "--sdk", "macosx", "clang++", "-std=c++17", "-fobjc-arc",
                            "-framework", "Foundation", "-x", "objective-c++", "-", "-o", str(exe)],
                           input=program, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
