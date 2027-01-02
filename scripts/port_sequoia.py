#!/usr/bin/env python3
"""Find the 24H232 patch sites in the binaries of another Sequoia build.

  port_sequoia.py <build> <new cache> [<root of the new system files>]

Writes sequoia/<build>.json, which gen_sequoia.py applies to the specs.

A site is accepted only when the whole function around it is found exactly once in
the new build, with every byte equal except the displacements that point out of the
function. Data and stub addresses (IMG() in the asm) are read from the same
instructions of the functions that refer to them, and all of those must agree.
"""
import bisect, collections, json, os, re, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
import gen_sequoia as gen

OLD_BUILD = gen.BASE
Insn = collections.namedtuple("Insn", "at size text field target")  # field: offset of a rel32, or None


class Image:
    """A Mach-O image; addresses are relative to its __TEXT."""

    slice = 0

    def __init__(self, read):
        self.read = read
        ncmds, size = struct.unpack_from("<II", read(0, 32), 16)
        cmds = read(32, size)
        off, base, linkedit, starts = 0, 0, None, None
        self.sections = {}
        for _ in range(ncmds):
            cmd, length = struct.unpack_from("<II", cmds, off)
            if cmd == 0x19:
                name = cmds[off + 8:off + 24].rstrip(b"\0")
                vmaddr, _, fileoff = struct.unpack_from("<QQQ", cmds, off + 24)
                if name == b"__TEXT":
                    base = vmaddr
                    for j in range(struct.unpack_from("<I", cmds, off + 64)[0]):
                        s = off + 72 + 80 * j
                        addr, ssize = struct.unpack_from("<QQ", cmds, s + 32)
                        self.sections[cmds[s:s + 16].rstrip(b"\0").decode()] = (addr - vmaddr, ssize)
                elif name == b"__LINKEDIT":
                    linkedit = (vmaddr, fileoff)
            elif cmd == 0x26:
                starts = struct.unpack_from("<II", cmds, off + 8)
            off += length
        self.base = base
        data = read(linkedit[0] + starts[0] - linkedit[1] - base, starts[1])
        self.starts, at, shift, delta = [], 0, 0, 0
        for byte in data:
            delta |= (byte & 0x7f) << shift
            shift += 7
            if byte < 0x80:
                if not delta:
                    break
                at += delta
                self.starts.append(at)
                shift, delta = 0, 0
        self.text_at, size = self.sections["__text"]
        self.text = read(self.text_at, size)
        self.cache = {}

    def function(self, at):
        """[start, end) of the function that holds at, trailing padding included."""
        i = bisect.bisect_right(self.starts, at) - 1
        end = self.starts[i + 1] if i + 1 < len(self.starts) else self.text_at + len(self.text)
        return self.starts[i], min(end, self.text_at + len(self.text))

    def code(self, start, end):
        return self.text[start - self.text_at:end - self.text_at]

    def insns(self, starts):
        """Disassemble the functions that begin at the given addresses."""
        todo = [s for s in starts if s not in self.cache]
        if todo:
            with tempfile.TemporaryDirectory() as tmp:
                blob, src, obj = (os.path.join(tmp, n) for n in ("blob", "a.s", "a.o"))
                with open(blob, "wb") as f:
                    f.write(self.text)
                spans, size = [], 0  # (offset in the object, function start, length)
                with open(src, "w") as f:
                    f.write(".section __TEXT,__text,regular,pure_instructions\n")
                    for s in todo:
                        a, b = self.function(s)
                        # The nops bring the disassembler back into step.
                        f.write('f_%x:\n.incbin "%s", %d, %d\n.fill 32, 1, 0x90\n' % (a, blob, a - self.text_at, b - a))
                        spans.append((size, a, b - a))
                        size += b - a + 32
                        self.cache[s] = []
                subprocess.run(["clang", "-arch", "x86_64", "-c", src, "-o", obj], check=True)
                listing = subprocess.run(["xcrun", "llvm-objdump", "-d", "-z", obj], capture_output=True,
                                         text=True, check=True).stdout
            offsets = [x[0] for x in spans]
            for line in listing.splitlines():
                m = re.match(r"\s*([0-9a-f]+): ((?:[0-9a-f]{2} )+)\s*(.*)", line)
                if not m:
                    continue
                offset = int(m.group(1), 16)
                origin, name, length = spans[bisect.bisect_right(offsets, offset) - 1]
                if offset - origin + len(m.group(2).split()) > length:  # runs into the nops
                    continue
                at = name + offset - origin
                raw = bytes.fromhex(m.group(2))
                if raw != self.code(at, at + len(raw)):
                    sys.exit("disassembly out of step at 0x%x in 0x%x: %r, image %s" %
                             (at, name, line, self.code(at, at + len(raw)).hex(" ")))
                text = m.group(3).split("#")[0].split(" <")[0].strip()
                field = target = None
                rip = re.search(r"(-?0x[0-9a-f]+|-?\d+)?\(%rip\)", text)
                if rip:
                    disp = int(rip.group(1) or "0", 0)
                    field = raw.rfind(struct.pack("<i", disp))
                elif len(raw) >= 5 and (raw[-5] in (0xe8, 0xe9) or (len(raw) >= 6 and raw[-6] == 0x0f and raw[-5] & 0xf0 == 0x80)) \
                        and re.match(r"(call|j)", text):
                    field = len(raw) - 4
                    disp = struct.unpack_from("<i", raw, field)[0]
                if field is not None:
                    target = at + len(raw) + disp
                self.cache[name].append(Insn(at, len(raw), text, field, target))
        return {s: self.cache[s] for s in starts}


