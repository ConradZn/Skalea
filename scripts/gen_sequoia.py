#!/usr/bin/env python3
"""Build the Sequoia patch tables from sequoia/*.py specs and the dyld shared caches.

The specs are written against 24H232. sequoia/<build>.json, made by port_sequoia.py,
moves them to another build. The cache of the running build is read from the system,
any other from build/<build>/cache/.

  gen              write src/sequoia_<build>.inc for every build
  check            fail if an .inc is out of date
  show <lib>       disassemble the patched ranges of one library
  dis <lib> <offset|symbol-substring> [count] [before]
  syms <lib> <regex>
  bytes <lib> <offset> <count>
  find <lib> <hex with ??>

The commands below work on the running build, or on SQ_BUILD.
Offsets are relative to the image base (start of __TEXT).
"""
import glob, json, mmap, os, re, struct, subprocess, sys, tempfile

BASE = "24H232"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SYSTEM_CACHE = "/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h"
RUNNING = subprocess.run(["sw_vers", "-buildVersion"], capture_output=True, text=True, check=True).stdout.strip()
BUILDS = [BASE] + sorted(os.path.basename(p)[:-5] for p in glob.glob(os.path.join(ROOT, "sequoia", "*.json")))
BUILD = os.environ.get("SQ_BUILD") or (RUNNING if RUNNING in BUILDS else BASE)
DISDIR = os.path.join(ROOT, "build", "sequoia-dis" + ("" if BUILD == BASE else "-" + BUILD))
LIVE = os.path.join(ROOT, "build", "live")  # tables of the kexts that have been booted
PAGE = 0x1000
CHECK = 32


def cache_path(build):
    if build == RUNNING:
        return SYSTEM_CACHE
    return os.path.join(ROOT, "build", build, "cache", os.path.basename(SYSTEM_CACHE))


def inc_path(build):
    return os.path.join(ROOT, "src", "sequoia_%s.inc" % build)


def port(build):
    """What port_sequoia.py found for a build; None for the build of the specs."""
    if build == BASE:
        return None
    with open(os.path.join(ROOT, "sequoia", build + ".json")) as f:
        return json.load(f)


def live_patches():
    """{(file, page): [(off, patched, original)]} from every table that may be running.

    With Skalea loaded, reading the cache returns the patched pages, so they are
    turned back into the originals before anything is verified against them.
    """
    found = {}
    for path in sorted(glob.glob(inc_path("*")) + glob.glob(os.path.join(LIVE, "*.inc"))):
        with open(path) as f:
            text = f.read()
        blob = bytes(int(x, 16) for x in re.findall(
            r"0x([0-9a-f]{2}),", text[text.index("kSequoiaBytes[]"):text.index("// page, file, off")]))
        for row in re.findall(r"^\t\{(0x[0-9a-f]+(?:, \w+){8})\},", text, re.M):
            page, index, off, check_off, _, length, _, check_pos, data_pos = (int(v, 0) for v in row.split(", "))
            start = check_pos + off - check_off
            entry = (off, blob[data_pos:data_pos + length], blob[start:start + length])
            if entry not in found.setdefault((index, page), []):
                found[(index, page)].append(entry)
    return found


