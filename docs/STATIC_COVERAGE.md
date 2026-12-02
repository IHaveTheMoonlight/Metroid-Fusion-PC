# Static coverage analysis — Metroid Fusion (AMTE)

Date: 2026-11-24  
Baseline binary used for measurement: the 12:04 build of
`build/host/MetroidFusionRecomp` (40,737,536 bytes; overwritten at 12:25 by
a concurrent rebuild, see §7/§8)  
ROM: `Metroid Fusion (USA).gba`, SHA-1
`ca33f4348c2c05dd330d37b97e2c5a69531dfe87`  
Decomp: `refs/mf` pinned at `419e87c1c82515b05820caca009ef9ca5e8664b0`
(`symbols/provenance.json`)  
Scope: **analysis only**. This document and
`docs/static_coverage_proposed.toml` are proposals. Nothing in `game.toml`,
`CMakeLists.txt`, `src/`, or the build was changed by this analysis.

---

## 0. Executive summary

* The report's five hot IWRAM misses are **not** missing ROM functions. They are
  IWRAM copies of ROM routines:
  * `0x03000BE8` / `0x03000CE4` ← ARM `InterruptCode` at ROM `0x08000104`.
  * `0x03003658` ← THUMB `CallSoundCodeA` at ROM `0x08003EBC` (followed by
    ARM `SoundCodeA`).
  * `0x03003CB4` ← THUMB `CallSoundCodeB` at ROM `0x08003D68`.
  * `0x03003D5C` ← THUMB `CallSoundCodeC` at ROM `0x08003E0C`.
  * `0x03001970` (seen in the 19,000-frame input run) ←
    `CUTSCENE_DATA.hBlankCode` at `gNonGameplayRam + 0x4EC`, filled from
    `NewFileIntroSamusGettingCuredNervousSystemHblank` at ROM `0x0808C9CC`.
* The `0x03007Dxx` misses are **not IRQ helpers**. They are stack-resident
  copies of `SramCheckInternal` (ROM `0x08004C94`) made by `SramCheck()`;
  their addresses move with the stack pointer.
* The single ROM-side miss `0x08004A3C` is the GOTO handler in
  `sMusicCommandFunctionPointers` (ROM table `0x080A5698`, 30 entries).
  A sized `[[jump_table]]` is the correct boundary fix.
* The proposal in `docs/static_coverage_proposed.toml` removes **all**
  frequent misses. It adds 50 functions and 615 dispatch entries
  (190,820 → 191,435) and no duplicate entries. Expected interpreted
  instruction reduction: **> 99 %** (and likely > 99.5 %; 47.66 M → on the
  order of 10^5 in a 3,600-frame run; 263.9 M → on the order of 10^5–10^6
  in a 19,000-frame save-heavy run).
* **Warning:** a concurrent edit to `game.toml` (mtime 12:24:37) declares the
  sound copies with the wrong ROM source (`0x08003ECC` / `0x08003D78` /
  `0x08003E1C`) and mode `arm` at the THUMB veneer addresses. Regenerating
  and rebuilding from that block produces ARM code at `0x03003658`
  (`ldr r12,[r0,#0x18]`) where the real bytes are THUMB
  (`f0 b4` = `push {r4-r7}`). A rebuilt 300-frame run did not finish in
  405 s (baseline: ~0.4 s for 300 frames), so that block must be replaced,
  not merged. See §7.

---

## 1. How the schema declares RAM code copied from ROM

Reference: `gbarecomp/docs/TOML_SCHEMA.md` sections `[[code_copy]]`,
`[[extra_func]]`, `[[resume_range]]`, `[[jump_table]]`.

### `[[code_copy]]` — the ROM backing mapping

```toml
[[code_copy]]
runtime_start = 0x03003658   # first executable IWRAM address after the copy
source_start  = 0x08003EBC   # first source byte in the ROM image
size          = 0x00000658   # number of bytes the finder may decode
name          = "gSoundCodeA"
note          = "InitializeAudio DMA"
```

`[[code_copy]]` **does not create a function entry by itself.** It only tells
the finder and code generator: “a runtime address in
`[runtime_start, runtime_start + size)` is backed by ROM byte
`source_start + (addr - runtime_start)`.” Generated code keeps the **runtime
PC** in `g_cpu.R[15]` and in the dispatch table while reading opcodes and
literal-pool words from the ROM source. Direct CFG edges inside the copied
range stay in the copied range.