def pattern(image, start, insns, lo, hi, loose=False):
    """Regex for the instructions, wild where a displacement leaves [lo, hi)."""
    out, end = [], insns[0].at
    for i in insns:
        out.append(re.escape(image.code(end, i.at)))  # bytes the disassembler left out
        end = i.at + i.size
        raw = image.code(i.at, end)
        if i.field is not None and (loose or not lo <= i.target < hi):
            out += [re.escape(raw[:i.field]), b"....", re.escape(raw[i.field + 4:])]
        else:
            out.append(re.escape(raw))
    return re.compile(b"".join(out), re.S)


def trim(insns):
    while insns and re.match(r"(nop|int3|data16|ud2$|addb\s+%al, \(%rax\))", insns[-1].text):
        insns = insns[:-1]
    return insns


def hits(image, regex):
    out, pos = [], 0
    while True:
        m = regex.search(image.text, pos)
        if not m:
            return out
        out.append(image.text_at + m.start())
        pos = m.start() + 1


class Porter:
    def __init__(self, name, old, new, log):
        self.name, self.old, self.new, self.log = name, old, new, log
        self.functions = {}

    def note(self, text):
        self.log.append("%s: %s" % (self.name, text))

    def whole(self, start):
        """New address of the old function, or None."""
        if start not in self.functions:
            end = self.old.function(start)[1]
            insns = trim(self.old.insns([start])[start])
            regex = pattern(self.old, start, insns, start, end)
            new = [a for a in hits(self.new, regex) if self.new.function(a)[0] == a]
            if len(new) > 1:
                twins = [a for a in hits(self.old, regex) if self.old.function(a)[0] == a]
                if len(twins) == len(new):
                    self.note("function 0x%x has %d identical copies, taken in order" % (start, len(new)))
                    new = [new[twins.index(start)]]
            self.functions[start] = new[0] if len(new) == 1 else None
        return self.functions[start]

    def code(self, at):
        """New address of an instruction of __text (or of the end of one)."""
        start, end = self.old.function(at)
        new = self.whole(start)
        if new is not None:
            return new + at - start
        insns = self.old.insns([start])[start]
        k = next((i for i, x in enumerate(insns) if x.at >= at), len(insns))
        for before, after in ((12, 12), (24, 8), (8, 24), (6, 6)):
            window = insns[max(0, k - before):k + after]
            found = hits(self.new, pattern(self.old, start, window, start, end, loose=True))
            if len(found) == 1:
                self.note("0x%x: function 0x%x differs; placed by %d+%d instructions around it -> 0x%x"
                          % (at, start, before, after, found[0] + at - window[0].at))
                return found[0] + at - window[0].at
        self.note("0x%x: NOT FOUND (function 0x%x)" % (at, start))
        return None

    def references(self, targets):
        """{target: [(function, instruction)]} for addresses that __text refers to."""
        text, base = self.old.text, self.old.text_at
        want = {t - k for t in targets for k in (0, 1, 2, 4)}
        spots = []
        for align in range(4):
            words = memoryview(text)[align:align + (len(text) - align) // 4 * 4].cast("i")
            at = base + align + 4
            for v in words:
                if at + v in want:
                    spots.append(at - 4)
                at += 4
        functions = collections.defaultdict(list)
        for s in spots:
            functions[self.old.function(s)[0]].append(s)
        found = collections.defaultdict(list)
        # A few functions are enough for each target.
        chosen, count = [], collections.Counter()
        for start in sorted(functions, key=lambda f: len(self.old.code(*self.old.function(f)))):
            near = [t for s in functions[start] for t in targets
                    if -4 <= t - (s + 4 + struct.unpack_from("<i", text, s - base)[0]) <= 4 and 0 <= t - (s + 4 + struct.unpack_from("<i", text, s - base)[0])]
            if any(count[t] < 12 for t in near):
                chosen.append(start)
                count.update(set(near))
        for start, insns in self.old.insns(chosen).items():
            for i in insns:
                if i.target in targets:
                    found[i.target].append((start, i))
        return found

    def addresses(self, targets):
        """{old: new} for every address the asm refers to."""
        out, rest = {}, set()
        for t in targets:
            if self.old.text_at <= t < self.old.text_at + len(self.old.text):
                out[t] = self.code(t)
            else:
                rest.add(t)
        refs = self.references(rest) if rest else {}
        for t in sorted(rest):
            seen = collections.Counter()
            for start, i in refs.get(t, []):
                at = self.code(i.at)
                if at is None:
                    continue
                raw = self.new.read(at, i.size)
                seen[at + i.size + struct.unpack_from("<i", raw, i.field)[0]] += 1
                if sum(seen.values()) >= 6:
                    break
            if len(seen) != 1:
                self.note("0x%x: NOT RESOLVED, references give %s" % (t, {hex(k): v for k, v in seen.items()}))
                out[t] = None
            else:
                out[t] = next(iter(seen))
                if sum(seen.values()) < 2:
                    self.note("0x%x -> 0x%x rests on one reference" % (t, out[t]))
        return out


class File(Image):
    """The x86_64 slice of a binary on disk."""

    def __init__(self, data):
        magic, count = struct.unpack_from(">II", data, 0)
        self.slice = 0
        if magic == 0xcafebabe:
            self.slice = next(off for cpu, _, off, _, _ in
                              (struct.unpack_from(">IIIII", data, 8 + 20 * i) for i in range(count))
                              if cpu == 0x01000007)
        segments = []
        off = self.slice + 32
        for _ in range(struct.unpack_from("<I", data, self.slice + 16)[0]):
            cmd, length = struct.unpack_from("<II", data, off)
            if cmd == 0x19:
                segments.append(struct.unpack_from("<QQQQ", data, off + 24))
            off += length
        base = next(v for v, _, f, n in segments if f == 0 and n)

        def read(at, count):
            for vmaddr, vmsize, fileoff, filesize in segments:
                if vmaddr - base <= at < vmaddr - base + filesize:
                    start = self.slice + fileoff + at - (vmaddr - base)
                    return data[start:start + count]
            sys.exit("no data at 0x%x" % at)

        super().__init__(read)


def standalone_sites():
    """The 24H232 Finder and Screen Sharing sites, as sequoia_standalone.hpp has them."""
    with open(os.path.join(gen.ROOT, "src", "sequoia_standalone.hpp")) as f:
        text = f.read()
    arrays = {m.group(1): bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2}),", m.group(2)))
              for m in re.finditer(r"kSeq(\w+)\[\] = \{(.*?)\};", text, re.S)}
    paths = re.findall(r'"(/System[^"]+)"', text)
    kinds = ["kStandaloneFinder", "kStandaloneVnc", "kStandaloneSsa"]
    return [dict(file=m.group(1), path=paths[kinds.index(m.group(1))], page=int(m.group(2), 16),
                 start=int(m.group(3), 16), patchAt=int(m.group(4), 16), name=m.group(5),
                 orig=arrays[m.group(5) + "Orig"], patch=arrays[m.group(5) + "Patch"])
            for m in re.finditer(r"STANDALONE_SITE\((kStandalone\w+), (0x\w+), (0x\w+), (0x\w+), (\w+)\),", text)]


