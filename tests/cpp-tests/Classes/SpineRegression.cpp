/****************************************************************************
 Copyright (c) 2018-2019 Xiamen Yaji Software Co., Ltd.

 http://www.cocos2d-x.org

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 ****************************************************************************/

#include "SpineRegression.h"

#include <spine/SkeletonBounds.h>
#include <spine/spine-cocos2dx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

using namespace spine;
using cocos2d::StringUtils::format;

namespace {

/** Creates attachments without looking for their images. */
class AttachmentsWithoutImages : public AttachmentLoader
{
public:
    bool hasRegions = true;

    RegionAttachment* newRegionAttachment(Skin&, const String& name, const String&) override { return hasRegions ? new (__FILE__, __LINE__) RegionAttachment(name) : nullptr; }
    MeshAttachment* newMeshAttachment(Skin&, const String& name, const String&) override { return new (__FILE__, __LINE__) MeshAttachment(name); }
    BoundingBoxAttachment* newBoundingBoxAttachment(Skin&, const String& name) override { return new (__FILE__, __LINE__) BoundingBoxAttachment(name); }
    PathAttachment* newPathAttachment(Skin&, const String& name) override { return new (__FILE__, __LINE__) PathAttachment(name); }
    PointAttachment* newPointAttachment(Skin&, const String& name) override { return new (__FILE__, __LINE__) PointAttachment(name); }
    ClippingAttachment* newClippingAttachment(Skin&, const String& name) override { return new (__FILE__, __LINE__) ClippingAttachment(name); }
    void configureAttachment(Attachment*) override {}
};

/** The parts of a skeleton file. Only the bones are needed. */
struct Description
{
    std::string bones;
    std::string constraints;
    std::string animations;
    std::string slots;
    std::string skins = R"({ "name": "default", "attachments": {} })";

    std::string json() const
    {
        return R"({ "skeleton": { "spine": "3.8.55" }, "bones": [)" + bones + R"(], "slots": [)" + slots + "]" + (constraints.empty() ? "" : ", " + constraints) + R"(, "skins": [)" + skins + R"(], "animations": {)" + animations + "} }";
    }
};

SkeletonData* readData(const std::string& json)
{
    static AttachmentsWithoutImages attachments;
    SkeletonJson reader(&attachments);
    auto data = reader.readSkeletonData(json.c_str());
    CCASSERT(data, reader.getError().buffer());
    return data;
}

/** A skeleton and what is needed to play its animations. */
class Actor
{
public:
    explicit Actor(const Description& description, float mixDuration = 0)
        : data(readData(description.json()))
        , skeleton(data.get())
        , mixes(data.get())
        , state(&mixes)
    {
        mixes.setDefaultMix(mixDuration);
        skeleton.setToSetupPose();
        skeleton.updateWorldTransform();
    }

    Animation* animation(const char* name) const { return data->findAnimation(name); }
    Bone& bone(const char* name) { return *skeleton.findBone(name); }

    void play(float seconds)
    {
        state.update(seconds);
        state.apply(skeleton);
        skeleton.updateWorldTransform();
    }

    std::unique_ptr<SkeletonData> data;
    Skeleton skeleton;
    AnimationStateData mixes;
    AnimationState state;
};

bool isNear(float actual, float expected, float tolerance = 0.01f)
{
    return std::abs(actual - expected) <= tolerance; // false if it is not a number
}

/** An animation that keeps the root bone at a horizontal position. */
std::string standAt(const char* name, float x)
{
    return format(R"("%s": { "bones": { "root": { "translate": [{ "time": 0, "x": %g }, { "time": 9, "x": %g }] } } })", name, x, x);
}

/** An animation that does nothing with the position. */
const char* const REST = R"("rest": { "bones": { "root": { "rotate": [{ "time": 0, "angle": 0 }, { "time": 9, "angle": 0 }] } } })";

const char* const ARM = R"({ "name": "root" }, { "name": "upper", "parent": "root", "length": 100 }, { "name": "lower", "parent": "upper", "x": 100, "length": 80 }, { "name": "target", "parent": "root", "x": 90, "y": 70 },
    { "name": "turned", "parent": "root", "rotation": 60 })";

// ---- Reading files ---------------------------------------------------------------------------------

