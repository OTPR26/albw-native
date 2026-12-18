# UI baseline

Every way a player reaches the port's UI and the game's own menus, on each platform, and how each one is
tested. Its purpose is that a UI change cannot quietly take away the only way to reach something. Read
`AGENTS.md` section 10 for when to run what.

**Automated:**
- `native/platform/test/ui_reach_test.c` checks Android touch reachability.
- `native/platform/test/ui_menu_check.py` checks the Esc menu items and the default bindings.

Both run in `tools/run_host_tests.sh`, so CI runs them on every PR. Everything else in this document is
checked by hand, using the checklist in section 5.

## 1. The ways in

| What | Keyboard | Controller | Android touch |
|---|---|---|---|
| Esc menu (port settings) | Esc, F1 | Guide, L3 | MENU button; Back gesture/key (also with the controls hidden) |
| Bottom menu (single-screen, past the title) | Tab | R3 | SCREEN button (landscape) |
| Other screen (single-screen: title, a bottom screen shown by hand) | Tab | R3 | SCREEN button (landscape) |
| Bottom screen itself | mouse on it | game cursor (bottom menu) | finger on it (stylus) |
| Items menu (single-screen, Esc menu > Screens > Open Items with: Start, the default; only in the field, where the game's own Items page can open: not at the title, in cutscenes or dialogue, with the item strip open or a finger on the bottom screen) | Return (Start); Start or B closes it | Start; Start or B closes it | START; START or B closes it |
| Game's Pause menu | Return (Start); single-screen with Open Items with: Start: Select | Start; single-screen with Open Items with: Start: Back/View (Select) | START; single-screen with Open Items with: Start: SELECT |
| Select | Right Shift, Backspace | Back/View | SELECT (single-screen with Open Items with: Start, Select acts as the game's Start: the field does not use Select; while the Items menu is open, Select does nothing) |
| Item strip (single-screen quick items) | E / R (ZL / ZR) | ZL / ZR | none (the 3DS has no ZL/ZR; touch uses the bottom screen) |
| Single-screen mode on/off | F9 | Esc menu > Screens | Esc menu > Screens |
| Save / load state | Esc menu > File (and the F-keys) | Esc menu > File | Esc menu > File |
| Game language | Esc menu > File > Game language > Restart | same | same |
| On-screen controls on/off/auto | – | – | Esc menu > Screens > On-screen controls |
| Recover from a bad binding | Esc menu > Controls > Reset bindings, opened with F1 or Esc (both are ordinary bindings: if both were cleared, delete their lines from `input.cfg`) | Guide / L3 (also bindings) | MENU button, Back |

**Portrait (Android), while the on-screen controls show and there is no second display:**
- Both screens show, stacked above the controls; this overrides single-screen mode.
- There is no SCREEN button, because both screens are already up.
- With the controls hidden (Off, or Auto with a controller), single-screen mode stays in effect.

## 2. Android on-screen controls (automated: `ui_reach_test.c`)

### 2.1 What is covered
- **Sizes:** 15 window sizes in both orientations:
  - phones from 5:3 to 21:9, including low resolutions and a 21:9 4K screen;
  - 4:3 and 16:10 tablets;
  - a foldable's inner and outer screens;
  - a square window.
- **Two-screen modes:** every layout preset, both ways round, with and without widescreen. Custom is
  checked with the rectangles it starts with; a player's own Custom rectangles are not covered.
- **Single-screen modes:** the top screen up, the bottom screen up, the bottom menu open, and a second display.
- **Hidden controls:** Off, Auto with a controller connected, and `ALBW_VPAD=0`.

### 2.2 Rules (each case)
| Rule | Requirement |
|---|---|
| R1 | Every control is present: L R A B X Y SELECT START MENU and the circle pad. SCREEN is present in single-screen landscape without a second display, and absent elsewhere. |
| R2 | A finger on a control's centre gets that control: not a neighbour, and not the bottom screen. The bottom screen wins a touch, so a control drawn over it cannot be pressed. The tap, sent as finger events, gives the input the label promises (START sends Start, MENU opens the menu) and nothing else. |
| R3 | The circle pad's centre gets the pad. |
| R4 | Every control lies fully inside the window. |
| R5 | Each touch area, measured through the hit test across the control's centre (its forgiving edge, the circle pad, nearer buttons and, where R2 holds, the bottom screen included, as a finger touching down sees them) and inside the window, is at least 4.5% of the window's short side each way. |
| R6 | The bottom screen is shown where the mode shows it (every two-screen preset but Top only, portrait, the bottom screen up, the bottom menu open; not with the top screen up or a second display), and there it takes a finger at its centre. |
| R7 | Portrait: no button covers either screen (the circle pad is held to R2 and R3). |
| R8 | Hidden controls: none are drawn, and Back still opens the Esc menu. |

**Over all cases:**

| Rule | Requirement |
|---|---|
| R9 | No control loses touch area. For each control, the test counts the points of a 4 px grid where a finger touching down gets it (the bottom screen first, as on a phone), adds them up over every case, and counts the cases where it gets none. Both must match `area_pin[]` in the test. Less area, or more cases with none, fails as a break: a change took touch area from that control, even where the control was already in a known gap. More area, or fewer cases with none, fails until the pin is raised to the new values. Lowering a pin to make a change pass needs the owner's agreement, as a bigger known gap does. |

R9 is there because R2 and R5 do not look at a control whose centre is already in K1. In the PR #145 review, a
smaller A B X Y diamond left B with no touch area at all in Picture-in-picture at 1920x1080 and 1280x720, and
the test passed.

### 2.3 Known gaps (allowed by the test until fixed)
| Id | Gap | Findings | Since |
|---|---|---|---|
| K1 | Landscape with the Side by side, Large top, Picture-in-picture or Bottom only presets: the screens fill the width, so some controls sit over the bottom screen and cannot be pressed. Depending on the preset and size, any of them can be: the face buttons, L, R, SELECT, START, MENU or the circle pad. The Back gesture still opens the Esc menu. Only findings where the bottom screen takes the finger count as K1. | 699 | before #133 |
| K2 | Foldable inner screen, portrait: the SELECT and START touch areas are about 10% short of the R5 minimum. | 68 | before #133 |
| K3 | Wherever the side bar is narrower than the A B X Y diamond (16:9 and wider phones, tablets, single-screen, and portrait with a second display), A is drawn up to 18% of its width past the right edge (R4). The part inside the window still presses it. Moving or shrinking the diamond to fit costs other buttons touch area (PR #145 review). | 522 | before #133 |

The test fails on any finding outside this list, and when a gap has more findings than its count: a change
that moves more controls into a gap fails. It also fails when a known gap, or any rule, preset or control it
lists, stops occurring, or its findings drop below its count (lower the count here and in `known[]`), so the
list only shrinks.

`known[]` also holds a digest of each gap's findings: the case and the finding, without its numbers. With the
same count but other findings (a change that fixes some and breaks as many), the test fails. When a fix lowers
a count, the test prints the new digest to put in `known[]`. Before you put it in, run the test with
`UI_REACH_LIST=1` before and after the change and diff the two lists: the new list may only lose lines.

## 3. Esc menu (automated: `ui_menu_check.py`)

The menu is checked twice, as the desktop build and as the Android build. Each of these items must be
added with no condition: not commented out, not under an `if`, `else`, loop, `?:`, an earlier `break` or
`return`, or a preprocessor condition other than the platform's own. The script tests its own parser on
these forms before it reads `menu.c`.

| Section | Items |
|---|---|
| File | Resume, Save state, Load state, Game language, Reset game, Quit |
| Display | Resolution, Widescreen, Brightness, UI scale |
| Screens | Single-screen, Layout preset; Android: On-screen controls, Second screen |
| Controls | Volume, Target device (Keyboard / Controller: the device Reset bindings acts on), Reload input.cfg, Reset bindings |
| Support | Check for updates, Bug report, Version |

## 4. Default bindings (automated: `ui_menu_check.py`)

**Keyboard:** MENU, QUIT, SCREEN, Start, Select, A and B must each keep a default key.

**Controller:** MENU, SCREEN, Start, Select, A and B must each keep a default button.

A default counts only if it binds something: not empty, `none` or `NULL`, and the last initializer of the
entry wins, as in C. `input_test` loads the defaults through `input_set_config`, which rejects a key or
button name that does not exist.

## 5. By hand (before each release, and where `AGENTS.md` section 10 requires it)

`AGENTS.md` section 10 says which changes need these steps. On the Pixel 6 or another phone, without a controller:
1. **Landscape, two screens** (Esc menu > Screens > Screen layout: "Default (top above bottom)"): check every on-screen button responds, and the stylus works on the bottom screen.
2. **Landscape, single-screen:**
   - SCREEN shows the bottom screen at the title, and opens the bottom menu in the field.
   - Tap an item, then return to the game.
   - In the field, START opens the Items menu and pauses; START or B closes it. SELECT opens the game's Pause menu.
   - Set Esc menu > Screens > Open Items with to Tab / right stick: START opens the Pause menu again. Set it back to Start.
3. **Portrait:** both screens show, and every button responds.
4. **MENU and Back:** each opens the Esc menu. Close it with a tap.
5. **Controls hidden:** set On-screen controls to Off, then use Back to open the Esc menu and turn them On again.
6. **Language:** set Game language to Arabic, then Restart. Check the text, then switch back.

With a controller, on desktop and on Android:

7. **Esc menu:** Guide or L3 opens it.
8. **Bottom menu:** R3 opens it. Walk the bottom menu with the D-pad and A, and close it with B or R3.
9. **Item strip:** ZL / ZR open the strip. Choose an item, then cancel.
10. **Bindings:** rebind a button in Esc menu > Controls, then Reset bindings.
