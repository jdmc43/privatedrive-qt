#pragma once

#include <QString>

class QApplication;

// What keeps PrivateDrive's windows from other apps, and its messages from
// the disk. Every setting here lasts until PrivateDrive quits; none is kept.
namespace Privacy {

// First thing, before Qt starts: nothing PrivateDrive or its libraries
// print is kept (messages would go to the system log, which is kept on
// disk, and media libraries print the names of the files they play).
void keepMessagesNowhere();

// At start, before any window: windows hidden from capture and from
// accessibility apps (unless a screen reader is running).
void install(QApplication &app);

// Hidden from screenshots, screen recording and screen sharing (macOS and
// Windows). On at every start.
bool canHideFromCapture();
bool hiddenFromCapture();
void setHiddenFromCapture(bool hidden);
// Where an app can't hide its windows (Linux): whether this session makes
// apps ask before capturing, and why.
struct CaptureStatus {
	bool protectedNow = false;
	QString detail;
};
CaptureStatus captureStatus();

// Windows covered by a plain panel while PrivateDrive isn't in front, so a
// screenshot taken meanwhile shows nothing of them (on every system). Off
// at every start.
bool coverWhenInactive();
void setCoverWhenInactive(bool cover);
bool covered();
// As the system tells it; for development, as a test says.
void applicationActive(bool active);

// Hidden from accessibility apps (which read windows' text without a
// screenshot), screen readers among them. On at every start unless a screen
// reader is running then.
bool hiddenFromAccessibility();
void setHiddenFromAccessibility(bool hidden);

} // namespace Privacy
