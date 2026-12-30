#include "Builder.h"
#include "GlslEmitter.h"
#include "ShaderPrecision.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>

namespace fs = std::filesystem;
using namespace ccshader;

namespace {

int failures = 0;
#define CHECK(condition) check((condition), #condition, __LINE__)

void check(bool condition, const char* text, int line)
{
    if (condition)
        return;
    ++failures;
    std::printf("  FAILED line %d: %s\n", line, text);
}

const char* const VERTEX = R"(attribute vec4 a_position;
attribute vec2 a_texCoord;
uniform mat4 u_MVPMatrix;
varying vec2 v_texCoord;
void main()
{
    gl_Position = u_MVPMatrix * a_position;
    v_texCoord = a_texCoord;
}
)";

struct Result
{
    bool isBuilt = false;
    PackagedProgram program;
    Diagnostics diagnostics;

    /** Whether there is an error or warning for this file, line and text. */
    bool reports(const char* file, int line, const std::string& text) const
    {
        for (const auto& item : diagnostics.list())
            if (item.file == file && item.line == line && item.text.find(text) != std::string::npos)
                return true;
        std::printf("  not reported: %s:%d %s\n", file, line, text.c_str());
        for (const auto& item : diagnostics.list())
            std::printf("    but: %s:%d %s\n", item.file.c_str(), item.line, item.text.c_str());
        return false;
    }
};

