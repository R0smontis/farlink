#import <Cocoa/Cocoa.h>
#include <errno.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

// Only the Dock identity lives here. The original Flutter process owns the
// window, transport, media, permissions, keyboard focus and close confirmation.
// The two inherited pipes carry no credentials or remote session data.
static void requestWindow(char action) {
  if (write(STDOUT_FILENO, &action, 1) != 1) _exit(0);
}

@interface SessionDock : NSObject <NSApplicationDelegate>
@end

@implementation SessionDock

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    char unused;
    while (read(STDIN_FILENO, &unused, 1) < 0 && errno == EINTR) {}
    // EOF also covers a crash or force-quit of the owning application.
    _exit(0);
  });
}

- (void)applicationDidBecomeActive:(NSNotification *)notification {
  requestWindow('F');
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender
                     hasVisibleWindows:(BOOL)visible {
  requestWindow('F');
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
