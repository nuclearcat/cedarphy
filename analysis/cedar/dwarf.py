"""Minimal DWARF reader built on 'readelf --debug-dump=info' text output.

Enough for the DWARF 2-4 that GCC 5 emitted for libphy: functions with
parameters and locals, global variables, structs, enums and typedefs.
Works on the linked reference ELF, where relocations are already applied.
"""

import re

from . import env

_DIE = re.compile(r"^ <(\d+)><([0-9a-f]+)>: Abbrev Number: (\d+)(?: \((DW_TAG_\w+)\))?")
_ATTR = re.compile(r"^\s+<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s?(.*)$")
_INDIRECT = re.compile(r"^\(indirect (?:line )?string, offset: 0x[0-9a-f]+\):\s?(.*)$")


class Die:
    __slots__ = ("offset", "tag", "attrs", "children", "parent")

    def __init__(self, offset, tag, parent):
        self.offset, self.tag, self.parent = offset, tag, parent
        self.attrs, self.children = {}, []

    def get(self, name, default=None):
        return self.attrs.get("DW_AT_" + name, default)

    @property
    def name(self):
        return self.get("name")

    def ref(self, name):
        v = self.get(name)
        if v and v.startswith("<0x"):
            return int(v[3:-1], 16)
        return None

    def num(self, name, default=None):
        v = self.get(name)
        if v is None:
            return default
        try:
            return int(v.split()[0], 0)
        except ValueError:
            return default


