# Third-party sources

Unmodified copies of the files `ccshader` needs. Nothing is downloaded while building.

| Library | Version | Commit | License |
|---|---|---|---|
| [glslang](https://github.com/KhronosGroup/glslang) | `vulkan-sdk-1.4.363.0` | `e1b562a8bed273a02f30b59b66a5d499793cede5` | `glslang/LICENSE.txt` |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | `vulkan-sdk-1.4.363.0` | `f11ba9f0b21ba8fc15153d50a2a1ae31ab1cf8f7` | `spirv-cross/LICENSE` |

To update: take both from the same Vulkan SDK tag, replace the files, run `ctest`, and change this table.
