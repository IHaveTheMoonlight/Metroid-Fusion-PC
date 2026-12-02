"""Fingerprint audited, resume-safe native opcodes in the reference ROM."""
import hashlib
import pathlib
import re
import sys

rom_path, generated_dir, output = map(pathlib.Path, sys.argv[1:])
rom = rom_path.read_bytes()
if hashlib.sha1(rom).hexdigest() != "ca33f4348c2c05dd330d37b97e2c5a69531dfe87":
    raise SystemExit("Hybrid manifest requires the original USA ROM")

# Ordinary data operations, plus audited cases where the generated code
# either branches to a fixed address or still reads the literal from the bus.
allowed = {
    "mov", "movs", "add", "adds", "sub", "subs", "cmp", "cmps", "lsl",
    "lsls", "lsr", "lsrs", "asr", "asrs", "and", "ands", "orr", "orrs",
    "eor", "eors", "bic", "bics", "ldr", "ldrb", "ldrh", "str", "strb", "strh",
}
thumb_data_ops = {
    "adcs", "sbcs", "rsbs", "cmns", "tsts", "mvns", "muls", "ldrsb", "ldrsh",
}
direct_branches = {
    "b", "beq", "bne", "bcs", "bcc", "bmi", "bpl", "bvs", "bvc",
    "bhi", "bls", "bge", "blt", "bgt", "ble",
}
iwram_base = 0x03000000
iwram_size = 0x8000
# The stock code copies declared in game.toml. Enable them only for the audited
# dispatch entries and generated function bodies below. A custom or newer
# generated build can still use the interpreter for these addresses.
iwram_copies = (
    (0x0BE8, 0x00104, 0x12C),
    (0x3658, 0x03EBC, 0x658),
    (0x3CB4, 0x03D68, 0x0A4),
    (0x3D5C, 0x03E0C, 0x0B0),
    (0x1970, 0x8C9CC, 0x020),
)
audited_iwram_dispatch = "81ac0c7102d54084328f92948b6fb45c071ad6ee3bc3e6dda8cb04b9a274f028"
dispatch_entry = re.compile(r"^\s*\{0x([0-9A-Fa-f]{8})u, ([01])u, ([01])u, (\w+)\},$", re.M)
iwram_dispatch = sorted(
    (int(pc, 16), int(thumb), int(resume), name)
    for pc, thumb, resume, name in dispatch_entry.findall((generated_dir / "dispatch_table.cpp").read_text())
    if iwram_base <= int(pc, 16) < iwram_base + iwram_size
)
iwram_entries = {(pc, "T" if thumb else "A") for pc, thumb, _, _ in iwram_dispatch}
iwram_functions = sorted({name for _, _, _, name in iwram_dispatch})
iwram_body = re.compile(
    r"^void (" + "|".join(map(re.escape, iwram_functions)) + r")\(void\) \{.*?^\}", re.M | re.S
)
iwram_body_hashes = {}
iwram_data_ops = allowed | thumb_data_ops | {
    "adc", "adcs", "sbc", "sbcs", "rsb", "rsbs", "rsc", "rscs", "cmn", "cmns",
    "tst", "tsts", "teq", "teqs", "mvn", "mvns", "mul", "muls", "mla", "mlas",
    "umull", "umulls", "umlal", "umlals", "smull", "smulls", "smlal", "smlals",
}
iwram_decoded = {}
decoded = {}
pattern = re.compile(
    r"/\* ([0-9A-Fa-f]{8})\s+[0-9A-Fa-f]{8} ([TA]) (\w+) ([^\n]*?) \*/"
    r"\s*\{\s*g_cpu\.R\[15\] = 0x[0-9A-Fa-f]+u;"
    r"\s*if \(runtime_should_yield\(\)\) return;"
)
for source in sorted(generated_dir.glob("recompiled_*.cpp")):
    generated = source.read_text()
    for body in iwram_body.finditer(generated):
        name = body[1]
        ihash = hashlib.sha256(body[0].encode()).hexdigest()
        # Multiple bodies for one symbol make its provenance ambiguous.
        iwram_body_hashes[name] = ihash if name not in iwram_body_hashes else ""
    for match in pattern.finditer(generated):
        address, mode, op, operands = match.groups()
        pc = int(address, 16)
        offset = pc - 0x08000000
        size = 2 if mode == "T" else 4
        if (pc, mode) in iwram_entries:
            ram_offset = pc - iwram_base
            for index, (destination, _, length) in enumerate(iwram_copies):
                if destination <= ram_offset <= destination + length - size:
                    uses_pc = re.search(r"\b(?:pc|r15)\b", operands)
                    safe = not uses_pc and (op in iwram_data_ops or (
                        op in {"ldm", "stm"} and "{}" not in operands and "^" not in operands))
                    # These branches are eligible only in the bounded co-op scheduler.
                    safe = safe or (op in direct_branches and
                                    bool(re.fullmatch(r"0x[\da-fA-F]+", operands)))
                    key = (index, ram_offset, mode)
                    iwram_decoded[key] = safe and iwram_decoded.get(key, True)
                    break
        if offset < 0 or offset + size > len(rom):
            continue
        key = (offset, mode)
        uses_pc = re.search(r"\b(?:pc|r15)\b", operands)
        safe = op in allowed and not uses_pc
        branch = False
        if mode == "T":
            # Thumb block transfers use the live bus. An empty register list
            # implicitly accesses PC, and PC loads may dispatch another body.
            if not uses_pc and (op in thumb_data_ops or
                    (op in {"ldm", "stm"} and "{}" not in operands and "^" not in operands)):
                safe = True
            if op in direct_branches and re.fullmatch(r"0x[\da-fA-F]+", operands):
                halfword = int.from_bytes(rom[offset:offset + 2], "little")
                branch = (halfword & 0xF800) == 0xE000 or 0xD000 <= halfword < 0xDE00
            elif op == "ldr" and re.fullmatch(r"r[0-7],\[r15,#0x[\da-fA-F]+\]", operands):
                end = generated.find("runtime_tick(", match.end())
                if end != -1:
                    body = generated[match.end():end]
                    # Reject folded constants and lowered jump tables. This
                    # native instruction must read the live modified ROM.
                    safe = f"bus_read_u32(_ea_{address.upper()} & ~3u)" in body
        # Native branches can tail-call generated functions. Only use them
        # in netplay, whose CPU slices bound the depth of those host calls.
        coverage = 3 if safe else 2 if branch else 0
        decoded[key] = decoded.get(key, coverage) & coverage