The practical rule learned here: **size the range to the executable extent,
not necessarily to the DMA byte count.** `collect_code_copy_seeds()` scans a
declared copy range for stack-push prologues and speculatively seeds each
one. If the range extends into the next ROM function, those pushes become
bogus RAM functions. Examples measured during this analysis:

| range | DMA size | executable size | dispatch entries if DMA-sized | if executable-sized |
|---|---:|---:|---:|---:|
| `gInterruptCode` | `0x200` | `0x12C` | 73 (clean base) | 73 |
| `gCutsceneHBlankCode` | `0x50` | `0x20` | 66 (+3 functions) | 10 (no extra) |
| `gSoundCodeA` | `0x658` | `0x658` | 410 | 410 |
| `gSoundCodeB` | `0xA4` | `0xA4` | 44 | 44 |
| `gSoundCodeC` | `0xB0` | `0xB0` | 47 | 47 |

`gInterruptCode`'s DMA-sized and executable-sized ranges happen to produce the
same 73 entries in a clean config (the extra bytes are THUMB `AgbMain`, which
is not scanned by the ARM code-copy prologue pass). The 747-entry explosion
seen with the current `game.toml` comes from its `resume_range` plus the
wrong sound block, not from `0x200` alone. Keep `0x12C` anyway: it ensures no
future walk can spill into `AgbMain`. For `hBlankCode`, `0x50` decodes the
first bytes of the next ROM function (`NewFileIntroSamusGettingCured…Init`);
`0x20` is the executable function and avoids that noise.

### `[[extra_func]]` — the entry points

A copy mapping is useless without seeds. Declare the copied routine's real
entry, with the mode of the **first instruction in IWRAM**, not the mode of
the ARM body that follows a veneer:

```toml
[[extra_func]]
addr = 0x03003658       # IWRAM address, not the ROM source
mode = "thumb"          # 0x03003658 holds `push {r4-r7}` (THUMB)
name = "gSoundCodeA_veneer"
```

`[[extra_func]]` also accepts `source_addr` for a relocated entry whose
runtime address is not covered by (or is not stable under) a fixed
`[[code_copy]]`. That is the intended escape hatch for stack copies, but see
§5 for why it is fragile here.

`resume = true` marks an interior exception-return PC and emits a thin alias
into the containing host. The entry `0x03000CE4` is such a return PC
(`InterruptCode+0xFC`), but the containing generated host is split at
`0x03000CD8`, so no compatible host exists and the entry remains a
standalone function. That is acceptable; the proposal declares it without
`resume` to be honest about the generated shape.

### `[[resume_range]]` — many interior IRQ returns

```toml
[[resume_range]]
start = 0x03000BE8
end   = 0x03000D14    # exclusive, aligned
mode  = "arm"
```

A `resume_range` keeps one host and emits aliases for every aligned
instruction after `start`. It is capped at `0x1000` bytes and must lie inside
the program image or a declared `[[code_copy]]` span.

**It is unnecessary in this game** because `[program].static_resume_all = true`
already emits a dispatch/resume entry for every instruction inside every
emitted native body. More importantly, a single range cannot span an
ARM/THUMB interworking boundary: the sound copies start with a THUMB veneer
and continue into an ARM mixer at +0x10, so a `mode = "arm"` range starting
at `0x03003658` is mode-invalid. If `static_resume_all` is ever disabled,
use two ranges per sound block:

```toml
[[resume_range]]
start = 0x03003658
end   = 0x03003668
mode  = "thumb"

[[resume_range]]
start = 0x03003668
end   = 0x03003CB0
mode  = "arm"
```

### `[[jump_table]]` — table-driven dispatch

```toml
[[jump_table]]
addr         = 0x080A5698
stride       = 4
count        = 30
format       = "abs32"
entries_mode = "auto"
name         = "sMusicCommandFunctionPointers"
```

The finder reads `count` entries, decodes each target, and registers each as
an `extra_func` equivalent. The table bytes are automatically excluded from
code decoding. `entries_mode = "auto"` uses bit 0 of each word to choose
ARM/THUMB, matching the GBA interworking convention. This is the correct
shape for a compiler-emitted mixed-mode table; for this specific table every
entry is THUMB, so `"thumb"` would also work, but `"auto"` is self-documenting.

