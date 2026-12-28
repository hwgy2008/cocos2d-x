/****************************************************************************
Copyright (c) 2008-2010 Ricardo Quesada
Copyright (c) 2010-2012 cocos2d-x.org
Copyright (c) 2011      Zynga Inc.
Copyright (c) 2013-2016 Chukong Technologies Inc.
Copyright (c) 2017-2018 Xiamen Yaji Software Co., Ltd.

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

#include "renderer/CCTextureCache.h"

#include <errno.h>
#include <stack>
#include <cctype>
#include <list>
#include <algorithm>
#include <atomic>
#include <memory>

#include "renderer/CCTexture2D.h"
#include "base/ccMacros.h"
#include "base/CCRefPtr.h"
#include "base/ccUTF8.h"
#include "base/CCDirector.h"
#include "base/CCScheduler.h"
#include "platform/CCFileUtils.h"
#include "base/ccUtils.h"
#include "base/CCNinePatchImageParser.h"
#include "renderer/backend/Device.h"
//#include "renderer/backend/StringUtils.h"


using namespace std;

NS_CC_BEGIN

std::string TextureCache::s_etc1AlphaFileSuffix = "@alpha";

// implementation TextureCache

void TextureCache::setETC1AlphaFileSuffix(const std::string& suffix)
{
    s_etc1AlphaFileSuffix = suffix;
}

std::string TextureCache::getETC1AlphaFileSuffix()
{
    return s_etc1AlphaFileSuffix;
}

TextureCache::TextureCache()
{
}

TextureCache::~TextureCache()
{
    CCLOGINFO("deallocing TextureCache: %p", this);

    waitForQuit();

    for (auto& texture : _textures)
        texture.second->release();
}

std::string TextureCache::getDescription() const
{
    return StringUtils::format("<TextureCache | Number of textures = %d>", static_cast<int>(_textures.size()));
}

struct TextureCache::AsyncStruct
{
public:
    AsyncStruct
    ( const std::string& fn,const std::function<void(Texture2D*)>& f,
      const std::string& key )
      : filename(fn), callback(f),callbackKey( key ),
        pixelFormat(Texture2D::getDefaultAlphaPixelFormat()),
        loadSuccess(false),
        isRepeated(false),
        isLoaded(false)
    {}

    std::string filename;
    std::function<void(Texture2D*)> callback;
    std::string callbackKey;
    Image image;
    Image imageAlpha;
    backend::PixelFormat pixelFormat;
    bool loadSuccess;
    bool isRepeated;            // An earlier request loads the same file.
    std::atomic<bool> isLoaded; // The loading thread does not use this object any more.
    RefPtr<Texture2D> texture;  // While a big image is uploaded in several frames. If repeated: what the earlier request loaded.
    AsyncStruct* repetition = nullptr; // The next request for the same file, which is later in the queue.
    int uploadedRows = 0;

    size_t getLoadedBytes() { return (image.getData() ? image.getDataLen() : 0) + (imageAlpha.getData() ? imageAlpha.getDataLen() : 0); }
};

/**
 The addImageAsync logic follow the steps:
 - find the image has been add or not, if not add an AsyncStruct to _asyncStructQueue and _requestQueue  (GL thread)
 - get AsyncStruct from _requestQueue, load res and fill image data to AsyncStruct.image, then set AsyncStruct.isLoaded (Load threads)
 - on schedule callback, take the loaded AsyncStructs from the front of _asyncStructQueue, convert image to texture, then delete AsyncStruct (GL thread)

 the Critical Area include these members:
 - _requestQueue, _loadedBytes, _needQuit: locked by _requestMutex
 - an AsyncStruct belongs to a load thread from the moment it leaves _requestQueue until isLoaded is set. Only callback
   is for the GL thread all the time.

 the object's life time:
 - AsyncStruct: construct and destruct in GL thread
 - image data: new in Load thread, delete in GL thread(by Image instance)

 Note:
 - all AsyncStruct referenced in _asyncStructQueue, for unbind function use. Its order is that of the requests, so the
   callbacks come in this order no matter which image was loaded first.

 How to deal add image many times?
 - If the image has been loaded, the after load image call will return immediately.
 - If the image request is in queue already, the later ones wait for it and use its texture.

 Does process all response in addImageAsyncCallback consume more time?
 - Not all of them: after a certain amount of data the others wait for the next frame.

 Call unbindImageAsync(path) to prevent the call to the callback when the
 texture is loaded.
 */
