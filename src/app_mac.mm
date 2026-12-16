// macOS menu bar app around Server. SPDX-License-Identifier: GPL-2.0-or-later
#import <Cocoa/Cocoa.h>

#include "app_text.hpp"

#include <cstdio>
#include <thread>

namespace
{

NSString* const kHideNotice = @"HideWelcome";

NSString* str(const std::string& text)
{
  return @(text.c_str());
}

// Safari usually blocks an https page from talking to this computer, so do not send people there.
void openPatternAgents()
{
  NSURL* url = [NSURL URLWithString:@(text::kUrl)];
  NSWorkspace* workspace = NSWorkspace.sharedWorkspace;
  NSURL* usual = [workspace URLForApplicationToOpenURL:url];
  NSURL* chrome = [workspace URLForApplicationWithBundleIdentifier:@"com.google.Chrome"];
  if (chrome && [[NSBundle bundleWithURL:usual].bundleIdentifier isEqualToString:@"com.apple.Safari"])
  {
    [workspace openURLs:@[ url ]
      withApplicationAtURL:chrome
             configuration:[NSWorkspaceOpenConfiguration configuration]
         completionHandler:nil];
    return;
  }
  [workspace openURL:url];
}

} // namespace

@interface AppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation AppDelegate
{
  Options _options;
  std::unique_ptr<Server> _server;
  std::thread _thread;
  NSStatusItem* _item;
  NSMenuItem* _status;
  NSMenuItem* _detail;
  id<NSObject> _activity;
  BOOL _showingDialog;
}

- (instancetype)initWithOptions:(Options)options
{
  if ((self = [super init]))
  {
    _options = std::move(options);
  }
  return self;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification
{
  _server = std::make_unique<Server>(_options, [self](Status status) {
    dispatch_async(dispatch_get_main_queue(), ^{ [self showStatus:status]; });
  });
  if (const auto error = _server->listen())
  {
    _server.reset(); // Gives SIGTERM its normal effect back while the dialog waits.
    [self explainFailure:error];
    exit(EXIT_FAILURE);
  }

  [self addStatusItem];
  _thread = std::thread([self] {
    _server->run();
    dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; }); // SIGINT or SIGTERM.
  });

  if (_options.notice && ![NSUserDefaults.standardUserDefaults boolForKey:kHideNotice])
  {
    [self showNotice:@(text::kRunning) relaunched:NO];
  }
}

- (void)applicationWillTerminate:(NSNotification*)notification
{
  if (_thread.joinable())
  {
    _server->stop();
    _thread.join();
  }
}

// Opening the app again while it runs lands here. The menu bar icon can be hidden behind a notch or by
// other icons, so this also offers Quit.
- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)visible
{
  if (!_showingDialog)
  {
    [self showNotice:@(text::kAlreadyRunning) relaunched:YES];
  }
  return NO;
}

- (void)addStatusItem
{
  NSMenu* menu = [NSMenu new];
  menu.autoenablesItems = NO;
  _status = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
  _detail = [menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
  _status.enabled = _detail.enabled = NO;
  [menu addItem:NSMenuItem.separatorItem];
  [menu addItemWithTitle:@(text::kOpen) action:@selector(open:) keyEquivalent:@""].target = self;
  [menu addItem:NSMenuItem.separatorItem];
  [menu addItemWithTitle:@(text::kQuit) action:@selector(terminate:) keyEquivalent:@""].target = NSApp;

  _item = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
  _item.button.image = [NSImage imageWithSystemSymbolName:@"link"
                                 accessibilityDescription:@(text::kAppName)];
  _item.menu = menu;
  [self showStatus:Status{}];
}

- (void)showStatus:(Status)status
{
  _status.title = str(text::statusLine(status));
  _detail.title = str(text::detailLine(status));
  _item.button.toolTip = [NSString stringWithFormat:@"%s: %@", text::kAppName, _status.title];

  // Keep App Nap from delaying replies, which are timing samples.
  if (status.connected && !_activity)
  {
    _activity = [NSProcessInfo.processInfo
      beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                        reason:@"Syncing with Ableton Link"];
  }
  else if (!status.connected && _activity)
  {
    [NSProcessInfo.processInfo endActivity:_activity];
    _activity = nil;
  }
}

- (void)open:(id)sender
{
  openPatternAgents();
}

- (NSModalResponse)runAlert:(NSAlert*)alert
{
  _showingDialog = YES;
  [NSApp activateIgnoringOtherApps:YES];
  const NSModalResponse response = [alert runModal];
  _showingDialog = NO;
  return response;
}

- (void)showNotice:(NSString*)title relaunched:(BOOL)relaunched
{
  NSAlert* alert = [NSAlert new];
  alert.messageText = title;
  alert.informativeText = [NSString
    stringWithFormat:@"Its chain-link icon is in the menu bar at the top right of the screen.\n\n%s",
                     text::kNext];
  [alert addButtonWithTitle:@(text::kOpen)];
  [alert addButtonWithTitle:@"OK"];
  if (relaunched)
  {
    [alert addButtonWithTitle:@(text::kQuit)];
  }
  else
  {
    alert.showsSuppressionButton = YES;
    alert.suppressionButton.title = @"Don't show this again";
  }
  const NSModalResponse response = [self runAlert:alert];
  if (alert.suppressionButton.state == NSControlStateValueOn)
  {
    [NSUserDefaults.standardUserDefaults setBool:YES forKey:kHideNotice];
  }
  if (response == NSAlertFirstButtonReturn)
  {
    openPatternAgents();
  }
  else if (response == NSAlertThirdButtonReturn)
  {
    [NSApp terminate:nil];
  }
}

- (void)explainFailure:(const std::error_code&)error
{
  BOOL otherCopy = NO;
  for (NSRunningApplication* app in [NSRunningApplication
         runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier ?: @""])
  {
    otherCopy |= app.processIdentifier != getpid();
  }
  NSAlert* alert = [NSAlert new];
  alert.messageText = @(text::kCannotStart);
  if (!text::isPortTaken(error))
  {
    alert.informativeText = str(error.message());
  }
  else if (otherCopy)
  {
    alert.messageText = @(text::kAlreadyRunning);
    alert.informativeText =
      [NSString stringWithFormat:@"Look for its chain-link icon in the menu bar at the top right of the "
                                 @"screen.\n\n%s",
                                 text::kNext];
  }
  else
  {
    alert.informativeText = str(text::portTaken(_options.port));
  }
  [alert addButtonWithTitle:@"OK"];
  [self runAlert:alert];
}

@end

int main(int argc, const char* argv[])
{
  @autoreleasepool
  {
    Options options = parseOptions(argc, argv);
    if (options.exitStatus >= 0)
    {
      fputs(options.message.c_str(), options.exitStatus ? stderr : stdout);
      return options.exitStatus;
    }
    NSApplication* app = NSApplication.sharedApplication;
    app.activationPolicy = NSApplicationActivationPolicyAccessory;
    static AppDelegate* delegate = [[AppDelegate alloc] initWithOptions:std::move(options)];
    app.delegate = delegate;
    [app run];
  }
}