def port_standalone(old_root, new_root, log):
    sites = standalone_sites()
    if len(sites) != 8:
        sys.exit("expected 8 standalone sites, read %d" % len(sites))
    out, porters, slices = [], {}, {}
    for s in sites:
        if s["path"] not in porters:
            with open(old_root + s["path"], "rb") as f:
                data = bytearray(f.read())
            for t in sites:  # a running patch shows in the file that is read back
                at = t["page"] + t["patchAt"]
                if t["path"] == s["path"] and data[at:at + len(t["patch"])] == t["patch"]:
                    first = t["patchAt"] - t["start"]
                    data[at:at + len(t["patch"])] = t["orig"][first:first + len(t["patch"])]
            with open(new_root + s["path"], "rb") as f:
                new = File(f.read())
            old = File(bytes(data))
            porters[s["path"]] = Porter(s["path"].rsplit("/", 1)[1], old, new, log)
            slices[s["path"]] = (old.slice, new.slice, bytes(data))
        porter = porters[s["path"]]
        old_slice, new_slice, data = slices[s["path"]]
        at = s["page"] + s["patchAt"] - old_slice  # in the image
        if data[s["page"] + s["start"]:][:len(s["orig"])] != s["orig"]:
            sys.exit("%s: the old file does not hold the original" % s["name"])
        result = dict(file=s["file"], name=s["name"], orig=None)
        out.append(result)
        there = porter.code(at)
        if there is None:
            continue
        # The patch calls out of its function; those calls move.
        start, end = porter.old.function(at)
        piece = File.__new__(File)
        piece.text, piece.text_at, piece.starts, piece.cache = s["patch"], at, [at], {}
        patch = bytearray(s["patch"])
        calls = [i for i in piece.insns([at])[at] if i.field is not None and not start <= i.target < end]
        targets = porter.addresses({i.target for i in calls}) if calls else {}
        if any(v is None for v in targets.values()):
            continue
        for i in calls:
            struct.pack_into("<i", patch, i.at - at + i.field, targets[i.target] - (there + i.at - at + i.size))
        # The checked bytes stay inside one page.
        patch_at = new_slice + there
        page = patch_at & ~0xfff
        first = max(page, patch_at - (s["patchAt"] - s["start"]))
        last = min(page + 0x1000, patch_at - (s["patchAt"] - s["start"]) + len(s["orig"]))
        if patch_at + len(patch) > page + 0x1000:
            porter.note("%s: the patch crosses a page end" % s["name"])
            continue
        if last - first != len(s["orig"]):
            porter.note("%s: checked bytes cut to %d at a page end" % (s["name"], last - first))
        result.update(page=page, start=first - page, patchAt=patch_at - page, patch=bytes(patch).hex(),
                      orig=porter.new.read(first - new_slice, last - first).hex())
    return out