/** The image "gun" on the root bone in the binary format. */
std::vector<unsigned char> oneImageInBinary()
{
    std::vector<unsigned char> data;
    const auto bytes = [&](std::initializer_list<int> values) {
        for (const int value : values)
            data.push_back(static_cast<unsigned char>(value));
    };
    const auto text = [&](const std::string& value) {
        data.push_back(static_cast<unsigned char>(value.size() + 1));
        data.insert(data.end(), value.begin(), value.end());
    };
    const auto numbers = [&](std::initializer_list<float> values) {
        for (const float value : values)
        {
            uint32_t bits;
            memcpy(&bits, &value, sizeof(bits));
            for (int shift = 24; shift >= 0; shift -= 8)
                data.push_back(static_cast<unsigned char>(bits >> shift));
        }
    };
    text("hash");
    text("3.8.55");
    numbers({0, 0, 1, 1}); // the area
    bytes({0, 1});         // nothing only the editor needs, one text
    text("gun");
    bytes({1}); // bones
    text("root");
    numbers({0, 0, 0, 1, 1, 0, 0, 0});
    bytes({0, 0, 1}); // slots
    text("gun");
    bytes({0, 255, 255, 255, 255, 255, 255, 255, 255, 1, 0, 0, 0, 0}); // bone, colors, attachment, blend mode, constraints
    bytes({1, 0, 1, 1, 0, 0, 0});                                       // the default skin with one image
    numbers({0, 0, 0, 1, 1, 9, 9});
    bytes({255, 255, 255, 255, 0, 0, 0}); // skins, events, animations
    return data;
}

/** An image that the atlas does not have is an error with a message, in both formats. */
std::string missingImagesAreReported()
{
    const auto binary = oneImageInBinary();
    AttachmentsWithoutImages attachments;
    SkeletonBinary reader(&attachments);
    attachments.hasRegions = false;
    std::unique_ptr<SkeletonData> data(reader.readSkeletonData(binary.data(), static_cast<int>(binary.size())));
    if (data || !strstr(reader.getError().isEmpty() ? "" : reader.getError().buffer(), "gun"))
        return "the binary format does not name the missing image";
    attachments.hasRegions = true;
    data.reset(reader.readSkeletonData(binary.data(), static_cast<int>(binary.size())));
    if (!data || !reader.getError().isEmpty())
        return "the reader is of no use after an error";
#if COCOS2D_DEBUG == 0
    // coin.atlas has none of the images of the goblins. A debug build stops with an assertion that shows the message.
    if (SkeletonAnimation::createWithJsonFile("spine/goblins-pro.json", "spine/coin.atlas") || SkeletonAnimation::createWithBinaryFile("spine/tank-pro.skel", "spine/coin.atlas"))
        return "a node is created from a file that cannot be read";
#endif
    return "";
}

/** A skin can have bones and constraints alone. */
std::string skinsNeedNoImages()
{
    Description description;
    description.bones = R"({ "name": "root" }, { "name": "own", "parent": "root", "skin": true })";
    description.skins += R"(, { "name": "bones", "bones": ["own"] })";
    Actor actor(description);
    if (actor.bone("own").isActive())
        return "the bone is active without its skin";
    actor.skeleton.setSkin("bones");
    return actor.bone("own").isActive() ? "" : "the bone is not active with its skin";
}

// ---- Playing animations ----------------------------------------------------------------------------

/** Playing animations from a callback adds events to the queue that is worked through. */
std::string callbacksCanPlayAnimations()
{
    static int completed = 0;
    static Animation* animation = nullptr;
    static std::vector<std::vector<unsigned char>> garbage; ///< Takes the place of what is freed meanwhile, so using it cannot go unnoticed.
    completed = 0;
    Description description;
    description.bones = R"({ "name": "root" })";
    description.animations = standAt("stand", 1);
    Actor actor(description);
    animation = actor.animation("stand");
    actor.state.setListener([](AnimationState*, EventType type, TrackEntry*, Event*) { completed += type == EventType_Complete; });
    actor.state.setAnimation(0, animation, false)->setListener([](AnimationState* state, EventType type, TrackEntry*, Event*) {
        if (type != EventType_Complete || garbage.size())
            return;
        for (int track = 1; track < 40; ++track)
            state->setAnimation(track, animation, false);
        for (int i = 0; i < 20000; ++i)
            garbage.emplace_back(64 + i % 56 * 8, static_cast<unsigned char>(0x55));
    });
    actor.play(10);
    garbage.clear();
    return completed == 1 ? "" : format("the end of the animation is reported %d times", completed);
}