---

## 2. Missing PCs and their ROM sources

Bridge counts are from the self-heal report. The 3,600-frame run is the
no-input baseline; the 19,000-frame numbers are from `logs/run19000c.log`
(input replay `tests/new-game-input.csv`).

| Miss PC | Mode | Bridges @3.6k | Bridges @19k | ROM source | What it is |
|---|---|---:|---:|---|---|
| `0x03000BE8` | ARM | 42,827 | 389,607 | `0x08000104` `InterruptCode` | IWRAM IRQ dispatcher (`gInterruptCode`) |
| `0x03000CE4` | ARM | 42,827 | 389,607 | `0x08000200` `InterruptCode+0xFC` | IRQ handler return PC inside the copied dispatcher |
| `0x03003658` | THUMB | 13,502 | 78,172 | `0x08003EBC` `CallSoundCodeA` | Sound mixer A THUMB veneer |
| `0x03003CB4` | THUMB | 4,030 | 21,270 | `0x08003D68` `CallSoundCodeB` | Sound mixer B THUMB veneer |
| `0x03003D5C` | THUMB | 4,030 | 21,270 | `0x08003E0C` `CallSoundCodeC` | Sound mixer C THUMB veneer |
| `0x03001970` | THUMB | 0 (not reached) | 162,738 | `0x0808C9CC` `NewFileIntroSamusGettingCuredNervousSystemHblank` | `CUTSCENE_DATA.hBlankCode` at `gNonGameplayRam+0x4EC` |
| `0x03007D10` | THUMB | 2 | 2 | `0x08004C94` `SramCheckInternal` | stack copy made by `SramCheck()` |
| `0x03007D1C` | THUMB | 0 | 1 | same | same, different stack depth |
| `0x03007D24` | THUMB | 2 | 2 | same | same |
| `0x03007D28` | THUMB | 1 | 1 | same | same |
| `0x03007D60` | THUMB | 1 | 1 | same | same; the 0x7E00-byte full-save compare |
| `0x03007D64` | THUMB | 1 | 1 | same | same |
| `0x03007D7C` | THUMB | 2 | 2 | same | same |
| `0x08004A3C` | THUMB | 6 | 16–21 | `0x080A5698[1]` `sMusicCommandFunctionPointers` | MIDI GOTO handler |

### 2.1 `InterruptCode` (0x03000BE8 / 0x03000CE4)

`refs/mf/src/init_helpers.c`:

```c
void LoadInterruptCode(void)
{
    DmaTransfer(3, InterruptCode, gInterruptCode, sizeof(gInterruptCode), 16);
    gInterruptCodePointer = gInterruptCode;
}
```

`gInterruptCode[512]` at IWRAM `0x03000BE8` (`refs/mf/linker.ld`); the ROM
symbol `InterruptCode` is `0x08000104` (`refs/mf/asm/intr_main.s`). The DMA
writes 0x200 bytes, but the routine and its literal pool end at
ROM `0x08000230` = IWRAM `0x03000D14`; the remaining 0xD4 bytes are the start
of `AgbMain` and are never executed from IWRAM.

`0x03000CE4` is not an independent function. `InterruptCode` sets up the
user handler with:

```asm
add lr, pc, #0x0   @ =0x08000200
bx  r0
```

When the copy runs at `0x03000BE8`, the saved LR is `0x03000CE4`, so every
IRQ return dispatches there. `static_resume_all = true` covers every
instruction **inside** an emitted host, but the host at `0x03000BE8` is split
at `0x03000CD8` (the indirect `bx r0`), so `0x03000CE4` needs an explicit
entry.

### 2.2 Sound mixers A / B / C

`refs/mf/src/audio_wrappers.c`:

```c
gSoundCodeAPointer = (SoundCodeAFunc_T)(gSoundCodeA + 1);
DMA3_COPY_16(CallSoundCodeA, gSoundCodeA, sizeof(gSoundCodeA) / 2);
gSoundCodeBPointer = (SoundCodeBFunc_T)(gSoundCodeB + 1);
DMA3_COPY_16(CallSoundCodeB, gSoundCodeB, sizeof(gSoundCodeB) / 2);
gSoundCodeCPointer = (SoundCodeCFunc_T)(gSoundCodeC + 1);
DMA3_COPY_16(CallSoundCodeC, gSoundCodeC, sizeof(gSoundCodeC) / 2);
```