def pointer(cache, address):
    """The target of a pointer in the cache's data, without the rebase chain bits."""
    return cache.maps[0][0] + (struct.unpack("<Q", cache.read(address, 8))[0] & 0x00ffffffffff)


def referenced(cache, address):
    """True when a pointer in the cache's data points to the address."""
    low = struct.pack("<Q", address - cache.maps[0][0])[:5]
    return any(m.find(low + b"\0") >= 0 or m.find(low + b"\x02") >= 0 for m in cache.files)


def selector_distance(old_cache, new_cache, libs, result, log):
    """swiftui.py adds the distance between two selectors to setOpaque:."""
    for name, ref in (("SwiftUI", 0x301d8b90), ("SwiftUICore", 0x32a2e118)):
        distances = []
        for cache, moved in ((old_cache, ref), (new_cache, int(result[name]["img"]["0x%x" % ref], 16))):
            opaque = pointer(cache, cache.image(name)[1] + moved)
            if cache.read(opaque, 11) != b"setOpaque:\0":
                sys.exit("%s: 0x%x does not point to setOpaque:" % (name, moved))
            index, off = cache.where(opaque)
            want = b"\0setContentsAlignsToPixels:\0"
            # The runtime's selector is the copy that the selector references point to.
            found = [m.start() + 1 - off for m in re.finditer(re.escape(want), cache.files[index])]
            found = [d for d in found if referenced(cache, opaque + d)]
            if len(found) != 1:
                sys.exit("%s: %d setContentsAlignsToPixels: selectors" % (name, len(found)))
            distances.append(found[0])
        if distances[0] != 0x8e694:
            sys.exit("%s: old selector distance is 0x%x" % (name, distances[0]))
        result[name]["const"] = {"0x8e694": "%s0x%x" % ("-" if distances[1] < 0 else "", abs(distances[1]))}


