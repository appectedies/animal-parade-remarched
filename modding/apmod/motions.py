"""Names for cutscene motions and effects, from watching them in the game (mods/test-motion-catalog,
2026-11-22: each one played with a caption and photographed three times, at about 0.4, 1 and 2 s).

Motions: actor_motion(actor, n, 1, 0, ~-1f, ~-1f), after motion_load(actor, n). A number means the same
move for every character with the same body type (cg/3d/chr/mot/MOCnn). The names describe what the
move looked like on the character it was tried on (Hamilton, or the female player).

Effects: an effect slot is readied with prop_load(#slot) before wait_loaded(0), put on a character
with cmd_28b(#slot, actor, 0) (or cmd_28a(#slot, actor, -1)), and an effect is played there with
cmd_28d(#slot, n, 1, -1, 0f, 0f, 0f) (the three floats move it). Most are marks over the head.
"""

# tried on Hamilton (17); 402-404 are his own, the others are shared by adult villagers
VILLAGER_MOTIONS = {
    0: "stand still",
    141: "stand, talking (hardly moves)",
    147: "explain: one hand out at the side",
    148: "small gesture with one hand at the waist",
    153: "raise a hand high (greeting, wave)",
    158: "lean forward, hand on the chest",
    167: "reach toward the other person, then hands to the chest",
    168: "hands clasped in front, then one hand out",
    174: "turn away",
    241: "turn aside and back",
    402: "lean back (laughing) - Hamilton's own",
    403: "hand to the face, other arm out - Hamilton's own",
    404: "hand to the face - Hamilton's own",
    597: "lying face down",
    600: "stretch an arm high, then smile with eyes closed",
    876: "turn aside, hand on the chest",
    1100: "lying face down (another)",
}

# tried on the player (0)
PLAYER_MOTIONS = {
    2: "both hands forward, palms up",
    6: "look down",
    19: "sit on the ground",
    46: "turn to face the camera, then away",
    55: "lean in to look, then point",
    58: "crouch, hands on the knees",
    143: "hold out both hands (offering)",
    144: "head down a little (disappointed)",
    152: "bow",
    154: "shrug",
    155: "hand on the chin (thinking)",
    156: "hands together at the chest, head down (shy)",
    157: "hand to the head (thinking)",
    161: "hands to the face (surprised)",
    164: "eyes shut, hand raised (determined)",
    165: "step forward with a hand out",
    166: "crouch with both arms out, then stand: receive an item",
    169: "hands clasped at the chest, looking down (nervous)",
    177: "reach out, then hand back to the chest",
    178: "slump, head down (sad)",
    182: "both hands out, then both arms up (cheer)",
    285: "one hand forward, palm out",
    414: "turn to face the camera",
    415: "look away",
    814: "deep bow",
    815: "raise a hand (wave)",
    865: "arms crossed at the waist, looking away",
    868: "hands behind the back, turning aside",
    877: "fold the arms (thinking)",
    955: "face the camera, smile, eyes closed",
}

EFFECTS = {
    96: "heart",
    97: "burst of hearts",
    98: "thought bubble with …",
    99: "thought bubble with a skull (gloom)",
    100: "anger mark (small)",
    101: "anger mark",
    103: "pink puff (faint)",
    104: "!",
    105: "! (bigger)",
    106: "! then ?",
    108: "Zzz",
    110: "thought bubble with a scribble (confused, frustrated)",
    111: "sweat drop",
    112: "blush",
    113: "music note",
    114: "yellow flash lines (startled)",
    116: "twinkling stars around the head",
    117: "green clovers",
    118: "tear drop",
    120: "music notes floating up",
    55: "blue broken hearts (gift: hate)",
    135: "three music notes (gift: neutral)",
    136: "gloom lines (gift: dislike)",
    17: "burst of music notes and stars (item get)",
    19: "burst of gold stars (item get)",
    21: "ring of green stars (item get)",
}
# Not seen on Hamilton in the catalog (maybe elsewhere on the body, too faint, or needing a held
# item): 102, 107, 109, 115, 119, 822, 823.


def motion_name(n):
    return VILLAGER_MOTIONS.get(n) or PLAYER_MOTIONS.get(n) or ""


def effect_name(n):
    return EFFECTS.get(n, "")

# actor_face(actor, n) and an emote's face: eyes and mouth (seen on Hamilton, 2026-11-22)
FACES = {
    0: "normal",
    1: "happy (eyes closed, smiling)",
    2: "troubled (frowning)",
    3: "annoyed (narrowed eyes)",
    4: "laughing (eyes closed)",
    5: "mouth open",
    6: "upset, mouth open",
    7: "angry, mouth open",
    8: "eyes closed",
    9: "eyes closed, mouth open",
    10: "shocked (wide eyes)",
    11: "shocked, mouth open",
    12: "wink (one eye closed)",
    13: "normal (2)",
    14: "normal (3)",
    15: "eyes closed, calm",
}


def face_name(n):
    return FACES.get(n, "")


def emote_text(p):
    """One line for an emt.dat preset: what it shows."""
    parts = []
    if p.get("face", -1) >= 0:
        parts.append("face: " + (FACES.get(p["face"]) or str(p["face"])))
    if p.get("motion", -1) >= 0:
        parts.append("motion " + str(p["motion"]) + (f" ({motion_name(p['motion'])})" if motion_name(p["motion"]) else ""))
    if p.get("effect", -1) >= 0:
        parts.append("effect: " + (EFFECTS.get(p["effect"]) or str(p["effect"])))
    if p.get("sound", -1) >= 0:
        parts.append(f"sound {p['sound']}")
    return ", ".join(parts) or "nothing"
