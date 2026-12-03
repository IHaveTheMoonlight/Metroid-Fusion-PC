#!/usr/bin/env python3
"""Generate src/mf_sound_catalog.cpp: names and categories for every sound id.

Usage: gen_sound_catalog.py <metroidret/mf checkout> <output.cpp>

Music (ids 0-99) is curated by hand below. Titles follow the official sound
test list quoted in the decomp (include/constants/audio.h); the rest were
identified from game code references, room data and the sound data itself
(loop structure, length and instrument set).

Sound effects (ids 100-744) are named from the decomp's SOUND_* constants and,
for unnamed ids, from the code that plays them (file + function). Categories
come from the same code references. Ids with no references are listed as
unused. Empty sound slots (null_track) are hidden.
"""
import os
import re
import sys

MUSIC = {
    # id: (category, name)
    1: ("Unused & Placeholder Music", "Unused Percussion Loop"),
    3: ("Events & Missions", "After Event"),
    4: ("Sector Music", "Sector 1 (SRX) - SR388 Reproduction Area"),
    6: ("Sector Music", "Sector 2 (TRO) - Tropical Area"),
    7: ("Sector Music", "Sector 3 (PYR) - High Temperature Area"),
    8: ("Sector Music", "Sector 5 (ARC) - Low Temperature Area"),
    9: ("Sector Music", "Sector 4 (AQA) - Water Level Control Area"),
    10: ("Sector Music", "Sector 6 (NOC) - Darkness Area"),
    11: ("Main Deck & Station", "Navigation Room"),
    13: ("Unused & Placeholder Music", "Placeholder Loop - Navigation Set 1"),
    14: ("Unused & Placeholder Music", "Placeholder Loop - Navigation Set 2"),
    15: ("Main Deck & Station", "Security / Data Room"),
    16: ("Jingles & Fanfares", "Item Obtainment Jingle"),
    17: ("Jingles & Fanfares", "Appearance Jingle (Loading a Save)"),
    18: ("Unused & Placeholder Music", "Placeholder Loop - Navigation Set 3"),
    19: ("Unused & Placeholder Music", "Placeholder Loop - Navigation Set 4"),
    20: ("Jingles & Fanfares", "Message Popup Jingle"),
    21: ("SA-X", "SA-X Appearance"),
    22: ("Unused & Placeholder Music", "Unused Sting (Main Deck Instruments)"),
    23: ("SA-X", "SA-X Chase"),
    24: ("Boss Music", "Tension Before a Confrontation"),
    25: ("Boss Music", "VS. Arachnus"),
    26: ("Boss Music", "VS. Zazabi"),
    27: ("Boss Music", "VS. B.O.X."),
    30: ("Main Deck & Station", "Main Deck (Ambience)"),
    31: ("Unused & Placeholder Music", "Unused - Main Deck Ambience + Tension"),
    32: ("Unused & Placeholder Music", "Unused - Dramatic Main Deck Theme"),
    39: ("Ambience", "Rumble / Quake Ambience"),
    40: ("Unused & Placeholder Music", "Placeholder Loop - Sector 1 Set 1"),
    41: ("Unused & Placeholder Music", "Placeholder Loop - Sector 1 Set 2"),
    42: ("Ambience", "Silence (Ship Conversation)"),
    43: ("Ambience", "Environment Sound (Tension)"),
    44: ("Events & Missions", "Head to the Huge Bio-Reactions"),
    45: ("Events & Missions", "Omega Metroid Defeated"),
    46: ("Main Deck & Station", "Operations Deck"),
    47: ("Ambience", "Elevator Offline (Sound + Ambience)"),
    48: ("Events & Missions", "X Invasion Detected"),
    49: ("SA-X", "SA-X Elevator"),
    50: ("Events & Missions", "Timer Mission (Reprise)"),
    51: ("Ambience", "Elevator Offline (Sound)"),
    52: ("Ambience", "Elevator Offline (Ambience)"),
    53: ("Events & Missions", "Sector 3 Cooling Restoration Timer Mission"),
    54: ("Unused & Placeholder Music", "SA-X Chase (Unused Variant)"),
    55: ("Unused & Placeholder Music", "Placeholder Loop - Sector 5 Set"),
    56: ("Events & Missions", "Station Escape Timer Mission"),
    59: ("Jingles & Fanfares", "Objective Complete Jingle"),
    60: ("Sector Music", "Sector 4 (AQA) - Underwater Area"),
    62: ("Unused & Placeholder Music", "Sector 4 Underwater (Unused Variant)"),
    63: ("Boss Music", "VS. Serris / Yakuza"),
    64: ("Boss Music", "VS. Varia Core-X"),
    65: ("Boss Music", "VS. Nightmare"),
    66: ("Boss Music", "VS. Neo-Ridley"),
    67: ("Boss Music", "VS. Core-X / Chozo Statue (2nd Form)"),
    68: ("Boss Music", "VS. Chozo Statue (1st Form) / Nettori"),
    70: ("Unused & Placeholder Music", "Placeholder Loop - Sector 6 Set 1"),
    71: ("Unused & Placeholder Music", "Placeholder Loop - Sector 6 Set 2"),
    72: ("Unused & Placeholder Music", "Placeholder Loop - Sector 1 Set 3"),
    73: ("Title & Story", "Title Intro (Lead-in)"),
    74: ("Title & Story", "Title"),
    75: ("Unused & Placeholder Music", "Placeholder Loop - Sector 6 Set 3"),
    77: ("Jingles & Fanfares", "Suit Recovery Sting"),
    79: ("Unused & Placeholder Music", "Unused Cinematic Piece (Ending Instruments)"),
    80: ("Unused & Placeholder Music", "Unused Cinematic Loop (Ending Instruments)"),
    81: ("Boss Music", "VS. SA-X"),
    82: ("Unused & Placeholder Music", "Placeholder Loop - Sector 1 Set 4"),
    83: ("Title & Story", "Epilogue End"),
    84: ("Unused & Placeholder Music", "Placeholder Loop - Main Deck Set"),
    85: ("Title & Story", "Ending / Credits"),
    86: ("Title & Story", "Epilogue"),
    87: ("Ambience", "Environment Sound (Disquieting)"),
    88: ("Ambience", "Environment Sound (Shock)"),
    89: ("Ambience", "Environment Sound (Silence 1)"),
    90: ("Events & Missions", "Sector 3 Emergency"),
    91: ("Events & Missions", "Final Order"),
    92: ("Ambience", "Environment Sound (Silence 2)"),
    93: ("Ambience", "Environment Sound (Intrigue)"),
    94: ("Unused & Placeholder Music", "Unused Suspense Sting"),
    95: ("Ambience", "Environment Sound (Unease)"),
    96: ("Title & Story", "Title Intro (Space View)"),
    97: ("Unused & Placeholder Music", "Placeholder Loop - Title Set"),
    98: ("Unused & Placeholder Music", "Placeholder Loop - Sector 6 Set 4"),
    99: ("Unused & Placeholder Music", "Placeholder Loop - Sector 6 Set 5"),
}
# Unnamed sound effects identified from the code that plays them.
SFX_OVERRIDES = {
    100: "Footstep 1", 101: "Footstep 2",
    102: "Footstep on Wet Ground 1", 103: "Footstep on Wet Ground 2",
    104: "Footstep on Dusty Ground 1", 105: "Footstep on Dusty Ground 2",
    106: "Speed Booster Running", 107: "Speed Booster Activated",
    108: "Skid", 110: "Spin Jump", 111: "Space Jump", 112: "Screw Attack",
    113: "Low Jump", 114: "High Jump", 115: "Mid-Air Pose Change 1",
    116: "Landing 1", 117: "Landing After Wall Touch",
    118: "Environment Effect 1", 119: "Environment Effect 2",
    120: "Landing on Wet Ground", 121: "Landing on Dusty Ground",
    122: "Landing on Very Dusty Ground", 123: "Landing on Bubbly Ground",
    126: "Mid-Air Pose Change 2", 127: "Morph Ball", 128: "Unmorph",
    129: "Crouch", 130: "Collision 1", 131: "Collision 2", 132: "Collision 3",
    133: "Lower Down to Hang", 134: "Grab Vertical Ladder",
    135: "Move Along Horizontal Ladder", 139: "Lava / Acid Damage",
    140: "Environment Effect 3", 142: "Wall Jump", 143: "Heat / Cold Damage",
    145: "Weapon Select", 147: "Skid Dust",
    148: "Spin Jump (Underwater)", 149: "Movement (Underwater)",
    150: "Pose Change (Underwater)", 151: "Landing (Underwater)",
    152: "Shinespark Stored Pulse", 153: "Shinespark Wind-Up",
    154: "Shinespark Impact", 170: "Music System Sting",
}