/** Entries of tracks are used again. The next animation must not be added to the pose because the last one was. */
std::string tracksForgetTheirBlendMode()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.animations = standAt("stand", 10);
    Actor actor(description);
    actor.state.setAnimation(0, actor.animation("stand"), true)->setMixBlend(MixBlend_Add);
    actor.play(0.1f);
    actor.state.clearTracks();
    actor.skeleton.setToSetupPose();
    actor.state.setAnimation(1, actor.animation("stand"), true);
    for (int i = 0; i < 5; ++i)
        actor.play(0.1f);
    const float x = actor.bone("root").getX();
    return isNear(x, 10) ? "" : format("the bone is at %g instead of 10", x);
}

/** Every frame that ends a loop reports it, also if it is longer than the loop. */
std::string loopsAreAllReported()
{
    static int completed = 0;
    Description description;
    description.bones = R"({ "name": "root" })";
    description.animations = R"("blink": { "bones": { "root": { "rotate": [{ "time": 0, "angle": 0 }, { "time": 0.125, "angle": 0 }] } } })";
    for (const float frame : {0.125f, 0.1875f, 0.25f, 0.625f})
    {
        Actor actor(description);
        completed = 0;
        actor.state.setListener([](AnimationState*, EventType type, TrackEntry*, Event*) { completed += type == EventType_Complete; });
        actor.state.setAnimation(0, actor.animation("blink"), true);
        actor.play(0);
        for (int i = 0; i < 20; ++i)
            actor.play(frame);
        if (completed != 20)
            return format("20 frames of %g seconds end a loop of 0.125 seconds, but %d of them report it", frame, completed);
    }
    return "";
}

/** first -> second -> rest: the first two move the bone, so it has to come back while the last mix goes on, not at its end. */
std::string mixesCanOverlap()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.animations = standAt("first", 100) + ", " + standAt("second", 100) + ", " + REST;
    Actor actor(description, 1);
    actor.state.setAnimation(0, actor.animation("first"), true);
    actor.play(0.1f);
    actor.state.setAnimation(0, actor.animation("second"), true);
    actor.play(0.3f);
    actor.state.setAnimation(0, actor.animation("rest"), true);
    float last = 100;
    for (int i = 1; i <= 10; ++i)
    {
        actor.play(0.1f);
        const float x = actor.bone("root").getX();
        if (x > last - 4 || last - x > 20)
            return format("%d tenths of a second after the last change the bone went from %g to %g", i, last, x);
        last = x;
    }
    return isNear(last, 0) ? "" : format("the bone stays at %g", last);
}

/** Track 1 is at half weight above track 0. Holding its previous animation while it mixes must not hide track 0. */
std::string heldTracksMixWithTracksBelow()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.animations = standAt("below", 100) + ", " + standAt("one", 40) + ", " + standAt("two", 40);
    Actor actor(description, 1);
    actor.state.setAnimation(0, actor.animation("below"), true);
    actor.state.setAnimation(1, actor.animation("one"), true)->setAlpha(0.5f);
    actor.play(0.1f);
    const float before = actor.bone("root").getX();
    auto entry = actor.state.setAnimation(1, actor.animation("two"), true);
    entry->setAlpha(0.5f);
    entry->setHoldPrevious(true);
    actor.play(0.01f);
    actor.play(0.01f);
    const float x = actor.bone("root").getX();
    return isNear(before, 70) && isNear(x, 70, 2) ? "" : format("the bone went from %g to %g", before, x);
}

