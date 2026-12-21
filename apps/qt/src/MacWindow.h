#pragma once

class QString;
class QWidget;

// macOS window details Qt doesn't reach: no title text over the sidebar.
void configureNativeWindow(QWidget *window);
// Hidden from screenshots, screen recording and screen sharing, or not (see
// Privacy, which applies it to every window).
void setHiddenFromCapture(QWidget *window, bool hidden);

// A double-click on the window's top band: zoom, minimize or nothing, as
// set in System Settings › Desktop & Dock.
void titleBarDoubleClicked(QWidget *window);

// Whether a folder is a package Finder shows as one file (an app, a
// document bundle): it opens in its app rather than as a folder.
bool isPackage(const QString &path);

// Before Qt starts: no window state saved by macOS for restoring windows
// (Saved Application State), every window also being non-restorable.
void keepNoWindowState();

// Whether VoiceOver is on: then the window stays readable to it.
bool screenReaderRunning();