class Cache:
    def __init__(self, cache=None):
        cache = cache or cache_path(BUILD)
        if not os.path.exists(cache):
            sys.exit("no shared cache " + cache)
        self.files, self.maps, self.images = [], [], {}
        self.live = live_patches()
        paths = [cache] + sorted(glob.glob(cache + ".[0-9][0-9]"))
        for path in paths:
            with open(path, "rb") as f:
                m = mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)
            self.files.append(m)
            offset, count = struct.unpack_from("<II", m, 16)
            for i in range(count):
                addr, size, fileoff = struct.unpack_from("<QQQ", m, offset + 32 * i)
                self.maps.append((addr, size, fileoff, len(self.files) - 1))
        m = self.files[0]
        offset, count = struct.unpack_from("<II", m, 0x18)
        if not offset or not count:
            offset, count = struct.unpack_from("<II", m, 0x1C0)
        for i in range(count):
            addr = struct.unpack_from("<Q", m, offset + 32 * i)[0]
            pos = struct.unpack_from("<I", m, offset + 32 * i + 24)[0]
            path = m[pos:m.find(b"\0", pos)].decode()
            self.images[path] = addr

    def image(self, name):
        for path, addr in self.images.items():
            if path.endswith("/" + name):
                return path, addr
        sys.exit("no image " + name)

    def where(self, addr):
        for start, size, fileoff, index in self.maps:
            if start <= addr < start + size:
                return index, fileoff + addr - start
        sys.exit("unmapped address 0x%x" % addr)

    def page(self, index, start):
        """One page of a cache file as it is on disk, without running patches."""
        data = self.files[index][start:start + PAGE]
        entries = self.live.get((index, start >> 12))
        if entries:
            data = bytearray(data)
            for off, patched, original in entries:
                if data[off:off + len(patched)] == patched:
                    data[off:off + len(patched)] = original
            data = bytes(data)
        return data

    def read(self, addr, count):
        out = []
        while count:
            index, off = self.where(addr)
            low = off & (PAGE - 1)
            step = min(count, PAGE - low)
            out.append(self.page(index, off - low)[low:low + step])
            addr += step
            count -= step
        return b"".join(out)

    def text(self, base):
        """(end of last __TEXT section, page-rounded segment size), relative to base."""
        ncmds, size = struct.unpack_from("<II", self.read(base, 32), 16)
        cmds = self.read(base + 32, size)
        off = 0
        for _ in range(ncmds):
            cmd, length = struct.unpack_from("<II", cmds, off)
            if cmd == 0x19 and cmds[off + 8:off + 24].rstrip(b"\0") == b"__TEXT":
                nsects = struct.unpack_from("<I", cmds, off + 64)[0]
                end = 0
                for j in range(nsects):
                    addr, ssize = struct.unpack_from("<QQ", cmds, off + 72 + 80 * j + 32)
                    end = max(end, addr + ssize - base)
                return end, (end + PAGE - 1) & ~(PAGE - 1)
            off += length
        sys.exit("no __TEXT")


def load_specs(build=None):
    libs = {}
    only = os.environ.get("SQ_ONLY")  # a single spec file, while others are being edited
    for path in sorted(glob.glob(os.path.join(ROOT, "sequoia", only or "*.py"))):
        state = {"lib": None}

        def lib(name):
            state["lib"] = libs.setdefault(name, {"patches": [], "caves": []})

        def patch(name, at, orig, asm, group):
            state["lib"]["patches"].append(
                dict(name=name, at=at, orig=bytes.fromhex(orig), asm=asm, group=group))

        def cave(name, asm, group):
            state["lib"]["caves"].append(dict(name=name, asm=asm, group=group))

        with open(path) as f:
            exec(compile(f.read(), path, "exec"), {"lib": lib, "patch": patch, "cave": cave})
    found = port(build or BUILD)
    if found:
        move_specs(libs, found)
    return libs


def dropped_groups(libs, found):
    """Groups with a site or an address that has no place in the build."""
    groups = set()
    for name, spec in libs.items():
        moved = found["libs"].get(name, {"at": {}, "img": {}})
        for item in spec["patches"] + spec["caves"]:
            lost = "at" in item and not moved["at"].get("0x%x" % item["at"])
            lost = lost or any(not moved["img"].get("0x%x" % int(x, 16))
                               for x in re.findall(r"IMG\((0x[0-9a-fA-F]+)\)", item["asm"]))
            if lost:
                groups.add(item["group"])
    return groups


