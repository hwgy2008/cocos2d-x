"""Summarizes golden runs by feature: which cases cover it, and how many pass on each run.

  python acceptance.py <reference run> <name=run> [<name=run> ...] [--expected file] [--json out.json]

A screenshot case passes when it equals the reference, or when the "expected" file lists it with the reason why it has
to differ. A check of RenderRegression passes when it says so itself. Skipped cases are listed and not counted.
"""
import argparse, json, pathlib, re, sys

# (group, feature, pattern of "suite/case")
FEATURES = [
    ("UI widgets", "Button", r"\d+:Button Test/|PropertyUIButton"),
    ("UI widgets", "CheckBox", r"CheckBox Test/|PropertyUICheckBox"),
    ("UI widgets", "RadioButton", r"RadioButton Test/"),
    ("UI widgets", "Slider", r"Slider Test/|PropertyUISlider"),
    ("UI widgets", "LoadingBar", r"LoadingBar Test/|PropertyUILoadingBar"),
    ("UI widgets", "ImageView", r"ImageView Test/|PropertyUIImageView"),
    ("UI widgets", "Scale9Sprite", r"Scale9Sprite Test/|PropertySpriteSlices"),
    ("UI widgets", "Text", r"\d+:Text Test/|PropertyUIText$"),
    ("UI widgets", "TextField, EditBox, text input", r"TextField Test/|EditBox Test/|Text Input/|PropertyUITextField"),
    ("UI widgets", "TextAtlas, TextBMFont", r"TextAtlas Test/|TextBMFont Test/|PropertyUITextAtlas|PropertyUITextBMFont"),
    ("UI widgets", "RichText", r"RichText Test/|PropertyUIRichText"),
    ("UI widgets", "Layout and clipping", r"Layout Test/|PropertyLayout$|PropertyNestedClipping|Workload/UI|ClearIgnoresLeftoverScissor"),
    ("UI widgets", "ScrollView", r"ScrollView Test/|PropertyUIScrollView"),
    ("UI widgets", "ListView, PageView, TableView", r"ListView Test/|PageView Test/|TableViewTest/"),
    ("UI widgets", "TabControl, focus, added nodes", r"TabControl Test/|Focus Test/|WidgetAddNode Test/"),
    ("2D", "Sprite", r"Node: Sprite/|Zwoptex/|TexturePacker|Workload/Sprites|PropertySprite$|PropertySpriteInBatchNode|PropertySpriteInBigBatchNode|SpritesDoNotShare|PropertySpriteWithChildren"),
    ("2D", "SpritePolygon, SpriteFrameCache", r"SpritePolygon/|SpriteFrameCache/"),
    ("2D", "Label (all kinds)", r"Label - New API/|Fonts/|Workload/Labels|PropertyLabel|LabelUsesOnly|LabelGrows"),
    ("2D", "Particles", r"Node: Particles/|Workload/Particles"),
    ("2D", "ClippingNode", r"Node: Clipping/|PropertyClippingNode|NewClippingNodeTest"),
    ("2D", "DrawNode", r"Node: Draw/|PropertyDrawNode|ShapesCanBeAdded|Workload/DrawNodes"),
    ("2D", "Layers and gradients", r"Node: Layer/|PropertyLayer"),
    ("2D", "ProgressTimer", r"Actions - Progress/|PropertyProgressTimer"),
    ("2D", "MotionStreak", r"MotionStreak/"),
    ("2D", "RenderTexture and readback", r"RenderTexture/|Workload/RenderTextures|Issue16894|ReadbackSurvives|SavedFile"),
    ("2D", "Screenshots", r"Screenshots"),
    ("2D", "Tile maps (TMX and fast TMX)", r"TileMap/|Workload/TileMap|PropertyTMX|PropertyFastTMX"),
    ("2D", "Nodes, parallax, scene, menu", r"Node: Node/|Node: Parallax/|Node: Scene/|Node: Menu/|Rotate World/|Click and Move/"),
    ("2D", "Transitions", r"Transitions/"),
    ("2D", "Grid effects", r"Effects - |PageTurn3D"),
    ("2D", "Actions", r"Actions - Basic/|Actions - Ease/|ActionManager/"),
    ("3D", "Sprite3D, animation, attachments", r"Sprite3D/|PropertySprite3D|Workload/Skinned3D|SpriteZVertex|SpriteBatchNodeZVertex"),
    ("3D", "Cameras, billboards, lights", r"Camera 3D Test/|BillBoard Test/|Node: Light/|Workload/MultiCamera"),
    ("3D", "Terrain, sky box, mixed scene", r"Terrain/|Scene3D/"),
    ("3D", "Particle3D (PU)", r"Particle3D"),
    ("3D", "Physics and navigation debug drawing", r"Physics|Navigation Mesh/|Chipmunk/"),
    ("Animation", "Spine", r"Spine/"),
    ("Animation", "Cocos Studio bones", r"BonesAreDrawn"),
    ("Renderer", "Materials and custom shaders", r"Material System|Shader - |MaterialClones"),
    ("Renderer", "Textures: formats, mipmaps, sampling, async loading", r"Texture2D/|TextureCache/"),
    ("Renderer", "Render commands, batching, global Z", r"Renderer/|CommandCopies|DifferentTextures|BuffersCanBeReplaced|VerticesAreTransformed|StillTrianglesAreKept"),
    ("Renderer", "Lifetime, caches, context loss", r"CachesCanBePurged|MergedTexturesAreReleased|LifetimeStress|EverythingReturns|SpawnAndDestroy|ReleasePool"),
    ("Renderer", "Fixed bugs of earlier versions", r"Bugs/"),
    ("Others", "Everything else in the test menu", r"."),
]