void TextureCache::addImageAsync(const std::string &path, const std::function<void(Texture2D*)>& callback)
{
    addImageAsync( path, callback, path );
}

void TextureCache::addImageAsync(const std::string &path, const std::function<void(Texture2D*)>& callback, const std::string& callbackKey)
{
    Texture2D *texture = nullptr;

    std::string fullpath = FileUtils::getInstance()->fullPathForFilename(path);

    auto it = _textures.find(fullpath);
    if (it != _textures.end())
        texture = it->second;

    if (texture != nullptr)
    {
        if (callback) callback(texture);
        return;
    }

    // check if file exists
    if (fullpath.empty() || !FileUtils::getInstance()->isFileExist(fullpath)) {
        if (callback) callback(nullptr);
        return;
    }

    // lazy init
    if (_loadingThreads.empty())
    {
        // Decoding takes much longer than reading. The threads of the game and of the renderer need their cores, too.
        static const unsigned int MAX_LOADING_THREADS = 3;
        const auto cores = std::thread::hardware_concurrency();
        const auto threadCount = std::min(MAX_LOADING_THREADS, cores > 3 ? cores - 2 : 1);
        _needQuit = false;
        for (unsigned int i = 0; i < threadCount; ++i)
            _loadingThreads.emplace_back(&TextureCache::loadImage, this);
    }

    if (_asyncStructQueue.empty())
    {
        Director::getInstance()->getScheduler()->schedule(CC_SCHEDULE_SELECTOR(TextureCache::addImageAsyncCallBack), this, 0, false);
    }

    // generate async struct
    AsyncStruct *data =
      new (std::nothrow) AsyncStruct(fullpath, callback, callbackKey);
    const auto earlier = std::find_if(_asyncStructQueue.rbegin(), _asyncStructQueue.rend(), [data](const AsyncStruct* other) { return other->pixelFormat == data->pixelFormat && other->filename == data->filename; });
    if (earlier != _asyncStructQueue.rend())
    {
        data->isRepeated = true;
        (*earlier)->repetition = data;
    }

    // add async struct into queue
    _asyncStructQueue.push_back(data);
    if (data->isRepeated)
    {
        data->isLoaded = true;
        return;
    }
    {
        std::lock_guard<std::mutex> ul(_requestMutex);
        _requestQueue.push_back(data);
    }
    _sleepCondition.notify_one();
}

void TextureCache::unbindImageAsync(const std::string& callbackKey)
{
    if (_asyncStructQueue.empty())
    {
        return;
    }

    for (auto& asyncStruct : _asyncStructQueue)
    {
        if (asyncStruct->callbackKey == callbackKey)
        {
            asyncStruct->callback = nullptr;
        }
    }
}

void TextureCache::unbindAllImageAsync()
{
    if (_asyncStructQueue.empty())
    {
        return;

    }
    for (auto& asyncStruct : _asyncStructQueue)
    {
        asyncStruct->callback = nullptr;
    }
}

void TextureCache::loadImage()
{
    // More would only fill the memory: the images are made textures one after the other.
    static const size_t MAX_LOADED_BYTES = 64 * 1024 * 1024;
    while (true)
    {
        AsyncStruct *asyncStruct = nullptr;
        {
            // The oldest request was taken before all others, so waiting for space never blocks what is waited for.
            std::unique_lock<std::mutex> ul(_requestMutex);
            _sleepCondition.wait(ul, [this] { return _needQuit || (!_requestQueue.empty() && _loadedBytes < MAX_LOADED_BYTES); });
            if (_needQuit)
                return;
            asyncStruct = _requestQueue.front();
            _requestQueue.pop_front();
        }

        // load image
        asyncStruct->loadSuccess = asyncStruct->image.initWithImageFileThreadSafe(asyncStruct->filename);

        // The pixels of a nine patch are looked at as they are in the file.
        if (asyncStruct->loadSuccess && !NinePatchImageParser::isNinePatchImage(asyncStruct->filename))
            asyncStruct->image.convertToFormat(Texture2D::getUploadFormat(asyncStruct->image.getPixelFormat(), asyncStruct->pixelFormat));

        // ETC1 ALPHA supports.
        if (asyncStruct->loadSuccess && asyncStruct->image.getFileType() == Image::Format::ETC && !s_etc1AlphaFileSuffix.empty())
        { // check whether alpha texture exists & load it
            auto alphaFile = asyncStruct->filename + s_etc1AlphaFileSuffix;
            if (FileUtils::getInstance()->isFileExist(alphaFile))
                asyncStruct->imageAlpha.initWithImageFileThreadSafe(alphaFile);
        }

        {
            std::lock_guard<std::mutex> ul(_requestMutex);
            _loadedBytes += asyncStruct->getLoadedBytes();
        }
        asyncStruct->isLoaded.store(true, std::memory_order_release);
    }
}