BOSS_TOKENS = ("ARACHNUS", "ZAZABI", "SERRIS", "YAKUZA", "NETTORI", "NIGHTMARE",
               "RIDLEY", "OMEGA", "BOX", "CORE_X", "MEGA_X", "CHOZO")

# 0 (no music) and 12 (room marker meaning "keep the current music") are
# never audible, so they are hidden along with the empty slots.
HIDDEN_MUSIC = {0, 12}

MUSIC_CATEGORIES = [
    "Sector Music", "Main Deck & Station", "Boss Music", "SA-X",
    "Events & Missions", "Jingles & Fanfares", "Ambience", "Title & Story",
    "Unused & Placeholder Music",
]
SFX_CATEGORIES = [
    "Samus", "Weapons & Explosions", "Enemies & Creatures", "Bosses",
    "SA-X SFX", "X Parasites", "Station Devices", "Environment",
    "Voice Announcements", "Menus & Dialogue", "Cutscenes",
    "Miscellaneous SFX", "Unused SFX",
]

BOSS_FILES = {
    "arachnus", "zazabi", "serris", "yakuza", "nettori", "nightmare",
    "ridley", "ridley_pre_spawn", "frozen_ridley", "box", "box_2",
    "omega_metroid", "omega_metroid_husk", "core_x", "beam_core_x", "mega_x",
    "chozo_statue", "core_x_downloading_varia", "ice_beam_ability",
}
DEVICE_FILES = {
    "save_pad", "recharge_pad", "data_pad", "security_pad", "navigation_pad",
    "operations_room_pad", "misc_pad", "destroyed_data_pad",
    "atmospheric_stabilizer", "gunship", "gate", "missile_hatch",
    "message_banner",
}
ENV_FILES = {
    "room_effect", "escape", "shake_trigger", "block", "bg_clip", "scroll",
    "room", "event", "electric_water", "lava_plume", "toxic_gas",
    "lab_debris", "pillar", "sound_event",
}
CUTSCENE_FILES = {"new_file_intro", "title_intro", "ending_cutscene", "ending"}
X_FILES = {"x_parasite_util", "x_parasite", "blue_x"}