def load(path):
    """Results by name. Some names occur twice in the menu; the later ones get a number."""
    results = {}
    for file in pathlib.Path(path).glob("result_*.txt"):
        for line in file.read_text(encoding="utf-8", errors="replace").splitlines():
            if match := re.match(r"ok (\d+) (.+) (\d+x\d+ [0-9a-f]{16})$", line):
                results[int(match[1])] = (match[2], match[3])
            elif match := re.match(r"(pass|fail) (\d+) ([^:]+)", line):
                results[int(match[2])] = (match[3], match[1])
            elif match := re.match(r"skip (\d+) (.+)$", line):
                results[int(match[1])] = (match[2], "skipped")
            elif match := re.match(r"begin (\d+) (.+)$", line):
                results.setdefault(int(match[1]), (match[2], "crash"))
    cases = {}
    for index in sorted(results):
        name, result = results[index]
        number = 2
        unique = name
        while unique in cases:
            unique = f"{name} #{number}"
            number += 1
        cases[unique] = result
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("reference")
    parser.add_argument("runs", nargs="+")
    parser.add_argument("--expected", help='lines of "<regular expression>\\t<reason>"')
    parser.add_argument("--json")
    args = parser.parse_args()
    reference = load(args.reference)
    expected = []
    if args.expected:
        expected = [line.split("\t", 1) for line in pathlib.Path(args.expected).read_text(encoding="utf-8").splitlines() if "\t" in line]

    def feature_of(name):
        return next(i for i, (_, _, pattern) in enumerate(FEATURES) if re.search(pattern, name))

    table, problems, skipped = [], [], []
    for run in args.runs:
        title, path = run.split("=", 1)
        counts = [[0, 0] for _ in FEATURES]
        for name, result in load(path).items():
            if result == "skipped":
                skipped.append(f"{title}: {name}")
                continue
            entry = counts[feature_of(name)]
            entry[1] += 1
            reason = next((why for pattern, why in expected if re.search(pattern, name)), None)
            good = result == "pass" or result not in ("fail", "crash") and (result == reference.get(name) or reason is not None)
            entry[0] += good
            if not good:
                problems.append(f"{title}: {name} ({result if result in ('fail', 'crash') else 'differs' if name in reference else 'no reference'})")
        table.append((title, counts))

    print("| Group | Feature | " + " | ".join(title for title, _ in table) + " |")
    print("|---|---|" + "---|" * len(table))
    for i, (group, feature, _) in enumerate(FEATURES):
        print(f"| {group} | {feature} | " + " | ".join(f"{c[i][0]}/{c[i][1]}" for _, c in table) + " |")
    print("| | Sum | " + " | ".join(f"{sum(x[0] for x in c)}/{sum(x[1] for x in c)}" for _, c in table) + " |")
    for problem in problems:
        print("NOT PASSED " + problem)
    for name in skipped:
        print("NOT RUN " + name)
    if args.json:
        data = [{"group": g, "feature": f, "runs": {title: c[i] for title, c in table}} for i, (g, f, _) in enumerate(FEATURES)]
        pathlib.Path(args.json).write_text(json.dumps(data, ensure_ascii=False, indent=1), encoding="utf-8")
    return 1 if problems else 0


sys.exit(main())
