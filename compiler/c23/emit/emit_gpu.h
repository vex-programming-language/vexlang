#ifndef VEX_EMIT_GPU_H
#define VEX_EMIT_GPU_H

#include "overseer/overseer.h"

/**
 * Lowers all `#discrete` methods referenced via `GraphicsCompute.fromDiscrete(...)`,
 * `VertexCompute.fromDiscrete(...)`, and `FragmentCompute.fromDiscrete(...)`
 * into Metal Shading Language (`.metal`) and Vulkan GLSL 450 / SPIR-V (`.comp`/`.vert`/`.frag` + `.spv`),
 * and writes `<outDir>/vex_gpu_shaders.h` with embedded MSL strings and SPIR-V paths.
 *
 * @param ov             validated program overseer
 * @param arena          compiler arena for temporary allocations
 * @param files          parsed translation units
 * @param fileCount      number of translation units
 * @param outDir         generated C23 output directory (e.g. `build/gen`)
 * @param isSoftwareOnly true under `--software-only` (emits empty stubs, skips GPU compilation)
 * @return true on success, false on shader emission or SPIR-V compilation error
 */
bool vex_emit_gpu_program(readonly VexOverseer *ov,
                          VexCompilerArena *arena,
                          readonly VexFile *files,
                          bytes fileCount,
                          string outDir,
                          bool isSoftwareOnly);


typedef enum VexGpuTarget {
    VEX_GPU_METAL = 0,
    VEX_GPU_GLSL  = 1
} VexGpuTarget;

typedef enum VexGpuStage {
    VEX_GPU_STAGE_COMPUTE  = 0,
    VEX_GPU_STAGE_VERTEX   = 1,
    VEX_GPU_STAGE_FRAGMENT = 2
} VexGpuStage;

/**
 * Lowers a single `#discrete` compute method into MSL or GLSL 450 source text in the arena.
 *
 * @param ov     validated program overseer
 * @param cls    owning class AST
 * @param meth   entry `#discrete` method AST
 * @param target VEX_GPU_METAL or VEX_GPU_GLSL
 * @param arena  compiler arena receiving the output string buffer
 * @param outSrc receives the emitted shader source string
 * @return true on success, false if arguments are invalid
 */
bool vex_emit_gpu_shader_source(readonly VexOverseer *ov,
                                readonly VexFile *cls,
                                readonly VexMethod *meth,
                                VexGpuTarget target,
                                VexCompilerArena *arena,
                                VexStr *outSrc);

/**
 * Lowers a single `#discrete` method for a specific GPU pipeline stage
 * (`VEX_GPU_STAGE_COMPUTE`, `VEX_GPU_STAGE_VERTEX`, or `VEX_GPU_STAGE_FRAGMENT`)
 * into MSL or GLSL 450 source text in the arena.
 *
 * @param ov     validated program overseer
 * @param cls    owning class AST
 * @param meth   entry `#discrete` method AST
 * @param target VEX_GPU_METAL or VEX_GPU_GLSL
 * @param stage  GPU pipeline stage to emit
 * @param arena  compiler arena receiving the output string buffer
 * @param outSrc receives the emitted shader source string
 * @return true on success, false if arguments are invalid
 */
bool vex_emit_gpu_stage_shader_source(readonly VexOverseer *ov,
                                      readonly VexFile *cls,
                                      readonly VexMethod *meth,
                                      VexGpuTarget target,
                                      VexGpuStage stage,
                                      VexCompilerArena *arena,
                                      VexStr *outSrc);

typedef struct VexGpuKernelRef {
    readonly VexFile   *cls;
    readonly VexMethod *meth;
    VexGpuStage         stage;
} VexGpuKernelRef;

typedef struct VexGpuKernelList {
    VexGpuKernelRef *items;
    bytes            count;
    bytes            cap;
} VexGpuKernelList;

typedef struct VexGpuModVarRef {
    readonly VexFile      *cls;
    readonly VexModuleVar *mv;
} VexGpuModVarRef;

typedef struct VexGpuModVarList {
    VexGpuModVarRef *items;
    bytes            count;
    bytes            cap;
} VexGpuModVarList;

typedef struct VexGpuStructList {
    readonly VexFile **items;
    bytes              count;
    bytes              cap;
} VexGpuStructList;

typedef struct VexGpuBuf {
    char *data;
    bytes len;
    bytes cap;
} VexGpuBuf;

typedef struct VexGpuEmitCtx {
    readonly VexOverseer *ov;
    VexGpuTarget          target;
    VexGpuStage           stage;
    readonly VexFile     *curCls;
    readonly VexMethod   *curMeth;
    readonly VexMethod   *entryMeth;
    bool                  inEntry;
    VexGpuBuf            *out;
    u32                   indent;
    VexStr                localNames[64];
    VexStr                localTypes[64];
    bytes                 localCount;
} VexGpuEmitCtx;


#endif
