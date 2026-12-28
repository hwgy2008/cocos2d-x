# Tests of the render backend without a window or a graphics API.

set(APP_NAME backend-tests)

add_executable(${APP_NAME}
    main.cpp
    TestSupport.h
    ModelExecutor.h
    ModelExecutor.cpp
    PropertyTest.cpp
    CommonExecutorTest.cpp
    BackendTest.cpp
    VulkanTest.cpp
)
target_link_libraries(${APP_NAME} cocos2d)
# These tests look behind the public headers.
set_target_properties(${APP_NAME} PROPERTIES CXX_STANDARD 20 FOLDER "Tests")

if(WINDOWS)
    set_target_properties(${APP_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${APP_NAME}")
    cocos_copy_target_dll(${APP_NAME})
endif()