The ROM layout is a three-block chain (each block is a 16-byte THUMB veneer
followed by an ARM mixer):

| IWRAM | Size | ROM source | Contents |
|---|---:|---|---|
| `0x03003658` | `0x658` | `0x08003EBC` | `CallSoundCodeA` veneer (0x10) + `SoundCodeA` ARM (0x648) |
| `0x03003CB4` | `0xA4` | `0x08003D68` | `CallSoundCodeB` veneer (0x10) + `SoundCodeB` ARM (0x94) |
| `0x03003D5C` | `0xB0` | `0x08003E0C` | `CallSoundCodeC` veneer (0x10) + `SoundCodeC` ARM (0xA0) |

The sizes are exact: `0x08003EBC + 0x658 = 0x08004514` (`CallGetNoteFrequency`),
`0x08003D68 + 0xA4 = 0x08003E0C` (`CallSoundCodeC`), and
`0x08003E0C + 0xB0 = 0x08003EBC` (`CallSoundCodeA`).

The first instruction in each IWRAM block is the **THUMB veneer**
(`f0 b4` = `push {r4-r7}`), not the ARM mixer. The ARM mixer starts 0x10 bytes
later (`0x03003668`, `0x03003CC4`, `0x03003D6C`) and is reached by the
veneer's `add r4,pc,#0; bx r4`. The generated code follows that constant
`bx` target automatically; the proposal therefore declares only the THUMB
veneer entry and leaves the ARM entry implicit. If a future finder stops
following the PC-relative `add`, add the ARM entries shown (commented) in
the proposal file.

### 2.3 `CUTSCENE_DATA.hBlankCode` (0x03001970)

`refs/mf/src/new_file_intro.c:5046`:

```c
DMA3_COPY_32(NewFileIntroSamusGettingCuredNervousSystemHblank,
             CUTSCENE_DATA.hBlankCode,
             sizeof(CUTSCENE_DATA.hBlankCode) / sizeof(u32));
CUTSCENE_DATA.hBlankCodePointer = CUTSCENE_DATA.hBlankCode + 1;
CallbackSetHBlank(CUTSCENE_DATA.hBlankCodePointer);
```

`CutsceneData.hBlankCode[80]` is at union offset `0x4EC`:
`gNonGameplayRam` is `0x03001484`, so `hBlankCode` is `0x03001970`.
`NewFileIntroSamusGettingCuredNervousSystemHblank` is a 0x20-byte THUMB
function at ROM `0x0808C9CC`. The DMA copies 0x50 bytes (the function plus
the next ROM function); only the first 0x20 bytes execute from RAM. This is
a fixed IWRAM address and a textbook `[[code_copy]]` case.

### 2.4 Stack-copied `SramCheckInternal` (0x03007Dxx)

`refs/mf/src/sram/sram.c`:

```c
static u8* SramCheckInternal(u8* src, u8* dest, u32 size) { ... }

u8* SramCheck(u8* src, u8* dest, u32 size)
{
    u16 code[0x60];
    ...
    func_ptr = (u16*)SramCheckInternal;
    func_ptr = (u16*)((u32)func_ptr ^ 1);       /* THUMB bit */
    for (csize = ((u32)SramCheck - (u32)SramCheckInternal) / 2; csize > 0; --csize)
        *code_ptr++ = *func_ptr++;
    func = (void* (*)(u8*, u8*, u32))code + 1;
    return func(src, dest, size);
}
```

`SramCheck` is at `0x08004CC4`; `SramCheckInternal` is at `0x08004C94`; the
copy is `0x30` bytes. The destination is `code`, a local array inside
`SramCheck`'s stack frame, so the runtime address is **stack-relative and
changes with call depth**. The runtime trace for `0x03007D60` shows the
copy loop writing `0x03007D10`… and the call:

```
call pc=0x08004D20 ... value=0x7
dispatch pc=0x080A3438           ; __call_via_r3
exchange pc=0x03007D60           ; r3 = sp+1
dispatch pc=0x03007D60
```