/** Track 1 mixes half of its angle to the one of track 0. If both change slowly, the result may not turn over, also after several rounds. */
std::string rotationsMixWithoutJumps()
{
    struct Path
    {
        const char* name;
        float angles[9];
    };
    const Path paths[] = {
        {"turning", {0, 90, 180, 270, 360, 450, 540, 630, 720}},
        {"turning back after a round", {0, 90, 180, 270, 360, 450, 360, 270, 180}},
        {"turning back after a round to the right", {0, -90, -180, -270, -360, -450, -360, -270, -180}},
        {"turning back after two rounds", {0, 150, 300, 450, 600, 720, 560, 400, 240}},
        {"swinging", {0, 100, 200, 100, 0, -100, -200, -100, 0}},
    };
    const auto rotate = [](const char* name, const std::string& keys) { return std::string("\"") + name + R"(": { "bones": { "bone": { "rotate": [)" + keys + "] } } }"; };
    std::string result;
    for (const auto& path : paths)
        for (const float above : {-150.0f, -90.0f, -40.0f, 10.0f, 90.0f, 130.0f, 170.0f})
        {
            std::string keys;
            for (int i = 0; i < 9; ++i)
                keys += format(R"(%s{ "time": %d, "angle": %g })", i ? ", " : "", i, path.angles[i]);
            Description description;
            description.bones = R"({ "name": "root" }, { "name": "bone", "parent": "root" })";
            description.animations = rotate("below", keys) + ", " + rotate("above", format(R"({ "time": 0, "angle": %g }, { "time": 9, "angle": %g })", above, above));
            Actor actor(description);
            actor.state.setAnimation(0, actor.animation("below"), false);
            actor.state.setAnimation(1, actor.animation("above"), true)->setAlpha(0.5f);
            actor.play(0);
            float last = actor.bone("bone").getRotation();
            for (int i = 1; i < 500; ++i) // the steps are exact, so that both angles are equal at times
            {
                actor.skeleton.setToSetupPose();
                actor.play(1 / 64.0f);
                const float rotation = actor.bone("bone").getRotation();
                if (std::abs(std::remainder(rotation - last, 360.0f)) > 10)
                {
                    result += format("%s, below %g: from %g to %g degrees after %g seconds; ", path.name, above, last, rotation, i / 64.0f);
                    break;
                }
                last = rotation;
            }
        }

    // If the angle of track 1 becomes the one of track 0, nothing of the mix is left.
    Description description;
    description.bones = R"({ "name": "root" }, { "name": "bone", "parent": "root" })";
    description.animations = std::string(REST) + ", " + rotate("wave", R"({ "time": 0, "angle": 20, "curve": "stepped" }, { "time": 0.5, "angle": 0 }, { "time": 9, "angle": 0 })");
    Actor actor(description);
    actor.state.setAnimation(0, actor.animation("rest"), true);
    actor.state.setAnimation(1, actor.animation("wave"), true)->setAlpha(0.5f);
    for (int i = 0; i < 8; ++i)
    {
        actor.skeleton.setToSetupPose();
        actor.play(0.1f);
    }
    if (!isNear(actor.bone("bone").getRotation(), 0))
        result += format("both tracks are at 0, but the bone is at %g degrees", actor.bone("bone").getRotation());
    return result;
}

/** Three animations follow each other so fast that their mixes overlap. When these are over, only the last animation may be left of them. */
std::string mixesEndWithTheLastAnimation()
{
    static AttachmentsWithoutImages attachments;
    std::string result;
    for (const char* file : {"spine/spineboy-pro.json", "spine/raptor-pro.json"})
    {
        SkeletonJson reader(&attachments);
        std::unique_ptr<SkeletonData> data(reader.readSkeletonDataFile(file));
        if (!data)
            return std::string(file) + ": " + reader.getError().buffer();
        AnimationStateData mixes(data.get());
        mixes.setDefaultMix(0.4f);
        auto& animations = data->getAnimations();
        int orders = 0;
        int wrongOrders = 0;
        std::string example;
        for (size_t first = 0; first < animations.size(); ++first)
            for (size_t second = 0; second < animations.size(); ++second)
                for (size_t third = 0; third < animations.size(); ++third)
                {
                    if (first == second || second == third)
                        continue;
                    Skeleton skeleton(data.get());
                    skeleton.setToSetupPose();
                    AnimationState state(&mixes);
                    TrackEntry* entry = nullptr;
                    const auto play = [&](size_t index, int steps) {
                        entry = state.setAnimation(0, animations[index], true);
                        for (int i = 0; i < steps; ++i)
                        {
                            state.update(0.1f);
                            state.apply(skeleton);
                        }
                    };
                    play(first, 3);
                    play(second, 2);
                    play(third, 8);
                    skeleton.updateWorldTransform();

                    Skeleton expected(data.get());
                    expected.setToSetupPose();
                    animations[third]->apply(expected, 0, entry->getAnimationTime(), false, nullptr, 1, MixBlend_Setup, MixDirection_In);
                    expected.updateWorldTransform();
                    ++orders;
                    for (size_t i = 0; i < skeleton.getBones().size(); ++i)
                    {
                        auto bone = skeleton.getBones()[i];
                        auto other = expected.getBones()[i];
                        if (isNear(bone->getWorldX(), other->getWorldX(), 0.5f) && isNear(bone->getWorldY(), other->getWorldY(), 0.5f))
                            continue;
                        ++wrongOrders;
                        example = std::string(animations[first]->getName().buffer()) + ", " + animations[second]->getName().buffer() + ", " + animations[third]->getName().buffer();
                        break;
                    }
                }
        if (wrongOrders)
            result += format("%s: %d of %d orders leave bones somewhere else, like ", file, wrongOrders, orders) + example + "; ";
    }
    return result;
}

