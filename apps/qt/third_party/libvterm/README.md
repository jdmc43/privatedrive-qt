# libvterm

The terminal state machine behind the Qt app's private terminal (VT220 and
xterm escape sequences, the screen, scrollback lines, the keyboard): the
widget in `src/Terminal.cpp` draws its screen and feeds it the shell's
output.

- Version 0.3.3, from https://launchpad.net/libvterm
  (`libvterm-0.3.3.tar.gz`, SHA-256
  `09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0`).
- MIT License, by Paul Evans: see `LICENSE`.
- Copied unchanged: `include/`, `src/` (with its generated `encoding/*.inc`).