with `r0=0x0E000200` (SRAM), `r1=0x02038200`, `r2=0x7E00` (32 KiB compare).
Other observed placements are `0x03007D10`, `0x03007D1C`, `0x03007D24`,
`0x03007D28`, `0x03007D64`, `0x03007D7C`; which ones appear depends on the
call path and even varies between two 19,000-frame runs. These are the
“IRQ helpers” in the runtime report; they are actually SRAM save-verify
copies, not interrupt code.

---

## 3. The ROM-side miss: 0x08004A3C

`refs/mf/asm/audio_internal.s` names it `unk_4a3c`; the decomp's
`src/data/audio.c` gives the table:

```c
const MusicFunc_T sMusicCommandFunctionPointers[30] = {
    [FINE - FINE] = Music_EmptyCommand,          /* 0x080021F1 */
    [GOTO - FINE] = (MusicFunc_T)0x8004a3d,      /* 0x08004A3C */
    [PATT - FINE] = (MusicFunc_T)0x8004a7d,      /* 0x08004A7C */
    ...
};
```

The table base is ROM `0x080A5698`, count 30. `UpdateTrack`'s table dispatch
at `0x08001860` loads the base and indexes it:

```asm
08001860  ldr r0, [pc, #0x10]   @ =0x080A5698
08001862  adds r1, r2, #0
08001864  subs r1, r1, #0xB1    @ FINE
08001866  lsls r1, r1, #2
08001868  adds r1, r1, r0
0800186A  ldr r1, [r1]
0800186C  adds r0, r4, #0
0800186E  bl __call_via_r1      @ 0x080A3430
```

Why it missed static coverage: the table is consumed indirectly through a
literal base + indexed load + `__call_via_r1`; the finder's speculative
literal harvest saw `0x080A5698` as an ARM code pointer, rejected it (it is a
table, not a function prologue), and the auto table detector did not
recognise this `ldr base` / `ldr [base+index]` / `bl` shape. Every table
target except `0x08004A3C` is already statically discovered, which is why only
the GOTO handler surfaced as a miss.

Fix: a sized `[[jump_table]]` at `0x080A5698` is the correct boundary fix and
covers all 30 entries. The minimal alternative is a single
`[[extra_func]] addr = 0x08004A3C mode = "thumb"`.

---

## 4. Proposed entries

The complete, valid TOML is in `docs/static_coverage_proposed.toml`. It is a
**replacement block**, not an addition: the current `game.toml` sound block
must be removed first (see §7).

Note: `recomp_master_misses_AMTE.toml.frag` lists `[[extra_func]]` entries for
the IWRAM PCs, but an `extra_func` at a RAM address with no matching
`[[code_copy]]` is dropped by `map_addr_to_source()`; the two sections must be
merged together. Also, an `extra_func` alone cannot tell the code generator
which ROM bytes to decode, so the `.frag` proposals for these PCs are
incomplete without the copy mappings below.

| Entry | Purpose | Expected benefit |
|---|---|---|
| `code_copy 0x03000BE8 ← 0x08000104, 0x12C` | IRQ dispatcher backing | Removes 42.8k (3.6k frames) / 389.6k (19k frames) entry bridges |
| `extra_func 0x03000BE8 arm` | IRQ entry | Same |
| `extra_func 0x03000CE4 arm` | IRQ return | Removes the matching 42.8k / 389.6k return bridges |
| `code_copy 0x03003658 ← 0x08003EBC, 0x658` | mixer A backing | Removes 13.5k / 78.2k bridges; largest single interpreted share |
| `extra_func 0x03003658 thumb` | mixer A veneer | Same |
| `code_copy 0x03003CB4 ← 0x08003D68, 0xA4` | mixer B backing | Removes 4.0k / 21.3k bridges |
| `extra_func 0x03003CB4 thumb` | mixer B veneer | Same |
| `code_copy 0x03003D5C ← 0x08003E0C, 0xB0` | mixer C backing | Removes 4.0k / 21.3k bridges |
| `extra_func 0x03003D5C thumb` | mixer C veneer | Same |
| `code_copy 0x03001970 ← 0x0808C9CC, 0x20` | new-file HBlank code | Removes 162.7k bridges in the 19k input run |
| `extra_func 0x03001970 thumb` | HBlank entry | Same |
| `jump_table 0x080A5698, 30 × abs32 auto` | MIDI command table | Removes 16–21 bridges and the last ROM-side miss |

