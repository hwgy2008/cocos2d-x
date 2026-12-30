# Vulkan cannot compile GLSL, so tools/ccshader builds the shaders of the engine and of games ahead. Nothing has to be
# installed or configured for it.

if(WINDOWS OR ANDROID)
    option(CC_ENABLE_VULKAN "Contain the Vulkan backend. A game chooses it with Renderer::setRenderBackend" ON)
else()
    set(CC_ENABLE_VULKAN OFF)
endif()

# A game can also set it before it includes the engine.
if(NOT DEFINED CC_SHADER_PRECISION)
    set(CC_SHADER_PRECISION highp CACHE STRING "Precision of the fragment shaders of the engine on phones, highp or mediump. See cocos/renderer/ccShaders.h")
    set_property(CACHE CC_SHADER_PRECISION PROPERTY STRINGS highp mediump)
endif()
if(NOT CC_SHADER_PRECISION MATCHES "^(highp|mediump)$")
    message(FATAL_ERROR "CC_SHADER_PRECISION is '${CC_SHADER_PRECISION}', but it can only be highp or mediump. See cocos/renderer/ccShaders.h.")
endif()

# Finds the tool that belongs to these sources: one that was built before if it fits, otherwise it is built once.
function(cocos_find_ccshader output)
    get_property(known GLOBAL PROPERTY COCOS_CCSHADER)
    if(known)
        set(${output} ${known} PARENT_SCOPE)
        return()
    endif()
    set(source ${COCOS2DX_ROOT_PATH}/tools/ccshader)
    file(STRINGS ${source}/src/Builder.h generator REGEX "GENERATOR_VERSION =")
    string(REGEX REPLACE ".*\"(.*)\".*" "\\1" generator "${generator}")
    file(STRINGS ${COCOS2DX_ROOT_PATH}/cocos/renderer/backend/shader/ShaderPackage.h package REGEX "PACKAGE_VERSION =")
    string(REGEX REPLACE ".*= ([0-9]+).*" "\\1" package "${package}")
    set(wanted "${generator}.${package}")

    string(TOLOWER "${CMAKE_HOST_SYSTEM_NAME}" system)
    set(suffix "")
    if(CMAKE_HOST_WIN32)
        set(suffix ".exe")
    endif()
    set(built ${CMAKE_BINARY_DIR}/ccshader)
    foreach(candidate ${source}/prebuilt/${system}-x86_64/ccshader${suffix} ${built}/bin/ccshader${suffix})
        if(EXISTS ${candidate})
            execute_process(COMMAND ${candidate} --version OUTPUT_VARIABLE version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE result)
            if(result EQUAL 0 AND version STREQUAL wanted)
                set_property(GLOBAL PROPERTY COCOS_CCSHADER ${candidate})
                set(${output} ${candidate} PARENT_SCOPE)
                return()
            endif()
        endif()
    endforeach()

    message(STATUS "Building tools/ccshader for this computer, which is done once")
    # A program for this computer, whatever the project is built for. So it does not get the toolchain of the project.
    execute_process(COMMAND ${CMAKE_COMMAND} -S ${source} -B ${built} -DCMAKE_BUILD_TYPE=Release -DCCSHADER_TESTS=OFF
        -DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${built}/bin -DCMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE=${built}/bin
        OUTPUT_VARIABLE log ERROR_VARIABLE log RESULT_VARIABLE result)
    if(result EQUAL 0)
        execute_process(COMMAND ${CMAKE_COMMAND} --build ${built} --config Release --parallel OUTPUT_VARIABLE log ERROR_VARIABLE log RESULT_VARIABLE result)
    endif()
    if(NOT result EQUAL 0 OR NOT EXISTS ${built}/bin/ccshader${suffix})
        message(FATAL_ERROR "tools/ccshader could not be built, which the Vulkan backend needs. Use -DCC_ENABLE_VULKAN=OFF to do without it.\n${log}")
    endif()
    set_property(GLOBAL PROPERTY COCOS_CCSHADER ${built}/bin/ccshader${suffix})
    set(${output} ${built}/bin/ccshader${suffix} PARENT_SCOPE)
endfunction()

if(ANDROID)
    set(COCOS_SHADER_PLATFORM android-vulkan)
else()
    set(COCOS_SHADER_PLATFORM windows-vulkan)
endif()
set(COCOS_ENGINE_SHADERS ${COCOS2DX_ROOT_PATH}/cocos/renderer/shaders/programs.txt)

# Builds the shaders of the engine into a file that VKExecutorFactory.cpp includes. The result is the folder it is in.
function(cocos_build_engine_shaders sources folder)
    cocos_find_ccshader(tool)
    set(generated ${CMAKE_BINARY_DIR}/generated)
    file(GLOB shaders CONFIGURE_DEPENDS ${COCOS2DX_ROOT_PATH}/cocos/renderer/shaders/*)
    add_custom_command(OUTPUT ${generated}/EngineShadersVulkan.inl
        COMMAND ${tool} build --platform ${COCOS_SHADER_PLATFORM} --precision ${CC_SHADER_PRECISION} --engine ${COCOS_ENGINE_SHADERS} --out ${generated}/EngineShadersVulkan.inl
        DEPENDS ${shaders} ${tool}
        COMMENT "Building the shaders of the engine for Vulkan" VERBATIM)
    set(${sources} ${generated}/EngineShadersVulkan.inl PARENT_SCOPE)
    set(${folder} ${generated} PARENT_SCOPE)
endfunction()

# Builds all shaders below the resource folders into one file next to the resources of the game:
#   cocos_build_shaders(<target> OUTPUT <folder> FOLDERS <resource folders>)
# Only what changed is built again. A mistake in a shader stops the build and names the line.
function(cocos_build_shaders cocos_target)
    if(NOT CC_ENABLE_VULKAN)
        return()
    endif()
    cmake_parse_arguments(opt "" "OUTPUT" "FOLDERS" ${ARGN})
    cocos_find_ccshader(tool)
    add_custom_target(SHADERS-${cocos_target} ALL
        COMMAND ${tool} build --platform ${COCOS_SHADER_PLATFORM} --precision ${CC_SHADER_PRECISION} --engine ${COCOS_ENGINE_SHADERS}
            --cache ${CMAKE_CURRENT_BINARY_DIR}/ccshader-cache --out ${opt_OUTPUT}/shaders-${COCOS_SHADER_PLATFORM}.ccsl ${opt_FOLDERS}
        COMMENT "Building the shaders of ${cocos_target} for Vulkan" VERBATIM)
    set_target_properties(SHADERS-${cocos_target} PROPERTIES FOLDER Utils)
    add_dependencies(${cocos_target} SHADERS-${cocos_target})
    if(TARGET SYNC_RESOURCE-${cocos_target})
        add_dependencies(SHADERS-${cocos_target} SYNC_RESOURCE-${cocos_target})
    endif()
endfunction()
