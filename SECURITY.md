# Security

## Reporting a problem

Please do not describe it in a public issue. Use **Report a vulnerability** on the
repository's [Security tab](https://github.com/SoWhatsGit/trophy-clips/security)
instead: only the maintainer sees that. If the button is not there, open an issue that
only asks for a private way to get in touch.

Say which version and system you use, what happens, and how to make it happen. Trophy is
one person's spare-time project, so an answer may take some days.

Fixes go into the newest version; older ones get none.

## Where to look

* **`trophy-clips-kms`** (Linux) has the capability `cap_sys_admin`, which the kernel asks
  for to read the screen from the graphics driver. It takes no options, opens only the
  graphics cards, and does nothing but hand out the frame on the screen. Any way to make
  it do more is a serious problem. That any program you run can use it to see the screen
  is known, and described [here](docs/ADVANCED.md#reading-the-screen-on-linux).
* **The recorder** takes commands over a local socket or pipe, meant for your user only.
* **Clips** from others, opened under "Trim and share", are decoded by FFmpeg. Problems in
  FFmpeg itself belong [there](https://ffmpeg.org/security.html). The Windows version
  comes with a copy of it, so do tell us if that one needs an update.
* **Links** are public to whoever has them. Trophy sends a clip only when you press
  "Get a link", under a neutral file name.
* **Updates** on Windows are installers from this repository's releases. Trophy runs one only if it is signed with a key that is not
  on GitHub, for the version it claims to be, and newer than what is there (`src/gui/update.cpp`).
