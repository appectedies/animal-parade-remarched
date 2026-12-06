"""Make the Tree of Tranquility flower and herb field models for Animal Parade, from your own
Tree of Tranquility export (the files it writes contain game assets, so they aren't shipped with
the mod):

    python3 mods/tot-flowers/make_tot_flowers.py [TOT_MODELS]

TOT_MODELS is the folder of your Tree of Tranquility model export (the one holding CRP/). Writes, next to this script, one .glb and one .png per Animal Parade growth stage.

Both games use the same units, the same internal names (CRP_PINKCAT, CRP_RABE...) and the same
layout per stage: one mesh, one cut-out material, one texture. Tree of Tranquility has four growth
models per flower or herb and Animal Parade three, so its first one (the sprout) is skipped (see
CROPS). The exported mesh object is named "000_...", which the importer matches to mesh 0; textures
go in at ToT's 128x128 (Animal Parade's are 64x64).
"""
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

# crop (internal name in both games) -> (Animal Parade archive, its three growth models). Tree of
# Tranquility has four (CRP_<NAME>1-4); its first, the sprout, is skipped, so 2-4 map onto these.
CROPS = {
    "PINKCAT": ("spring", [160, 161, 162]),    # pink cat
    "RABE": ("spring", [151, 152, 153]),       # lavender
    "BEGONIA": ("summer", [184, 185, 186]),
    "ASAGAO": ("summer", [178, 179, 180]),     # morning glory
    "HERBB": ("summer", [139, 140, 141]),      # blue herb
    "HERBG": ("summer", [136, 137, 138]),      # green herb
    "COSMOS": ("automn", [172, 173, 174]),
    "BARA": ("automn", [181, 182, 183]),       # rose
    "HERBP": ("automn", [130, 131, 132]),      # purple herb
    "HERBR": ("automn", [133, 134, 135]),      # red herb
    "GRINRIN": ("winter", [196, 197, 198]),    # bellflower
    "SDROP": ("winter", [193, 194, 195]),      # snowdrop
    "HERBY": ("winter", [142, 143, 144]),      # yellow herb
}


def glb_image(data):
    """The first embedded image of a .glb, as PNG bytes."""
    jl = struct.unpack_from("<I", data, 12)[0]
    doc = json.loads(data[20:20 + jl])
    view = doc["bufferViews"][doc["images"][0]["bufferView"]]
    start = 20 + jl + 8 + view.get("byteOffset", 0)
    return data[start:start + view["byteLength"]]


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    src = Path(sys.argv[1])
    if not (src / "CRP").is_dir():
        sys.exit(f"no CRP folder in {src}\n\n{__doc__}")
    mod = {
        "name": "Tree of Tranquility flowers",
        "description": "Personal mod: flower and herb field models from Tree of Tranquility (growth "
                       "stages 2-4, 128x128 textures) in place of Animal Parade's simpler ones: "
                       + ", ".join(CROPS) + ". Run make_tot_flowers.py first.",
        "crop_models": {},
    }
    for name, (archive, numbers) in CROPS.items():
        for stage, number in enumerate(numbers, 2):
            data = (src / "CRP" / f"CRP_{name}{stage}.glb").read_bytes()
            stem = f"{name.lower()}_{number}"
            (HERE / f"{stem}.glb").write_bytes(data)
            (HERE / f"{stem}.png").write_bytes(glb_image(data))
            # texture by slot: some originals carry another crop's texture name (139: T_CRP139_HERBG)
            mod["crop_models"][str(number)] = {"archive": archive, "model": f"{stem}.glb",
                                               "textures": {"0": f"{stem}.png"}}
        print(f"{name}: CRP{numbers[0]}-{numbers[-1]} ({archive}) <- CRP_{name}2-4")
    (HERE / "mod.json").write_text(json.dumps(mod, indent=1) + "\n")
    print("wrote mod.json")


if __name__ == "__main__":
    main()
