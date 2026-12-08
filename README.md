# skvirt

A touch-driven on-screen keyboard for **KDE Plasma / KWin (Wayland)** that works
**with** fcitx5 instead of replacing it.

Unlike input-method-based on-screen keyboards, skvirt does not take over the
Wayland input-method slot and does not put fcitx5 into its virtual-keyboard
mode. It types by creating a **kernel virtual keyboard via `/dev/uinput`**, so
key taps travel the normal input path — libinput → KWin → fcitx5 — exactly like
a physical keyboard. Your active fcitx5 layout and engine (e.g. `keyboard-ru`,
Pinyin) compose the input and show candidates in fcitx5's usual window, and the
fcitx5 tray icon keeps working. fcitx5 never even knows skvirt exists.

![skvirt keyboard with pinyin suggestions](screenshots/keyboard.png)

## Features

- **macOS-style panel and key set:** the layout of a Mac keyboard — number row,
  the three letter rows framed by `tab` / `caps lock` / `shift` / `return` /
  `delete`, and a bottom row of 🌐 `⌃` `⌥` `⌘` space `⌘` `⌥` plus the
  inverted-T arrow cluster — drawn as a floating slab with square caps, in a
  **light or dark** appearance that can follow the system colour scheme.
  `⌃` `⌥` `⌘` latch like the one-shot Shift: tap one, and the next key is sent
  with it held. 🌐 switches the input source (the fcitx5 IM), and `caps lock`
  has its indicator light.
- **Touch-driven, Windows-like:** touching a text field with a finger/pen pops
  the keyboard up; reaching for the mouse/touchpad/trackpoint, losing the field,
  or pressing the ▼ button hides it. A mouse click never summons it — unless
  *show automatically* is turned on, then any activated field does.
- **Multi-monitor aware:** the keyboard appears on the screen where the event
  that summoned it happened — the touched screen for a finger/pen, the
  pointer's screen for a mouse click or the tray icon — not on whichever
  output the compositor currently considers active.
- **Coexists with fcitx5:** input goes through fcitx5, so layouts, composing and
  CJK candidate selection all work normally.
- **Autosuggestion bar:** word completions above the key rows — Hunspell
  dictionaries for Latin/Cyrillic layouts, and **libime pinyin candidates**
  (the same engine and data as fcitx5-pinyin) when a Chinese IM is active.
  Tapping a pinyin candidate commits the hanzi directly.
- **Voice input via Vosk (built in, offline):** tap `space`, then
  press-and-hold it to dictate — the current phrase appears **live,
  underlined** (as an IME preedit) while you speak, and every finished phrase
  is committed when Vosk hits a pause, so long dictation never piles up. With
  the fcitx5-commit addon (≥ 0.2.0) you get this live preedit; with an older
  addon (or none), phrases appear one by one after each pause instead —
  nothing is ever erased. The recognition model for the active keyboard
  language loads lazily on the first dictation and is released again once the
  keyboard has been hidden for a minute, so it costs memory only while in
  use. Without a model for the current language the 🎤 corner hint on the
  space bar stays hidden and the gesture only shows a short note.
- **Layout generator:** the on-screen rows are generated at runtime from the
  active IM's xkb symbols (`/usr/share/X11/xkb/symbols/*`), so any
  `keyboard-XX` layout (de, fr, …) shows the right legends on all four typing
  rows, dead keys (`^` `´` `¨`) included. Hardcoded QWERTY/ЙЦУКЕН remain as
  fallback.
- **Long-press symbols:** holding a key opens an alternates strip — the
  digit/symbol of its physical position first (`1` on `q`, `@` on `a`, `?` on
  `m`), then the accented variants of the letter on the cap (à á â ä, ё/й, …).
  Slide to pick, release to type. What a key hides is printed small in its
  corner, so the strip is not a secret.
