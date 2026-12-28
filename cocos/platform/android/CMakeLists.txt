cmake_minimum_required(VERSION 3.6)

# need to whole-archive this lib
set(target_name cpp_android_spec)

project(${target_name})

set(${target_name}_src
  CCDevice-android.cpp
  javaactivity-android.cpp
  CCWindowSurface-android.cpp
  jni/JniHelper.cpp
  jni/TouchesJni.cpp
  jni/Java_org_cocos2dx_lib_Cocos2dxAccelerometer.cpp
  jni/Java_org_cocos2dx_lib_Cocos2dxBitmap.cpp
  jni/Java_org_cocos2dx_lib_Cocos2dxHelper.cpp
  jni/Java_org_cocos2dx_lib_Cocos2dxRenderer.cpp
)

add_library(${target_name} STATIC
  ${${target_name}_src}
)

target_include_directories(${target_name}
  PRIVATE ..
  PRIVATE ../..
)

# uses internal headers of the engine
set_target_properties(${target_name} PROPERTIES CXX_STANDARD 20)

# Which backends there are has to be the same in all parts of the engine.
if(CC_ENABLE_VULKAN)
    target_compile_definitions(${target_name} PRIVATE CC_USE_VULKAN)
endif()