def move_specs(libs, found):
    dropped = dropped_groups(libs, found)
    for name, spec in libs.items():
        moved = found["libs"].get(name)
        for kind in ("patches", "caves"):
            spec[kind] = [item for item in spec[kind] if item["group"] not in dropped]
        for item in spec["patches"] + spec["caves"]:
            if "at" in item:
                item["orig"] = bytes.fromhex(moved["orig"][item["name"]])
                item["at"] = int(moved["at"]["0x%x" % item["at"]], 16)
            item["asm"] = re.sub(r"IMG\((0x[0-9a-fA-F]+)\)",
                                 lambda m: "IMG(%s)" % moved["img"]["0x%x" % int(m.group(1), 16)], item["asm"])
            for old, new in moved.get("const", {}).items():
                item["asm"] = re.sub(r"\b%s\b" % old, new, item["asm"])
    for name in [n for n, s in libs.items() if not s["patches"] and not s["caves"]]:
        del libs[name]


def expand(asm):
    # IMG(0x123) is an address in the image, CAVE(name) the start of a cave.
    asm = re.sub(r"IMG\((0x[0-9a-fA-F]+)\)", r"(Lbase+\1)", asm)
    return re.sub(r"CAVE\((\w+)\)", r"Lc_\1", asm)


def assemble(cache, name, spec, tmp):
    base = cache.image(name)[1]
    end, limit = cache.text(base)
    tail = (end + 15) & ~15
    patches = sorted(spec["patches"], key=lambda p: p["at"])
    lines = [".section __TEXT,__text,regular,pure_instructions", "Lbase:"]
    for i, p in enumerate(patches):
        lines += [".org 0x%x, 0x90" % p["at"], "Lp%d_s:" % i, expand(p["asm"]),
                  ".org 0x%x, 0x90" % (p["at"] + len(p["orig"]))]
    lines.append(".org 0x%x, 0x00" % tail)
    for c in spec["caves"]:
        lines += [".p2align 4, 0x90", "Lc_%s:" % c["name"], expand(c["asm"]), "Le_%s:" % c["name"]]
    lines.append(".section __DATA,__sizes")
    for c in spec["caves"]:
        lines += [".long Lc_%s - Lbase" % c["name"], ".long Le_%s - Lbase" % c["name"]]
    src, obj = os.path.join(tmp, name + ".s"), os.path.join(tmp, name + ".o")
    with open(src, "w") as f:
        f.write("\n".join(lines) + "\n")
    subprocess.run(["clang", "-arch", "x86_64", "-c", src, "-o", obj], check=True)
    with open(obj, "rb") as f:
        o = f.read()
    sections, off = {}, 32
    for _ in range(struct.unpack_from("<I", o, 16)[0]):
        cmd, length = struct.unpack_from("<II", o, off)
        if cmd == 0x19:
            for j in range(struct.unpack_from("<I", o, off + 64)[0]):
                s = off + 72 + 80 * j
                sname = o[s:s + 16].rstrip(b"\0").decode()
                size, fileoff = struct.unpack_from("<QI", o, s + 40)
                nreloc = struct.unpack_from("<I", o, s + 60)[0]
                if nreloc:
                    sys.exit("%s %s: unresolved references" % (name, sname))
                sections[sname] = o[fileoff:fileoff + size]
        off += length
    code = sections["__text"]
    ranges = []
    for p in patches:
        have = cache.read(base + p["at"], len(p["orig"]))
        if have != p["orig"]:
            sys.exit("%s %s: original mismatch at 0x%x, cache has %s" %
                     (name, p["name"], p["at"], have.hex(" ")))
        ranges.append((p["at"], p["at"] + len(p["orig"]), p, False))
    sizes = sections.get("__sizes", b"")
    for i, c in enumerate(spec["caves"]):
        start, stop = struct.unpack_from("<II", sizes, 8 * i)
        if stop > limit:
            sys.exit("%s %s: cave ends at 0x%x, __TEXT padding ends at 0x%x" % (name, c["name"], stop, limit))
        if any(cache.read(base + start, stop - start)):
            sys.exit("%s %s: cave space is not zero" % (name, c["name"]))
        ranges.append((start, stop, c, True))
    ranges.sort(key=lambda r: r[0])
    for a, b in zip(ranges, ranges[1:]):
        if b[0] < a[1]:
            sys.exit("%s: %s overlaps %s" % (name, a[2]["name"], b[2]["name"]))
    return base, code, ranges, obj


