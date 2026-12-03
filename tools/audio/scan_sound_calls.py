#!/usr/bin/env python3
"""Find every place the Metroid Fusion decomp plays a sound or music id.

scan(root) returns (consts, users):
  consts: id -> MUSIC_*/SOUND_* constant name
  users:  id -> ['file:function', ...] for C sources ('src/...') and
          'asm:function' for still-assembly code.

Run directly to print a TSV: id, constant, users.
"""
import collections
import os
import re
import sys

# Function -> argument index carrying the sound id.
FUNCS = {
    "SoundPlay": 0, "SoundPlayNotAlreadyPlaying": 0, "SoundPlay_3b1c": 0,
    "SoundStop": 0, "PlayMusic": 0, "unk_3778": 0, "unk_38a8": 0,
    "unk_372c": 1, "unk_3b78": 0, "unk_3cd4": 0, "unk_3bd4": 0,
    "unk_3c14": 0, "CheckSetNewMusicTrack": 0, "PlayFadingSound": 0,
}


def _split_args(s):
    depth = 0
    cur = ""
    out = []
    for ch in s:
        if ch == "," and depth == 0:
            out.append(cur)
            cur = ""
            continue
        if ch == "(":
            depth += 1
        if ch == ")":
            depth -= 1
        cur += ch
    out.append(cur)
    return out


def scan(root):
    consts = {}
    header = os.path.join(root, "include/constants/audio.h")
    for line in open(header, encoding="utf-8", errors="replace"):
        m = re.match(r"\s*((?:MUSIC|SOUND)_\w+)\s*(?:=\s*\w+)?\s*,\s*//\s*0x[0-9a-fA-F]+\s+(\d+)", line)
        if m:
            consts[int(m.group(2))] = m.group(1)
    name_to_id = {v: k for k, v in consts.items()}
    users = collections.defaultdict(list)

    def add(i, where):
        if i is not None and 0 <= i < 745 and where not in users[i]:
            users[i].append(where)

    def resolve(tok):
        tok = re.sub(r"\((?:u8|u16|s32|u32)\)", "", tok).strip().strip("()").strip()
        if tok in name_to_id:
            return name_to_id[tok]
        try:
            return int(tok, 0)
        except ValueError:
            return None

    call_re = re.compile(r"\b(" + "|".join(FUNCS) + r")\s*\(")
    src = os.path.join(root, "src")
    for dp, _, files in os.walk(src):
        for f in sorted(files):
            if not f.endswith(".c"):
                continue
            rel = os.path.relpath(os.path.join(dp, f), src).replace("\\", "/")
            func = "?"
            for line in open(os.path.join(dp, f), encoding="utf-8", errors="replace"):
                fm = re.match(r"^(?:static\s+)?[A-Za-z_][\w\*\s]*?\b(\w+)\s*\([^;]*\)?\s*$", line)
                if fm and fm.group(1) not in ("if", "while", "for", "switch"):
                    func = fm.group(1)
                calls = list(call_re.finditer(line))
                for m in calls:
                    start = m.end()
                    depth = 1
                    j = start
                    while j < len(line) and depth:
                        if line[j] == "(":
                            depth += 1
                        elif line[j] == ")":
                            depth -= 1
                        j += 1
                    args = _split_args(line[start:j - 1])
                    k = FUNCS[m.group(1)]
                    if k < len(args):
                        add(resolve(args[k]), f"{rel}:{func}")
                if not calls:
                    # Sound ids stored in tables or struct initialisers.
                    for t in re.findall(r"\b(?:SOUND|MUSIC)_\w+\b", line):
                        if t in name_to_id:
                            add(name_to_id[t], f"{rel}:{func}")

    asm = os.path.join(root, "asm")
    for dp, _, files in os.walk(asm):
        for f in sorted(files):
            if not f.endswith(".s"):
                continue
            func = "?"
            regs = {}
            for line in open(os.path.join(dp, f), encoding="utf-8", errors="replace"):
                s = line.strip()
                m = re.match(r"(?:thumb|arm)_func_start (\w+)", s)
                if m:
                    func = m.group(1)
                    regs = {}
                    continue
                m = re.match(r"movs (r[0-7]), #(0x[0-9a-fA-F]+|\d+)$", s)
                if m:
                    regs[m.group(1)] = int(m.group(2), 0)
                    continue
                m = re.match(r"(adds|lsls) (r[0-7]), (r[0-7]), #(0x[0-9a-fA-F]+|\d+)$", s)
                if m and m.group(3) in regs:
                    v = regs[m.group(3)]
                    imm = int(m.group(4), 0)
                    regs[m.group(2)] = v + imm if m.group(1) == "adds" else v << imm
                    continue
                m = re.match(r"ldr (r[0-7]), _\w+ @ =(0x[0-9a-fA-F]+)$", s)
                if m:
                    regs[m.group(1)] = int(m.group(2), 16)
                    continue
                m = re.match(r"bl (\w+)$", s)
                if m:
                    if m.group(1) in FUNCS:
                        reg = f"r{FUNCS[m.group(1)]}"
                        if reg in regs:
                            add(regs[reg], f"asm:{func}")
                    regs = {}
                    continue
                m = re.match(r"(\w+) (r[0-7])", s)
                if m and m.group(1) not in ("cmp", "str", "strh", "strb", "push", "tst", "b", "bx"):
                    regs.pop(m.group(2), None)
    return consts, users


if __name__ == "__main__":
    consts, users = scan(sys.argv[1])
    for i in range(745):
        print(f"{i}\t{consts.get(i, '?')}\t{'; '.join(users.get(i, []))}")