bool TextureCache::uploadImage(AsyncStruct* asyncStruct, size_t maxBytes)
{
    auto image = &asyncStruct->image;
    if (!asyncStruct->loadSuccess || asyncStruct->isRepeated || _textures.find(asyncStruct->filename) != _textures.end())
        return true;

    if (!asyncStruct->texture)
    {
        image->shareData();
        if (static_cast<size_t>(image->getDataLen()) <= maxBytes)
            return true;
        auto texture = new (std::nothrow) Texture2D();
        if (texture->beginWithImage(image, asyncStruct->pixelFormat))
            asyncStruct->texture = texture;
        texture->release();
        if (!asyncStruct->texture)
            return true;
    }
    else if (!asyncStruct->texture->getBackendTexture()->hasContent())
    {
        // The graphics context was lost in the middle.
        asyncStruct->texture->beginWithImage(image, asyncStruct->pixelFormat);
        asyncStruct->uploadedRows = 0;
    }

    const int height = image->getHeight();
    const int rows = std::min(height - asyncStruct->uploadedRows, std::max(1, static_cast<int>(maxBytes / (image->getDataLen() / height))));
    asyncStruct->texture->updateRows(image, asyncStruct->uploadedRows, rows);
    asyncStruct->uploadedRows += rows;
    return asyncStruct->uploadedRows == height;
}

void TextureCache::addImageAsyncCallBack(float /*dt*/)
{
    // Uploading an image of 2048 x 2048 pixels takes a good part of a frame. While only one is loaded now and then, it is
    // spread over some frames. If many wait, as on a loading screen, it is more important that they are soon done.
    static const size_t MIN_BYTES_PER_FRAME = 4 * 1024 * 1024, MAX_BYTES_PER_FRAME = 16 * 1024 * 1024;
    size_t maxBytes = 0, bytes = 0;
    {
        std::lock_guard<std::mutex> ul(_requestMutex);
        maxBytes = std::max(MIN_BYTES_PER_FRAME, std::min(_loadedBytes / 4, MAX_BYTES_PER_FRAME));
    }
    while (bytes < maxBytes && !_asyncStructQueue.empty() && _asyncStructQueue.front()->isLoaded.load(std::memory_order_acquire))
    {
        if (!uploadImage(_asyncStructQueue.front(), maxBytes - bytes))
            break;

        Texture2D *texture = nullptr;
        std::unique_ptr<AsyncStruct> asyncStruct(_asyncStructQueue.front());
        _asyncStructQueue.pop_front();
        const auto loadedBytes = asyncStruct->getLoadedBytes();
        bytes += loadedBytes;

        // check the image has been convert to texture or not
        auto it = _textures.find(asyncStruct->filename);
        if (it != _textures.end())
        {
            texture = it->second;
        }
        else if (asyncStruct->isRepeated)
        {
            // It was removed from the cache meanwhile. Without a texture the earlier request could not load it.
            texture = asyncStruct->texture;
            if (texture)
            {
                _textures.emplace(asyncStruct->filename, texture);
                texture->retain();
            }
        }
        else
        {
            // convert image to texture
            if (asyncStruct->loadSuccess)
            {
                Image* image = &(asyncStruct->image);
                // generate texture in render thread
                texture = asyncStruct->texture;
                if (texture)
                {
                    texture->retain();
                }
                else
                {
                    texture = new (std::nothrow) Texture2D();
                    image->shareData();
                    texture->initWithImage(image, asyncStruct->pixelFormat);
                }
                //parse 9-patch info
                this->parseNinePatchImage(image, texture, asyncStruct->filename);
#if CC_ENABLE_CACHE_TEXTURE_DATA
                // cache the texture file name
                VolatileTextureMgr::addImageTexture(texture, asyncStruct->filename);
#endif
                // cache the texture. retain it, since it is added in the map
                _textures.emplace(asyncStruct->filename, texture);
                texture->retain();

                texture->autorelease();
                // ETC1 ALPHA supports.
                if (asyncStruct->imageAlpha.getFileType() == Image::Format::ETC) {
                    asyncStruct->imageAlpha.shareData();
                    auto alphaTexture = new(std::nothrow) Texture2D();
                    if(alphaTexture != nullptr && alphaTexture->initWithImage(&asyncStruct->imageAlpha, asyncStruct->pixelFormat)) {
                        texture->setAlphaTexture(alphaTexture);
                    }
                    CC_SAFE_RELEASE(alphaTexture);
                }
            }
            else {
                texture = nullptr;
                CCLOG("cocos2d: failed to call TextureCache::addImageAsync(%s)", asyncStruct->filename.c_str());
            }
        }

        // The next request for this file may only be answered in a later frame, when the cache does not have it any more.
        if (asyncStruct->repetition)
            asyncStruct->repetition->texture = texture;

        // The texture has the pixels now.
        if (loadedBytes)
        {
            {
                std::lock_guard<std::mutex> ul(_requestMutex);
                _loadedBytes -= loadedBytes;
            }
            _sleepCondition.notify_all();
        }

        // call callback function
        if (asyncStruct->callback)
        {
            (asyncStruct->callback)(texture);
        }
    }

    if (_asyncStructQueue.empty())
    {
        Director::getInstance()->getScheduler()->unschedule(CC_SCHEDULE_SELECTOR(TextureCache::addImageAsyncCallBack), this);
    }
}