/** Track 1 shows an image and mixes to an animation without images. Meanwhile the image of the setup pose must not show up. */
std::string mixesKeepAttachments()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.slots = R"({ "name": "slot", "bone": "root", "attachment": "setup" })";
    description.skins = R"({ "name": "default", "attachments": { "slot": { "setup": {}, "below": {}, "above": {} } } })";
    description.animations = std::string(REST) + R"(, "below": { "slots": { "slot": { "attachment": [{ "time": 0, "name": "below" }] } } }, "above": { "slots": { "slot": { "attachment": [{ "time": 0, "name": "above" }] } } })";
    Actor actor(description, 1);
    const auto shown = [&] {
        auto attachment = actor.skeleton.findSlot("slot")->getAttachment();
        return std::string(attachment ? attachment->getName().buffer() : "nothing");
    };
    actor.state.setAnimation(0, actor.animation("below"), true);
    actor.state.setAnimation(1, actor.animation("above"), true);
    actor.play(0.1f);
    if (shown() != "above")
        return "track 1 does not show its image but " + shown();
    actor.state.setAnimation(1, actor.animation("rest"), true);
    for (int i = 1; i < 10; ++i)
    {
        actor.play(0.1f);
        if (shown() != "above" && shown() != "below")
            return "while mixing the slot shows " + shown();
    }
    actor.play(0.2f);
    actor.play(0.1f);
    if (shown() != "below")
        return "after mixing the slot shows " + shown();

    // Without another track, the image goes away as soon as nothing keys it anymore, as before.
    actor.state.clearTracks();
    actor.state.setAnimation(0, actor.animation("above"), true);
    actor.play(0.1f);
    actor.state.setAnimation(0, actor.animation("rest"), true);
    actor.play(0.1f);
    return shown() == "setup" ? "" : "when nothing keys the slot it shows " + shown();
}

// While an added animation fades out, it still set its images and draw order, instead of those of the track below.
std::string addedAnimationsReleaseTheSlots()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.slots = R"({ "name": "slot", "bone": "root", "attachment": "setup" }, { "name": "other", "bone": "root" })";
    description.skins = R"({ "name": "default", "attachments": { "slot": { "setup": {}, "below": {}, "above": {} } } })";
    description.animations = R"("below": { "slots": { "slot": { "attachment": [{ "time": 0, "name": "below" }] } }, "drawOrder": [{ "time": 0 }] },
        "above": { "slots": { "slot": { "attachment": [{ "time": 0, "name": "above" }] } }, "drawOrder": [{ "time": 0, "offsets": [{ "slot": "slot", "offset": 1 }] }] })";
    Actor actor(description);
    const auto shown = [&] {
        auto attachment = actor.skeleton.findSlot("slot")->getAttachment();
        return std::string(attachment ? attachment->getName().buffer() : "nothing") + (actor.skeleton.getDrawOrder()[0]->getData().getName() == "slot" ? " behind" : " in front");
    };
    actor.state.setAnimation(0, actor.animation("below"), true);
    actor.state.setAnimation(1, actor.animation("above"), true)->setMixBlend(MixBlend_Add);
    actor.play(0.1f);
    if (shown() != "above in front")
        return "the added animation shows " + shown();
    actor.state.setEmptyAnimation(1, 1);
    for (int i = 1; i < 12; ++i)
    {
        actor.play(0.1f);
        if (shown() != "below behind")
            return format("%g of the way faded out, the slot shows ", i * 0.1f) + shown();
    }
    return "";
}

/** Mixed or not, a key frame is valid until the next one. */
std::string bendDirectionsLastUntilTheNextKey()
{
    Description description;
    description.bones = ARM;
    description.constraints = R"("ik": [{ "name": "reach", "bones": ["upper", "lower"], "target": "target" }])";
    description.animations = R"("bend": { "ik": { "reach": [{ "time": 0, "bendPositive": true }, { "time": 1, "bendPositive": true }, { "time": 2, "bendPositive": false }] } })";
    Actor actor(description);
    for (const auto blend : {MixBlend_Setup, MixBlend_First, MixBlend_Replace})
        for (const float time : {0.5f, 1.5f, 2.5f})
        {
            actor.skeleton.setToSetupPose();
            actor.animation("bend")->apply(actor.skeleton, 0, time, false, nullptr, 0.5f, blend, MixDirection_In);
            const int expected = time < 2 ? 1 : -1;
            const int actual = actor.skeleton.findIkConstraint("reach")->getBendDirection();
            if (actual != expected)
                return format("after %g seconds the arm bends to %d instead of %d", time, actual, expected);
        }
    return "";
}