- **Optional function row** — `esc` and F1–F12 across the top. With it off, the
  same keys stay reachable by holding the key below them (and are shown in that
  key's corner): hold `` ` `` for `esc`, `1` for F1, … `=` for F12.
- **Tablet-mode aware:** can auto-show only when the convertible is folded
  into tablet mode (via the `SW_TABLET_MODE` evdev switch).
- **KDE settings module:** *System Settings → skvirt* (KCM) toggles all of
  the above live, no restart needed.
- **Wayland layer-shell** panel docked at the bottom; never steals input focus
  from the application you are typing into.

## Requirements

- KDE Plasma 6 / KWin on Wayland
- Qt 6 (Core, Gui, Quick, Qml, DBus, Network, Multimedia)
- LayerShellQt
- KF6: Config, CoreAddons, I18n, KCMUtils (+ Kirigami at runtime, for the
  settings module)
- **libime** (pinyin suggestions) and **hunspell** (Latin/Cyrillic
  suggestions; dictionaries `hunspell-en_us`, `hunspell-ru`, … install
  separately — without them only pinyin suggestions work)
- fcitx5 as the active input method
- **vosk-api** (Arch: `vosk-api`) — voice input is decoded in-process, no
  server; a microphone, obviously
- *voice models:* one Vosk model per keyboard language under
  `~/.local/share/skvirt/vosk-models/` (or the directory set in System
  Settings), each in a subfolder named after the language — `ru/`, `en/`,
  `cn/` (the pinyin IM), …:
  ```sh
  mkdir -p ~/.local/share/skvirt/vosk-models && cd $_
  curl -LO https://alphacephei.com/vosk/models/vosk-model-small-ru-0.22.zip
  unzip vosk-model-small-ru-0.22.zip && mv vosk-model-small-ru-0.22 ru
  curl -LO https://alphacephei.com/vosk/models/vosk-model-small-en-us-0.15.zip
  unzip vosk-model-small-en-us-0.15.zip && mv vosk-model-small-en-us-0.15 en
  ```
  `keyboard-us`/`keyboard-gb` both use `en/`; any other layout can get voice
  input by naming its model subfolder after its xkb suffix (`keyboard-de` →
  `de/`). The small models are ~45 MB each and ~300 MB of RAM while loaded —
  only held while the keyboard is up and in use, never otherwise.
- *optional:* **[fcitx5-commit](https://github.com/Vendetta1871/fcitx5-commit)**
  (AUR `fcitx5-commit`, or `fcitx5-commit-git` with `skvirt-git`) — lets skvirt insert dictated text, pinyin
  candidates and characters the layout has no key for as one input-method
  commit instead of key taps: instant and layout-independent. Version
  **0.2.0 or newer** also enables *live* voice dictation: the phrase being
  spoken shows as an underlined preedit and finished phrases replace it;
  with an older version phrases appear one by one after each pause. Without
  the addon skvirt types them (slower; unicode entry for the rest)
- The user must be in the **`input`** group (to read the touchscreen via evdev
  and to write to `/dev/uinput`):

  ```sh
  sudo usermod -aG input "$USER"
  ```

  Log out and back in for the group change to take effect. (For a quick test in
  the current session without re-login: `sg input -c '.../build/skvirt'`.)

## Build

```sh
cmake -B build
cmake --build build
```

## Run

```sh
./build/skvirt
```

Then touch a text field — the keyboard appears. To start it automatically at
login, copy `skvirt.desktop` (adjust the `Exec` path) to
`~/.config/autostart/`, or add the binary in *System Settings → Autostart*.

## Settings

Install (`sudo cmake --install build`) to get the **skvirt** page in System
Settings (or run it from the build tree:
`QT_PLUGIN_PATH=build/bin kcmshell6 kcm_skvirt`). It edits
`~/.config/skvirtrc`; a running skvirt picks changes up live:

- **Show automatically (on text field activation)** — auto-show on any
  activated field, clicked with the mouse or reached with Tab, not only on a
  touch (default off). The panel then stays up while the field keeps focus, so *hide when
  mouse is moved* does not apply.
- **Show only in tablet mode** — auto-show only while the convertible's
  `SW_TABLET_MODE` switch is engaged.
- **Hide when mouse is moved** — reaching for a pointer device dismisses the
  panel (default on).
- **Show autosuggestions** — completion/candidate bar above the keys.
- **Show symbols on long press** — accent popup on held letters, and F1–F12 on
  the held number row when the function row is off.
- **Function key row** — `esc` and F1–F12 on top; the panel keeps its height
  budget, so the keys shrink to make room.
- **Voice input** — tap `space`, then press-and-hold it to dictate. Decoded
  in-process by Vosk with the model for the active keyboard layout
  (`keyboard-ru` → `ru/`, `keyboard-us`/`keyboard-gb` → `en/`, the pinyin IM
  → `cn/`). **Model directory** holds those subfolders; empty means
  `~/.local/share/skvirt/vosk-models`. The model loads lazily on the first
  dictation in a language and is released 60 s after the keyboard hides;
  switching layouts releases a model that no longer matches. The 🎤 hint on
  the space bar only appears when a model for the current language is
  installed.
- **Appearance** — light, dark, or follow the system colour scheme.

![skvirt settings page in System Settings](screenshots/settings.png)

(The screenshot predates the appearance and function-row options.)

## How it works

- `UinputKeyboard` — creates the `/dev/uinput` virtual keyboard and injects
  US-position evdev keycodes (with Shift as needed). Output follows the active
  fcitx5 layout/IM, per window. Arbitrary Unicode (hanzi candidates, accented
  letters) goes through fcitx5's unicode addon direct mode (Ctrl+Shift+U,
  hex, Enter).
- `InputMonitor` — reads `/dev/input/event*` and classifies devices by kernel
  properties (`INPUT_PROP_DIRECT` = touchscreen vs pointer devices) to tell
  finger/pen from mouse; also tracks the `SW_TABLET_MODE` switch.
- `KWinVk` — asks KWin (`org.kde.kwin.VirtualKeyboard`) whether the focused
  window accepts text input, to know when there is a field to type into; and
  where to show the panel: which output a touch/pen device is mapped to
  (`org.kde.KWin.InputDevice.outputName`, the internal panel when unmapped)
  and the active output for pointer-driven shows.
- `KeyboardWindow` — the layer-shell panel; marked
  `Qt::WindowDoesNotAcceptFocus` so mapping it never pulls focus off the app.
  Its layer surface is bound to the target output on every map.
- `SuggestionEngine` — word completions: Hunspell dictionaries for keyboard
  layouts, libime (`PinyinIME` + `sc.dict` + `zh_CN.lm`) for pinyin IMs.
- `LayoutGenerator` — parses the active layout's xkb symbols into the four QML
  typing rows (number row + AD/AC/AB), keeping their US-position names so keys
  commit by physical position.
- `MacTheme.qml` — the light/dark palette (and the SF Pro → Inter → Noto Sans
  font fallback) every key paints from.
- `SettingsBridge` + `kcm/` — KConfigXT settings (`skvirtrc`) shared with a
  KQuickManagedConfigModule KCM; `KConfigWatcher` reloads them live.
- `VoiceInput` — push-to-talk dictation: records the microphone with Qt
  Multimedia and streams mono 16-bit PCM to a vosk-api worker thread while
  you speak; finalized utterances come out as segments, the in-progress one
  as partial results (the model loads lazily per keyboard language and vosk
  refcounts it, so the idle-unload timer can drop it while a take still
  decodes). In live mode partials show as an fcitx5 preedit and segments are
  committed through fcitx5-commit; otherwise segments are typed on the keys
  of the active layout (looked up from the generated rows), with the unicode
  path for characters the layout has no key for.

## Limitations

- Input devices are enumerated at startup; hot-plugged keyboards/mice/touchscreens
  are not picked up until restart.
- Generated layouts cover the four typing rows (group 1 of the `basic` xkb
  section); exotic variants and multi-group layouts fall back to the hardcoded
  QWERTY/ЙЦУКЕН rows. A key whose group-1 symbol has no printable form (an
  uncommon dead key, say) is dropped from its row, which then renders a little
  narrower than the rest.
- Pinyin candidates committed from the suggestion bar do not teach fcitx5's
  history (the candidate is injected as Unicode after cancelling the preedit).
- If focus moves to another text-capable window while in touch mode, the
  keyboard may stay up until you use the mouse.
- A panel that is already up stays on its screen; it moves to another one
  only on its next show.

## License

GPLv3 — see [LICENSE](LICENSE). Voice input links vosk-api (Apache 2.0); the
Vosk models referenced above are Apache 2.0 as well.