Texture2D * TextureCache::addImage(const std::string &path)
{
    Texture2D * texture = nullptr;
    Image* image = nullptr;
    // Split up directory and filename
    // MUTEX:
    // Needed since addImageAsync calls this method from a different thread

    std::string fullpath = FileUtils::getInstance()->fullPathForFilename(path);
    if (fullpath.size() == 0)
    {
        return nullptr;
    }
    auto it = _textures.find(fullpath);
    if (it != _textures.end())
        texture = it->second;

    if (!texture)
    {
        // all images are handled by UIImage except PVR extension that is handled by our own handler
        do
        {
            image = new (std::nothrow) Image();
            CC_BREAK_IF(nullptr == image);

            bool bRet = image->initWithImageFile(fullpath);
            CC_BREAK_IF(!bRet);
            image->shareData();

            texture = new (std::nothrow) Texture2D();

            if (texture && texture->initWithImage(image))
            {
#if CC_ENABLE_CACHE_TEXTURE_DATA
                // cache the texture file name
                VolatileTextureMgr::addImageTexture(texture, fullpath);
#endif
                // texture already retained, no need to re-retain it
                _textures.emplace(fullpath, texture);

                //-- ANDROID ETC1 ALPHA SUPPORTS.
                std::string alphaFullPath = path + s_etc1AlphaFileSuffix;
                if (image->getFileType() == Image::Format::ETC && !s_etc1AlphaFileSuffix.empty() && FileUtils::getInstance()->isFileExist(alphaFullPath))
                {
                    Image alphaImage;
                    if (alphaImage.initWithImageFile(alphaFullPath))
                    {
                        alphaImage.shareData();
                        Texture2D *pAlphaTexture = new(std::nothrow) Texture2D;
                        if(pAlphaTexture != nullptr && pAlphaTexture->initWithImage(&alphaImage)) {
                            texture->setAlphaTexture(pAlphaTexture);
                        }
                        CC_SAFE_RELEASE(pAlphaTexture);
                    }
                }

                //parse 9-patch info
                this->parseNinePatchImage(image, texture, path);
            }
            else
            {
                CCLOG("cocos2d: Couldn't create texture for file:%s in TextureCache", path.c_str());
                CC_SAFE_RELEASE(texture);
                texture = nullptr;
            }
        } while (0);
    }

    CC_SAFE_RELEASE(image);

    return texture;
}

void TextureCache::parseNinePatchImage(cocos2d::Image *image, cocos2d::Texture2D *texture, const std::string& path)
{
    if (NinePatchImageParser::isNinePatchImage(path))
    {
        Rect frameRect = Rect(0, 0, image->getWidth(), image->getHeight());
        NinePatchImageParser parser(image, frameRect, false);
        texture->addSpriteFrameCapInset(nullptr, parser.parseCapInset());
    }

}