/** Adding a scale with half the weight gives half the change, also if it flips the bone. */
std::string flippedScalesAreAdded()
{
    for (const float setup : {1.0f, -1.0f})
        for (const float scale : {2.0f, -2.0f})
            for (const auto direction : {MixDirection_In, MixDirection_Out})
            {
                Description description;
                description.bones = format(R"({ "name": "root", "scaleX": %g })", setup);
                description.animations = format(R"("scale": { "bones": { "root": { "scale": [{ "time": 0, "x": %g }, { "time": 1, "x": %g }] } } })", scale, scale);
                Actor actor(description);
                actor.animation("scale")->apply(actor.skeleton, 0, 0.5f, false, nullptr, 0.5f, MixBlend_Add, direction);
                const float expected = setup + (setup * scale - setup) / 2;
                const float actual = actor.bone("root").getScaleX();
                if (!isNear(actual, expected))
                    return format("%g scaled by %g with half the weight is %g instead of %g", setup, scale, actual, expected);
            }
    return "";
}

/** Without a delay, an animation starts so that its mix ends with the animation before it, but not earlier than now. */
std::string queuedAnimationsStartInTime()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.animations = std::string(REST) + R"(, "short": { "bones": { "root": { "rotate": [{ "time": 0, "angle": 0 }, { "time": 0.5, "angle": 0 }] } } }, "long": { "bones": { "root": { "rotate": [{ "time": 0, "angle": 0 }, { "time": 2, "angle": 0 }] } } })";
    {
        Actor actor(description, 1.5f);
        actor.state.setAnimation(0, actor.animation("short"), false);
        actor.play(0.25f);
        const float delay = actor.state.addAnimation(0, actor.animation("rest"), false, 0)->getDelay();
        actor.play(0.25f);
        const float time = actor.state.getCurrent(0)->getTrackTime();
        if (delay != 0 || time > 0.51f)
            return format("a mix longer than the animation gives a delay of %g, and the next one starts at %g seconds", delay, time);
    }
    Actor actor(description, 0.5f);
    const auto queue = [&](const char* name, float mixDuration, float delay) {
        actor.state.clearTracks();
        actor.state.setAnimation(0, actor.animation(name), false);
        return actor.state.addEmptyAnimation(0, mixDuration, delay)->getDelay();
    };
    if (!isNear(queue("long", 0.4f, 0), 1.6f) || !isNear(queue("long", 0.4f, -1), 0.6f) || !isNear(queue("long", 0.4f, 1), 1) || !isNear(queue("short", 0.4f, 0), 0.1f) || !isNear(queue("short", 0.7f, 0), 0))
        return format("fading out within 0.4 seconds at the end of 2 seconds starts after %g seconds", queue("long", 0.4f, 0));
    return "";
}

// ---- Bones -----------------------------------------------------------------------------------------

/** Where the end of a bone is, and where it should be. */
std::string checkTip(Actor& actor, const char* bone, float length, const std::string& when)
{
    float x, y;
    auto& target = actor.bone("target");
    actor.bone(bone).localToWorld(length, 0, x, y);
    return isNear(x, target.getWorldX(), 0.1f) && isNear(y, target.getWorldY(), 0.1f) ? "" : format("%s the tip is at (%g, %g) instead of (%g, %g); ", when.c_str(), x, y, target.getWorldX(), target.getWorldY());
}

/** An arm that something else has turned before still reaches its target. If it does not reach for it, it stays as it is. */
std::string armsFollowOtherConstraints()
{
    const std::string turn = R"("transform": [{ "name": "turn", "order": 0, "bones": ["%s"], "target": "turned", "translateMix": 0, "scaleMix": 0, "shearMix": 0, "local": %s }])";
    const std::string reach = R"(, "ik": [{ "name": "reach", "order": 1, "bones": ["upper", "lower"], "target": "target", "mix": %g }])";
    std::string result;
    for (const char* bone : {"upper", "lower"})
        for (const char* local : {"true", "false"})
        {
            Description description;
            description.bones = ARM;
            description.constraints = format((turn + reach).c_str(), bone, local, 1.0f);
            Actor reaching(description);
            result += checkTip(reaching, "lower", 80, std::string("with a turned ") + bone + " bone");

            description.constraints = format((turn + reach).c_str(), bone, local, 0.0f);
            Actor resting(description);
            description.constraints = format(turn.c_str(), bone, local);
            Actor expected(description);
            const float actual = resting.bone("lower").getWorldRotationX();
            if (!isNear(actual, expected.bone("lower").getWorldRotationX()))
                result += format("a constraint without weight turns the lower bone from %g to %g degrees; ", expected.bone("lower").getWorldRotationX(), actual);
        }
    return result;
}

