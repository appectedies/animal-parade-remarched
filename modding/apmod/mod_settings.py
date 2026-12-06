"""Mod settings: options a mod declares in its mod.json ("settings") that players change in the
port's Mods tab (or by editing the mod's settings.json). The native port's runtime does the same
(nWiiRuntime src/core/mod_settings.cpp): keep the two in step.

mod.json:
  "settings": [
    {"id": "price", "label": "Seed price", "type": "int", "default": 1, "min": 1, "max": 999,
     "description": "What a bag of Turnip Seeds costs."},
    {"id": "message", "label": "Say so in the description", "type": "bool", "default": true},
    {"id": "size", "label": "Size", "type": "float", "default": 1.0, "min": 0.5, "max": 2.0, "step": 0.05},
    {"id": "who", "label": "Who", "type": "choice", "default": "owen",
     "options": [{"value": "owen", "label": "Owen"}, {"value": "luna", "label": "Luna"}]}
  ]

Anywhere else in the mod.json:
  {"$setting": "price"}          the setting's value (a number, true/false or the choice's value)
  "only ${price}G!"              the value written into text
  {"$if": "message", ...}        this object only when the setting is on (removed from its list or
                                 its parent otherwise); also {"$if": {"setting": "who", "is": "luna"}}
                                 with "is", "not", "in" (a list), "<", "<=", ">", ">="

The player's choices: <mod folder>/settings.json, {"price": 25, ...}; a setting not in it (or not
valid) has its default. The mod's own files never change, so updating a mod keeps the choices.
"""
import json
import re
from pathlib import Path

TYPES = ("bool", "int", "float", "choice")
_REMOVE = object()
_REF = re.compile(r"\$\{([A-Za-z0-9_.-]+)\}")


def declared(doc):
    """The mod's settings declarations that are usable (a list of dicts with an id and a type)."""
    out = []
    for s in doc.get("settings", []) if isinstance(doc.get("settings"), list) else []:
        if isinstance(s, dict) and isinstance(s.get("id"), str) and s.get("type") in TYPES:
            out.append(s)
    return out


def option_values(s):
    return [o.get("value") if isinstance(o, dict) else o for o in s.get("options", [])]


def default_of(s):
    t, d = s["type"], s.get("default")
    if t == "bool":
        return bool(d) if isinstance(d, bool) else False
    if t == "choice":
        vals = option_values(s)
        return d if d in vals else (vals[0] if vals else None)
    lo, hi = s.get("min"), s.get("max")
    if not isinstance(d, (int, float)) or isinstance(d, bool):
        d = lo if isinstance(lo, (int, float)) else 0
    return valid(s, d)


def valid(s, v):
    """v as a value of setting s, or None when it can't be one (clamped to min/max)."""
    t = s["type"]
    if t == "bool":
        return v if isinstance(v, bool) else None
    if t == "choice":
        return v if v in option_values(s) else None
    if not isinstance(v, (int, float)) or isinstance(v, bool):
        return None
    if t == "int":
        if v != int(v):
            return None
        v = int(v)
    else:
        v = float(v)
    lo, hi = s.get("min"), s.get("max")
    if isinstance(lo, (int, float)) and v < lo:
        v = type(v)(lo)
    if isinstance(hi, (int, float)) and v > hi:
        v = type(v)(hi)
    return v


def values(doc, stored):
    """Every declared setting's value: the stored one when valid, else the default."""
    out = {}
    for s in declared(doc):
        v = valid(s, stored.get(s["id"])) if isinstance(stored, dict) and s["id"] in stored else None
        out[s["id"]] = default_of(s) if v is None else v
    return out


def load_stored(mod_dir):
    try:
        with open(Path(mod_dir) / "settings.json", encoding="utf-8") as f:
            v = json.load(f)
        return v if isinstance(v, dict) else {}
    except (OSError, ValueError):
        return {}


def save_stored(mod_dir, stored):
    p = Path(mod_dir) / "settings.json"
    tmp = p.with_suffix(".json.tmp")
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(stored, f, ensure_ascii=False, indent=1)
        f.write("\n")
    tmp.replace(p)


def text_of(v):
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, float):
        return f"{v:g}"
    return str(v)


def _cond(c, vals, errors):
    if isinstance(c, str):
        if c not in vals:
            errors.append(f'"$if": no setting "{c}"')
            return False
        return bool(vals[c])
    if not isinstance(c, dict) or c.get("setting") not in vals:
        errors.append(f'"$if": {json.dumps(c)} names no setting')
        return False
    v = vals[c["setting"]]
    num = isinstance(v, (int, float)) and not isinstance(v, bool)
    for op, want in c.items():
        if op == "setting":
            continue
        if op == "is":
            ok = v == want
        elif op == "not":
            ok = v != want
        elif op == "in":
            ok = isinstance(want, list) and v in want
        elif op in ("<", "<=", ">", ">=") and num and isinstance(want, (int, float)):
            ok = {"<": v < want, "<=": v <= want, ">": v > want, ">=": v >= want}[op]
        else:
            errors.append(f'"$if": unknown test "{op}"')
            ok = False
        if not ok:
            return False
    return True


def _resolve(node, vals, errors):
    if isinstance(node, dict):
        if set(node) == {"$setting"}:
            k = node["$setting"]
            if k not in vals:
                errors.append(f'"$setting": no setting "{k}"')
                return None
            return vals[k]
        if "$if" in node and not _cond(node["$if"], vals, errors):
            return _REMOVE
        out = {}
        for k, v in node.items():
            if k == "$if":
                continue
            r = _resolve(v, vals, errors)
            if r is not _REMOVE:
                out[k] = r
        return out
    if isinstance(node, list):
        return [r for r in (_resolve(v, vals, errors) for v in node) if r is not _REMOVE]
    if isinstance(node, str) and "${" in node:
        def sub(m):
            if m.group(1) in vals:
                return text_of(vals[m.group(1)])
            errors.append(f'"${{{m.group(1)}}}": no setting of that name')
            return m.group(0)
        return _REF.sub(sub, node)
    return node


def apply(doc, mod_dir, errors=None):
    """The mod.json with its settings applied (values from the mod folder's settings.json). The
    "settings" declarations themselves are kept as written; "resolved_settings" holds the values."""
    errors = [] if errors is None else errors
    decl = declared(doc)
    if not decl:
        return doc
    vals = values(doc, load_stored(mod_dir))
    out = {}
    for k, v in doc.items():
        if k == "settings":
            out[k] = v
            continue
        r = _resolve(v, vals, errors)
        if r is not _REMOVE:
            out[k] = r
    out["resolved_settings"] = vals
    return out
