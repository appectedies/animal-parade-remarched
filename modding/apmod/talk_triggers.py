"""When villagers say each everyday talk line (talk_la/*.tak), decoded from the game's talk code.

There is no trigger data: main.dol's talk code (0x801D22D0-0x801DA700) picks the line numbers itself,
the same numbers for every villager. A conversation gets up to two lines:

- an opening line (a greeting), 0x801D4D00;
- a main line, 0x801D470C: it goes down a fixed list of checks (the STEPS below, in order) and stops at
  the first line that passes.

Each try (0x801D9FFC) skips a line that its "how often" rule has already used up, then rolls 1-100
against the line's chance (the talk file's DAT chunk). The rule is one byte per line in a table in
main.dol (0x804A9F40, 512 bytes):

- 0: once a day (bits at 0x805D3E60, cleared each morning, 0x8012A910);
- 1: once per area visit (bits at 0x805D4E60, cleared whenever you change map, 0x8012611C);
- 255: no limit.

A line that is said sets both bits. Story-progress lines (STEPS "story") are also limited to two per
villager per area visit (counter at 0x805D5E60, cleared with the visit bits).

Conditions use world variables (apmod/evtp.py WORLD; 76 = your spouse's character number, -1 single;
80 = days married?, 188 = your spouse is expecting, 190 = your fiance), story flags (1472 + N: main
event N reached) and character variables (1 affection, 15/16 used below)."""

import re
import struct

ONCE_ADDR = 0x804A9F40
ONCE_LINES = 512
ONCE = {0: "once a day", 1: "once per area visit", 255: "any time"}
ONCE_LONG = {0: "once a day (again tomorrow)",
             1: "once per area visit (again after you go into a building or another field and come back)",
             255: "any time (only its chance limits it)"}
MAIN_FLAG = 1472            # flag 1472 + N: main story event N reached

FESTIVAL_NAMES = {1: "Flower Festival", 2: "Animal Festival", 3: "Summer Festival", 4: "Firefly Festival",
                  5: "Moon Festival", 6: "Harvest Festival", 7: "Harmony Day", 8: "Starry Night Festival",
                  9: "New Year's Festival"}
HOURS = ["6-8 am", "9-11 am", "noon-2 pm", "3-5 pm", "6-9 pm", "10 pm and later"]
SEASONS = ["spring", "summer", "autumn", "winter"]

# the checks of the main line, in the game's order: (key, title, note)
STEPS = [
    ("greeting", "Greetings (said first, before the main line)",
     "Before 6 am nobody greets you."),
    ("gift", "Gifts: you talk to them holding an item",
     "The item's gift value for this villager picks the reaction (Items tab)."),
    ("carry", "You're carrying an animal", ""),
    ("rules", "Your rules (checked after gifts and carried animals)",
     "This mod's talk_rules: lines it makes this villager say under its own conditions (native port only)."),
    ("festival", "Festivals and contests", ""),
    ("story", "Story progress",
     "Main-story lines, each between two points of the story. At most two of them per villager each "
     "time you enter an area."),
    ("work", "After working for you", ""),
    ("wish", "Once ever, at 3 hearts", ""),
    ("bond", "How close you are (everyone but your spouse)",
     "Hearts are affection / 100. Checked in order: the first line that passes is said."),
    ("spouse_bond", "How happy your spouse is", "Spouse hearts are (affection - 1,000) / 100."),
    ("walk", "Out walking together (outdoors only)", ""),
    ("chat", "Everyday chat (everyone but your spouse)",
     "Family news (when you're married), the season, tomorrow's typhoon and today's weather, then the "
     "catch-all line."),
    ("spouse_chat", "Everyday chat with your spouse", ""),
    ("none", "No trigger found",
     "These lines have text, but the talk code never picks them (cut content, or used by other code)."),
    ("free", "Unused (free)", "Placeholder lines (just their number): the game never says these."),
]
STEP_ORDER = {k: i for i, (k, _, _) in enumerate(STEPS)}

