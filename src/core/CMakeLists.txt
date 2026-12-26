find_program(FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64"
    "$ENV{WindowsSdkDir}/bin/$ENV{WindowsSDKVersion}/x64" REQUIRED)
add_library(lsfg_core STATIC shader_pack.cpp generator.cpp lsfg4.cpp lsfg3.cpp timer.cpp color.cpp)
target_include_directories(lsfg_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/.." PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(lsfg_core PUBLIC d3d11 PRIVATE d3dcompiler dxguid)

function(embed_shader entry profile)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/${entry}.h")
    add_custom_command(OUTPUT "${header}"
        COMMAND "${FXC}" /nologo /WX /O3 /T ${profile} /E ${entry} /Vn ${entry} /Fh "${header}"
                "${CMAKE_CURRENT_SOURCE_DIR}/color.hlsl"
        DEPENDS color.hlsl VERBATIM)
    target_sources(lsfg_core PRIVATE "${header}")
endfunction()
embed_shader(fullscreen vs_5_0)
foreach(entry copy_color swap_rb decode_pq encode_pq decode_pq_half)
    embed_shader(${entry} ps_5_0)
endforeach()