def build_table(cache, libs, tmp):
    entries, groups = [], []
    for name, spec in libs.items():
        base, code, ranges, _ = assemble(cache, name, spec, tmp)
        for start, stop, item, is_cave in ranges:
            if item["group"] not in groups:
                groups.append(item["group"])
            at = start
            while at < stop:
                index, fileoff = cache.where(base + at)
                off = fileoff & (PAGE - 1)
                length = min(stop - at, PAGE - off)
                if is_cave:
                    first, last = max(0, off - CHECK), off + length
                else:
                    first = max(0, off - max(0, CHECK - length))
                    last = max(off + length, min(PAGE, first + CHECK))
                check = cache.page(index, fileoff - off)[first:last]
                entries.append(dict(page=fileoff >> 12, file=index, off=off, checkOff=first,
                                    check=check, data=code[at:at + length],
                                    group=groups.index(item["group"]),
                                    name=name + " " + item["name"]))
                at += length
    entries.sort(key=lambda e: (e["page"], e["file"], e["off"]))
    if len(groups) > 64:
        sys.exit("more than 64 groups")
    return entries, groups


def render_standalone(sites):
    out = ["", "// Finder and Screen Sharing, in the order of kStandaloneSites in sequoia_standalone.hpp."]
    rows = []
    for s in sites:
        if s.get("orig") is None:
            rows.append("\t{%s, 0xffffffff, 0, 0, nullptr, 0, 0, nullptr}, // %s: not found" % (s["file"], s["name"]))
            continue
        for kind in ("orig", "patch"):
            data = bytes.fromhex(s[kind])
            out.append("static constexpr uint8_t kSeq%s%s[] = {" % (s["name"], kind.title()))
            out += ["\t" + " ".join("0x%02x," % b for b in data[i:i + 12]) for i in range(0, len(data), 12)]
            out.append("};")
        rows.append("\t{%s, 0x%06x, 0x%x, sizeof(kSeq%sOrig), kSeq%sOrig, 0x%x, sizeof(kSeq%sPatch), kSeq%sPatch}," % (
            s["file"], s["page"], s["start"], s["name"], s["name"], s["patchAt"], s["name"], s["name"]))
    return out + ["static constexpr StandaloneSite kStandaloneSites[] = {"] + rows + ["};"]


def render(build, entries, groups):
    chunks = len({(e["file"], e["page"] >> 4) for e in entries})
    blob = bytearray()
    rows = []
    for e in entries:
        check_pos = len(blob)
        blob += e["check"]
        data_pos = len(blob)
        blob += e["data"]
        rows.append("\t{0x%x, %d, 0x%x, 0x%x, %d, %d, %d, %d, %d}, // %s" % (
            e["page"], e["file"], e["off"], e["checkOff"], len(e["check"]), len(e["data"]),
            e["group"], check_pos, data_pos, e["name"]))
    out = ["// Generated by scripts/gen_sequoia.py for macOS %s. Do not edit." % build, "",
           "namespace sequoia_%s {" % build, "",
           "static constexpr const char *kSequoiaBuild = \"%s\";" % build,
           "static constexpr size_t kSequoiaGroupCount = %d;" % len(groups),
           "static constexpr size_t kSequoiaEntryCount = %d;" % len(entries),
           "static constexpr size_t kSequoiaChunkCount = %d;" % chunks, "",
           "static constexpr const char *kSequoiaGroups[] = {"]
    out += ["\t\"%s\"," % g for g in groups]
    out += ["};", "", "static constexpr uint8_t kSequoiaBytes[] = {"]
    for i in range(0, len(blob), 16):
        out.append("\t" + " ".join("0x%02x," % b for b in blob[i:i + 16]))
    out += ["};", "",
            "// page, file, off, checkOff, checkLen, len, group, checkPos, dataPos",
            "static constexpr SequoiaPatch kSequoiaPatches[] = {"]
    out += rows + ["};"]
    found = port(build)
    if found:
        out += render_standalone(found["standalone"])
    out += ["", "} // namespace sequoia_%s" % build, ""]
    return "\n".join(out)


