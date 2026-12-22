# PrivateDrive privacy policy

PrivateDrive is a file manager that runs on your computer. It has no
servers, no accounts and no telemetry: the people who make it receive
nothing about you or your files.

## What stays on your computer

- PrivateDrive keeps listings, previews and thumbnails in memory, never on
  disk, and discards them when it quits. Its jobs, settings and keys are in
  memory too: there is no data folder, no cache and no log file. The only
  things it creates in the file system are its private sockets, which hold
  no data. macOS itself keeps two small things for the app, as for any
  other: a window-state file in its temporary folder, and a cache of
  compiled drawing code.
- Encrypted drives are encrypted on your computer, with rclone's crypt
  format, before anything is written to their storage. The key or
  passphrase that opens a drive is never stored anywhere; you enter it each
  time.
- An encrypted container kept in a drive is read in parts, as they're
  needed, and decrypted in memory. Nothing of it is written to disk, and
  the container is never changed.
- Zip archives and mailboxes are unpacked in memory, a part at a time.
  Showing a message fetches nothing from the internet: pictures and styles
  it links to aren't loaded, and a link opens only after you're shown its
  whole address and agree.
- Transfers between in-app drives stream through memory without temporary
  files. If the upload size is unknown and the destination needs it up
  front, PrivateDrive buffers up to 8 MiB in memory or rejects the upload.
  **Mount for Other Apps** is separate: while a drive is mounted, its write
  cache is in memory (on macOS a memory disk of its own; on Linux a private
  folder in your session's memory folder). Unmounting (or quitting) first
  uploads what was written; the cache is removed after.
- A drive's storage settings, including the sign-in token for cloud
  storage, are kept in your computer's keychain.
- On macOS and Windows, PrivateDrive's windows are left out of
  screenshots, screen recordings and screen sharing, so apps that capture
  the screen (AI assistants among them) don't see them. You can turn this
  off in Settings, Privacy, until PrivateDrive next starts.
- Apps with accessibility access can't read the text in PrivateDrive's
  windows either, unless a screen reader was running when PrivateDrive
  started (so its users aren't locked out). This too can be turned off in
  Settings, Privacy.

## Google Drive and Dropbox

When you add an encrypted drive on Google Drive or Dropbox, you sign in on
that provider's own page and grant PrivateDrive access to your account.

- **What PrivateDrive accesses.** On Google Drive, only the files and
  folders PrivateDrive itself creates (the `drive.file` scope); it cannot
  see the rest of your Drive. On Dropbox, the sign-in grants access to
  your Dropbox, and PrivateDrive uses only the folder you choose for the
  drive.
- **What it does with it.** It creates, reads, updates and deletes the
  encrypted files of your drive there, when you use the drive. Nothing
  else.
- **What the provider sees.** Encrypted file names and contents, their
  sizes and dates. Not the key, not your files' names or contents.
- **What leaves your computer.** Only those encrypted files, sent directly
  from your computer to the provider. Data from your Google or Dropbox
  account is not sent to the makers of PrivateDrive or anyone else, not
  sold, not used for advertising, and not used to train AI models.
- **What is kept.** The sign-in token, in your computer's keychain, until
  you remove the drive from PrivateDrive.

You can withdraw access at any time: remove the drive in PrivateDrive, and
revoke PrivateDrive at
[myaccount.google.com/connections](https://myaccount.google.com/connections)
(Google) or in Dropbox's settings under Connected apps.

PrivateDrive's use of information received from Google APIs adheres to the
[Google API Services User Data Policy](https://developers.google.com/terms/api-services-user-data-policy),
including the Limited Use requirements.

## Contact

Questions: open an issue at
[github.com/jdmc43/privatedrive-qt](https://github.com/jdmc43/privatedrive-qt/issues).
