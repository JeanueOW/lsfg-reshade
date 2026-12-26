include(FetchContent)
# The presets share FetchContent's population scripts and source directories.
file(MAKE_DIRECTORY "${FETCHCONTENT_BASE_DIR}")
file(LOCK "${FETCHCONTENT_BASE_DIR}/populate.lock" TIMEOUT 90)
function(pinned_archive name project revision digest)
    set(url "https://codeload.github.com/${project}/zip/${revision}")
    if(EXISTS "${FETCHCONTENT_BASE_DIR}/${name}.zip")
        set(url "${FETCHCONTENT_BASE_DIR}/${name}.zip")
    endif()
    FetchContent_Declare(${name} URL "${url}" URL_HASH SHA256=${digest} SOURCE_SUBDIR headers_only)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
pinned_archive(minhook TsudaKageyu/minhook 8fda4f5481fed5797dc2651cd91e238e9b3928c6
    D0EDA11DBEEF0D300A320FBC0EDE64F6C03CC6F20382C2EA56D97A1BBBD21002)
pinned_archive(imgui ocornut/imgui 144727fad6ded3055d388dadc4072c9c25ee1891
    A246CF3D961E295D2A1AB0C46FBE98FDDBC10C594A6B49890D5B37789F630FE8)
pinned_archive(reshade_sdk crosire/reshade 564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a
    5578D2AC78D5ADD15FD9CDB122F01AA11813DDE0EF97AF1F38CB41684BD0DB81)
file(LOCK "${FETCHCONTENT_BASE_DIR}/populate.lock" RELEASE)
add_library(minhook STATIC
    "${minhook_SOURCE_DIR}/src/buffer.c" "${minhook_SOURCE_DIR}/src/hook.c"
    "${minhook_SOURCE_DIR}/src/trampoline.c" "${minhook_SOURCE_DIR}/src/hde/hde${compiler_bits}.c")
target_include_directories(minhook SYSTEM PUBLIC "${minhook_SOURCE_DIR}/include")
