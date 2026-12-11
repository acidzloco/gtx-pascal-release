# aav_fix.py: remove dx.op.attributeAtVertex from a pixel shader by rewriting it as dx.op.loadInput,
# then assemble and sign the result with Microsoft's validator.
#
#   python -I aav_fix.py <in.dxil> <out.dxil>
#
# Why: the title's pixel shaders that read an attribute per vertex use opcode 137. LARP strips the
# Barycentrics flag so Pascal accepts the pipeline (dxil.dll itself reports "Flags declared=1075314704,
# actual=1079509008" on the original container), but GP102 has no per-vertex attribute fetch, so the first
# draw reads address 0 and the device is removed. The shader already recomputes the interpolation from
# SV_Barycentrics, so reading the (constant) input instead is the same arithmetic with every per-vertex
# term multiplied by zero.
#
# Two stages:
#   1. rewrite the calls (always): kills the fault.
#   2. flip the interpolation mode of the affected float rows from nointerpolation to linear, so those
#      attributes interpolate again instead of being flat. Tried first; if the validator refuses the result,
#      the script falls back to stage 1 so the crash fix is never lost.
#
# Exit codes: 0 ok, 1 failure (caller should use the original shader).
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DXC = os.path.join(HERE, "dxc.exe")
DXASM = os.path.join(HERE, "dxasm_noatl.exe")

# call <ty> @dx.op.attributeAtVertex.<sfx>(i32 137, i32 sig, i32 row, i8 col, i8 vertex)
CALL = re.compile(
    r"call (\S+) @dx\.op\.attributeAtVertex\.(\w+)\(i32 137, i32 (\d+), i32 (\d+), i8 (\d+), i8 (\d+)\)")
DECL = re.compile(r"^declare .*@dx\.op\.attributeAtVertex\.\w+\(.*$", re.M)
# Signature element: !{i32 id, !"NAME", i8 comp, i8 kind, !sem, i8 interp, i32 rows, i8 cols, i32 startRow, i8 startCol, tail}
ELEM = re.compile(
    r'^(!\d+ = )!\{i32 (\d+), !"([^"]+)", i8 (\d+), i8 (\d+), (!\d+), i8 (\d+), (i32 \d+), (i8 \d+), '
    r'(i32 \d+), (i8 \d+)(.*)$')
FLOAT_COMPS = {8, 9}  # min16float, float
NOINTERP, LINEAR = 1, 2


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


def rewrite(text):
    """attributeAtVertex -> loadInput; returns (text, {(sig id, column)}, count)."""
    used = set()

    def to_load(m):
        ty, sfx, sig, row, col, vertex = m.groups()
        used.add((int(sig), int(col)))
        return f"call {ty} @dx.op.loadInput.{sfx}(i32 4, i32 {sig}, i32 {row}, i8 {col}, i32 undef)"

    text, n = CALL.subn(to_load, text)
    return text, used, n


def drop_decls(text):
    """The validator refuses an unused dx.op declaration; the loadInput form of the same result type is
    added when the shader did not already have one."""
    decls = {}
    for line in DECL.findall(text):
        m = re.match(r"declare (\S+) @dx\.op\.attributeAtVertex\.(\w+)\((.*?)\)(.*)$", line.strip())
        if m:
            decls[m.group(2)] = (m.group(1), m.group(3), m.group(4))
    text = DECL.sub("", text)
    for sfx, (ret, args, attrs) in decls.items():
        if not re.search(rf"^declare .*@dx\.op\.loadInput\.{sfx}\(", text, re.M):
            text += f"declare {ret} @dx.op.loadInput.{sfx}({args.replace('i8, i8', 'i8, i32')}){attrs}\n"
    return text


def _sig_line(line):
    """(prefix, id, name, comp, kind, sem, interp, rows, cols, startRow, startCol, tail) or None."""
    m = ELEM.match(line)
    if not m:
        return None
    return (m.group(1), m.group(2), m.group(3), m.group(4), m.group(5), m.group(6), m.group(7), m.group(8),
            m.group(9), m.group(10), m.group(11), m.group(12))


