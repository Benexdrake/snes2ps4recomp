"""create-gp4 writes a fixed <rootdir>; rebuild it from the listed files."""
import re, sys
p = sys.argv[1]
s = open(p, encoding="utf-8-sig").read()
tree = {}
for path in re.findall(r'targ_path="([^"]+)"', s):
    node = tree
    for part in path.split("/")[:-1]:
        node = node.setdefault(part, {})
def xml(node, depth):
    out = ""
    for name, sub in node.items():
        pad = "\t" * depth
        out += (f'{pad}<dir targ_name="{name}">\n{xml(sub, depth + 1)}{pad}</dir>\n' if sub
                else f'{pad}<dir targ_name="{name}" />\n')
    return out
s = re.sub(r"<rootdir>.*</rootdir>", lambda m: "<rootdir>\n" + xml(tree, 2) + "\t</rootdir>", s, flags=re.S)
open(p, "w", encoding="utf-8").write(s)
