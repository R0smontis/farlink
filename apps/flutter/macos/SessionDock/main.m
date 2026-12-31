#import <Cocoa/Cocoa.h>
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

// Only the Dock identity lives here. The original Flutter process owns the
// window, transport, media, permissions, keyboard focus and close confirmation.
// The parent sends window title and icon changes. No session credentials.
static void requestWindow(char action) {
  if (write(STDOUT_FILENO, &action, 1) != 1) _exit(0);
}

@interface SessionDock : NSObject <NSApplicationDelegate>
@property(nonatomic, copy) NSString *device;
@end

@implementation SessionDock

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
  // Use the main application's logo until the platform-badged icon arrives.
  NSRunningApplication *owner = [NSRunningApplication runningApplicationWithProcessIdentifier:getppid()];
  if (owner.icon) NSApp.applicationIconImage = owner.icon;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    char *line = NULL;
    size_t capacity = 0;
    for (;;) {
      ssize_t size = getline(&line, &capacity, stdin);
      if (size < 0) {
        if (errno == EINTR && ferror(stdin)) { clearerr(stdin); continue; }
        break;
      }
      if (size > 384 * 1024) continue;
      @autoreleasepool {
        NSData *data = [NSData dataWithBytes:line length:(NSUInteger)size];
        NSDictionary *update = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
        if (![update isKindOfClass:NSDictionary.class]) continue;
        dispatch_async(dispatch_get_main_queue(), ^{
          NSString *title = update[@"title"];
          if ([title isKindOfClass:NSString.class] && title.length) {
            self.device = title;
          }
          NSString *image = update[@"image"];
          if ([image isKindOfClass:NSString.class]) {
            NSData *png = [[NSData alloc] initWithBase64EncodedString:image options:0];
            NSApp.applicationIconImage = png.length ? [[NSImage alloc] initWithData:png] : owner.icon;
            [NSApp.dockTile display];
          }
        });
      }
    }
    free(line);
    // EOF also covers a crash or force-quit of the owning application.
    _exit(0);
  });
}

- (void)raiseSession:(id)sender {
  if (@available(macOS 14, *)) {
    NSRunningApplication *owner = [NSRunningApplication runningApplicationWithProcessIdentifier:getppid()];
    if (owner) [NSApp yieldActivationToApplication:owner];
  }
  requestWindow('F');
}

- (NSMenu *)applicationDockMenu:(NSApplication *)sender {
  if (!self.device.length) return nil;
  NSMenu *menu = [[NSMenu alloc] initWithTitle:self.device];
  NSMenuItem *item = [menu addItemWithTitle:self.device action:@selector(raiseSession:) keyEquivalent:@""];
  item.target = self;
  return menu;
}

- (void)applicationDidBecomeActive:(NSNotification *)notification {
  [self raiseSession:nil];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender
                     hasVisibleWindows:(BOOL)visible {
  [self raiseSession:nil];
  return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
  requestWindow('Q');
  return NSTerminateCancel;
}

@end

int main(int argc, const char *argv[]) {
  // An old pinned shortcut must not leave a nonfunctional Dock icon behind.
  struct stat input, output;
  if (argc != 2 || strcmp(argv[1], "--session-dock") != 0 ||
      fstat(STDIN_FILENO, &input) != 0 || !S_ISFIFO(input.st_mode) ||
      fstat(STDOUT_FILENO, &output) != 0 || !S_ISFIFO(output.st_mode)) return 0;
  signal(SIGPIPE, SIG_IGN);
  @autoreleasepool {
    NSApplication *app = NSApplication.sharedApplication;
    __attribute__((objc_precise_lifetime)) SessionDock *delegate = [[SessionDock alloc] init];
    app.delegate = delegate;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    [app run];
    app.delegate = nil;
  }
  return 0;
}
