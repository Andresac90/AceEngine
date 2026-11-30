# Shader build. The shaders are plain HLSL (engine/shaders/*.hlsl, shared code in
# *.hlsli): no Slang-only syntax, and they also pass glslang's HLSL front end.
# They are compiled by slangc, which reads HLSL, because Microsoft's DXC has no
# macOS arm64 release. Each file's vsMain and fsMain become one file per entry
# point (<name>.vs.spv / <name>.fs.spv). Vulkan consumes the SPIR-V directly,
# Metal transpiles it at load time, D3D12 gets DXIL (Windows).
set(ACE_SLANG_VERSION 2026.22)
# slangc is a host tool: when cross-compiling (iOS, Android) do not look in the target sysroot.
# Only the pinned release's folders, never PATH: the Vulkan SDK puts its own,
# different slangc on PATH (2026.17 rejects these shaders). -DSLANGC=<path> overrides.
find_program(SLANGC slangc PATHS $ENV{HOME}/.cache/ace/slang/bin ${CMAKE_BINARY_DIR}/_slang/bin NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
if(NOT SLANGC)
  if(CMAKE_HOST_APPLE)
    set(_slang_pkg macos-aarch64)
  elseif(CMAKE_HOST_WIN32)
    set(_slang_pkg windows-x86_64)
  else()
    set(_slang_pkg linux-x86_64)
  endif()
  message(STATUS "Downloading Slang ${ACE_SLANG_VERSION} (${_slang_pkg})")
  FetchContent_Declare(slang_bin
    URL https://github.com/shader-slang/slang/releases/download/v${ACE_SLANG_VERSION}/slang-${ACE_SLANG_VERSION}-${_slang_pkg}.tar.gz
    SOURCE_DIR ${CMAKE_BINARY_DIR}/_slang)
  FetchContent_MakeAvailable(slang_bin)
  find_program(SLANGC slangc HINTS ${CMAKE_BINARY_DIR}/_slang/bin NO_CMAKE_FIND_ROOT_PATH REQUIRED)
endif()
message(STATUS "slangc: ${SLANGC}")

# ace_compile_shaders(<target> <out_dir> <shader.hlsl>...)
# A file named <base>_hw.hlsl is the hardware ray-tracing variant of <base>.hlsl
# (it includes it): it needs SPIR-V 1.4 with ray queries and shader model 6.5,
# and is only loaded on devices that have them.
function(ace_compile_shaders target out_dir)
  set(outputs)
  file(GLOB _includes ${CMAKE_SOURCE_DIR}/engine/shaders/*.hlsli ${CMAKE_SOURCE_DIR}/engine/shaders/*.h)
  foreach(src ${ARGN})
    get_filename_component(name ${src} NAME_WE)
    set(spirv_profile -profile spirv_1_3)
    set(dxil_profile sm_6_0)
    set(depends ${src})
    if(name MATCHES "_hw$")
      set(spirv_profile -profile spirv_1_4 -capability spvRayQueryKHR)
      set(dxil_profile sm_6_5)
      string(REPLACE "_hw.hlsl" ".hlsl" base_src ${src})
      list(APPEND depends ${base_src})
    endif()
    foreach(stage vs fs)
      if(stage STREQUAL vs)
        set(entry vsMain)
        set(slang_stage vertex)
      else()
        set(entry fsMain)
        set(slang_stage fragment)
      endif()
      set(out ${out_dir}/${name}.${stage}.spv)
      add_custom_command(OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${out_dir}
        COMMAND ${SLANGC} -lang hlsl ${src} -target spirv ${spirv_profile} -entry ${entry} -stage ${slang_stage}
                -matrix-layout-column-major -O2 -o ${out}
        DEPENDS ${depends} ${_includes} VERBATIM
        COMMENT "slangc ${name}.${stage}")
      list(APPEND outputs ${out})
      if(WIN32) # DXIL for the D3D12 backend; slangc ships dxcompiler on Windows.
        set(out_dx ${out_dir}/${name}.${stage}.dxil)
        add_custom_command(OUTPUT ${out_dx}
          COMMAND ${SLANGC} -lang hlsl ${src} -target dxil -profile ${dxil_profile} -entry ${entry} -stage ${slang_stage}
                  -matrix-layout-column-major -O2 -o ${out_dx}
          DEPENDS ${depends} ${_includes} VERBATIM)
        list(APPEND outputs ${out_dx})
      endif()
    endforeach()
  endforeach()
  add_custom_target(${target} ALL DEPENDS ${outputs})
endfunction()