Texture2D* TextureCache::addImage(Image *image, const std::string &key)
{
    CCASSERT(image != nullptr, "TextureCache: image MUST not be nil");
    CCASSERT(image->getData() != nullptr, "TextureCache: image MUST not be nil");

    Texture2D * texture = nullptr;

    do
    {
        auto it = _textures.find(key);
        if (it != _textures.end()) {
            texture = it->second;
            break;
        }

        texture = new (std::nothrow) Texture2D();

        if (texture)
        {
            if (texture->initWithImage(image))
            {
                _textures.emplace(key, texture);
            }
            else
            {
                CC_SAFE_RELEASE(texture);
                texture = nullptr;
                CCLOG("cocos2d: initWithImage failed!");
            }
        }
        else
        {
            CCLOG("cocos2d: Allocating memory for Texture2D failed!");
        }

    } while (0);

#if CC_ENABLE_CACHE_TEXTURE_DATA
    VolatileTextureMgr::addImage(texture, image);
#endif

    return texture;
}

bool TextureCache::reloadTexture(const std::string& fileName)
{
    Texture2D * texture = nullptr;
    Image * image = nullptr;

    std::string fullpath = FileUtils::getInstance()->fullPathForFilename(fileName);
    if (fullpath.size() == 0)
    {
        return false;
    }

    auto it = _textures.find(fullpath);
    if (it != _textures.end()) {
        texture = it->second;
    }

    bool ret = false;
    if (!texture) {
        texture = this->addImage(fullpath);
        ret = (texture != nullptr);
    }
    else
    {
        do {
            image = new (std::nothrow) Image();
            CC_BREAK_IF(nullptr == image);

            bool bRet = image->initWithImageFile(fullpath);
            CC_BREAK_IF(!bRet);

            image->shareData();
            ret = texture->initWithImage(image);
        } while (0);
    }

    CC_SAFE_RELEASE(image);

    return ret;
}

// TextureCache - Remove

void TextureCache::removeAllTextures()
{
    for (auto& texture : _textures) {
        texture.second->release();
    }
    _textures.clear();
}

void TextureCache::removeUnusedTextures()
{
    for (auto it = _textures.cbegin(); it != _textures.cend(); /* nothing */) {
        Texture2D *tex = it->second;
        if (tex->getReferenceCount() == 1 && !tex->isBackendTextureInUse()) {
            CCLOG("cocos2d: TextureCache: removing unused texture: %s", it->first.c_str());

            tex->release();
            it = _textures.erase(it);
        }
        else {
            ++it;
        }

    }
}

void TextureCache::removeTexture(Texture2D* texture)
{
    if (!texture)
    {
        return;
    }

    for (auto it = _textures.cbegin(); it != _textures.cend(); /* nothing */) {
        if (it->second == texture) {
            it->second->release();
            it = _textures.erase(it);
            break;
        }
        else
            ++it;
    }
}

void TextureCache::removeTextureForKey(const std::string &textureKeyName)
{
    std::string key = textureKeyName;
    auto it = _textures.find(key);

    if (it == _textures.end()) {
        key = FileUtils::getInstance()->fullPathForFilename(textureKeyName);
        it = _textures.find(key);
    }

    if (it != _textures.end()) {
        it->second->release();
        _textures.erase(it);
    }
}

Texture2D* TextureCache::getTextureForKey(const std::string &textureKeyName) const
{
    std::string key = textureKeyName;
    auto it = _textures.find(key);

    if (it == _textures.end()) {
        key = FileUtils::getInstance()->fullPathForFilename(textureKeyName);
        it = _textures.find(key);
    }

    if (it != _textures.end())
        return it->second;
    return nullptr;
}

std::string TextureCache::getTextureFilePath(cocos2d::Texture2D* texture) const
{
    for (auto& item : _textures)
    {
        if (item.second == texture)
        {
            return item.first;
            break;
        }
    }
    return "";
}

void TextureCache::waitForQuit()
{
    // notify sub threads to quick
    {
        std::lock_guard<std::mutex> ul(_requestMutex);
        _needQuit = true;
        _requestQueue.clear();
    }
    _sleepCondition.notify_all();
    for (auto& thread : _loadingThreads)
        thread.join();
    _loadingThreads.clear();

    for (auto asyncStruct : _asyncStructQueue)
        delete asyncStruct;
    _asyncStructQueue.clear();
    _loadedBytes = 0;
}

