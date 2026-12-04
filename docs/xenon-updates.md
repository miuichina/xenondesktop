# Xenon updates

Windows x64 and standalone Linux x64 builds find the latest GitHub release
with update metadata for their platform. Both verify signed Xenon v2 packages
and use the existing downloader and platform installer.

Xenon Settings contains **Automatically check for updates** (enabled by default),
**Automatically install updates** (disabled by default) and **Check now**.
Automatic checks run at startup and hourly. Automatic installation downloads and
prepares a package in the background, then installs it on the next restart.
With automatic installation disabled, **Download** closes the release dialog
immediately and downloads the package in the background. The chat list's update
bar and the main menu show download progress and package preparation. Once ready,
their update button installs the package and restarts Xenon only when clicked;
download completion never restarts the client or reopens the release dialog.
**Skip** remembers only that release. Checking manually includes skipped releases.

**Force update**, next to **Check now**, is available on Windows and writable
Linux installations. It downloads the latest release even if
the installed build is identical or newer. It ignores skipped releases and Git
ancestry, but still verifies the package signature, platform, channel and exact
release version. The exception to version ordering is recorded only in that
prepared update, so it also works when installing after a later restart.
Installation still waits for the update button or a normal restart.

The update dialog lists every commit between the installed and candidate hashes,
including intermediate releases. GitHub compare results are paginated; unrelated
or diverged histories are rejected. Network failures and incomplete metadata are
reported as errors rather than as an up-to-date installation.

## Build and release identity

Configuration embeds the current Git commit hash and its committer timestamp.
The Windows and Linux workflows pass `XENON_BUILD_NUMBER` from `github.run_number`.
The signed package version combines the Telegram base version and this build
number, so rebuilding the same Telegram version can still produce an update.
Keep that sequence increasing within a Telegram base version when changing the
workflow. Dates are displayed for context; version ordering and Git ancestry
prevent accidental downgrades or updates from another branch.

Windows releases include `Telegram.exe`, `Updater.exe`, a signed
`td-update-win-x64-*` package and `xenon-update.json`. Linux releases include
`Xenon-Linux-x64.zip` for manual installation, a signed `td-update-linux-x64-*`
package and `xenon-update-linux-x64.json`. The metadata records the source
commit, time, base version, build number and package name. Release notes include
commits since the preceding release. A delayed older build cannot replace a
newer release as latest.

## Signing keys

Public trust files live under `Telegram/Resources/xenon-update`. The root key
signs the manifest, which authorizes a separate Ed25519 release signing key.
The client verifies the package before decompression and checks its signed
version against the release it selected.

GitHub Actions requires the repository secret `XENON_UPDATE_SIGNING_KEY`, holding
the release private PEM. The root private key stays offline. Neither private key
belongs in Git or uploaded build artifacts. To bootstrap another installation,
use Python with `cryptography` and fresh directories:

```powershell
python .github/scripts/xenon_updates.py init-keys --public-dir <public-directory> --private-dir <private-directory>
Get-Content -Raw <private-directory>/release-private.pem | gh secret set XENON_UPDATE_SIGNING_KEY --repo miuichina/xenondesktop
```

Replace public trust files only as part of a planned key migration: installed
clients retain their embedded root. Back up private keys outside the build tree.
Install the first build with GitHub updates manually when migrating from an
older Xenon build.