# main line, story progress (0x801D78CC): (line, flag set, flag not set yet)
STORY = [
    (75, 0x5C7, 0x1082), (76, 0x1082, 0x1083), (77, 0x1083, 0x4F2), (79, 0x5D8, 0x1083),
    (80, 0x5CF, 0x5D0), (81, 0x5D0, 0x5D2), (24, 0x5CF, 0x5D2), (25, 0x5D2, 0x5DC), (26, 0x5DC, 0x5DD),
    (27, 0x5DE, 0x5E5), (28, 0x5DE, 0x5EE), (29, 0x5E5, 0x5E7), (30, 0x5E6, 0x5E7), (31, 0x5E7, 0x5E8),
    (32, 0x5E8, 0x5E9), (33, 0x5E9, 0x5EB), (34, 0x5EB, 0x4FA), (35, 0x5DE, 0x5FC), (36, 0x5EE, 0x5EF),
    (37, 0x5EF, 0x5F8), (38, 0x5F0, 0x5F3), (39, 0x5F8, 0x5F4), (40, 0x5F4, 0x5F5), (41, 0x5F5, 0x5F9),
    (42, 0x5F9, 0x4FB), (43, 0x5FB, 0x5FC), (44, 0x5FC, 0x5FD), (45, 0x5FD, 0x5FF), (46, 0x5FF, 0x601),
    (47, 0x601, 0x602), (48, 0x602, 0x605), (49, 0x605, 0x60A), (50, 0x60A, 10), (51, 10, 0x60C),
    (52, 0x60C, 0x60E), (53, 0x60E, 0x611), (54, 0x613, 0x614), (55, 0x616, 0x4FD), (56, 0x611, 0x612),
    (57, 0x61E, 0x621), (58, 0x621, 0x623), (59, 0x623, 0x625), (60, 0x625, 0x628), (62, 0x626, 0x629),
    (63, 0x628, 0x62A), (64, 0x62A, 0x62B), (65, 0x62B, 0x62C), (66, 0x62C, 0x62E), (67, 0x630, 0x632),
    (68, 0x639, 0x63C), (69, 0x62D, 0x630),
]


def once_table(dol):
    """The 512 "how often" bytes from main.dol (bytes), or None."""
    offs = struct.unpack(">18I", dol[0:72])
    addrs = struct.unpack(">18I", dol[72:144])
    sizes = struct.unpack(">18I", dol[144:216])
    for o, a, s in zip(offs, addrs, sizes):
        if s and a <= ONCE_ADDR and ONCE_ADDR + ONCE_LINES <= a + s:
            return list(dol[o + ONCE_ADDR - a:o + ONCE_ADDR - a + ONCE_LINES])
    return None


def is_placeholder(text):
    """The game's unused lines hold just their own number (often full-width) and a button wait."""
    import unicodedata
    core = re.sub(r"\s+", "", unicodedata.normalize("NFKC", text or "").replace("%k%", ""))
    return not core or bool(re.fullmatch(r"\d+", core))