ASM_PREFIXES = [
    (("Navigation", "Pause", "Menu", "Map", "Text", "Message", "Title", "FileSelect", "Options", "GameOver", "Status"), "Menus & Dialogue"),
    (("Ending", "Credits", "Intro", "Cutscene", "Gunship"), "Cutscenes"),
    (("Samus",), "Samus"),
    (("SaX",), "SA-X SFX"),
    (("Projectile", "Missile", "Beam", "Bomb", "Particle"), "Weapons & Explosions"),
]

WORD_FIXES = {
    "Sa X": "SA-X", "Core X": "Core-X", "X Parasite": "X Parasite",
    "Bsl": "BSL", "Sr388": "SR388", "Box": "B.O.X.", "Ai": "AI",
}


def humanize(token):
    words = token.replace("_", " ").split()
    out = " ".join(w.capitalize() if w.isupper() or w.islower() else w for w in words)
    for a, b in WORD_FIXES.items():
        out = re.sub(r"\b%s\b" % re.escape(a), b, out)
    return out


def camel_words(name):
    name = re.sub(r"_[0-9a-f]{3,}$", "", name)
    parts = re.findall(r"[A-Z]+(?=[A-Z][a-z]|\d|\b)|[A-Z]?[a-z]+|\d+", name)
    return parts


def describe_user(user):
    """'sprites_AI/kago.c:KagoDying' -> ('kago', 'Kago - Dying')."""
    path, _, func = user.partition(":")
    stem = os.path.splitext(os.path.basename(path))[0] if path != "asm" else ""
    words = camel_words(func) if func and func != "?" else []
    stem_words = [w.lower() for w in stem.split("_")]
    # Drop the entity prefix from the function name ("KagoDying" -> "Dying").
    lowered = [w.lower() for w in words]
    i = 0
    while i < len(lowered) and i < len(stem_words) and lowered[i] == stem_words[i]:
        i += 1
    if stem in ("sa_x",) and lowered[:2] == ["sa", "x"]:
        i = 2
    rest = " ".join(words[i:]).strip()
    entity = humanize(stem) if stem else humanize(" ".join(words[:1]))
    if path == "asm":
        entity = " ".join(words[:2]) if words else "Game"
        rest = " ".join(words[2:])
    return stem, entity, rest


def categorize(users, const):
    c = const.upper()
    if c.startswith("SOUND_VOICE_"):
        return "Voice Announcements"
    if c.startswith("SOUND_SAMUS"):
        return "Samus"
    if c.startswith("SOUND_SA_X"):
        return "SA-X SFX"
    if any(("_" + t + "_") in (c + "_") for t in BOSS_TOKENS):
        return "Bosses"
    if any(k in c for k in ("BEAM", "MISSILE", "BOMB")):
        return "Weapons & Explosions"
    for user in users:
        path, _, func = user.partition(":")
        stem = os.path.splitext(os.path.basename(path))[0]
        if path == "asm":
            for prefixes, cat in ASM_PREFIXES:
                if func.startswith(prefixes):
                    return cat
            continue
        if stem.startswith("samus") or path.startswith("data/samus"):
            return "Samus"
        if stem in ("projectile", "particle", "power_bomb_explosion"):
            return "Weapons & Explosions"
        if stem in BOSS_FILES:
            return "Bosses"
        if stem.startswith("sa_x"):
            return "SA-X SFX"
        if stem in X_FILES:
            return "X Parasites"
        if stem in DEVICE_FILES:
            return "Station Devices"
        if stem in ENV_FILES:
            return "Environment"
        if path.startswith("menus/") or stem in ("music_wrappers", "text", "navigation"):
            return "Menus & Dialogue"
        if path.startswith("cutscenes/") or stem in CUTSCENE_FILES:
            return "Cutscenes"
        if path.startswith("sprites_AI/") or stem == "sprite_util":
            return "Enemies & Creatures"
    if c.startswith("SOUND_SAMUS"):
        return "Samus"
    return "Miscellaneous SFX"


