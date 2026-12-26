cmake_minimum_required(VERSION 3.20)
project(vex C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(vex_rt STATIC
    runtime/vex_runtime.c
    runtime/vex_os_shim.c
    runtime/vex_crypto.c
    runtime/vex_cap.c
    runtime/vex_vm.c
    runtime/vex_arm64_enc.c
    runtime/vex_jit_arm64.c
    runtime/vex_macho_arm64.c
    runtime/vex_relational.c
)
target_include_directories(vex_rt PUBLIC runtime)
target_compile_options(vex_rt PRIVATE -Oz -Wall -Wextra -Wpedantic)
set_source_files_properties(runtime/vex_vm.c PROPERTIES COMPILE_OPTIONS "-O2")

add_library(vex_x64_aot STATIC
    runtime/vex_x86_64_enc.c
    runtime/vex_x86_64_codegen.c
    runtime/vex_macho_x86_64.c
    runtime/vex_elf_x86_64.c
    runtime/vex_pe_x86_64.c
)
target_include_directories(vex_x64_aot PUBLIC runtime)
target_compile_options(vex_x64_aot PRIVATE -Os -Wall -Wextra -Wpedantic)
if(UNIX AND NOT APPLE)
    target_link_libraries(vex_rt PUBLIC m pthread)
else()
    target_link_libraries(vex_rt PUBLIC m)
endif()

add_executable(vexrun
    runtime/vexrun_main.c
)
target_link_libraries(vexrun PRIVATE vex_rt)
target_compile_options(vexrun PRIVATE -Os -Wall -Wextra -Wpedantic)
if(APPLE)
    target_link_options(vexrun PRIVATE -Wl,-dead_strip -Wl,-x)
endif()

if(APPLE)
    add_executable(vexrun-gpu
        runtime/vexrun_gpu_main.c
        runtime/vex_gpu_vulkan.c
    )
    target_include_directories(vexrun-gpu PRIVATE runtime /opt/homebrew/include)
    target_link_libraries(vexrun-gpu PRIVATE
        vex_rt
        objc
        "-framework Foundation"
    )
    target_compile_options(vexrun-gpu PRIVATE -Os -Wall -Wextra -Wpedantic)
    target_link_options(vexrun-gpu PRIVATE -Wl,-dead_strip -Wl,-x)
else()
    add_executable(vexrun-gpu
        runtime/vexrun_gpu_main.c
        runtime/vex_gpu_vulkan.c
    )
    target_include_directories(vexrun-gpu PRIVATE runtime)
    target_link_libraries(vexrun-gpu PRIVATE vex_rt dl)
    target_compile_options(vexrun-gpu PRIVATE -Os -Wall -Wextra -Wpedantic)
endif()

add_library(vex_front STATIC
    compiler/c23/base/base.c
    compiler/c23/instance/instance.c
    compiler/c23/diag/diag.c
    compiler/c23/ast/ast.c
    compiler/c23/lex/lex.c
    compiler/c23/parse/parse.c
    compiler/c23/parse/parse_expr.c
    compiler/c23/parse/parse_stmt.c
    compiler/c23/overseer/overseer.c
    compiler/c23/mir/mir.c
    compiler/c23/doctor/doctor_cfg.c
    compiler/c23/doctor/doctor_proof.c
    compiler/c23/doctor/doctor.c
    compiler/c23/check/check_types.c
    compiler/c23/check/check_expr.c
    compiler/c23/check/check.c
    compiler/c23/substrate/substrate.c
    compiler/c23/emit/emit_gpu.c
    compiler/c23/emit/emit_air_metallib.c
    compiler/c23/emit/emit_spirv.c
    compiler/c23/emit/emit_ptx.c
    compiler/c23/emit/emit_dxil.c
    compiler/c23/compactor/compactor_trim.c
    compiler/c23/compactor/compactor_write.c
    compiler/c23/compactor/compactor_read.c
    compiler/c23/front/vex_front.c
)
target_include_directories(vex_front PUBLIC compiler/c23/front PRIVATE compiler/c23 runtime)
target_compile_options(vex_front PRIVATE -Wall -Wextra -Wpedantic)

add_executable(vexrun-script
    runtime/vexrun_script_main.c
)
target_link_libraries(vexrun-script PRIVATE vex_rt vex_front)
target_compile_options(vexrun-script PRIVATE -Wall -Wextra -Wpedantic)

add_library(vex_shims STATIC
    runtime/vex_runtime.c
)
target_include_directories(vex_shims PRIVATE runtime ../library/core ../library/core/shim)
target_compile_options(vex_shims PRIVATE -Os -Wall -Wextra)
if(APPLE)
    target_compile_options(vex_shims PRIVATE -mmacosx-version-min=14.0)
endif()

add_executable(vexc
    compiler/c23/compactor/vex_emit_arm64_macos.c
    compiler/c23/cli/cli.c
    compiler/c23/main.c
)

target_include_directories(vexc PRIVATE compiler/c23 runtime)
target_link_libraries(vexc PRIVATE vex_front vex_rt vex_x64_aot)
add_dependencies(vexc vex_shims)
target_compile_options(vexc PRIVATE -Wall -Wextra -Wpedantic)

add_executable(vex-lsp
    lsp/lsp_json.c
    lsp/lsp_server.c
    lsp/vex_lsp_main.c
)
target_include_directories(vex-lsp PRIVATE lsp)
target_link_libraries(vex-lsp PRIVATE vex_front)
target_compile_options(vex-lsp PRIVATE -Os -Wall -Wextra -Wpedantic)
if(APPLE)
    target_link_options(vex-lsp PRIVATE -Wl,-dead_strip)
endif()