std::string TextureCache::getCachedTextureInfo() const
{
    std::string buffer;
    char buftmp[4096];

    unsigned int count = 0;
    unsigned int totalBytes = 0;

    for (auto& texture : _textures) {

        memset(buftmp, 0, sizeof(buftmp));


        Texture2D* tex = texture.second;
        unsigned int bpp = tex->getBitsPerPixelForFormat();
        // Each texture takes up width * height * bytesPerPixel bytes.
        auto bytes = tex->getPixelsWide() * tex->getPixelsHigh() * bpp / 8;
        totalBytes += bytes;
        count++;
        snprintf(buftmp, sizeof(buftmp) - 1, "\"%s\" rc=%lu id=%p %lu x %lu @ %ld bpp => %lu KB\n",
            texture.first.c_str(),
            (long)tex->getReferenceCount(),
            tex->getBackendTexture(),
            (long)tex->getPixelsWide(),
            (long)tex->getPixelsHigh(),
            (long)bpp,
            (long)bytes / 1024);

        buffer += buftmp;
    }

    snprintf(buftmp, sizeof(buftmp) - 1, "TextureCache dumpDebugInfo: %ld textures, for %lu KB (%.2f MB)\n", (long)count, (long)totalBytes / 1024, totalBytes / (1024.0f*1024.0f));
    buffer += buftmp;

    return buffer;
}

void TextureCache::renameTextureWithKey(const std::string& srcName, const std::string& dstName)
{
    std::string key = srcName;
    auto it = _textures.find(key);

    if (it == _textures.end()) {
        key = FileUtils::getInstance()->fullPathForFilename(srcName);
        it = _textures.find(key);
    }

    if (it != _textures.end()) {
        std::string fullpath = FileUtils::getInstance()->fullPathForFilename(dstName);
        Texture2D* tex = it->second;

        Image* image = new (std::nothrow) Image();
        if (image)
        {
            bool ret = image->initWithImageFile(dstName);
            if (ret)
            {
                image->shareData();
                tex->initWithImage(image);
                _textures.erase(it);
                _textures.emplace(fullpath, tex);
            }
            CC_SAFE_DELETE(image);
        }
    }
}

#if CC_ENABLE_CACHE_TEXTURE_DATA

std::list<VolatileTexture*> VolatileTextureMgr::_textures;
std::unordered_map<Texture2D*, std::list<VolatileTexture*>::iterator> VolatileTextureMgr::_positions;
bool VolatileTextureMgr::_isReloading = false;

VolatileTexture::VolatileTexture(Texture2D *t)
: _texture(t)
, _uiImage(nullptr)
, _cashedImageType(kInvalid)
, _textureData(nullptr)
, _pixelFormat(backend::PixelFormat::RGBA8888)
, _fileName("")
, _text("")
{
}

VolatileTexture::~VolatileTexture()
{
    CC_SAFE_RELEASE(_uiImage);
}

void VolatileTextureMgr::addImageTexture(Texture2D *tt, const std::string& imageFileName)
{
    if (_isReloading)
    {
        return;
    }

    VolatileTexture *vt = findVolotileTexture(tt);

    vt->_cashedImageType = VolatileTexture::kImageFile;
    vt->_fileName = imageFileName;
    vt->_pixelFormat = tt->getPixelFormat();
}

void VolatileTextureMgr::addImage(Texture2D *tt, Image *image)
{
    if (tt == nullptr || image == nullptr)
        return;
    
    VolatileTexture *vt = findVolotileTexture(tt);
    image->retain();
    CC_SAFE_RELEASE(vt->_uiImage);
    vt->_uiImage = image;
    vt->_cashedImageType = VolatileTexture::kImage;
    vt->_pixelFormat = tt->getPixelFormat();
}