class Namer:
    """Readable names for story flags and villagers, from your game files."""

    def __init__(self, files=None, villagers=None):
        self.villagers = villagers or {}
        self.main = {}
        self.setters = {}
        if files is None:
            return
        try:
            db = (files / "viewer/script/scriptViewer.db").read_bytes().decode("shift_jis", "replace")
            for name, no in re.findall(r'evtName\s+"(\w+)"\s+evtNo\s+(\d+)', db):
                if name.startswith("M0"):
                    self.main[int(no)] = name
        except OSError:
            pass
        wanted = {f for _, a, b in STORY for f in (a, b)} | {0x501}
        try:
            from apmod import opal
            for p in sorted((files / "script").rglob("*.opb")):
                if "/config/" in p.as_posix() or "/test/" in p.as_posix():
                    continue
                try:
                    st = opal.parse(p.read_bytes())["statements"]
                except (OSError, ValueError):
                    continue
                for s in st:
                    if s["cmd"] == 0x102 and s["args"] and s["args"][0] in wanted:
                        self.setters.setdefault(s["args"][0], p.stem)
        except ImportError:
            pass

    def who(self, n):
        return self.villagers.get(n) or f"villager {n}"

    def short(self, f):
        """A story flag in a few words: "main event 15" / "flag 1274"."""
        n = f - MAIN_FLAG
        return f"main event {n}" if 0 <= n < 1000 else f"flag {f}"

    def flag(self, f, number=False):
        """A story flag as the point of the story that sets it; number=True adds the flag number."""
        n = f - MAIN_FLAG
        tail = f", flag {f}" if number else ""
        if 0 <= n < 1000:
            script = self.main.get(n)
            chapter = f", chapter {int(script[2])}" if script and script[2].isdigit() else ""
            return f"main event {n}" + (f" ({script}{chapter}{tail})" if script else (f" ({tail[2:]})" if tail else ""))
        if f in self.setters:
            return f"event {self.setters[f]}" + (f" ({tail[2:]})" if tail else "")
        return f"story flag {f}"


