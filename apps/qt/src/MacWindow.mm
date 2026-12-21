#include "MacWindow.h"

#import <AppKit/AppKit.h>

#include <QGuiApplication>
#include <QWidget>

namespace {
// The window's AppKit view, or nothing when Qt draws elsewhere (the
// offscreen platform test runs use).
NSView *viewOf(QWidget *window) {
	if (QGuiApplication::platformName() != QLatin1String("cocoa")) return nil;
	return reinterpret_cast<NSView *>(window->winId());
}
} // namespace

void titleBarDoubleClicked(QWidget *window) {
	NSWindow *native = viewOf(window).window;
	if (!native) return;
	NSString *action = [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleActionOnDoubleClick"];
	if ([action isEqualToString:@"Minimize"]) [native performMiniaturize:nil];
	else if (![action isEqualToString:@"None"]) [native performZoom:nil];
}

bool isPackage(const QString &path) {
	return [[NSWorkspace sharedWorkspace] isFilePackageAtPath:path.toNSString()];
}

void keepNoWindowState() {
	// In memory only (the registration domain is never written): AppKit
	// neither restores windows nor records them for restoring.
	[[NSUserDefaults standardUserDefaults] registerDefaults:@{
		@"ApplePersistenceIgnoreState" : @YES,
		@"NSQuitAlwaysKeepsWindows" : @NO,
	}];
	// No window tabs.
	NSWindow.allowsAutomaticWindowTabbing = NO;
}

bool screenReaderRunning() { return [[NSWorkspace sharedWorkspace] isVoiceOverEnabled]; }

void configureNativeWindow(QWidget *window) {
	NSView *view = viewOf(window);
	NSWindow *native = view.window;
	if (!native) return;
	native.titleVisibility = NSWindowTitleHidden;
	native.titlebarAppearsTransparent = YES;
	native.restorable = NO;
}

void setHiddenFromCapture(QWidget *window, bool hidden) {
	NSWindow *native = viewOf(window).window;
	if (!native) return;
	// Hidden from screenshots, recordings and screen sharing, as the Tauri
	// app is.
	native.sharingType = hidden ? NSWindowSharingNone : NSWindowSharingReadOnly;
	// No window state saved for restoring, no window indexed for tabs.
	native.restorable = NO;
	native.tabbingMode = NSWindowTabbingModeDisallowed;
}