Verification (clean base + `symbols/AMTE_symbols.toml` + proposal, no current
game.toml `0x0300xxxx` block):

```
discovered: 22,859 functions (baseline 22,809; +50)
dispatch:   191,435 entries (baseline 190,820; +615)
copied range dispatch entries:
  interrupt 73   (all unique)
  hblank    10   (all unique)
  sound A  410   (all unique)
  sound B   44   (all unique)
  sound C   47   (all unique)
0x08004A3C: 1 entry
0 duplicate (addr, host) entries in the copied ranges
```

---

## 5. Why the stack copies are not in the proposal

They can be expressed with `[[extra_func]] source_addr`, and a clean test of

```toml
[[extra_func]]
addr = 0x03007D10
mode = "thumb"
source_addr = 0x08004C94
```

generates a correct host (decoded as `push {r4,r5,lr}` from ROM
`0x08004C94`, runtime PC `0x03007D10`). But:

* the destination is `SP + 1`, not a fixed address; `0x03007D1C` appeared in
  one 19k run and not another;
* the same address can hold a different frame's data on another call path,
  so a stale static host would execute `SramCheckInternal` bytes where the
  guest did not copy them;
* the benefit is small: the whole cost is one `SramCheckInternal` loop,
  dominated by the observed `0x7E00`-byte compare (about `3 × 10^5`
  interpreted instructions per full save verification), not per frame.

Recommendation: leave these interpreter-bridged and, if they matter later,
teach the recompiler/runtime to recognise a `bx` to a stack range filled by a
known copy loop (or support a stack-relative `code_copy`). The optional
stopgap entries are documented but **commented out** in
`docs/static_coverage_proposed.toml`.

The current `recomp_master_misses_AMTE.toml.frag` flags the run
`0x03007D10 … 0x03007D7C` as a “JUMP-TABLE CANDIDATE”. That diagnosis is
wrong: the addresses are six different stack placements of the same 0x30-byte
`SramCheckInternal` copy, not case targets of one computed-jump switch. Do not
add a sized `[[jump_table]]` there.

---

## 6. Risk

| Entry | Risk | Mitigation |
|---|---|---|
| `InterruptCode` copy | Low. Source/addresses confirmed by `init_helpers.c` and `asm/intr_main.s`; 0x12C executable extent. | `0x200` (the literal DMA size) also gives 73 entries in a clean config, but `0x12C` keeps future walks out of `AgbMain`. |
| Sound A/B/C copies | Low *with the corrected sources*. Medium if the source is off by 0x10 or the mode is ARM; the generated code will execute the wrong instruction stream. | The proposal uses the THUMB veneer addresses and modes. Validate the first generated instruction at `0x03003658` is `push {r4-r7}`. |
| `0x03000CE4` | Low. It is a known exception-return PC. | `static_resume_all` does not cover it because the host is split; keep the explicit entry. |
| `hBlank 0x03001970` | Low. Fixed IWRAM address; source function is 0x20 bytes. | Use size `0x20`, not the DMA's `0x50`; the trailing bytes are the next ROM function. |
| `jump_table 0x080A5698` | Low. The table is 30 abs32 THUMB pointers and is already data in the ROM. | Table bytes are auto-excluded; verify count 30 against `sizeof(sMusicCommandFunctionPointers)/4`. |
| Stack copies | High if forced into fixed `extra_func` entries. | Do not add without a per-scenario re-observation; prefer a runtime feature. |

---

## 7. Current `game.toml` warning (read this before merging)

A concurrent edit at **2026-11-24 12:24:37** added four `[[code_copy]]`,
four `[[extra_func]]`, and four `[[resume_range]]` entries for the IWRAM
blocks. This analysis did not make that edit and did not change it. The
interrupt block is usable, but the three sound blocks are wrong:

| Current `game.toml` | Correct value |
|---|---|
| `gSoundCodeA source_start = 0x08003ECC` | `0x08003EBC` (`CallSoundCodeA` veneer) |
| `gSoundCodeB source_start = 0x08003D78` | `0x08003D68` (`CallSoundCodeB` veneer) |
| `gSoundCodeC source_start = 0x08003E1C` | `0x08003E0C` (`CallSoundCodeC` veneer) |
| `gSoundCodeA/B/C entry mode = "arm"` | `"thumb"` |
| `resume_range 0x03003658… mode = "arm"` | redundant (and mode-invalid across the veneer/mixer boundary) |

Measured effect of the current block (clean regeneration):

* `0x03003658` is generated as ARM `ldr r12,[r0,#0x18]`, but the real byte
  pattern at `0x03003658` is `f0 b4` = THUMB `push {r4-r7}`.
* 23,362 functions (vs 22,809 baseline) and 201,287 dispatch entries, with
  duplicate keys such as `0x03003CB4` appearing with five different hosts.
* A rebuilt 300-frame headless run did not finish in 405 s and was killed;
  the same 300-frame workload is ≈0.4 s on the clean baseline (derived from
  the 4.59 s / 3,600-frame measurement). The rebuilt 600-frame run in
  `logs/run600c.log` was still running after 20+ minutes.

**Do not build or merge the current sound block as-is.** Replace it with the
entries in `docs/static_coverage_proposed.toml` (or apply the corrections in
the table above) and regenerate. The `resume_range` entries can be dropped
entirely while `[program].static_resume_all = true`; if they are kept, the
sound ranges must start with `mode = "thumb"` and stop at `+0x10`.

---

## 8. Baseline benchmark (3,600 frames, headless, no input)

Command (the binary was the 12:04 baseline, 40,737,536 bytes, before the
12:24 `game.toml` edit; the rebuilt 12:25 binary is 43,578,832 bytes and is
not the baseline):

```
./build/host/MetroidFusionRecomp --no-window --frames 3600 \
    --rom "Metroid Fusion (USA).gba" --bios bios/open_gba_bios.bin
```

`/usr/bin/time` is not installed on this host, so the run was wrapped in
Python with `subprocess` and `resource.getrusage(RUSAGE_CHILDREN)` (wall
clock + `ru_maxrss`; RSS is the kernel-reported high-water mark):

| Metric | Value |
|---|---:|
| Wall time | **4.593 s** |
| User CPU | 4.571 s |
| System CPU | 0.010 s |
| Peak RSS (`ru_maxrss`) | **46,252 KiB (≈45.2 MiB)** |
| Frames | 3,600 |
| Effective rate | ≈784 fps |
| `steps` / `cycles` | 105,177 / 823,363,415 |
| Dispatch misses | 12 |
| Interpreted instructions | 47,658,921 |

The run is deterministic and matches `logs/perf3600.log` exactly
(`steps=105177 cycles=823363415 interpreted_insns=47658921`). A `--save` was
not passed, so it loaded and flushed the normal
`saves/metroid_fusion_usa.sav` (32 KiB).

After the proposal, the only remaining interpreter bridges are the
stack-copied `SramCheckInternal` calls. In the 3,600-frame run those are
~9 bridges; the largest observed save compare is `0x7E00` bytes, so the
residual is on the order of `10^5` interpreted instructions, versus 47.66 M
at baseline. A precise post-fix wall time was **not** measured because this
task forbids changing the build.

---

## 9. Reproduction / artifacts

* Proposal: `docs/static_coverage_proposed.toml`
* This report: `docs/STATIC_COVERAGE.md`
* Self-heal proposal reviewed: `recomp_master_misses_AMTE.toml.frag`
* Coverage report: `recomp_coverage_AMTE.json`
* Validation command (clean base; the current `game.toml` block must not be
  present or it will win over the replacement):

```
./build/generator/gba_recompile --rom "Metroid Fusion (USA).gba" \
  --config /tmp/opencode/base_clean.toml \
  --config symbols/AMTE_symbols.toml \
  --config docs/static_coverage_proposed.toml \
  --symbols symbols/imported_symbols.tsv \
  --data-symbols symbols/imported_data_symbols.tsv \
  --out /tmp/opencode/gen_min_clean --max-functions 65536
```

The validation used a temporary copy of the pre-12:24 `game.toml` as the base
because the working-tree `game.toml` now contains the conflicting block.