def port_specs(old_cache, new_cache, log):
    result = {}
    for name, spec in gen.load_specs(OLD_BUILD).items():
        old_base, new_base = old_cache.image(name)[1], new_cache.image(name)[1]
        old = Image(lambda a, n, b=old_base: old_cache.read(b + a, n))
        new = Image(lambda a, n, b=new_base: new_cache.read(b + a, n))
        porter = Porter(name, old, new, log)
        at, orig = {}, {}
        for p in spec["patches"]:
            there = porter.code(p["at"])
            at["0x%x" % p["at"]] = None if there is None else "0x%x" % there
            if there is not None:
                orig[p["name"]] = new.read(there, len(p["orig"])).hex()
        targets = set()
        for item in spec["patches"] + spec["caves"]:
            targets.update(int(x, 16) for x in re.findall(r"IMG\((0x[0-9a-fA-F]+)\)", item["asm"]))
        img = porter.addresses(targets)
        result[name] = {"at": at, "orig": orig,
                        "img": {"0x%x" % k: None if v is None else "0x%x" % v for k, v in sorted(img.items())}}
        print(name, len(at), "sites,", len(img), "addresses", file=sys.stderr, flush=True)
    return result


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    build, cache = sys.argv[1], sys.argv[2]
    new_root = sys.argv[3] if len(sys.argv) > 3 else ""
    old_root = "" if gen.RUNNING == OLD_BUILD else os.path.join(gen.ROOT, "build", OLD_BUILD, "root")
    log = []
    old_cache, new_cache = gen.Cache(gen.cache_path(OLD_BUILD)), gen.Cache(cache)
    result = port_specs(old_cache, new_cache, log)
    selector_distance(old_cache, new_cache, gen.load_specs(OLD_BUILD), result, log)
    standalone = port_standalone(old_root, new_root, log)
    with open(os.path.join(gen.ROOT, "sequoia", build + ".json"), "w") as f:
        json.dump({"libs": result, "standalone": standalone, "notes": log}, f, indent=1)
        f.write("\n")
    print("\n".join(log))


if __name__ == "__main__":
    main()
