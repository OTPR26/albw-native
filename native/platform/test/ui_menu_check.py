#!/usr/bin/env python3
"""UI baseline, menu and bindings part (docs/testing/UI-BASELINE.md, sections 3 and 4).

Reads native/platform/menu.c's menu_collect_section once for the desktop build and once for Android (it follows
#ifdef / #ifndef ALBW_ANDROID) and checks that every key Esc-menu item is still added, and added without a
condition. Then checks that input.c's default bindings still reach the menu, the bottom screen and the game's
Start / Select from the keyboard and from a controller. Run from the repository root (run_host_tests.sh)."""
import re
import sys

# key items: (section, item, platforms). A player must always find these.
REQUIRED = [
    ("UI_SEC_FILE", "MI_RESUME", "desktop android"),
    ("UI_SEC_FILE", "MI_SS_SAVE", "desktop android"),
    ("UI_SEC_FILE", "MI_SS_LOAD", "desktop android"),
    ("UI_SEC_FILE", "MI_LANG", "desktop android"),
    ("UI_SEC_FILE", "MI_RESET", "desktop android"),
    ("UI_SEC_FILE", "MI_QUIT", "desktop android"),
    ("UI_SEC_DISPLAY", "MI_RES", "desktop android"),
    ("UI_SEC_DISPLAY", "MI_WIDE", "desktop android"),
    ("UI_SEC_DISPLAY", "MI_BRIGHT", "desktop android"),
    ("UI_SEC_DISPLAY", "MI_UI_SCALE", "desktop android"),
    ("UI_SEC_SCREENS", "MI_SINGLE", "desktop android"),   # the way out of single-screen mode
    ("UI_SEC_SCREENS", "MI_PRESET", "desktop android"),
    ("UI_SEC_SCREENS", "MI_TOUCH", "android"),            # the way back to the on-screen controls
    ("UI_SEC_SCREENS", "MI_SCREEN2", "android"),
    ("UI_SEC_CONTROLS", "MI_VOLUME", "desktop android"),
    ("UI_SEC_CONTROLS", "MI_CONTROLS", "desktop android"),
    ("UI_SEC_CONTROLS", "MI_BIND_DEV", "desktop android"),     # Reset bindings resets this device only
    ("UI_SEC_CONTROLS", "MI_BIND_RESET", "desktop android"),   # the way out of a bad binding
    ("UI_SEC_SUPPORT", "MI_UPD_CHECK", "desktop android"),
    ("UI_SEC_SUPPORT", "MI_REPORT", "desktop android"),
    ("UI_SEC_SUPPORT", "MI_ABOUT_VER", "desktop android"),
]
# default bindings that must not be empty: (action, keyboard?, controller?)
BINDINGS = [("IN_MENU", 1, 1), ("IN_QUIT", 1, 0), ("IN_SCREEN", 1, 1), ("IN_START", 1, 1), ("IN_SELECT", 1, 1),
            ("IN_A", 1, 1), ("IN_B", 1, 1)]