iwram_fingerprint = hashlib.sha256("".join(
    f"{pc:08x}:{thumb}:{resume}:{name}:{iwram_body_hashes.get(name, '')}\n"
    for pc, thumb, resume, name in iwram_dispatch
).encode()).hexdigest()
iwram_opcodes = [key for key, safe in sorted(iwram_decoded.items()) if safe]
if iwram_fingerprint != audited_iwram_dispatch:
    iwram_opcodes.clear()

def digest_initializer(digest):
    return "{" + ", ".join(map(str, digest)) + "}"


with output.open("w") as out:
    print("// Generated from the verified USA ROM and native instruction prologues.", file=out)
    print("constexpr HybridPage hybrid_pages[] = {", file=out)
    for page in sorted({offset // 4096 for offset, _ in decoded}):
        data = rom[page * 4096 : (page + 1) * 4096]
        digest = digest_initializer(hashlib.sha1(data).digest())
        print(f"    {{{page}, {digest}}},", file=out)
    print("};\nconstexpr HybridSpan hybrid_spans[] = {", file=out)

    digest_indices = {}
    instruction_digests = []

    def emit_span(begin, end, step, bit, netplay_only):
        digest = digest_initializer(hashlib.sha1(rom[begin:end]).digest())
        first_digest = len(instruction_digests)
        if end - begin > step:
            for offset in range(begin, end, step):
                value = hashlib.sha1(rom[offset:offset + step]).digest()
                instruction_digests.append(digest_indices.setdefault(value, len(digest_indices)))
        print(f"    {{{begin}, {end}, {first_digest}, {step}, {bit}, {str(netplay_only).lower()}, {digest}}},", file=out)

    for mode, bit in (("T", 1), ("A", 2)):
        step = 2 if mode == "T" else 4
        for coverage in (3, 2):
            starts = sorted(offset for (offset, m), flag in decoded.items()
                            if m == mode and flag == coverage)
            begin = end = -step
            for offset in starts:
                if offset != end or offset // 4096 != begin // 4096:
                    if begin >= 0:
                        emit_span(begin, end, step, bit, coverage == 2)
                    begin = offset
                end = offset + step
            if begin >= 0:
                emit_span(begin, end, step, bit, coverage == 2)
    print("};", file=out)
    index_type = "uint16_t" if len(digest_indices) <= 65536 else "uint32_t"
    print(f"constexpr {index_type} hybrid_instruction_digest_ids[] = {{", file=out)
    for start in range(0, len(instruction_digests), 16):
        print("    " + ", ".join(map(str, instruction_digests[start:start + 16])) + ",", file=out)
    print("};\nconstexpr HybridDigest hybrid_instruction_digests[] = {", file=out)
    for digest in digest_indices:
        print(f"    {digest_initializer(digest)},", file=out)
    print("};", file=out)
    print("constexpr HybridRamCopy hybrid_iwram_copies[] = {", file=out)
    for destination, source, size in iwram_copies:
        digest = digest_initializer(hashlib.sha1(rom[source:source + size]).digest())
        print(f"    {{{destination}, {source}, {size}, {digest}}},", file=out)
    print("};", file=out)
    print(f"constexpr std::array<HybridRamInstruction, {len(iwram_opcodes)}> hybrid_iwram_instructions{{{{", file=out)
    for copy, offset, mode in iwram_opcodes:
        destination, source, _ = iwram_copies[copy]
        start = source + offset - destination
        width, bit = (2, 1) if mode == "T" else (4, 2)
        digest = digest_initializer(hashlib.sha1(rom[start:start + width]).digest())
        print(f"    {{{offset}, {bit}, {copy}, {digest}}},", file=out)
    print("}};", file=out)
    native_end = max(offset + (2 if mode == "T" else 4)
                     for (offset, mode), coverage in decoded.items() if coverage)
    print(f"constexpr uint32_t hybrid_end = {native_end};", file=out)
    intro = rom[0x87760:0x8777E]
    print(f"constexpr HybridDigest intro_sha1 = {digest_initializer(hashlib.sha1(intro).digest())};", file=out)
    # Leave only the title, its header checksum, and the audited Debug byte
    # outside the USA co-op verification ranges.
    debug_offset = 0x76A2E
    print(f"constexpr uint32_t usa_coop_debug_offset = {debug_offset};", file=out)
    print(f"constexpr uint32_t usa_coop_rom_size = {len(rom)};", file=out)
    print("constexpr CoopRomRegion usa_coop_regions[] = {", file=out)
    for begin, end in ((0, 0xA0), (0xAC, 0xBD), (0xBE, debug_offset), (debug_offset + 1, len(rom))):
        digest = digest_initializer(hashlib.sha1(rom[begin:end]).digest())
        print(f"    {{{begin}, {end}, {digest}}},", file=out)
    print("};", file=out)