class Dwarf:
    def __init__(self, target, elf):
        self.by_offset = {}
        self.units = []
        text = env.run(target, "readelf", "--debug-dump=info", elf)
        stack = []
        cur = None
        for line in text.splitlines():
            m = _DIE.match(line)
            if m:
                depth, off, abbrev, tag = int(m.group(1)), int(m.group(2), 16), int(m.group(3)), m.group(4)
                if abbrev == 0 or tag is None:
                    cur = None
                    continue
                del stack[depth:]
                parent = stack[-1] if stack else None
                cur = Die(off, tag[len("DW_TAG_"):], parent)
                self.by_offset[off] = cur
                if parent is not None:
                    parent.children.append(cur)
                else:
                    self.units.append(cur)
                stack.append(cur)
                continue
            m = _ATTR.match(line)
            if m and cur is not None:
                val = m.group(2).strip()
                im = _INDIRECT.match(val)
                if im:
                    val = im.group(1).strip()
                cur.attrs[m.group(1)] = val

    # -- types ---------------------------------------------------------

    def type_die(self, die):
        off = die.ref("type")
        return self.by_offset.get(off) if off is not None else None

    def origin(self, die):
        """Follow abstract_origin / specification to the defining entry."""
        seen = 0
        while seen < 8:
            off = die.ref("abstract_origin")
            if off is None:
                off = die.ref("specification")
            if off is None or off not in self.by_offset:
                break
            die = self.by_offset[off]
            seen += 1
        return die

    def type_str(self, die, decl=""):
        """C spelling of the type of 'die' applied to declarator 'decl'."""
        return self._ty(self.type_die(die), decl)

    def _ty(self, t, decl):
        def join(base):
            return f"{base} {decl}".strip() if decl else base

        if t is None:
            return join("void")
        tag = t.tag
        if tag in ("base_type", "typedef"):
            return join(t.name)
        if tag in ("structure_type", "union_type", "enumeration_type"):
            kw = {"structure_type": "struct", "union_type": "union", "enumeration_type": "enum"}[tag]
            return join(f"{kw} {t.name}" if t.name else f"{kw} <anon@{t.offset:x}>")
        if tag == "pointer_type":
            inner = self.type_die(t)
            if inner is not None and inner.tag in ("subroutine_type", "array_type"):
                return self._ty(inner, f"(*{decl})")
            return self._ty(inner, f"*{decl}")
        if tag in ("const_type", "volatile_type"):
            q = "const" if tag == "const_type" else "volatile"
            inner = self.type_die(t)
            if inner is not None and inner.tag == "pointer_type":
                return self._ty(inner, f"{q} {decl}".strip())
            return f"{q} " + self._ty(inner, decl)
        if tag == "array_type":
            dims = ""
            for c in t.children:
                if c.tag == "subrange_type":
                    ub = c.num("upper_bound")
                    dims += f"[{ub + 1}]" if ub is not None else "[]"
            return self._ty(self.type_die(t), f"{decl}{dims}")
        if tag == "subroutine_type":
            params = [self.type_str(c) for c in t.children if c.tag == "formal_parameter"]
            if not params:
                params = ["void"] if t.get("prototyped") else []
            return self._ty(self.type_die(t), f"{decl}({', '.join(params)})")
        return join(f"<{tag}>")

    def type_size(self, t):
        while t is not None:
            n = t.num("byte_size")
            if n is not None:
                return n
            if t.tag == "pointer_type":
                return 4
            if t.tag == "array_type":
                count = 1
                for c in t.children:
                    if c.tag == "subrange_type":
                        count *= (c.num("upper_bound", -1) + 1)
                inner = self.type_size(self.type_die(t))
                return None if inner is None else inner * count
            t = self.type_die(t)
        return None

    # -- queries -------------------------------------------------------

    def unit_name(self, die):
        while die.parent is not None:
            die = die.parent
        return die.name

    def functions(self):
        """Concrete (has code) subprograms."""
        out = []
        for unit in self.units:
            for d in unit.children:
                if d.tag != "subprogram" or d.get("low_pc") is None:
                    continue
                o = self.origin(d)
                # Parameters and locals: names live on the abstract entry
                # when the function was cloned or partially inlined.
                src = d if any(c.name for c in d.children if c.tag == "formal_parameter") else o
                params = [(self.origin(c).name, self.type_str(self.origin(c)))
                          for c in src.children if c.tag == "formal_parameter"]
                local = []

                def walk(node):
                    for c in node.children:
                        if c.tag == "variable":
                            oc = self.origin(c)
                            if oc.name:
                                local.append((oc.name, self.type_str(oc), bool(oc.get("location") and "DW_OP_addr" in oc.get("location"))))
                        elif c.tag in ("lexical_block", "inlined_subroutine"):
                            walk(c)

                walk(d)
                inlined = []

                def walk_inl(node):
                    for c in node.children:
                        if c.tag == "inlined_subroutine":
                            inlined.append(self.origin(c).name)
                        if c.tag in ("lexical_block", "inlined_subroutine"):
                            walk_inl(c)

                walk_inl(d)
                out.append({
                    "name": o.name,
                    "unit": unit.name,
                    "line": o.num("decl_line"),
                    "addr": d.num("low_pc"),
                    "size": d.num("high_pc"),
                    "external": bool(o.get("external")),
                    "prototyped": bool(o.get("prototyped")),
                    "ret": self.type_str(o),
                    "params": params,
                    "locals": local,
                    "inlined": sorted(set(n for n in inlined if n)),
                })
        return out

    def globals(self):
        out = {}
        for unit in self.units:
            for d in unit.children:
                if d.tag != "variable":
                    continue
                loc = d.get("location") or ""
                m = re.search(r"DW_OP_addr: ([0-9a-f]+)", loc)
                if not m:
                    continue
                o = self.origin(d)
                if not o.name:
                    continue
                out[o.name] = {
                    "name": o.name,
                    "unit": unit.name,
                    "line": o.num("decl_line"),
                    "addr": int(m.group(1), 16),
                    "decl": self.type_str(o, o.name),
                    "size": self.type_size(self.type_die(o)),
                    "external": bool(o.get("external")),
                }
        return sorted(out.values(), key=lambda g: g["addr"])

    def named_types(self):
        """Structs, unions, enums and typedefs, deduplicated across units."""
        structs, enums, typedefs = {}, {}, {}
        for d in self.by_offset.values():
            if d.parent is None or d.parent.tag != "compile_unit":
                continue
            if d.tag in ("structure_type", "union_type") and d.name and not d.get("declaration"):
                members = []
                for c in d.children:
                    if c.tag == "member":
                        members.append({
                            "name": c.name,
                            "offset": c.num("data_member_location", 0),
                            "size": self.type_size(self.type_die(c)),
                            "decl": self.type_str(c, c.name or ""),
                        })
                structs.setdefault(d.name, {
                    "kind": "struct" if d.tag == "structure_type" else "union",
                    "name": d.name, "size": d.num("byte_size"), "members": members,
                })
            elif d.tag == "typedef" and d.name:
                target = self.type_die(d)
                entry = {"name": d.name, "decl": self.type_str(d, d.name)}
                if target is not None and target.tag == "enumeration_type":
                    entry["enum"] = [(c.name, c.num("const_value")) for c in target.children if c.tag == "enumerator"]
                typedefs.setdefault(d.name, entry)
            elif d.tag == "enumeration_type" and d.name:
                enums.setdefault(d.name, [(c.name, c.num("const_value")) for c in d.children if c.tag == "enumerator"])
        return structs, enums, typedefs
