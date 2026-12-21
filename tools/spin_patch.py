"""Stop MHFU's game thread spinning on the GE finish flag.

Right after enqueueing a frame's display list the game waits in a loop for a
byte its GE finish callback sets (EU 0x088597D8: lbu $a0, 0x2C45($v1) on
0x08A62C45; sltu; xori 1; bne back). With the GE on its own thread
(PSPRECOMP_GE_THREAD) that loop spun on the CPU for the whole list: in the PC
village profile (2026-12-21) psp_read8 + the loop were ~half the game thread.

This finds the loop by its instructions in the generated C (every release,
EBOOT code: work/<sub>/gen) and makes it wait for the GE to go idle first
(psp_ge_wait_idle: a stalled list counts as idle, and it delivers the queued
callbacks, which set the flag). Inline GE: psp_ge_wait_idle returns at once.

    python tools/spin_patch.py GEN_DIR [--revert]

Run by setup.ps1 after emit. Idempotent.
"""
import glob
import os
import re
import sys

MARK = "/* spin_patch: wait for the GE */"
# The loop body as allegrexrecomp writes it: two nops, lbu $a0 off($v1),
# sltu, xori 1, then the bne back to the body's own label.
LOOP = re.compile(
    r"(L_(?P<lab>[0-9A-F]{8}): PSP_MARK\(0x(?P=lab)u\);\n"
    r"    /\* [0-9A-F]{8}  nop \*/\n    ;\n"
    r"    /\* [0-9A-F]{8}  nop \*/\n    ;\n"
    r"    /\* [0-9A-F]{8}  lbu        \$a0, -?\d+\(\$v1\) \*/\n"
    r"    r_a0 = psp_read8\(r_v1 \+ -?\d+\);\n"
    r"    /\* [0-9A-F]{8}  sltu       \$a0, \$zero, \$a0 \*/\n"
    r"    r_a0 = psp_sltu\(r_zero, r_a0\);\n"
    r"    /\* [0-9A-F]{8}  xori       \$a0, \$a0, 0x1 \*/\n"
    r"    r_a0 = r_a0 \^ 0x1u;\n"
    r"    /\* [0-9A-F]{8}  bne        \$a0, \$zero, 0x(?P=lab) \*/\n"
    r"    \{ int _c = \(r_a0 != r_zero\);\n"
    r"    /\* [0-9A-F]{8}  nop \*/\n      ;\n)"
    r"(?P<loop>      if \(_c\) PSP_LOOP\(0x(?P=lab)u\);\n)")
PATCHED = "      if (_c) psp_ge_wait_idle(); " + MARK + "\n"
PROTO = "void psp_ge_wait_idle(void); " + MARK + "\n"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    revert = "--revert" in sys.argv
    if len(args) != 1:
        sys.exit(__doc__)
    found = 0
    for path in sorted(glob.glob(os.path.join(args[0], "*.c"))):
        with open(path, encoding="utf-8", newline="") as f:
            src = f.read()
        if "psp_read8(r_v1 +" not in src:
            continue
        new = src.replace(PATCHED, "").replace(PROTO, "")      # start from the plain C
        if not revert:
            def put(m):
                print("spin_patch: GE flag loop at %s in %s" % (m.group("lab"), os.path.basename(path)))
                return m.group(1) + PATCHED + m.group("loop")
            new, n = LOOP.subn(put, new)
            if n:
                found += n
                new = new.replace('#include "mhfu_funcs.h"\n', '#include "mhfu_funcs.h"\n' + PROTO, 1)
        if new != src:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(new)
    if not revert and found != 1:
        sys.exit("spin_patch: expected the GE flag loop once, found it %d times" % found)


if __name__ == "__main__":
    main()
