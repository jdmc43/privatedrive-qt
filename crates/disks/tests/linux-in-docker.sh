#!/bin/sh
# Run sd-disks' Linux tests, as root in a privileged Rust container: here
# (Docker Desktop's Linux), or on a Linux machine with Docker over SSH.
#
#   sh crates/disks/tests/linux-in-docker.sh            # here
#   sh crates/disks/tests/linux-in-docker.sh <ssh-host> # there
#
# A small workspace with just the crates involved (sd-disks, sd-luks,
# sd-veracrypt, sd-diskfs, the patched fatfs) is put together under
# target/linux-ws, so nothing else needs fetching or building.
set -eu
host=${1:-}
repo=$(cd "$(dirname "$0")/../../.." && pwd)
ws="$repo/target/linux-ws"
rm -rf "$ws" && mkdir -p "$ws/crates" "$ws/third_party"
for crate in disks luks veracrypt diskfs; do
	rsync -a --exclude target "$repo/crates/$crate" "$ws/crates/"
done
rsync -a "$repo/third_party/fatfs" "$ws/third_party/"
cp "$repo/Cargo.lock" "$ws/"
# The app's API types aren't needed here (and come from git).
sed -i.bak 's/^specta = \["dep:specta"\]/specta = []/; /^specta = { workspace/d' "$ws/crates/disks/Cargo.toml"
rm "$ws/crates/disks/Cargo.toml.bak"
python3 - "$repo/Cargo.toml" "$ws/Cargo.toml" <<'EOF'
import re, sys
main = open(sys.argv[1]).read()
package = re.search(r"^\[workspace\.package\]\n(.*?)(?=^\[)", main, re.S | re.M).group(0)
deps = [l for l in main.splitlines() if re.match(r"^(base64|chrono|serde|serde_json|tempfile|thiserror|zeroize)\s*=", l)]
open(sys.argv[2], "w").write(f"""[workspace]
resolver = "2"
members = ["crates/disks", "crates/luks", "crates/veracrypt", "crates/diskfs"]

{package}
[workspace.dependencies]
{chr(10).join(deps)}

[patch.crates-io]
fatfs = {{ path = "third_party/fatfs" }}

[profile.dev.package."*"]
opt-level = 3
[profile.dev.package.sd-veracrypt]
opt-level = 3
[profile.dev.package.sd-luks]
opt-level = 3
""")
EOF

image=rust:1.97.1-bookworm
steps='apt-get update -qq >/dev/null && apt-get install -y -qq cryptsetup-bin e2fsprogs dosfstools fdisk jq util-linux >/dev/null && cd /ws && cargo test -q -p sd-disks -- --include-ignored --test-threads=1'
if [ -z "$host" ]; then
	docker run --rm --privileged -v "$ws:/ws" -v pd-cargo-registry:/usr/local/cargo/registry \
		-v pd-linux-target:/ws/target "$image" sh -eu -c "$steps"
else
	rsync -a --delete "$ws/" "$host:pd-disks-test/"
	ssh "$host" "docker run --rm --privileged -v \$HOME/pd-disks-test:/ws -v pd-cargo-registry:/usr/local/cargo/registry -v pd-linux-target:/ws/target $image sh -eu -c '$steps'"
fi