void VolatileTextureMgr::saveRenderTarget(Texture2D* texture)
{
    auto backendTexture = texture ? texture->getBackendTexture() : nullptr;
    if (!backendTexture || backendTexture->getTextureFormat() != backend::PixelFormat::RGBA8888) // others cannot be read
        return;
    texture->retain();
    backendTexture->getSharedBytes(0, 0, texture->getPixelsWide(), texture->getPixelsHigh(), false, [texture](const std::shared_ptr<void>& pixels, std::size_t width, std::size_t height) {
        auto image = new (std::nothrow) Image();
        if (image && image->initWithSharedPixels(pixels, (int)width, (int)height, texture->hasPremultipliedAlpha()))
            addImage(texture, image);
        else
            CCLOG("cocos2d: the content of a render target could not be saved");
        CC_SAFE_RELEASE(image);
        texture->release();
    }, false);
}

void VolatileTextureMgr::saveRenderTargets()
{
    for (const auto& item : _textures)
        if (item->_texture->isRenderTarget())
            saveRenderTarget(item->_texture);
}

void VolatileTextureMgr::releaseSavedRenderTargets()
{
    for (const auto& item : _textures)
    {
        if (!item->_texture->isRenderTarget())
            continue;
        CC_SAFE_RELEASE_NULL(item->_uiImage);
        item->_cashedImageType = VolatileTexture::kInvalid;
    }
}

VolatileTexture* VolatileTextureMgr::findVolotileTexture(Texture2D *tt)
{
    const auto found = _positions.find(tt);
    if (found != _positions.end())
        return *found->second;

    auto vt = new (std::nothrow) VolatileTexture(tt);
    _positions.emplace(tt, _textures.insert(_textures.end(), vt));
    return vt;
}

void VolatileTextureMgr::addDataTexture(Texture2D *tt, void* data, int dataLen, backend::PixelFormat pixelFormat, const Size& contentSize)
{
    if (_isReloading)
    {
        return;
    }

    VolatileTexture *vt = findVolotileTexture(tt);

    vt->_cashedImageType = VolatileTexture::kImageData;
    vt->_textureData = data;
    vt->_dataLen = dataLen;
    vt->_pixelFormat = pixelFormat;
    vt->_textureSize = contentSize;
}

void VolatileTextureMgr::addStringTexture(Texture2D *tt, const char* text, const FontDefinition& fontDefinition)
{
    if (_isReloading)
    {
        return;
    }

    VolatileTexture *vt = findVolotileTexture(tt);

    vt->_cashedImageType = VolatileTexture::kString;
    vt->_text = text;
    vt->_fontDefinition = fontDefinition;
}

void VolatileTextureMgr::removeTexture(Texture2D *t)
{
    const auto found = _positions.find(t);
    if (found == _positions.end())
        return;
    delete *found->second;
    _textures.erase(found->second);
    _positions.erase(found);
}

void VolatileTextureMgr::reloadAllTextures()
{
    _isReloading = true;
    CCLOG("reload all texture");

    for (auto& texture : _textures)
    {
        VolatileTexture *vt = texture;

        switch (vt->_cashedImageType)
        {
        case VolatileTexture::kImageFile:
        {
            reloadTexture(vt->_texture, vt->_fileName, vt->_pixelFormat);

            // etc1 support check whether alpha texture exists & load it
            auto alphaFile = vt->_fileName + TextureCache::getETC1AlphaFileSuffix();
            reloadTexture(vt->_texture->getAlphaTexture(), alphaFile, vt->_pixelFormat);
        }
        break;
        case VolatileTexture::kImageData:
        {
            vt->_texture->initWithData(vt->_textureData,
                vt->_dataLen,
                vt->_pixelFormat,
                vt->_textureSize.width,
                vt->_textureSize.height,
                vt->_textureSize);
        }
        break;
        case VolatileTexture::kString:
        {
            vt->_texture->initWithString(vt->_text.c_str(), vt->_fontDefinition);
        }
        break;
        case VolatileTexture::kImage:
        {
            vt->_texture->initWithImage(vt->_uiImage, vt->_pixelFormat);
        }
        break;
        default:
            break;
        }
    }

    _isReloading = false;
}

void VolatileTextureMgr::reloadTexture(Texture2D* texture, const std::string& filename, backend::PixelFormat pixelFormat)
{
    if (!texture)
        return;

    Image* image = new (std::nothrow) Image();
    Data data = FileUtils::getInstance()->getDataFromFile(filename);

    if (image && image->initWithImageData(data.getBytes(), data.getSize()))
    {
        image->shareData();
        texture->initWithImage(image, pixelFormat);
    }

    CC_SAFE_RELEASE(image);
}

#endif // CC_ENABLE_CACHE_TEXTURE_DATA

NS_CC_END

