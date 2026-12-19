#!/usr/bin/env python3
"""The modes the kernel publishes and the ones the paravirtual display publishes (the macOS
path, tools/fwprep/macos.go) must be the same shape: the guest reads them the same way. This
compares them key by key, so a key or a number that is copied wrong is caught here and not on
the device."""
import io, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE) if os.path.basename(HERE) == "tools" else HERE
KERNEL = os.path.join(ROOT, "kernel", "iokit.cpp")
MACOS = os.path.join(ROOT, "tools", "fwprep", "macos.go")

def region(text, start, end):
    i = text.index(start)
    j = text.index(end, i)
    return text[i:j]

def go_block(text, name):
    """The vArray{...} of a named key."""
    i = text.index('"%s"' % name)
    j = text.index("{", i)
    depth = 0
    for k in range(j, len(text)):
        if text[k] == "{":
            depth += 1
        elif text[k] == "}":
            depth -= 1
            if depth == 0:
                return text[j:k + 1]
    raise ValueError("no end for " + name)

k = io.open(KERNEL, encoding="utf-8").read()
m = io.open(MACOS, encoding="utf-8").read()
pub = region(k, "void publish_display_modes(", "\n}\n")

g_colors = go_block(m, "ColorElements")
g_timings = go_block(m, "TimingElements")

# every key in the macOS blocks, and every key the kernel sets
g_color_keys = set(re.findall(r'"(\w+)"\s*,', g_colors))
g_timing_keys = set(re.findall(r'"(\w+)"\s*,', g_timings))
def kernel_keys(var):
    return set(m.group(1) for m in re.finditer(r'set_prop\(%s, "(\w+)"' % var, pub))
k_elem_keys = kernel_keys("elem")
k_ha = kernel_keys("ha")
k_va = kernel_keys("va")
k_all_keys = k_elem_keys | k_ha | k_va
k_color = dict((x[0], int(x[1])) for x in
               re.findall(r'set_prop\(color, "(\w+)", make_num\((\d+)', pub))

# the colour mode's numbers on the macOS side
g_color_nums = dict((a, int(b)) for a, b in
                     re.findall(r'"(\w+)",\s*vU32\((\d+)\)', g_colors))

ok = True
def same(name, a, b):
    global ok
    if a == b:
        print("  ok   %s: %s" % (name, a))
    else:
        ok = False
        print("  FAIL %s: the kernel has %s, macOS has %s" % (name, a, b))

print("== the colour mode")
same("the keys", sorted(k_color), sorted(g_color_nums))
same("the numbers", k_color, g_color_nums)

print("== the timing: every key of both")
# the macOS block has the axes' keys inside it; the kernel has them in its two axes
g_axis_keys = {"Active", "Total", "SyncRate", "PreciseSyncRate"}
g_elem_keys = {"ID", "IsPreferred", "IsVirtual", "Score", "HorizontalAttributes",
               "VerticalAttributes", "ColorModes"}
same("the element's keys", sorted(k_all_keys - g_axis_keys), sorted(g_elem_keys))
same("the axes' keys", sorted(k_all_keys & g_axis_keys), sorted(g_axis_keys))
same("all of them", sorted(k_all_keys), sorted(g_elem_keys | g_axis_keys))
same("the macOS block has the same keys", sorted(g_timing_keys), sorted(g_elem_keys | g_axis_keys))

print("== the numbers the kernel takes from the macOS path")
k_elem_nums = dict((a, int(b)) for a, b in
                    re.findall(r'set_prop\(elem, "(\w+)", make_num\((\d+)', pub))
same("the timing's ID", k_elem_nums.get("ID"), 1)
same("the timing's Score", k_elem_nums.get("Score"), 1)
k_modes = re.search(r'colors\.arr\.push_back\(make_num\((\d+)', pub).group(1)
same("the colour mode a timing names", k_modes, "1")

print("== the depth that decides the framebuffer's size")
if k_color.get("Depth") == 8 and g_color_nums.get("Depth") == 8:
    print("  ok   the depth is 8 bits a pixel")
else:
    ok = False
    print("  FAIL the depth is not 8")

sys.exit(0 if ok else 1)