def disasm(cache, name):
    os.makedirs(DISDIR, exist_ok=True)
    out = os.path.join(DISDIR, name + ".txt")
    path, base = cache.image(name)
    if not os.path.exists(out):
        if any(cache.where(base)[0] == k[0] for k in cache.live):
            print("note: dyld_info shows running patches; image may be patched", file=sys.stderr)
        tmp = "%s.%d" % (out, os.getpid())
        with open(tmp, "w") as f:
            subprocess.run(["dyld_info", "-arch", "x86_64h", "-disassemble", path], stdout=f, check=True)
        os.rename(tmp, out)
    lines = []
    with open(out, errors="replace") as f:
        for line in f:
            line = line.rstrip()
            if line.startswith("0x"):
                addr, _, rest = line.partition(" ")
                lines.append("%x  %s" % (int(addr, 16) - base, rest.strip()))
            else:
                lines.append(line)
    return lines


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "gen"
    args = sys.argv[2:]
    if cmd in ("gen", "check"):
        for build in BUILDS:
            cache = Cache(cache_path(build))
            libs = load_specs(build)
            with tempfile.TemporaryDirectory() as tmp:
                entries, groups = build_table(cache, libs, tmp)
            text = render(build, entries, groups)
            chunks = {(e["file"], e["page"] >> 4) for e in entries}
            if cmd == "check":
                with open(inc_path(build)) as f:
                    if f.read() != text:
                        sys.exit("sequoia_%s.inc is out of date" % build)
            else:
                with open(inc_path(build), "w") as f:
                    f.write(text)
            print("%s: %d entries, %d groups, %d wired 64KB chunks" % (build, len(entries), len(groups), len(chunks)))
        return
    cache = Cache()
    if cmd == "show":
        libs = load_specs()
        with tempfile.TemporaryDirectory() as tmp:
            _, _, ranges, obj = assemble(cache, args[0], libs[args[0]], tmp)
            listing = subprocess.run(["otool", "-tvj", obj], capture_output=True, text=True, check=True).stdout
            spans = [(r[0], r[1], r[2]["name"]) for r in ranges]
            k = 0
            for line in listing.splitlines():
                m = re.match(r"^([0-9a-f]{16})\s", line)
                if not m:
                    continue
                a = int(m.group(1), 16)
                while k < len(spans) and a >= spans[k][1]:
                    k += 1
                if k == len(spans):
                    break
                if a >= spans[k][0]:
                    if a == spans[k][0]:
                        print("== %s 0x%x..0x%x" % (spans[k][2], spans[k][0], spans[k][1]))
                    print(line)
        return
    base = cache.image(args[0])[1]
    if cmd == "bytes":
        print(cache.read(base + int(args[1], 16), int(args[2], 0)).hex(" "))
    elif cmd == "find":
        pat = b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)]))
                       for t in " ".join(args[1:]).split())
        data = cache.read(base, cache.text(base)[1])
        for m in list(re.finditer(pat, data, re.S))[:40]:
            print(hex(m.start()))
    elif cmd == "syms":
        for line in disasm(cache, args[0]):
            if line.endswith(":") and re.search(args[1], line):
                print(line)
    elif cmd == "dis":
        lines = disasm(cache, args[0])
        count = int(args[2]) if len(args) > 2 else 60
        before = int(args[3]) if len(args) > 3 else 0
        try:
            target = int(args[1], 16)
            hits = [next(i for i, l in enumerate(lines)
                         if re.match(r"[0-9a-f]+ ", l) and int(l.split()[0], 16) >= target)]
        except ValueError:
            hits = [i for i, l in enumerate(lines) if l.endswith(":") and args[1] in l][:3]
        for i in hits:
            symbol = next((lines[j] for j in range(i, -1, -1) if lines[j].endswith(":")), "")
            print("== in", symbol)
            print("\n".join(lines[max(0, i - before):i + count]))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