def table(namer=None):
    """{line: (step key, short text, long text)} for every line the talk code can pick."""
    nm = namer or Namer()
    t = {}

    def add(line, step, short, long=None):
        t[line] = (step, short, long or short)

    # greetings (0x801D4D00)
    add(302, "greeting", "Greeting: you married someone else after romancing them",
        "Greeting, checked first: you married someone else after getting close to them (a story flag per "
        "candidate, 0x801DA2EC)")
    for i, line in enumerate((295, 296, 297, 297, 299, 300)):
        if i == 3:
            continue
        hours = HOURS[i] if line != 297 else "noon-5 pm"
        add(line, "greeting", f"Greeting, {hours}",
            f"Greeting from anyone but your spouse, {hours}"
            + (" (the game uses this line for 3-5 pm too, so line 298 is never said)" if line == 297 else ""))
    for i, line in enumerate(range(366, 372)):
        add(line, "greeting", f"Spouse's greeting, {HOURS[i]}",
            f"Your spouse's greeting, {HOURS[i]}, unless their affection is 901-1,099")
    add(373, "greeting", "Spouse's greeting when they're unhappy",
        "Your spouse's greeting when their affection is 901-1,099 (spouse hearts 0), at any hour from 6 am")

    # gifts (0x801D5B90)
    for i, (what, value) in enumerate((("love", "9 to 30"), ("like", "5 to 8"), ("neutral", "0 to 4"),
                                       ("dislike", "-3 to -1"), ("hate", "-5 to -4"))):
        add(i, "gift", f"Gift they {what}" if i != 2 else "Gift: neutral",
            f"You give them an item they {what} (gift value {value})" if i != 2 else
            f"You give them an item they're neutral about (gift value {value})")
        add(i + 5, "gift", f"Birthday gift they {what}" if i != 2 else "Birthday gift: neutral",
            f"The same, on their birthday (gift value {value})" + ("; adds 8 more affection" if i < 3 else ""))
    add(10, "gift", "You show them a Blue Feather", "You talk to them holding a Blue Feather (item 1269)")
    add(11, "gift", "An item they can't accept", "You talk to them holding something that can't be given")
    add(12, "gift", "A Harmony Day cake on Harmony Day",
        "A cake (items 809-820) on Harmony Day; adds 10 affection")
    add(15, "gift", "Second gift today", "You already gave them a gift today")

    # carrying (0x801D470C)
    add(13, "carry", "You're carrying your pet", "You talk to them carrying your pet (or another animal)")
    add(14, "carry", "You're carrying your baby", "You talk to them carrying your baby")

    # festivals and contests (0x801D8230)
    add(182, "festival", "You won a contest", "You recently won a contest; %0x% is the contest's name")
    staff = ", ".join(nm.who(n) for n in (17, 18, 23))
    on_day = (f"on the day, until it ends (for {staff}: only while it's on)")
    for f, (before, day, after) in {1: (152, 153, 154), 2: (155, 156, 157), 3: (158, 159, 160),
                                    4: (161, 162, 163), 5: (164, 165, 166), 6: (167, 168, 169),
                                    8: (170, 171, 172), 9: (173, 174, None)}.items():
        name = FESTIVAL_NAMES[f]
        add(before, "festival", f"{name}: the day before", f"The day before the {name}")
        add(day, "festival", f"{name}: on the day", f"The {name}, {on_day}")
        if after:
            add(after, "festival", f"{name}: after it ends", f"The day of the {name}, after it has ended")
    add(176, "festival", "Harmony Day: the day before", "The day before Harmony Day")
    add(177, "festival", "Harmony Day, under 5 hearts",
        f"Harmony Day, {on_day}: affection under 500, they haven't given you a cake yet and you aren't "
        f"carrying anything")
    add(178, "festival", "Harmony Day: they give you a cake",
        f"Harmony Day, {on_day}: 5+ hearts, they haven't given you a cake yet; they give you one "
        f"(item 813)")
    add(184, "festival", "Harmony Day: cake, but your rucksack is full",
        "As the cake line, when there's no room in your rucksack")
    add(179, "festival", "Circus: the day before", "The day before the Circus (the 22nd of each season)")
    add(180, "festival", "Circus: on the day", f"The Circus, {on_day}")
    add(181, "festival", "Circus: after it ends", "The day of the Circus, after it has ended")

    # story progress (0x801D78CC)
    for line, on, off in STORY:
        add(line, "story", f"Story: {nm.short(on)} to {nm.short(off)}",
            f"Main story: from {nm.flag(on, True)} until {nm.flag(off, True)}")
    add(78, "story", f"Story: {nm.who(18)} only",
        f"{nm.who(18)} only, checked first: on field 3, holding and carrying nothing, story flag 21 set "
        f"and no festival on")
    add(82, "story", f"Story: once after {nm.flag(0x501)}",
        f"Once, after {nm.flag(0x501)} sets flag 1281; saying the line clears the flag")

    # work, wish (0x801D470C)
    add(278, "work", "Worked for you: it went well",
        "They worked for you today (their character variable 15 is 5) and it went well")
    add(281, "work", "Worked for you: it went badly",
        "They worked for you today (their character variable 15 is 5) and it went badly")
    for line in (279, 280, 282, 283):
        add(line, "work", "Your child helped today", "Your child helped you today (how it went)")
    add(183, "wish", "Once ever: 3+ hearts, after main event 99",
        f"Once ever (saved: their character variable 16): affection 300+, after {nm.flag(0x623)}")

    # closeness, not your spouse (0x801D8828)
    add(238, "bond", "You married someone else after romancing them",
        "Checked first: you married someone else after getting close to them")
    for h in range(5):
        add(216 + h, "bond", f"{h} hearts", f"{h} hearts (affection {h * 100}-{h * 100 + 99})")
    for h in range(5, 10):
        last = h == 9
        hearts = f"{h}+ hearts" if last else f"{h} hearts"
        add(233 + h - 5, "bond", f"{hearts}, you could romance them",
            f"{hearts}, when you could romance them (you're single and they're a candidate for you)")
        add(221 + h - 5, "bond", f"{hearts}, not a romance",
            f"{hearts}, when you can't romance them (married, or not a candidate for you)")
    add(239, "bond", "Engaged to you", "They're your fiance(e) (world variable 190)")
    add(227, "bond", "You're wearing something they like",
        "You could romance them, and you're wearing an outfit or accessory they like")
    add(244, "bond", "They're married, no children", "They're married (to someone else), without children")
    for line in (246, 247, 248):
        add(line, "bond", "They're married, with a baby", "They're married with a baby (tried in turn)")
    for line in (249, 250, 251):
        add(line, "bond", "They're married, child growing up",
            "They're married and their child has grown a little (tried in turn)")

    # spouse hearts (0x801D8AEC)
    for h in range(10):
        add(261 + h, "spouse_bond", f"Spouse, {h}{'+' if h == 9 else ''} hearts",
            f"Your spouse, spouse hearts {h}{'+' if h == 9 else ''} "
            f"(affection {1000 + h * 100}{'+' if h == 9 else f'-{1099 + h * 100}'})")

    # walks (0x801D6C20), outdoors only
    for base, who in ((303, "everyone but your spouse"), (374, "your spouse")):
        pet, liked, spouse, child = (base, base + 1, base + 2, base + 3)
        if base == 303:
            add(spouse, "walk", "Walking with your spouse", f"Outdoors, your spouse is with you ({who})")
        else:
            add(spouse, "walk", "Your spouse: out walking together", "Outdoors, out walking with your spouse")
        add(child, "walk", "Walking with your child",
            f"Outdoors, your child is with you; %0x% is the child's name ({who})")
        add(liked, "walk", "Walking a pet they like",
            f"Outdoors, your pet is with you and it's a kind they like ({who})")
        add(pet, "walk", "Walking a pet", f"Outdoors, your pet is with you ({who})")

    # everyday chat (0x801D95AC, spouse 0x801D9AE4)
    for off, step, who in ((0, "chat", ""), (71, "spouse_chat", "Spouse: ")):
        def c(line, short, long):
            add(line + off, step, ("Spouse chat: " if off else "Chat: ") + short,
                ("Your spouse: " + long[:1].lower() + long[1:]) if off else long)
        c(307, "newlyweds", "You married recently (world variable 80 under 8)")
        c(308, "your spouse is expecting", "Your spouse is expecting a baby")
        c(309, "your baby is newborn", "Your baby was born a few days ago")
        c(310, "your baby", "Your child is a baby")
        c(311, "your child is a toddler", "Your child is at their second stage")
        c(312, "your child is growing", "Your child is at their third or fourth stage")
        for line in (313, 314, 315):
            c(line, "your child has grown up", "Your first child has grown up (tried in turn)")
        for line in (316, 317, 318):
            c(line, "your second child has grown up", "Your second child has grown up (tried in turn)")
        for s, season in enumerate(SEASONS):
            c(319 + 2 * s, f"{season}, 1st-14th", f"{season.capitalize()}, days 1-14")
            c(320 + 2 * s, f"{season}, 15th-28th", f"{season.capitalize()}, days 15-28")
        c(331, "a typhoon tomorrow", "Tomorrow's forecast is a typhoon")
        for line, weather in ((327, "sunny or clear"), (328, "cloudy"), (329, "rain"), (330, "thunderstorm"),
                              (332, "typhoon"), (333, "snow"), (334, "heavy snow")):
            c(line, f"{weather}, 6 am-4 pm", f"Today is {weather}, 6 am to 4 pm")
        c(341, "anything else", "Nothing else was said: the catch-all line (always picked last)")
    for line in (175, 226, 240, 245, 298, *range(335, 341), *range(406, 412)):
        t.setdefault(line, ("none", "No trigger found", "The talk code never picks this line"))
    return t


def describe(line, text, triggers, once=None):
    """(step key, short, long) for a line, with its "how often" rule when known."""
    step, short, long = triggers.get(line) or (
        ("free", "Unused (free)", "A placeholder: the game never says this line") if is_placeholder(text)
        else ("none", "No trigger found", "The talk code never picks this line"))
    if step not in ("free", "none") and is_placeholder(text):
        short += " (no line here)"
        long += ". This villager has no line for it (just a placeholder, at 0%)"
    if step == "free" or once is None or line >= len(once):
        return step, short, long
    return step, short, f"{long}.\nHow often: {ONCE_LONG.get(once[line], once[line])}."
