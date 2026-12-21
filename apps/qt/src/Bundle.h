#pragma once

#include <QString>

// Where PrivateDrive's own programs and resources are: in the app bundle
// (the daemon, rclone, the private terminal and its shell in Contents/MacOS,
// the terminal's tools in Contents/Helpers/toolbox, Vim's runtime and the
// WebAssembly packages in Contents/Resources); in development builds, in
// the repository's target folder when the bundle has none.
namespace Bundle {

// A program beside the app (sd-daemon, sd-private-terminal).
QString program(const QString &name);
// The folder holding the programs (where sd-vault-shell is).
QString programs();
// The private terminal's tools.
QString tools();
// vim (Vim's runtime) or wasm (the drive terminal's packages).
QString resource(const QString &name);

} // namespace Bundle