const char* const TRANSFORM_MODES[] = {"normal", "onlyTranslation", "noRotationOrReflection", "noScale", "noScaleOrReflection"};

/** A single bone points at its target, whatever it takes from its parent, and gets as long as it has to be. */
std::string bonesPointAtTheirTargets()
{
    std::string result;
    for (const char* mode : TRANSFORM_MODES)
        for (const float skeletonScale : {1.0f, 2.0f, -1.0f})
            for (const bool isStretched : {false, true})
            {
                Description description;
                description.bones = format(R"({ "name": "root", "rotation": 20 }, { "name": "parent", "parent": "root", "rotation": 50, "x": 10, "scaleX": 1.5, "scaleY": 1.5 }, { "name": "bone", "parent": "parent", "rotation": 15, "x": 20, "length": 10, "transform": "%s" },
                    { "name": "target", "parent": "root", "x": 80, "y": 60 })", mode);
                description.constraints = std::string(R"("ik": [{ "name": "point", "bones": ["bone"], "target": "target", "stretch": )") + (isStretched ? "true" : "false") + " }]";
                Actor actor(description);
                actor.skeleton.setScaleX(skeletonScale);
                actor.skeleton.setScaleY(std::abs(skeletonScale));
                actor.skeleton.updateWorldTransform();
                const auto when = format("%s, skeleton scaled by %g:", mode, skeletonScale);
                if (isStretched)
                {
                    result += checkTip(actor, "bone", 10, when + " stretched,");
                    continue;
                }
                auto& bone = actor.bone("bone");
                auto& target = actor.bone("target");
                const float expected = std::atan2(target.getWorldY() - bone.getWorldY(), target.getWorldX() - bone.getWorldX()) * MathUtil::Rad_Deg;
                if (std::abs(std::remainder(bone.getWorldRotationX() - expected, 360.0f)) > 0.1f)
                    result += format("%s it points to %g instead of %g degrees; ", when.c_str(), bone.getWorldRotationX(), expected);
            }
    return result;
}

/** Scaling the skeleton scales everything once. */
std::string scaledSkeletonsKeepTheirShape()
{
    std::string result;
    for (const char* mode : TRANSFORM_MODES)
        for (const auto& scale : {cocos2d::Vec2(2, 2), cocos2d::Vec2(-1, 1), cocos2d::Vec2(0.5f, 3)})
        {
            Description description;
            description.bones = format(R"({ "name": "root", "rotation": 20 }, { "name": "parent", "parent": "root", "rotation": 30, "x": 10, "scaleX": 1.5 }, { "name": "bone", "parent": "parent", "rotation": 15, "x": 20, "shearY": 10, "transform": "%s" })", mode);
            Actor actor(description);
            auto& bone = actor.bone("bone");
            const float expected[] = {bone.getA() * scale.x, bone.getB() * scale.x, bone.getC() * scale.y, bone.getD() * scale.y};
            actor.skeleton.setScaleX(scale.x);
            actor.skeleton.setScaleY(scale.y);
            actor.skeleton.updateWorldTransform();
            const float actual[] = {bone.getA(), bone.getB(), bone.getC(), bone.getD()};
            for (int i = 0; i < 4; ++i)
                if (!isNear(actual[i], expected[i], 0.001f))
                {
                    result += format("%s, scaled by %g, %g: %g %g %g %g instead of %g %g %g %g; ", mode, scale.x, scale.y, actual[0], actual[1], actual[2], actual[3], expected[0], expected[1], expected[2], expected[3]);
                    break;
                }
        }
    return result;
}

/** An arm that may stretch reaches targets beyond its length, also if its joint is not on the axis of the upper bone. */
std::string armsStretchToTheirTargets()
{
    std::string result;
    for (const float offset : {0.0f, 30.0f})
    {
        Description description;
        description.bones = format(R"({ "name": "root" }, { "name": "upper", "parent": "root", "length": 100 }, { "name": "lower", "parent": "upper", "x": 100, "y": %g, "length": 80 }, { "name": "target", "parent": "root", "x": 240, "y": 70 })", offset);
        description.constraints = R"("ik": [{ "name": "reach", "bones": ["upper", "lower"], "target": "target", "stretch": true }])";
        Actor actor(description);
        result += checkTip(actor, "lower", 80, format("with the joint %g beside the axis", offset));
    }
    return result;
}

// ---- Attachments -----------------------------------------------------------------------------------