def main():
    root, out = sys.argv[1], sys.argv[2]
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from scan_sound_calls import scan  # noqa: E402

    consts, users = scan(root)
    null = set()
    entries = open(os.path.join(root, "sound/sound_entries.s"), encoding="utf-8").read()
    words = re.findall(r"\.word (\w+)", entries)
    for i, w in enumerate(words):
        if w == "null_track":
            null.add(i)

    rows = []  # (id, category, name)
    seen_names = {}
    for i in range(745):
        if i in null or i in HIDDEN_MUSIC:
            rows.append((i, None, consts.get(i, "")))
            continue
        if i < 100:
            cat, name = MUSIC[i]
            rows.append((i, cat, name))
            continue
        const = consts.get(i, "")
        u = users.get(i, [])
        unnamed = re.fullmatch(r"SOUND_[0-9A-F]+", const) is not None
        if not u:
            # Countdown voices are picked by index arithmetic, not by name.
            cat = "Voice Announcements" if const.startswith("SOUND_VOICE_") else "Unused SFX"
            name = humanize(const[6:]) if not unnamed else "Unused Sound"
        else:
            cat = categorize(u, const)
            if not unnamed:
                name = humanize(const[6:])
            else:
                _, entity, rest = describe_user(u[0])
                name = f"{entity} - {rest}" if rest else entity
        if i in SFX_OVERRIDES:
            name = ("Samus - " if cat == "Samus" else "") + SFX_OVERRIDES[i]
        if cat == "Voice Announcements" and name.startswith("Voice "):
            name = name[len("Voice "):]
        name = (name.replace("Fourty", "Forty").replace("S Hip", "Ship")
                .replace("Sr 388", "SR388").replace("Bsl", "BSL"))
        name = re.sub(r"^unk (\d+)$", r"Unknown Sound \1", name)
        name = re.sub(r" - unk$", "", name)
        rows.append((i, cat, name))

    # Disambiguate duplicate names with a running number.
    counts = {}
    for _, cat, name in rows:
        if cat:
            counts[name] = counts.get(name, 0) + 1
    running = {}
    final = []
    for i, cat, name in rows:
        if cat and counts[name] > 1:
            running[name] = running.get(name, 0) + 1
            name = f"{name} {running[name]}"
        final.append((i, cat, name))

    cats = MUSIC_CATEGORIES + SFX_CATEGORIES
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("// mf_sound_catalog.cpp - generated by tools/audio/gen_sound_catalog.py.\n")
        f.write("// Do not edit by hand; edit the generator and re-run it.\n\n")
        f.write('#include "mf_sound_catalog.h"\n\n')
        f.write("namespace {\n\n")
        f.write("const MfSoundCategory kCategories[] = {\n")
        for c in cats:
            f.write(f'    {{"{c}", {1 if c in SFX_CATEGORIES else 0}}},\n')
        f.write("};\n\n")
        f.write("const MfSoundEntry kSounds[MF_SOUND_COUNT] = {\n")
        for i, cat, name in final:
            idx = cats.index(cat) if cat else -1
            esc = name.replace("\\", "\\\\").replace('"', '\\"')
            f.write(f'    {{{idx}, "{esc}"}},  // {i}\n')
        f.write("};\n\n}  // namespace\n\n")
        f.write("int mf_sound_category_count(void) {\n")
        f.write("    return static_cast<int>(sizeof(kCategories) / sizeof(kCategories[0]));\n}\n\n")
        f.write("const MfSoundCategory* mf_sound_category(int index) {\n")
        f.write("    if (index < 0 || index >= mf_sound_category_count()) return nullptr;\n")
        f.write("    return &kCategories[index];\n}\n\n")
        f.write("const MfSoundEntry* mf_sound_entry(int id) {\n")
        f.write("    if (id < 0 || id >= MF_SOUND_COUNT) return nullptr;\n")
        f.write("    return &kSounds[id];\n}\n")
    shown = sum(1 for _, c, _ in final if c)
    print(f"wrote {out}: {shown} visible sounds, {len(cats)} categories")


if __name__ == "__main__":
    main()