def sections(src, android):
    m = re.search(r"int menu_collect_section\([^)]*\) \{.*?\n\}\n", src, re.S)
    if not m:
        sys.exit("ui_menu_check: menu_collect_section not found in menu.c")
    # comments out first (a block comment keeps its line breaks), so a commented-out ADD is not an item
    text = re.sub(r"/\*.*?\*/", lambda c: "\n" * c.group(0).count("\n"), m.group(0), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    # stack: one entry per open #if: plat (the ALBW_ANDROID test, or None for any other condition), active (this
    # build compiles the branch), taken (an earlier branch was active), cond (the branch depends on more than the
    # platform: its items count as conditional)
    out, sec, stack, depth, pending = {}, None, [], 0, False
    for line in text.splitlines():
        s = line.strip()
        p = re.match(r"#\s*(ifdef|ifndef|if|elif|else|endif)\b\s*(.*)", s)
        if p:
            kw, arg = p.group(1), p.group(2).strip()
            if kw in ("ifdef", "ifndef", "if"):
                want = {("ifdef", "ALBW_ANDROID"): True, ("ifndef", "ALBW_ANDROID"): False,
                        ("if", "defined(ALBW_ANDROID)"): True, ("if", "!defined(ALBW_ANDROID)"): False}.get((kw, arg))
                if want is None:
                    stack.append({"plat": None, "active": True, "taken": True, "cond": True})
                else:
                    act = android == want
                    stack.append({"plat": want, "active": act, "taken": act, "cond": False})
            elif kw == "elif" and stack:
                e = stack[-1]
                e["cond"] = True
                if e["plat"] is not None:
                    e["active"] = not e["taken"]
                    e["taken"] = e["taken"] or e["active"]
            elif kw == "else" and stack:
                e = stack[-1]
                if e["plat"] is not None:
                    e["active"] = not e["taken"]
                    e["taken"] = True
            elif kw == "endif" and stack:
                stack.pop()
            continue
        if not all(e["active"] for e in stack):
            continue
        c = re.match(r"case (UI_SEC_\w+):", s)
        if c:   # a new section; code on the label's own line belongs to it
            sec = c.group(1); out.setdefault(sec, {}); depth = 0; pending = after = False; dead = False
            s = s[c.end():].strip()
        if sec is None or not s:
            continue
        # statements: split at ';' outside parentheses (a for header keeps its own)
        stmts, cur, par = [], "", 0
        for ch in s:
            par += (ch == "(") - (ch == ")")
            cur += ch
            if ch == ";" and par == 0:
                stmts.append(cur); cur = ""
        if cur.strip():
            stmts.append(cur)
        for st in stmts:
            lead = len(st.strip()) - len(st.strip().lstrip("}"))   # '}' before the statement: its block ends first
            depth = max(depth - lead, 0)
            t = st.strip().lstrip("{}").strip()
            control = re.match(r"(if|else|for|while)\b", t)
            cond = bool(control) or pending or after or depth > 0 or any(e["cond"] for e in stack)
            if not dead:
                for a in re.finditer(r"ADD\(([^()]*(?:\([^()]*\)[^()]*)*)\)", t):
                    for it in re.findall(r"MI_\w+", a.group(1)):
                        ic = cond or "?" in a.group(1)
                        out[sec].setdefault(it, ic)
                        out[sec][it] = out[sec][it] and ic   # unconditional anywhere wins
            if re.search(r"\b(break|return)\b", t):   # leaves the case: unconditionally, later items are dead
                if cond:
                    after = True
                else:
                    dead = True
            end = st.rstrip()
            if control and not end.endswith((";", "{", "}")):
                pending = True    # a brace-less if / else / for: the next statement depends on it
            elif pending and not end.endswith((";", "{", "}")):
                pass              # the condition goes on over another line
            else:
                pending = False
            depth += st.count("{") - (st.count("}") - lead)
            if depth < 0:
                depth = 0
    return out


def bound(table, act):
    """The default for act in a KEYS / PAD table body binds at least one input (input.c in_parse_bind: an empty
    string, "none" or NULL binds nothing, and empty alternatives, or ones with only '&', are skipped)."""
    b = re.findall(r"\[" + act + r'\]\s*=\s*(?:"([^"]*)"|NULL|0)', table)
    if not b or b[-1].strip().lower() == "none":   # C: the last initializer of an element wins
        return False
    return any(any(e.strip() for e in alt.split("&")) for alt in b[-1].split(","))


def defaults_table(src, table):
    """The body of input.c's default KEYS or PAD table without its comments, or None if it is not found or has a
    preprocessor line."""
    t = re.search(r"static const char \*const " + table + r"\[IN_ACTION_COUNT\] = \{(.*?)\};", src, re.S)
    if not t:
        return None
    body = re.sub(r"/\*.*?\*/", " ", t.group(1), flags=re.S)   # comments are not defaults
    body = re.sub(r"//[^\n]*", "", body)
    return None if re.search(r"(?m)^\s*#", body) else body   # #if: which defaults are compiled is unknown here


ANDROID_SHARE = "Android/data/io.github.spacestate1.albwnative/files/.local/share"   # android.c g_base/.local/share
ANDROID_DIR = ANDROID_SHARE + "/albw-port/"


def lang_help(src, android):
    """The help lines of Esc > File > Game language in menu.c's menu_help as this build compiles them: the string
    of each return in case MI_LANG (#ifdef / #ifndef ALBW_ANDROID followed, adjacent literals joined), as
    (condition, text) pairs: the condition of the if in front of the return, spaces removed, else None."""
    f = re.search(r"const char \*menu_help\(int i\) \{(.*?)\n\}\n", src, re.S)
    c = f and re.search(r"case MI_LANG:(.*?)\n\s*case MI_", f.group(1), re.S)
    if not c:
        return None
    keep, stack = [], []
    for line in c.group(1).splitlines():
        p = re.match(r"\s*#\s*(ifdef|ifndef|else|endif)\b\s*(\w*)", line)
        if p:
            kw, arg = p.groups()
            if kw in ("ifdef", "ifndef"):
                stack.append(True if arg != "ALBW_ANDROID" else android == (kw == "ifdef"))
            elif kw == "else" and stack:
                stack[-1] = not stack[-1]
            elif kw == "endif" and stack:
                stack.pop()
            continue
        if all(stack):
            keep.append(line)
    text = re.sub(r"/\*.*?\*/", "", "\n".join(keep), flags=re.S)
    return [(re.sub(r"\s", "", c) if c else None, "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', r)))
            for c, r in re.findall(r"(?:if\s*\(([^\n]*?)\)\s*)?return\s+(.*?);", text, re.S)]


LANG_FOLDERS = ((7, "portuguese"), (8, "chinese"))   # menu.c's language numbers (layout.c lang_names)


def check_lang_help(src):
    """Portuguese / Chinese need files the player adds: the help line names their folder. A phone has no README
    and no ~/.local: there it is the app's own folder (android.c makes both). The desktop text stays. Each line
    is the one returned under its own language's condition (menu_language() == 7 / 8), and names only its folder."""
    bad = []
    for plat in ("desktop", "android"):
        h = lang_help(src, plat == "android")
        if not h:
            return [f"{plat}: menu_help case MI_LANG not found"]
        for lang, folder in LANG_FOLDERS:
            other = [f for _, f in LANG_FOLDERS if f != folder]
            hits = [t for c, t in h if c == f"menu_language()=={lang}"]
            if len(hits) != 1:
                bad.append(f"{plat}: {len(hits)} help lines under menu_language() == {lang} ({folder}), want 1")
                continue
            t = hits[0]
            if any(o in t for o in other):
                bad.append(f"{plat}: the language {lang} ({folder}) help line names another folder: {t!r}")
            elif plat == "android":
                # the folder first (the phone's detail card is short: menu_help_fit_test), then where it is
                if f"albw-port/{folder}" not in t or ANDROID_SHARE not in t or "see README" in t:
                    bad.append(f"android: the {folder} help line does not name albw-port/{folder} in {ANDROID_SHARE}")
            elif f"in the {folder} folder (see README)" not in t:
                bad.append(f"desktop: the {folder} help line changed (want 'in the {folder} folder (see README)')")
    return bad


def self_test():
    """The parser against small menu_collect_section bodies: each hides an item behind a condition it must see."""
    def body(text):
        return "int menu_collect_section(int sec, int *out, int max_n) {\n    switch (sec) {\n    case UI_SEC_X:\n" + \
            text + "        break;\n    }\n}\n"
    cases = [   # (name, body, android, item, expected: None = absent, True = conditional, False = unconditional)
        ("plain", "        ADD(MI_A); ADD(MI_B);\n", False, "MI_B", False),
        ("same-line if", "        if (g_x) ADD(MI_A);\n", False, "MI_A", True),
        ("if on the line before", "        if (g_x)\n            ADD(MI_A);\n        ADD(MI_B);\n", False, "MI_A", True),
        ("statement after a brace-less if", "        if (g_x)\n            ADD(MI_A);\n        ADD(MI_B);\n", False, "MI_B", False),
        ("else on its own line", "        if (g_x) ADD(MI_A);\n        else\n            ADD(MI_B);\n", False, "MI_B", True),
        ("else with the item", "        if (g_x) ADD(MI_A);\n        else ADD(MI_B);\n", False, "MI_B", True),
        ("#if 0", "#if 0\n        ADD(MI_A);\n#endif\n", False, "MI_A", True),
        ("other #ifdef", "#ifdef _WIN32\n        ADD(MI_A);\n#endif\n", False, "MI_A", True),
        ("other #ifdef nested in Android, desktop",
         "#ifdef ALBW_ANDROID\n#ifdef FOO\n        ADD(MI_A);\n#endif\n        ADD(MI_B);\n#endif\n", False, "MI_B", None),
        ("other #ifdef nested in Android, android",
         "#ifdef ALBW_ANDROID\n#ifdef FOO\n        ADD(MI_A);\n#endif\n        ADD(MI_B);\n#endif\n", True, "MI_B", False),
        ("#if defined(ALBW_ANDROID)", "#if defined(ALBW_ANDROID)\n        ADD(MI_A);\n#endif\n", False, "MI_A", None),
        ("#ifndef ... #else", "#ifndef ALBW_ANDROID\n        ADD(MI_A);\n#else\n        ADD(MI_B);\n#endif\n", True, "MI_B", False),
        ("braced if block", "        if (g_x) {\n            ADD(MI_A);\n        }\n        ADD(MI_B);\n", False, "MI_A", True),
        ("after a braced if block", "        if (g_x) {\n            ADD(MI_A);\n        }\n        ADD(MI_B);\n", False, "MI_B", False),
        ("commented out", "        // ADD(MI_A);\n", False, "MI_A", None),
        ("commented out after code", "        ADD(MI_B); // ADD(MI_A);\n", False, "MI_A", None),
        ("block comment", "        /* ADD(MI_A);\n           ADD(MI_B); */\n", False, "MI_B", None),
        ("inline block comment", "        ADD(MI_B); /* ADD(MI_A); */\n", False, "MI_A", None),
        ("comment ending a brace-less if", "        if (g_x) // why\n            ADD(MI_A);\n", False, "MI_A", True),
        ("if in mid-line", "        ADD(MI_B); if (g_x) ADD(MI_A);\n", False, "MI_A", True),
        ("before an if in mid-line", "        ADD(MI_B); if (g_x) ADD(MI_A);\n", False, "MI_B", False),
        ("ternary", "        ADD(g_x ? MI_A : MI_B);\n", False, "MI_A", True),
        ("after a conditional break", "        if (g_x) break;\n        ADD(MI_A);\n", False, "MI_A", True),
        ("after a break", "        ADD(MI_B);\n        break;\n        ADD(MI_A);\n", False, "MI_A", None),
        ("after a return", "        return n;\n        ADD(MI_A);\n", False, "MI_A", None),
        ("next case after a break", "        break;\n    case UI_SEC_X:\n        ADD(MI_A);\n", False, "MI_A", False),
        ("code after a case label", "        break;\n    case UI_SEC_X: if (g_x) break;\n        ADD(MI_A);\n", False, "MI_A",
         True),
        ("item after a case label", "        break;\n    case UI_SEC_X: ADD(MI_A);\n", False, "MI_A", False),
        ("braced if closed mid-line", "        if (g_x) { ADD(MI_A); } ADD(MI_B);\n", False, "MI_B", False),
        ("braced if closed mid-line, inside", "        if (g_x) { ADD(MI_A); } ADD(MI_B);\n", False, "MI_A", True),
    ]
    bad = 0
    for name, text, android, item, want in cases:
        got = sections(body(text), android).get("UI_SEC_X", {}).get(item)
        if got != want:
            print(f"ui_menu_check self-test: {name}: {item} gave {got}, want {want}", file=sys.stderr)
            bad += 1
    table = '[IN_A] = "X", [IN_B] = "none", [IN_X] = " , ", [IN_MENU] = "guide, leftstick", [IN_Y] = "None",' \
        ' [IN_R] = "W", [IN_START] = "Return", [IN_R] = NULL, [IN_ZL] = "", [IN_START] = "Space",'
    for act, want in (("IN_A", True), ("IN_B", False), ("IN_X", False), ("IN_MENU", True), ("IN_Y", False),
                      ("IN_L", False), ("IN_R", False), ("IN_ZL", False), ("IN_START", True)):
        if bound(table, act) != want:
            print(f"ui_menu_check self-test: binding {act} gave {bound(table, act)}, want {want}", file=sys.stderr)
            bad += 1
    # the defaults as input.c in_parse_bind reads them: comments are not code, an alternative of only '&' binds
    # nothing, and a preprocessor line in the table means the check cannot tell which defaults are compiled
    body = defaults_table('static const char *const KEYS[IN_ACTION_COUNT] = {\n'
                          '    [IN_A] = "X", // was [IN_A] = NULL\n    /* [IN_B] = "Z", */ [IN_L] = "&", [IN_R] = " & , W",\n'
                          '    [IN_X] = "Q", /* [IN_X] = NULL */\n};\n', "KEYS")
    for act, want in (("IN_A", True), ("IN_B", False), ("IN_L", False), ("IN_R", True), ("IN_X", True)):
        if body is None or bound(body, act) != want:
            print(f"ui_menu_check self-test: binding {act} (comments, '&') gave "
                  f"{None if body is None else bound(body, act)}, want {want}", file=sys.stderr)
            bad += 1
    if defaults_table('static const char *const PAD[IN_ACTION_COUNT] = {\n#if 0\n    [IN_A] = "a",\n#endif\n};\n',
                      "PAD") is not None:
        print("ui_menu_check self-test: a defaults table with a preprocessor line was accepted", file=sys.stderr)
        bad += 1
    # lang_help: the Android branch for Android, the other for the desktop; literals over two lines are one string
    fn = ('static const char *menu_help(int i) {\n    switch (i) {\n    case MI_LANG:\n#ifdef ALBW_ANDROID\n'
          '        if (x) return "a" /* c */\n            "b";\n#else\n        if (x) return "d";\n#endif\n'
          '        return "e";\n    case MI_QUIT: return "q";\n    }\n}\n')
    for android, want in ((True, [("x", "ab"), (None, "e")]), (False, [("x", "d"), (None, "e")])):
        if lang_help(fn, android) != want:
            print(f"ui_menu_check self-test: lang_help android={android} gave {lang_help(fn, android)}, want {want}",
                  file=sys.stderr)
            bad += 1
    # check_lang_help: each line is tied to its language's condition (7 Portuguese, 8 Chinese): lines swapped
    # between the two conditions name the wrong folder for the language chosen
    def help_fn(android_7, android_8, desk_7, desk_8):
        return ('static const char *menu_help(int i) {\n    switch (i) {\n    case MI_LANG:\n#ifdef ALBW_ANDROID\n'
                f'        if (menu_language() == 7)\n            return "{android_7}";\n'
                f'        if (menu_language() == 8)\n            return "{android_8}";\n#else\n'
                f'        if (menu_language() == 7) return "{desk_7}";\n'
                f'        if (menu_language() == 8) return "{desk_8}";\n#endif\n'
                '        return "Use < and > to choose a language.";\n    case MI_QUIT: return "q";\n    }\n}\n')
    a = {f: f"Files go in {f}: {ANDROID_DIR}{f}. Restart to apply." for f in ("portuguese", "chinese")}
    d = {f: f"Needs the translation files in the {f} folder (see README). Restart to apply." for f in ("portuguese", "chinese")}
    for name, fn, want_bad in (
            ("in order", help_fn(a["portuguese"], a["chinese"], d["portuguese"], d["chinese"]), False),
            ("Android lines swapped", help_fn(a["chinese"], a["portuguese"], d["portuguese"], d["chinese"]), True),
            ("desktop lines swapped", help_fn(a["portuguese"], a["chinese"], d["chinese"], d["portuguese"]), True)):
        got = check_lang_help(fn)
        if bool(got) != want_bad:
            print(f"ui_menu_check self-test: check_lang_help {name} gave {got}, want {'a' if want_bad else 'no'} "
                  "complaint", file=sys.stderr)
            bad += 1
    return bad


def main():
    if sys.argv[1:] == ["--android-lang-help"]:
        # for menu_help_fit_test (run_host_tests.sh): each folder, then its Android help line, one per line
        h = dict(lang_help(open("native/platform/menu.c", encoding="utf-8").read(), True) or [])
        for lang, folder in LANG_FOLDERS:
            print(folder)
            print(h.get(f"menu_language()=={lang}", ""))
        return 0
    if self_test():
        return 1
    src = open("native/platform/menu.c", encoding="utf-8").read()
    bad = []
    for plat in ("desktop", "android"):
        secs = sections(src, plat == "android")
        for sec, item, plats in REQUIRED:
            if plat not in plats.split():
                continue
            got = secs.get(sec, {})
            if item not in got:
                bad.append(f"{plat}: Esc menu {sec} no longer has {item}")
            elif got[item]:
                bad.append(f"{plat}: Esc menu {sec} adds {item} only under a condition (a player may not find it)")
    bad += check_lang_help(src)
    inp = open("native/platform/input.c", encoding="utf-8").read()
    for table, col in (("KEYS", 1), ("PAD", 2)):
        t = defaults_table(inp, table)
        if t is None:
            bad.append(f"input.c: default {table} table not found, or it has a preprocessor line"); continue
        for act, kb, pad in BINDINGS:
            if (kb if col == 1 else pad) and not bound(t, act):
                bad.append(f"input.c: {act} has no default {'keyboard key' if col == 1 else 'controller button'}")
    for b in bad:
        print("ui_menu_check:", b, file=sys.stderr)
    if bad:
        return 1
    print(f"ui_menu_check: ok ({len(REQUIRED)} menu items, {len(BINDINGS)} bindings)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