Result build(const std::string& fragment, const Macros& macros = {}, const std::string& platform = "android", const std::string& vertex = VERTEX)
{
    Result result;
    result.isBuilt = buildProgram("test", {"a.vert", vertex}, {"a.frag", fragment}, macros, platform, result.program, result.diagnostics);
    return result;
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

/** A mistake has to be reported where it is, on every platform. */
void expectError(const std::string& fragment, int line, const std::string& text)
{
    for (const auto& platform : platformNames())
    {
        const auto result = build(fragment, {}, platform);
        CHECK(!result.isBuilt);
        CHECK(result.reports("a.frag", line, text));
    }
}

void testMistakesAreReportedInTheSource()
{
    expectError("varying vec2 v_texCoord;\nuinform sampler2D u_texture;\nvoid main() { gl_FragColor = texture2D(u_texture, v_texCoord); }\n", 2, "");
    expectError("uniform vec4 u_a\n\nvoid main()\n{\n    gl_FragColor = u_a;\n}\n", 1, "expected ';'");
    expectError("uniform vec4 u_a\nuniform vec4 u_b;\nvoid main() { gl_FragColor = u_a; }\n", 1, "expected ';'");
    expectError("uniform vec4 u_a;\nvoid main()\n{\n    gl_FragColor = vec4(sin(u_a.x);\n}\n", 5, "");
    expectError("void main()\n{\n    /* two\n    lines */\n    gl_FragColor = u_missing;\n}\n", 5, "u_missing");
    expectError("void main()\n{\n    float a = vec3(1.0);\n    gl_FragColor = vec4(a);\n}\n", 3, "");
    expectError("#ifdef A\nvoid main() {}\n", 1, "#endif");
    expectError("#endif\nvoid main() {}\n", 1, "without #if");
    expectError("#include \"x\"\nvoid main() {}\n", 1, "#include");
    expectError("#error stop\nvoid main() {}\n", 1, "stop");
    expectError("uniform vec4 u_a[N];\nvoid main() {}\n", 1, "constant");
    expectError("uniform vec4 u_a;\nuniform vec4 u_a;\nvoid main() {}\n", 2, "twice");
    expectError("attribute vec4 a_b;\nvoid main() {}\n", 1, "no attributes");
    expectError("varying vec4 v_color;\nvoid main() { gl_FragColor = v_color; }\n", 1, "not set by a.vert");
    expectError("varying vec3 v_texCoord;\nvoid main() { gl_FragColor = vec4(v_texCoord, 1.0); }\n", 1, "another type");
    expectError("uniform vec3 u_MVPMatrix;\nvoid main() { gl_FragColor = vec4(u_MVPMatrix, 1.0); }\n", 1, "another type");
    expectError("void main()\n{\n    int a = 5 % 2;\n    gl_FragColor = vec4(float(a));\n}\n", 3, "operator '%'");
    expectError("void main()\n{\n    gl_FragColor = vec4(1.0);\n}}\n", 4, "closes nothing");
    expectError("void main()\n{\n    gl_FragColor = vec4(1.0);\n", 3, "not closed");
    expectError("", 0, "");
}

void testLinesSurviveMacrosAndContinuations()
{
    const auto result = build("#define LONG 1.0 + \\\n    2.0\n#if 0\nskipped\n#endif\n#define TWICE(x) (x * 2.0)\nvoid main()\n{\n    gl_FragColor = vec4(TWICE(LONG));\n    broken;\n}\n");
    CHECK(!result.isBuilt);
    CHECK(result.reports("a.frag", 10, "broken"));
}

void testConditions()
{
    const std::string source = "#if defined(A) && (A * 2 + 1 == 7 || B > 1)\nuniform vec4 u_yes;\n#elif B\nuniform vec4 u_elif;\n#else\nuniform vec4 u_else;\n#endif\nvoid main() { gl_FragColor = vec4(1.0); }\n";
    const auto first = [&source](const Macros& macros) {
        const auto result = build(source, macros);
        return result.isBuilt && result.program.uniforms.size() == 2 ? result.program.uniforms[1].name : "failed";
    };
    CHECK(first({{"A", "3"}, {"B", "0"}}) == "u_yes");
    CHECK(first({{"A", "1"}, {"B", "2"}}) == "u_yes");
    CHECK(first({{"A", "1"}, {"B", "1"}}) == "u_elif");
    CHECK(first({{"B", "0"}}) == "u_else");
    CHECK(build("#if UNKNOWN\n#endif\nvoid main() { gl_FragColor = vec4(1.0); }\n").reports("a.frag", 1, "counts as 0"));
}

void testPlatformsGetTheirLanguage()
{
    const std::string source = "#ifdef GL_ES\nprecision lowp float;\n#endif\nvarying vec2 v_texCoord;\nuniform sampler2D u_texture;\nvoid main()\n{\n    gl_FragColor = texture2D(u_texture, v_texCoord);\n}\n";
    const auto windows = build(source, {}, "windows"), android = build(source, {}, "android"), ios = build(source, {}, "ios");
    CHECK(windows.isBuilt && contains(windows.program.fragment, "#version 330") && contains(windows.program.fragment, "cc_FragColor = texture(u_texture") && !contains(windows.program.fragment, "precision"));
    CHECK(android.isBuilt && contains(android.program.fragment, "#version 100") && contains(android.program.fragment, "precision lowp float;") && contains(android.program.fragment, "gl_FragColor = texture2D("));
    CHECK(ios.isBuilt && contains(ios.program.fragment, "fragment main0_out main0(") && contains(ios.program.vertex, "out.gl_Position.z + out.gl_Position.w"));
}

/** How many values of a SPIR-V module may be calculated with less than 32 bits. */
int countRelaxed(const std::string& spirv)
{
    const auto word = [&spirv](std::size_t index) {
        uint32_t value = 0;
        for (int i = 3; i >= 0; --i)
            value = value << 8 | static_cast<unsigned char>(spirv[index * 4 + i]);
        return value;
    };
    constexpr uint32_t DECORATE = 71, MEMBER_DECORATE = 72, RELAXED_PRECISION = 0;
    int count = 0;
    // Five words of header, then instructions that start with their length and their code.
    for (std::size_t i = 5; i < spirv.size() / 4 && word(i) >> 16; i += word(i) >> 16)
    {
        const auto code = word(i) & 0xffff;
        count += (code == DECORATE && word(i + 2) == RELAXED_PRECISION) || (code == MEMBER_DECORATE && word(i + 3) == RELAXED_PRECISION);
    }
    return count;
}

/** Vulkan gets the precision the author asked for, neither more nor less. That includes the output, which only the tool declares. */
void testPrecisionIsWhatTheAuthorWrote()
{
    const std::string body = "varying vec2 v_texCoord;\nuniform sampler2D u_texture;\nuniform vec4 u_color;\nvoid main()\n{\n    gl_FragColor = texture2D(u_texture, v_texCoord) * u_color;\n}\n";
    const std::string checked = "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n";
    const auto relaxed = [&body](const std::string& precision, const std::string& platform) {
        const auto result = build(precision + body, {}, platform);
        CHECK(result.isBuilt && !result.program.fragment.empty());
        return countRelaxed(result.program.fragment);
    };
    CHECK(relaxed("precision highp float;\n", "android-vulkan") == 0);
    CHECK(relaxed(checked, "android-vulkan") == 0);
    CHECK(relaxed("precision mediump float;\n", "android-vulkan") > 0);
    CHECK(relaxed("precision lowp float;\n", "android-vulkan") > 0);
    CHECK(relaxed("", "android-vulkan") > 0); // the engine puts mediump in front of it for OpenGL ES
    CHECK(relaxed("precision lowp float;\n", "windows-vulkan") == 0);

    // A lowp shader still has a mediump output as in OpenGL ES 2.0. A single highp variable does not change the output.
    const auto output = [&body](const std::string& precision, GlslVersion version) {
        Diagnostics diagnostics;
        return emitGlsl(parseProgram({"a.vert", VERTEX}, {"a.frag", precision + body}, {}, diagnostics), Stage::FRAGMENT, version).text;
    };
    for (const auto version : {GlslVersion::GLSL_450_VULKAN_MOBILE, GlslVersion::ESSL_300})
    {
        CHECK(contains(output("precision highp float;\n", version), "out highp vec4 cc_FragColor;"));
        CHECK(contains(output("precision mediump float;\n", version), "out mediump vec4 cc_FragColor;"));
        CHECK(contains(output("precision lowp float;\n", version), "out mediump vec4 cc_FragColor;"));
        CHECK(contains(output("precision mediump float;\nuniform highp float u_time;\n", version), "out mediump vec4 cc_FragColor;"));
    }
    CHECK(contains(output("precision highp float;\n", GlslVersion::GLSL_450_VULKAN), "out vec4 cc_FragColor;"));

    // Devices without highp get what the shader has for them.
    CHECK(contains(build(checked + body, {}, "android").program.fragment, "precision mediump float;"));
}

void testUniformsHaveStd140Offsets()
{
    const auto result = build("uniform float u_a;\nuniform vec3 u_b;\nuniform float u_c;\nuniform float u_d[2];\nuniform vec2 u_e;\nuniform mat3 u_f;\nuniform float u_g;\nuniform sampler2D u_s, u_t;\nvoid main() { gl_FragColor = vec4(u_a); }\n");
    CHECK(result.isBuilt);
    const std::pair<const char*, uint32_t> expected[] = {{"u_MVPMatrix", 0}, {"u_a", 64}, {"u_b", 80}, {"u_c", 92}, {"u_d", 96}, {"u_e", 128}, {"u_f", 144}, {"u_g", 192}};
    CHECK(result.program.uniforms.size() == std::size(expected));
    for (std::size_t i = 0; i < result.program.uniforms.size() && i < std::size(expected); ++i)
        CHECK(result.program.uniforms[i].name == expected[i].first && result.program.uniforms[i].offset == expected[i].second);
    CHECK(result.program.uniformBytes == 208);
    CHECK(result.program.samplers.size() == 2 && result.program.samplers[1].name == "u_t" && result.program.samplers[1].offset == 1);
}

void testUniformOfBothStages()
{
    // Precisions differ on OpenGL ES, so the stages need different names there. The game still sees one.
    const std::string vertex = "attribute vec4 a_position;\nuniform vec4 u_shared;\nvoid main() { gl_Position = a_position + u_shared; }\n";
    const std::string fragment = "uniform vec4 u_shared;\nvoid main() { gl_FragColor = u_shared; }\n";
    const auto android = build(fragment, {}, "android", vertex), windows = build(fragment, {}, "windows", vertex);
    CHECK(android.isBuilt && android.program.uniforms.size() == 1 && android.program.uniforms[0].vertexName == "u_shared_vs" && android.program.uniforms[0].fragmentName == "u_shared");
    CHECK(contains(android.program.vertex, "a_position + u_shared_vs"));
    CHECK(windows.isBuilt && windows.program.uniforms[0].vertexName == "u_shared");
}

void testNamesThatBecameReserved()
{
    const std::string source = "uniform sampler2D texture;\nvarying vec2 v_texCoord;\nvoid main()\n{\n    vec4 sample = texture2D(texture, v_texCoord);\n    gl_FragColor = sample;\n}\n";
    for (const auto& platform : platformNames())
    {
        const auto result = build(source, {}, platform);
        CHECK(result.isBuilt && result.program.samplers.size() == 1 && result.program.samplers[0].name == "texture");
    }
}

void testWarningsForOldDevices()
{
    const auto result = build("precision highp float;\nuniform vec4 u_many[17];\nuniform float u_count;\nvoid main()\n{\n    vec4 sum = vec4(0.0);\n    for (float i = 0.0; i < u_count; i += 1.0)\n        sum += u_many[0];\n    for (int i = 0; i < 4; ++i)\n        sum += u_many[i];\n    gl_FragColor = sum;\n}\n");
    CHECK(result.isBuilt);
    CHECK(result.reports("a.frag", 0, "uses 18 uniform vectors"));
    CHECK(result.reports("a.frag", 0, "highp"));
    CHECK(result.reports("a.frag", 7, "constant limits"));
    CHECK(result.diagnostics.list().size() == 3);

    // highp is fine if the shader checks that it exists, no matter how. An unrelated condition is no check.
    const std::string rest = "\nprecision highp float;\n#endif\nvoid main() { gl_FragColor = vec4(1.0); }\n";
    for (const auto& platform : {"android", "android-vulkan"})
    {
        for (const auto& question : {"#ifdef GL_FRAGMENT_PRECISION_HIGH", "#if defined(GL_FRAGMENT_PRECISION_HIGH)", "#if defined GL_FRAGMENT_PRECISION_HIGH && 1", "#ifndef GL_FRAGMENT_PRECISION_HIGH\n#else"})
            CHECK(build(question + rest, {}, platform).diagnostics.list().empty());
        CHECK(build("#ifdef GL_ES" + rest, {}, platform).reports("a.frag", 0, "GL_FRAGMENT_PRECISION_HIGH"));
    }
}

void testPackageSurvivesDamage()
{
    Package package;
    package.platform = "android";
    package.programs.push_back(build("uniform vec4 u_a;\nvoid main() { gl_FragColor = u_a; }\n").program);
    package.programs.push_back(package.programs[0]);
    package.programs[1].name = "second";
    const auto data = serialize(package);
    Package loaded;
    std::string problem;
    CHECK(deserialize(data, loaded, problem) && serialize(loaded) == data && loaded.programs[1].fragment == package.programs[0].fragment);
    for (std::size_t i = 0; i < data.size(); ++i)
    {
        CHECK(!deserialize(std::string_view(data).substr(0, i), loaded, problem) && loaded.programs.empty());
        auto damaged = data;
        damaged[i] ^= 0x41;
        CHECK(!deserialize(damaged, loaded, problem) && !problem.empty());
        if (failures > 20)
            return;
    }
    CHECK(!deserialize(data + "x", loaded, problem));
}

void testRulesOfOpenGLES()
{
    // Desktop drivers accept this, devices do not.
    const std::string source = "uniform float u_time;\nfloat speed = u_time * 2.0;\nvoid main() { gl_FragColor = vec4(speed); }\n";
    const auto android = build(source, {}, "android");
    CHECK(!android.isBuilt && android.reports("a.frag", 2, ""));
    CHECK(build("#extension GL_OES_standard_derivatives : enable\nvarying vec2 v_texCoord;\nvoid main() { gl_FragColor = vec4(dFdx(v_texCoord.x)); }\n", {}, "android").isBuilt);
}

/** A folder that is removed again. */
class Folder
{
public:
    Folder()
    : path(fs::temp_directory_path() / "ccshader-test")
    {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Folder() { fs::remove_all(path); }
    void write(const std::string& name, const std::string& text) const
    {
        const auto file = path / fs::path(std::u8string(name.begin(), name.end()));
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    const fs::path path;
};

void testProgramsAreFound()
{
    Folder folder;
    const std::string fragment = "void main() { gl_FragColor = vec4(1.0); }\n";
    folder.write("engine/a.vert", "// license\nconst char* positionTextureColor_vert = R\"(\n" + std::string(VERTEX) + ")\";\nconst char* lit_vert = R\"(" + VERTEX + ")\";\n");
    folder.write("engine/b.frag", "const char* lit_frag = R\"(\nvoid main()\n{\n    gl_FragColor = vec4(float(MAX_SPOT_LIGHT_NUM));\n}\n)\";\n");
    folder.write("engine/programs.txt", "# comment\npositionTextureColor_vert lit_frag MAX_SPOT_LIGHT_NUM=7\n\nlit_vert lit_frag LIGHTS NORMALS # comment\n");
    folder.write("res/config.plist", "<key>cocos2d.x.3d.max_spot_light_in_shader</key>\n<integer>3</integer>\n");
    folder.write("res/a.frag", fragment);
    folder.write("res/b.frag", "// @variants FAST | SIZE=3, FAST\r\n" + fragment);
    folder.write("res/b.vert", VERTEX);
    folder.write("res/e.frag", "// @vertex lit_vert\n" + fragment);
    folder.write("res/deep/\xE6\xB0\xB4.fsh", "// @vertex ../b.vert | b.vert\n" + fragment);
    folder.write("res/c.material", "material c\n{\n    technique t\n    {\n        pass 0\n        {\n            shader\n            {\n                defines = LIGHTS 2;NAMED\n                vertexShader = b.vert\n                fragmentShader = a.frag\n            }\n        }\n    }\n}\n");
    Diagnostics diagnostics;
    EngineShaders engine;
    CHECK(engine.load(folder.path / "engine/programs.txt", "highp", diagnostics));
    const auto jobs = findJobs({folder.path / "res"}, engine, diagnostics);
    std::string names;
    for (const auto& job : jobs)
        names += job.name + "\n";
    const std::string expected = "a.frag\na.frag@b.vert+LIGHTS=2+NAMED=\nb.frag\nb.frag+FAST\nb.frag+FAST+SIZE=3\ndeep/\xE6\xB0\xB4.fsh\ne.frag\n";
    if (names != expected)
        std::printf("%s", names.c_str());
    CHECK(names == expected);
    CHECK(!diagnostics.hasErrors());

    BuildOptions options;
    options.platform = "android";
    options.cache = folder.path / "cache";
    BuildStatistics first, second, third;
    const auto one = serialize(buildPackage(jobs, options, first, diagnostics));
    const auto two = serialize(buildPackage(jobs, options, second, diagnostics));
    CHECK(first.built == 7 && first.failed == 0 && second.reused == 7 && one == two);
    folder.write("res/b.vert", std::string(VERTEX) + "\n");
    buildPackage(jobs, options, third, diagnostics);
    CHECK(third.built == 5 && third.reused == 2); // a.frag and e.frag do not use b.vert

    folder.write("res/bad.frag", "// @vertex none.vert\n// @variants A-B\n" + fragment);
    Diagnostics mistakes;
    findJobs({folder.path / "res"}, engine, mistakes);
    CHECK(mistakes.list().size() == 2 && mistakes.list()[0].line == 1 && mistakes.list()[1].line == 2);

    // The programs of the engine, for the number of lights the game asks for. Lines are those of the C++ file.
    const auto lights = findLightLimits({folder.path / "res"}, diagnostics);
    CHECK(lights == (LightLimits{1, 1, 3}));
    const auto lit = engine.jobs(lights, true), all = engine.jobs({}, false);
    CHECK(lit.size() == 1 && lit[0].name == "lit_frag@lit_vert+MAX_DIRECTIONAL_LIGHT_NUM+MAX_POINT_LIGHT_NUM+MAX_SPOT_LIGHT_NUM=3+NORMALS");
    CHECK(all.size() == 2 && all[1].name == "lit_frag@positionTextureColor_vert+MAX_SPOT_LIGHT_NUM=7");
    std::string text;
    CHECK(readSource(lit[0].vertex, text) && std::count(text.begin(), text.begin() + text.find("a_position"), '\n') == 12);
    BuildStatistics fourth;
    CHECK(buildPackage(all, options, fourth, diagnostics).programs.size() == 2 && !diagnostics.hasErrors());
}

/** The compiler puts CC_FRAGMENT_PRECISION in front of a shader. The tool only reads the file, but has to get the same text. */
void testEngineShadersHaveTheChosenPrecision()
{
    Folder folder;
    const std::string body = "\nuniform vec4 u_color;\nvoid main()\n{\n    gl_FragColor = u_color * 0.5;\n}\n", license(20, '\n');
    const std::string fixed = "\n#ifdef GL_ES\nprecision highp float;\n#endif" + body;
    folder.write("a.vert", license + "const char* positionTextureColor_vert = R\"(" + VERTEX + ")\";\n");
    folder.write("b.frag", license + "const char* chosen_frag = CC_FRAGMENT_PRECISION R\"(" + body + ")\";\n\nconst char* fixed_frag = R\"(" + fixed + ")\";\n");
    folder.write("programs.txt", "positionTextureColor_vert chosen_frag\npositionTextureColor_vert fixed_frag\n");
    CHECK(precisionNames().size() == 2 && precisionNames().front() == "highp");
    for (const auto& precision : precisionNames())
    {
        const bool isHighp = precision == "highp";
        Diagnostics diagnostics;
        BuildStatistics statistics;
        EngineShaders engine;
        CHECK(engine.load(folder.path / "programs.txt", precision, diagnostics));
        const auto jobs = engine.jobs({}, false);
        const auto programs = buildPackage(jobs, {"android-vulkan", {}}, statistics, diagnostics).programs;
        CHECK(programs.size() == 2 && !diagnostics.hasErrors());
        if (programs.size() != 2)
            continue;
        CHECK((countRelaxed(programs[0].fragment) == 0) == isHighp);
        CHECK(countRelaxed(programs[1].fragment) == 0);
        CHECK(programs[0].key == makeProgramKey(VERTEX, (isHighp ? CC_PRECISION_STATEMENT("highp") : CC_PRECISION_STATEMENT("mediump")) + body));
        CHECK(programs[1].key == makeProgramKey(VERTEX, fixed));

        // Messages still name the line of the C++ file.
        std::string text;
        CHECK(readSource(jobs[0].fragment, text) && std::count(text.begin(), text.begin() + text.find("u_color"), '\n') == 21);
        CHECK(readSource(jobs[1].fragment, text) && std::count(text.begin(), text.begin() + text.find("precision"), '\n') == 30);
    }
}

/** The game asks for a program with the text it has in memory, which does not have to look like the file. */
void testKeysOnlyDependOnTheMeaning()
{
    const std::string source = "#define A 1\n#define B 2\n#ifdef GL_ES\nprecision mediump float;\n#endif\nuniform vec4 u_a; // comment\nvoid main() { gl_FragColor = u_a; }\n";
    const auto key = [](const std::string& fragment) { return makeProgramKey(VERTEX, fragment); };
    const auto isSame = [&](const std::string& other) { return key(source) == key(other); };
    CHECK(isSame("\xEF\xBB\xBF\r\n#define B 2 \r\n\r\n#define  A 1\r\n#ifdef GL_ES\r\nprecision   mediump float;\r\n#endif\r\nuniform vec4 u_a;\r\nvoid main()\r\n{ gl_FragColor /* two\r\n lines */ = u_a; }"));
    CHECK(!isSame("#define A 2\n#define B 1\n" + source.substr(source.find("#ifdef"))));
    CHECK(!isSame(source + "// A\n#define C\n"));
    CHECK(!(makeProgramKey(source, VERTEX) == makeProgramKey(VERTEX, source)));
    CHECK(normalizeSource("a\nb\n#if 1\nc\n#endif\nd") == "a b\n#if 1\nc\n#endif\nd");
    CHECK(normalizeSource("a /* open") == "a" && normalizeSource("// only") == "" && normalizeSource("a//b\nc") == "a c" && normalizeSource("a/ /b") == "a/ /b");
    // What the tool puts in front of a file is what the engine puts there.
    const auto program = build("void main() { gl_FragColor = vec4(float(A + B)); }\n", {{"B", "2"}, {"A", "1"}}).program;
    CHECK(program.key == makeProgramKey("\n#define A 1 \n\n#define B 2 \n" + std::string(VERTEX), "\n#define A 1 \n\n#define B 2 \nvoid main() { gl_FragColor = vec4(float(A + B)); }\n"));
}

void testVulkanMakesUpForItsDifferences()
{
    const auto words = [](const std::string& code) { return code.size() > 20 && code.size() % 4 == 0 && code.compare(0, 4, "\x03\x02\x23\x07") == 0; };
    for (const std::string platform : {"windows-vulkan", "android-vulkan"})
    {
        const auto plain = build("uniform sampler2D u_texture;\nvarying vec2 v_texCoord;\nvoid main() { gl_FragColor = texture2D(u_texture, v_texCoord); }\n", {}, platform);
        CHECK(plain.isBuilt && words(plain.program.vertex) && words(plain.program.fragment) && !plain.program.dependsOnFlip);
        const auto flipped = build("varying vec2 v_texCoord;\nvoid main() { if (gl_PointCoord.x > 2.0) return; gl_FragColor = vec4(gl_FragCoord.xy, dFdy(v_texCoord)); }\n", {}, platform);
        CHECK(flipped.isBuilt && flipped.program.dependsOnFlip == 1);
    }
    Diagnostics diagnostics;
    const auto parsed = parseProgram({"a.vert", VERTEX}, {"a.frag", "void main() { gl_FragColor = gl_FragCoord; }\n"}, {}, diagnostics);
    const auto vertex = emitGlsl(parsed, Stage::VERTEX, GlslVersion::GLSL_450_VULKAN).text, fragment = emitGlsl(parsed, Stage::FRAGMENT, GlslVersion::GLSL_450_VULKAN).text;
    CHECK(contains(vertex, "void cc_main()") && contains(vertex, "if (cc_ConvertsDepth) gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5") && contains(vertex, "if (cc_DrawsPoints) gl_PointSize = 1.0"));
    CHECK(contains(fragment, "cc_FragColor = cc_FragCoord") && contains(fragment, "gl_FragCoord.y * cc_Flip.x + cc_Flip.y") && !contains(fragment, "gl_Position"));
    const auto sized = parseProgram({"a.vert", "attribute vec4 a_position;\nvoid main() { gl_Position = a_position; gl_PointSize = 4.0; }\n"}, {"a.frag", "void main() { gl_FragColor = vec4(1.0); }\n"}, {}, diagnostics);
    CHECK(!contains(emitGlsl(sized, Stage::VERTEX, GlslVersion::GLSL_450_VULKAN).text, "cc_DrawsPoints"));
}

void testUnusedDeclarationsAreMarked()
{
    const std::string vertex = "attribute vec4 a_position;\nattribute vec4 a_unused;\nuniform vec4 u_unused;\nvoid main() { gl_Position = a_position; }\n";
    const auto result = build("void main() { gl_FragColor = vec4(1.0); }\n", {}, "windows-vulkan", vertex);
    CHECK(result.isBuilt && result.program.attributes.size() == 2 && result.program.attributes[0].isUsed && !result.program.attributes[1].isUsed);
    CHECK(result.program.uniforms.size() == 1 && result.program.uniforms[0].vertexName.empty() && result.program.uniforms[0].fragmentName.empty());
}

}

int main()
{
    const std::pair<const char*, std::function<void()>> TESTS[] = {
        {"mistakes are reported in the source", testMistakesAreReportedInTheSource},
        {"lines survive macros and continuations", testLinesSurviveMacrosAndContinuations},
        {"conditions", testConditions},
        {"platforms get their language", testPlatformsGetTheirLanguage},
        {"precision is what the author wrote", testPrecisionIsWhatTheAuthorWrote},
        {"uniforms have std140 offsets", testUniformsHaveStd140Offsets},
        {"uniform of both stages", testUniformOfBothStages},
        {"names that became reserved", testNamesThatBecameReserved},
        {"warnings for old devices", testWarningsForOldDevices},
        {"rules of OpenGL ES", testRulesOfOpenGLES},
        {"package survives damage", testPackageSurvivesDamage},
        {"programs are found", testProgramsAreFound},
        {"engine shaders have the chosen precision", testEngineShadersHaveTheChosenPrecision},
        {"keys only depend on the meaning", testKeysOnlyDependOnTheMeaning},
        {"Vulkan makes up for its differences", testVulkanMakesUpForItsDifferences},
        {"unused declarations are marked", testUnusedDeclarationsAreMarked}};
    for (const auto& [name, test] : TESTS)
    {
        const int before = failures;
        test();
        std::printf("%s %s\n", failures == before ? "passed" : "FAILED", name);
    }
    std::printf("%d checks failed\n", failures);
    return failures ? 1 : 0;
}