def _n(field):
    return int(field.split()[-1])


def make_linear(text, used):
    """Flip the interpolation mode of every float signature element on a row that attributeAtVertex reads.
    The whole row is flipped because the validator rejects a row that carries two modes."""
    rows = set()
    for line in text.splitlines():
        f = _sig_line(line)
        if not f:
            continue
        if _n(f[3]) in FLOAT_COMPS and (_n(f[1]), _n(f[10])) in used:
            rows.add(_n(f[9]))
    # A row may only be flipped when every element in it is float: a row that also carries int/uint data has to
    # stay flat (integer interpolation is not a thing), and mixing modes inside one row is exactly what the
    # validator refuses. Drop such rows from the set instead of producing a half-flipped signature.
    all_float, seen = {}, set()
    for line in text.splitlines():
        f = _sig_line(line)
        if not f:
            continue
        row = _n(f[9])
        seen.add(row)
        all_float[row] = all_float.get(row, True) and _n(f[3]) in FLOAT_COMPS
    rows = {r for r in rows if all_float.get(r, False)}
    if not rows:
        return text, 0

    out, flipped = [], 0
    for line in text.splitlines():
        f = _sig_line(line)
        if f and _n(f[9]) in rows and _n(f[3]) in FLOAT_COMPS and _n(f[6]) == NOINTERP:
            line = (f"{f[0]}!{{i32 {f[1]}, !\"{f[2]}\", i8 {f[3]}, i8 {f[4]}, {f[5]}, i8 {LINEAR}, {f[7]}, "
                    f"{f[8]}, {f[9]}, {f[10]}{f[11]}")
            flipped += 1
        out.append(line)
    return "\n".join(out) + "\n", flipped


def assemble(ll, dst):
    # The assembler occasionally exits without a message (measured: 2 of 167 shaders in a batch, then fine when
    # re-run). A single retry keeps a transient failure from becoming a permanent .failed marker.
    why = ""
    for _ in range(2):
        r = run([DXASM, ll, dst + ".tmp"])
        if r.returncode == 0 and os.path.exists(dst + ".tmp"):
            os.replace(dst + ".tmp", dst)
            return True, ""
        why = (r.stdout + r.stderr).strip()[-300:]
        if os.path.exists(dst + ".tmp"):
            os.remove(dst + ".tmp")
    return False, why


def main(argv):
    if len(argv) != 3:
        sys.stderr.write("usage: aav_fix.py <in.dxil> <out.dxil>\n")
        return 2
    src, dst = argv[1], argv[2]
    # No cheap pre-check: the container's bitcode carries no plain ASCII (measured: zero occurrences of
    # "dx.op." or "attributeAtVertex" in a dumped PS), so the caller decides by shader id instead.
    ll = dst + ".aav.ll"
    r = run([DXC, "-dumpbin", src, "-Fc", ll])
    if r.returncode != 0 or not os.path.exists(ll):
        sys.stderr.write("dumpbin failed: " + (r.stdout + r.stderr)[-400:] + "\n")
        return 1
    text = open(ll, encoding="utf-8", errors="replace").read()

    text, used, n = rewrite(text)
    if not n:
        os.remove(ll)
        sys.stderr.write("attributeAtVertex present but no call matched\n")
        return 1
    text = drop_decls(text)

    smooth, flipped = make_linear(text, used)
    ll2 = dst + ".linear.ll"
    open(ll2, "w", encoding="utf-8", newline="").write(smooth)
    ok, why = assemble(ll2, dst) if flipped else (False, "no float rows to flip")
    if ok:
        os.remove(ll)
        os.remove(ll2)
        sys.stderr.write(f"aav: {n} calls, {flipped} rows linear\n")
        return 0

    open(ll, "w", encoding="utf-8", newline="").write(text)
    ok, why2 = assemble(ll, dst)
    for p in (ll, ll2):
        if os.path.exists(p):
            os.remove(p)
    if not ok:
        sys.stderr.write(f"assemble failed (linear: {why}; flat: {why2})\n")
        return 1
    sys.stderr.write(f"aav: {n} calls, flat fallback ({why[:120]})\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
