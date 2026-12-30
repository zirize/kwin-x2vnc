# The portal capture backend (`src/portal.c`, `-backend portal`)

Studied and built 2026-12-30.

Question at the start: can a public version drop the `/dev/input` access that the evdev grab needs? **Yes**, on
Plasma 6.1 or later, with the portal (`org.freedesktop.portal.InputCapture`) plus libei.

Sources read: xdg-desktop-portal-kde and KWin at v6.6.5, v6.8.4 and master. "Proved" = shown by
`tests/kwin_capture_probe.sh` on a virtual KWin 6.6.7, which calls KWin's own D-Bus interface, the layer
the KDE portal is built on. `tests/portal.sh` then runs the whole path on the real KDE portal 6.6.7, dialog included.

| Point | Finding |
|---|---|
| Input access | none needed; KWin delivers the events over libei. Proved |
| Local pointer | hidden by KWin during capture; it can be placed on release |
| Motion | KWin forwards its own event delta, so libinput acceleration should apply (evdev: raw counts); read in the source, not measured |
| Trigger | the KDE portal accepts only barriers that fill a whole outer screen edge, no corners |
| Corner, edge | arm on demand: keep the session disabled, let the KWin script report the pointer, then `Enable` with a full-edge barrier. The next push outward starts capture. From corner to capture takes about 80 ms. An unused `Enable` is withdrawn after 1.5 s |
| Permission dialog | Plasma 6.6 and older: every time the session is created (each login). 6.7 and later: `persist_mode` / `restore_token` let it be remembered |
| Notification | "Input Capture started" on every crossing, not suppressible by the application, event `inputcapturestarted` |
| Hotkey | cannot cross over (no way to start a capture without an edge), only come back |
| Escape | KWin's own Meta+Shift+Esc always ends capture |

## Rejected: calling KWin's interface directly

`org.kde.KWin.EIS.InputCaptureManager` needs no dialog, sends no notification and takes a corner-sized
barrier (proved). But it is private and already changed: `enable` takes `a((ii)(ii))` in 6.6 and
`(uint, QPoint, QPoint)` tuples in 6.8.4, and `activated` gained an argument. Not for a public release.

## Traps

- **KDE's `Disable` does not disable**: `InputCapturePortal::Disable()` calls `session->enable()` (6.6.5 to
  master on 2026-12-30), so the edges stay live. Setting the barriers again does end an `Enable`; that
  is what `set_barriers()` is for. Reported on 2026-12-30: https://bugs.kde.org/show_bug.cgi?id=531126 .
- The START_EMULATING event, not the `Activated` signal, marks the beginning: it is in order with the
  input events. `Activated` only supplies the pointer position.
- Version 2 of the portal (Plasma 6.7+, `CreateSession2`/`Start`, restore token) ran on Debian sid with Plasma 6.7.4
  on 2026-12-30: the dialog has a box to remember the answer, and later starts then show none.
- **If `xdg-desktop-portal` dies during a capture**, its KDE half keeps the session and KWin keeps the keyboard, though the pointer
  is free (seen on Plasma 6.3 and 6.7, not 6.6). `close_orphan()` closes the session at the KDE half directly. Any check
  that "the input is back" has to try the keyboard too.
- A virtual KWin needs its global shortcuts on, or it handles no screen edges at all.
- A held button is not known at the start of a capture, so a drag into the corner may cross over.

- libei 1.5: every event must be `ei_event_unref`ed, sync events included, or the handshake stalls
  after CONNECT with no error.
