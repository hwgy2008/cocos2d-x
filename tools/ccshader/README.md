# ccshader

Turns the shaders of a game into one file per platform while the game is built. It runs on the computer, never on the device.

## Writing shaders

Put `.vert` / `.frag` (or `.vsh` / `.fsh`) files into the resource folder and write them as before, with `attribute`, `varying` and `texture2D`.

- `tint.frag` uses `tint.vert`. Without one it uses the vertex shader of sprites.
- `// @vertex other.vert` names another vertex shader; separate several with `|`.
- `// @variants GRAY | SIZE=3, GRAY` also builds these combinations of macros.
- What `.material` files use is found without a comment.

- A name of the engine, like `positionTextureColor_vert` in `cocos/renderer/ccShaders.h`, works as well as a file.
- Precisions stay as written. Only `highp` looks the same with every backend: `lowp` and `mediump` may be calculated more exactly with OpenGL ES than with Vulkan. The shaders of the engine use `highp`. `cocos/renderer/ccShaders.h` says why and how to choose `mediump` instead.

Vulkan has no compiler on the device, so with it a game can only use what was found here. The other backends still compile the sources themselves; for them this tool only checks.

A mistake stops the build and is reported as `file:line: error: text`. Every shader is also checked against the rules of the target platform, so what only fails on a device is found here.

## How a game gets the result

`cocos_build_shaders()` in `CMakeLists.txt` and `shaders.gradle` in the `build.gradle` of an Android app do it in every build, the templates have both. They write `shaders-windows-vulkan.ccsl` or `shaders-android-vulkan.ccsl` next to the resources. A file of the same name in the writable folder is used first, which is how an update brings new shaders.

By hand, for example for such an update:

    ccshader build --platform android-vulkan --engine cocos/renderer/shaders/programs.txt --out shaders-android-vulkan.ccsl Resources

Add `--precision mediump` if the game was built with `CC_SHADER_PRECISION=mediump`. Otherwise programs that use a fragment shader of the engine are not found.

`cocos/renderer/shaders/programs.txt` lists the programs of the engine itself. They are compiled into the library.

## Building the tool

CMake builds it once for the computer it runs on. Gradle does not: build it as below and copy it to `prebuilt/windows-x86_64`, `prebuilt/darwin-x86_64` or `prebuilt/linux-x86_64`, or name it in the environment variable `CCSHADER`. The repository contains no built one.

    cmake -S tools/ccshader -B build/ccshader
    cmake --build build/ccshader --config Release
    ctest --test-dir build/ccshader -C Release

Everything it needs is in `third_party`. Run `ccshader --help` for its commands.

## How it is organized

| File | What it does |
|---|---|
| `Discovery` | Finds the programs of a game: pairs, comments, materials. Reads the programs of the engine and the limits their loops use |
| `Preprocessor` | Resolves conditions and macros, keeps line numbers |
| `Shader` | Reads declarations, lays out uniforms, warns about old devices |
| `GlslEmitter` | Writes GLSL 3.30, GLSL ES 1.00 / 3.00 and the input for SPIR-V. Only declarations change; Vulkan also gets what its other coordinates need |
| `Spirv` | The only file that calls glslang and SPIRV-Cross |
| `cocos/renderer/backend/shader/ShaderPackage` | The file format and how a program is found in it. The engine uses the same code |
| `cocos/renderer/backend/shader/ShaderPrecision.h` | What `CC_FRAGMENT_PRECISION` puts in front of the shaders of the engine. The engine uses the same |
| `Builder` | Platforms, cache, threads |

To add a platform, add a line to `platforms()` in `Builder.cpp`. Change `GENERATOR_VERSION` there whenever generated text changes, and `PACKAGE_VERSION` in `ShaderPackage.h` whenever the file format changes.
