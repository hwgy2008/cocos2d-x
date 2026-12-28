# Spine

The runtime for skeletons of [Spine](http://esotericsoftware.com) 3.8. Skeletons have to be exported with that version, as `.skel` or `.json`. Loading `.skel` is faster and takes less memory.

```cpp
#include <spine/spine-cocos2dx.h>

auto node = spine::SkeletonAnimation::createWithBinaryFile("hero.skel", "hero.atlas", 1);
node->setAnimation(0, "walk", true);
```

- World transforms and vertices are computed by several threads, right before the first skeleton of a frame is drawn.
- Timelines that do not change are skipped, and skeletons in the same pose are computed once.
- Adjacent slots with the same material are drawn with one command.
- Optionally, animations are cached, or the GPU computes the vertices.

`SkeletonRenderer` and `SkeletonAnimation` are the nodes. The directory `playback` computes what they draw, `v4` submits it to the engine, and everything else is spine-cpp.

The license is that of the Spine Runtimes, see the start of the source files. Every user of a product that contains them needs a license of the Spine editor.

## Modes

`PlayMode` decides how a skeleton is turned into draw commands. If a mode cannot be used, the skeleton is drawn in the one named in the last column.

| Mode | Use it for | Difference in the picture | Falls back to |
|---|---|---|---|
| `Exact` (default) | Everything | None | |
| `Cached` | Many skeletons that play whole animations | Positions differ by 0.5 pixels at most, which can be set | `Exact` |
| `GpuSkinned` | A busy processor and an idle GPU. Measure it on the device first | Rounding | `Exact` |
| `GpuInstanced` | Large crowds of the same skeleton | As with `Cached` | `Cached`, `Exact` |
| `Original` | Comparing when something looks wrong. Computes every skeleton separately on the main thread | | |

`GpuSkinned` and `GpuInstanced` cannot be used with Vulkan.

```cpp
node->setPlayMode(spine::PlayMode::Cached);                // for a node, at any time

spine::SpineConfig config;                                 // for all nodes that are created from a file
config.mode = spine::PlayMode::GpuInstanced;
config.shareData = true;                                   // required by Cached and GpuInstanced
spine::SpinePlayback::configure("monster.skel", config);

const spine::PlayStatus status = node->getPlayStatus();    // requested, active, reason
```

All reasons are described in `PlayMode.h`.

The settings can also be in a JSON file. If there is an error in it, none of it is used and `error` tells where it is.

```json
{
  "threads": 4,
  "cacheBudgetMB": 32,
  "default": {"shareData": true, "compactKeys": true},
  "skeletons": {
    "monster.skel": {"mode": "gpuInstanced"},
    "npc.skel": {"mode": "cached", "maxErrorPixels": 0.3, "bakedFile": "npc.baked"}
  }
}
```

```cpp
std::string error;
if (!spine::SpinePlayback::loadConfig("spine.json", error)) CCLOG("%s", error.c_str());
```

The names of the modes are `exact`, `cached`, `gpuSkinned`, `gpuInstanced` and `original`.

## Cache

A cache stores the vertices of an animation at many times. For a complex skeleton that is about 1 MB for every second, and preparing it costs about as much as playing the animation ten times. So it is meant for crowds, not for the hero or for animations that are played once.

- Preparing starts after an animation was played ten times in total and takes some dozens to some hundreds of frames. Until then it is drawn as `Exact`.
- All caches together take 32 MB at most, see `SpinePlayback::setCacheBudget`. An animation that needs more than a quarter of that is not cached.
- `SpinePlayback::bake` writes animations to a file, so that they do not have to be prepared at run time. Bake again after the skeleton, the atlas or the scale has changed.
- `SpinePlayback::purge` releases everything that is not in use. Call it when the system warns about low memory.
- `SpinePlayback::invalidateData` has to be called after code has changed the content of skeleton data.

## Shared skeleton data

With `shareData`, nodes that are created with the same skeleton file, atlas and scale share the data, which is loaded once. `SpinePlayback::preload` loads it in advance. Code that changes the data then affects all of these nodes.

Keyframes that are not needed are removed from shared data, which saves memory and does not change the picture. If code changes keyframes by index, set `compactKeys` to false.

## Threads

Time, events and all callbacks of animations stay on the main thread at their original moment. A node only takes part if the result is certain to be the same. `getParallelBlocker` tells why it does not:

| Reason | When | What to do |
|---|---|---|
| `PointerExposed` | `getSkeleton`, `findBone`, `findSlot` or `getAttachment` was called | Use `getBoneWorldTransform` to read positions, and `setSkin` and `setAttachment` of the node. Or see below |
| `Subclass` | The node is a subclass, such as `LuaSkeletonAnimation` | Override `usesOnlyNodeInterface` if it does not access `_skeleton`. Or see below |
| `PostUpdateListener` | A listener for after the update is set | Remove it if possible |
| `ExternalSkeleton` | It was created by `createWithSkeleton` | Cannot take part |
| `NotRunning`, `OriginalMode`, `Disabled` | It is not in the running scene, uses `Original`, or there is only one thread | |

Nodes with a pointer and subclasses can take part if `syncPose` is called whenever the skeleton is read or changed through the pointer:

```cpp
node->setParallelPolicy(spine::ParallelPolicy::Always);

node->syncPose();
node->findBone("head")->setRotation(30);
```

`SkeletonRenderer::setThreadCount` sets the number of threads including the main thread. The default is the number of cores, but 4 at most, so there are up to 3 more threads. With 1 there are none.

## What to keep in mind

- The create functions return a null pointer if a file cannot be read, and log the reason.
- Release skeleton data only after all nodes that use it have left the scene, even if they are not visible.
- If you replace `SpineExtension`, its functions are called by several threads at the same time.
- After replacing a skin, call `setSlotsToSetupPose` before the old skin is deleted.
- Nodes with a vertex effect are drawn with the original code.
- A shader that needs every slot to be drawn separately works with `PlayMode::Original` only.
- With dozens of skeletons that have just one or two slots, preparing the threads can cost more than it saves. Set the number of threads to 1 then.
- `SkeletonRenderer::setSpotCheck` compares some of the skeletons with the original code while the game runs, and reports differences.