/** Two skins that show the same mesh share how it is deformed. */
std::string skinsKeepDeformedMeshes()
{
    Description description;
    description.bones = R"({ "name": "root" })";
    description.slots = R"({ "name": "slot", "bone": "root", "attachment": "mesh" })";
    description.skins += R"(, { "name": "one", "attachments": { "slot": { "mesh": { "type": "mesh", "uvs": [0, 0, 1, 0, 1, 1], "triangles": [0, 1, 2], "vertices": [0, 0, 10, 0, 10, 10], "hull": 3 } } } },
        { "name": "two", "attachments": { "slot": { "mesh": { "type": "linkedmesh", "skin": "one", "parent": "mesh" } } } },
        { "name": "other", "attachments": { "slot": { "mesh": { "type": "linkedmesh", "skin": "one", "parent": "mesh", "deform": false } } } })";
    Actor actor(description);
    auto slot = actor.skeleton.findSlot("slot");
    actor.skeleton.setSkin("one");
    actor.skeleton.setSlotsToSetupPose();
    slot->getDeform().setSize(6, 5);
    actor.skeleton.setSkin("two");
    if (slot->getDeform().size() != 6)
        return "the deformed vertices are lost";
    actor.skeleton.setSkin("other");
    return slot->getDeform().size() == 0 ? "" : "a mesh with its own deformation takes that of another one";
}

/** The box around all boxes of a skeleton. */
std::string boundsEncloseTheBoxes()
{
    for (const auto& position : {cocos2d::Vec2(-500, 300), cocos2d::Vec2(-500, -300), cocos2d::Vec2(500, 300)})
    {
        Description description;
        description.bones = format(R"({ "name": "root", "x": %g, "y": %g })", position.x, position.y);
        description.slots = R"({ "name": "slot", "bone": "root", "attachment": "box" })";
        description.skins = R"({ "name": "default", "attachments": { "slot": { "box": { "type": "boundingbox", "vertexCount": 4, "vertices": [-10, -20, 10, -20, 10, 20, -10, 20] } } } })";
        Actor actor(description);
        SkeletonBounds bounds;
        bounds.update(actor.skeleton, true);
        if (!isNear(bounds.getWidth(), 20) || !isNear(bounds.getHeight(), 40))
            return format("a box of 20 x 40 at (%g, %g) has the bounds %g x %g", position.x, position.y, bounds.getWidth(), bounds.getHeight());
        if (!bounds.aabbcontainsPoint(position.x, position.y) || bounds.aabbcontainsPoint(position.x + 11, position.y) || bounds.aabbcontainsPoint(0, 0))
            return "the bounds contain the wrong points";
        bounds.update(actor.skeleton, false); // without a box of all, every point may be inside
        if (!bounds.aabbcontainsPoint(-1000, -1000) || !bounds.aabbcontainsPoint(1000, 1000))
            return "points are excluded without a box that was calculated";
    }
    return "";
}

} // namespace

std::vector<RenderRegression::Case> SpineRegression::cases()
{
    return {
        {"SpineAddedAnimationsReleaseTheSlots", addedAnimationsReleaseTheSlots},
        {"SpineArmsFollowOtherConstraints", armsFollowOtherConstraints},
        {"SpineArmsStretchToTheirTargets", armsStretchToTheirTargets},
        {"SpineBendDirectionsLastUntilTheNextKey", bendDirectionsLastUntilTheNextKey},
        {"SpineBonesPointAtTheirTargets", bonesPointAtTheirTargets},
        {"SpineBoundsEncloseTheBoxes", boundsEncloseTheBoxes},
        {"SpineCallbacksCanPlayAnimations", callbacksCanPlayAnimations},
        {"SpineFlippedScalesAreAdded", flippedScalesAreAdded},
        {"SpineHeldTracksMixWithTracksBelow", heldTracksMixWithTracksBelow},
        {"SpineLoopsAreAllReported", loopsAreAllReported},
        {"SpineMissingImagesAreReported", missingImagesAreReported},
        {"SpineMixesCanOverlap", mixesCanOverlap},
        {"SpineMixesEndWithTheLastAnimation", mixesEndWithTheLastAnimation},
        {"SpineMixesKeepAttachments", mixesKeepAttachments},
        {"SpineQueuedAnimationsStartInTime", queuedAnimationsStartInTime},
        {"SpineRotationsMixWithoutJumps", rotationsMixWithoutJumps},
        {"SpineScaledSkeletonsKeepTheirShape", scaledSkeletonsKeepTheirShape},
        {"SpineSkinsKeepDeformedMeshes", skinsKeepDeformedMeshes},
        {"SpineSkinsNeedNoImages", skinsNeedNoImages},
        {"SpineTracksForgetTheirBlendMode", tracksForgetTheirBlendMode},
    };
}
