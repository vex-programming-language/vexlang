#include "compactor/compactor.h"

static u8 VexCompRead_u8(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 1u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u8 v = (*rd).data[(*rd).pos];
    (*rd).pos = (*rd).pos + 1u;
    return v;
}

static u16 VexCompRead_u16(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 2u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u16 v = (u16) ((u16) (*rd).data[(*rd).pos] | ((u16) (*rd).data[(*rd).pos + 1u] << 8u));
    (*rd).pos = (*rd).pos + 2u;
    return v;
}

static u32 VexCompRead_u32(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 4u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u32 v = 0u;
    for (u32 i = 0u; i < 4u; i++) {
        v = v | ((u32) (*rd).data[(*rd).pos + i] << (i * 8u));
    }
    (*rd).pos = (*rd).pos + 4u;
    return v;
}

static u64 VexCompRead_u64(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 8u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u64 v = 0u;
    for (u32 i = 0u; i < 8u; i++) {
        v = v | ((u64) (*rd).data[(*rd).pos + i] << (i * 8u));
    }
    (*rd).pos = (*rd).pos + 8u;
    return v;
}

static VexStr VexCompRead_str(VexCompReader *rd)
{
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    u32 n = VexCompRead_u32(rd);
    if ((*rd).hadError || n > (*rd).len - (*rd).pos) {
        (*rd).hadError = true;
        return empty;
    }
    char *buf = (char *) VexCompilerArena_alloc((*rd).arena, (bytes) n + 1u);
    if (n > 0u) {
        memcpy(buf, (*rd).data + (*rd).pos, (bytes) n);
    }
    buf[n] = '\0';
    (*rd).pos = (*rd).pos + (bytes) n;
    VexStr out;
    out.data = buf;
    out.len = (bytes) n;
    return out;
}

/**
 * Reads and validates a binary .vexc v2 file into a VexCompUnit.
 * @param arena compiler arena
 * @param path  path to .vexc file
 * @param out   receives populated VexCompUnit
 * @return true when valid and loaded cleanly
 */
bool vex_compactor_read_file(VexCompilerArena *arena,
                             string path,
                             VexCompUnit *out)
{
    memset(out, 0, sizeof(VexCompUnit));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: cannot open '%s'\n", path);
        return false;
    }
    (discard) fseek(fp, 0, SEEK_END);
    i64 sz = ftell(fp);
    (discard) fseek(fp, 0, SEEK_SET);
    if (sz < 38) {
        fclose(fp);
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: '%s' is too small or corrupt\n", path);
        return false;
    }
    u8 *raw = (u8 *) VexCompilerArena_alloc(arena, (bytes) sz);
    bytes got = fread(raw, 1u, (bytes) sz, fp);
    fclose(fp);
    if (got != (bytes) sz) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: short read on '%s'\n", path);
        return false;
    }

    VexCompReader rd;
    memset(&rd, 0, sizeof(VexCompReader));
    rd.arena = arena;
    rd.data = raw;
    rd.len = (bytes) sz;

    u8 m0 = VexCompRead_u8(&rd);
    u8 m1 = VexCompRead_u8(&rd);
    u8 m2 = VexCompRead_u8(&rd);
    u8 m3 = VexCompRead_u8(&rd);
    if (m0 != (u8) VEX_COMP_MAGIC_0 || m1 != (u8) VEX_COMP_MAGIC_1 ||
        m2 != (u8) VEX_COMP_MAGIC_2 || m3 != (u8) VEX_COMP_MAGIC_3) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: invalid magic header in '%s' (expected 'VEXC')\n", path);
        return false;
    }

    (*out).versionMajor = VexCompRead_u16(&rd);
    (*out).versionMinor = VexCompRead_u16(&rd);
    if ((*out).versionMajor != VEX_COMP_VERSION_MAJOR || (*out).versionMinor != VEX_COMP_VERSION_MINOR) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: unsupported format version %u.%u in '%s'\n",
                (*out).versionMajor, (*out).versionMinor, path);
        return false;
    }
    (*out).flags = VexCompRead_u32(&rd);
    (*out).abiHash = VexCompRead_u64(&rd);
    (*out).requiredCaps = VexCompRead_u64(&rd);
    (*out).structSize = VexCompRead_u32(&rd);
    (*out).structAlign = VexCompRead_u16(&rd);
    (*out).structPadding = VexCompRead_u16(&rd);
    (*out).parentTypeIdx = VexCompRead_u16(&rd);
    (*out).className = VexCompRead_str(&rd);
    (*out).packageName = VexCompRead_str(&rd);
    (*out).symbolPrefix = VexCompRead_str(&rd);

    (*out).depCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).depCount > 4096u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: corrupt deps table in '%s'\n", path);
        return false;
    }
    if ((*out).depCount > 0u) {
        (*out).deps = (VexCompDep *) VexCompilerArena_alloc(arena, (bytes) (*out).depCount * sizeof(VexCompDep));
        for (u32 i = 0u; i < (*out).depCount; i++) {
            (*out).deps[i].kind = VexCompRead_u8(&rd);
            (*out).deps[i].path = VexCompRead_str(&rd);
            (*out).deps[i].alias = VexCompRead_str(&rd);
            (*out).deps[i].targetPrefix = VexCompRead_str(&rd);
        }
    }

    (*out).nameCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).nameCount > 65535u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: corrupt names table in '%s'\n", path);
        return false;
    }
    if ((*out).nameCount > 0u) {
        (*out).names = (VexCompNameEntry *) VexCompilerArena_alloc(
            arena, (bytes) (*out).nameCount * sizeof(VexCompNameEntry));
        for (u32 i = 0u; i < (*out).nameCount; i++) {
            (*out).names[i].kind = VexCompRead_u8(&rd);
            (*out).names[i].flags = VexCompRead_u8(&rd);
            (*out).names[i].auxA = VexCompRead_u16(&rd);
            (*out).names[i].auxB = VexCompRead_u16(&rd);
            (*out).names[i].text = VexCompRead_str(&rd);
        }
    }

    (*out).fieldCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).fieldCount > 4096u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: corrupt fields table in '%s'\n", path);
        return false;
    }
    if ((*out).fieldCount > 0u) {
        (*out).fields = (VexCompField *) VexCompilerArena_alloc(
            arena, (bytes) (*out).fieldCount * sizeof(VexCompField));
        for (u32 i = 0u; i < (*out).fieldCount; i++) {
            (*out).fields[i].nameIdx = VexCompRead_u16(&rd);
            (*out).fields[i].typeIdx = VexCompRead_u16(&rd);
            u16 ff = VexCompRead_u16(&rd);
            (*out).fields[i].flags = ff;
            (*out).fields[i].isSlice = (ff & VEX_CFLD_SLICE) != 0u;
            (*out).fields[i].isPrivate = (ff & VEX_CFLD_PRIVATE) != 0u;
            (*out).fields[i].isFinal = (ff & VEX_CFLD_FINAL) != 0u;
            (*out).fields[i].offsetBytes = VexCompRead_u32(&rd);
            (*out).fields[i].sizeBytes = VexCompRead_u32(&rd);
            (*out).fields[i].alignBytes = VexCompRead_u16(&rd);
            (*out).fields[i].arrayLen = VexCompRead_u32(&rd);
            if ((*out).fields[i].nameIdx >= (*out).nameCount || (*out).fields[i].typeIdx >= (*out).nameCount) {
                rd.hadError = true;
            }
        }
    }

    (*out).modVarCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).modVarCount > 4096u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: corrupt modvars table in '%s'\n", path);
        return false;
    }
    if ((*out).modVarCount > 0u) {
        (*out).modVars = (VexCompModVar *) VexCompilerArena_alloc(
            arena, (bytes) (*out).modVarCount * sizeof(VexCompModVar));
        for (u32 i = 0u; i < (*out).modVarCount; i++) {
            (*out).modVars[i].nameIdx = VexCompRead_u16(&rd);
            (*out).modVars[i].typeIdx = VexCompRead_u16(&rd);
            (*out).modVars[i].flags = VexCompRead_u16(&rd);
            (*out).modVars[i].initImm = (i64) VexCompRead_u64(&rd);
            if ((*out).modVars[i].nameIdx >= (*out).nameCount || (*out).modVars[i].typeIdx >= (*out).nameCount) {
                rd.hadError = true;
            }
        }
    }

    (*out).shaderCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).shaderCount > 1024u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: corrupt shaders table in '%s'\n", path);
        return false;
    }
    if ((*out).shaderCount > 0u) {
        (*out).shaders = (VexCompShader *) VexCompilerArena_alloc(
            arena, (bytes) (*out).shaderCount * sizeof(VexCompShader));
        for (u32 i = 0u; i < (*out).shaderCount; i++) {
            VexCompShader *sh = &(*out).shaders[i];
            memset(sh, 0, sizeof(VexCompShader));
            (*sh).symNameIdx = VexCompRead_u16(&rd);
            (*sh).mslEntryIdx = VexCompRead_u16(&rd);
            (*sh).vkEntryIdx = VexCompRead_u16(&rd);
            (*sh).sliceBufCount = VexCompRead_u8(&rd);
            (*sh).hasUniforms = VexCompRead_u8(&rd);
            (*sh).uniformSizeBytes = VexCompRead_u16(&rd);
            (*sh).localX = VexCompRead_u32(&rd);
            (*sh).localY = VexCompRead_u32(&rd);
            (*sh).localZ = VexCompRead_u32(&rd);
            (*sh).mslSrc = VexCompRead_str(&rd);
            (*sh).glslSrc = VexCompRead_str(&rd);
            (*sh).spvByteLen = VexCompRead_u32(&rd);
            if (rd.hadError || (*sh).spvByteLen > rd.len - rd.pos) {
                rd.hadError = true;
                break;
            }
            if ((*sh).spvByteLen > 0u) {
                (*sh).spvBytes = (u8 *) VexCompilerArena_alloc(arena, (bytes) (*sh).spvByteLen);
                memcpy((*sh).spvBytes, rd.data + rd.pos, (bytes) (*sh).spvByteLen);
                rd.pos = rd.pos + (bytes) (*sh).spvByteLen;
            }
            if ((*sh).symNameIdx >= (*out).nameCount ||
                (*sh).mslEntryIdx >= (*out).nameCount ||
                (*sh).vkEntryIdx >= (*out).nameCount) {
                rd.hadError = true;
            }
        }
    }

    (*out).methodCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).methodCount > 4096u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: corrupt methods table in '%s'\n", path);
        return false;
    }
    if ((*out).methodCount > 0u) {
        (*out).methods = (VexCompMethod *) VexCompilerArena_alloc(
            arena, (bytes) (*out).methodCount * sizeof(VexCompMethod));
        for (u32 m = 0u; m < (*out).methodCount; m++) {
            VexCompMethod *cm = &(*out).methods[m];
            memset(cm, 0, sizeof(VexCompMethod));
            (*cm).nameIdx = VexCompRead_u16(&rd);
            (*cm).retTypeIdx = VexCompRead_u16(&rd);
            u8 rf = VexCompRead_u8(&rd);
            (*cm).retFlags = rf;
            (*cm).retIsSlice = (rf & VEX_CREG_SLICE) != 0u;
            (*cm).flags = VexCompRead_u32(&rd);
            (*cm).requiredCaps = VexCompRead_u64(&rd);
            (*cm).checkCount = VexCompRead_u16(&rd);
            (*cm).provedSafeCount = VexCompRead_u16(&rd);
            (*cm).externAliasIdx = VexCompRead_u16(&rd);
            if ((*cm).nameIdx >= (*out).nameCount || (*cm).retTypeIdx >= (*out).nameCount) {
                rd.hadError = true;
            }

            (*cm).paramCount = VexCompRead_u16(&rd);
            if ((*cm).paramCount > 0u && !rd.hadError) {
                (*cm).params = (VexCompParam *) VexCompilerArena_alloc(
                    arena, (bytes) (*cm).paramCount * sizeof(VexCompParam));
                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    (*cm).params[p].nameIdx = VexCompRead_u16(&rd);
                    (*cm).params[p].typeIdx = VexCompRead_u16(&rd);
                    u8 pf = VexCompRead_u8(&rd);
                    (*cm).params[p].flags = pf;
                    (*cm).params[p].isSlice = (pf & VEX_CPARAM_SLICE) != 0u;
                    (*cm).params[p].isSelf = (pf & VEX_CPARAM_SELF) != 0u;
                    if ((*cm).params[p].nameIdx >= (*out).nameCount || (*cm).params[p].typeIdx >= (*out).nameCount) {
                        rd.hadError = true;
                    }
                }
            }

            (*cm).regCount = VexCompRead_u16(&rd);
            if ((*cm).regCount > 0u && !rd.hadError) {
                (*cm).regTypes = (VexCompRegType *) VexCompilerArena_alloc(
                    arena, (bytes) (*cm).regCount * sizeof(VexCompRegType));
                for (u16 r = 0u; r < (*cm).regCount; r++) {
                    (*cm).regTypes[r].typeIdx = VexCompRead_u16(&rd);
                    (*cm).regTypes[r].elemTypeIdx = VexCompRead_u16(&rd);
                    u8 rfl = VexCompRead_u8(&rd);
                    (*cm).regTypes[r].regFlags = rfl;
                    (*cm).regTypes[r].isSlice = (rfl & VEX_CREG_SLICE) != 0u;
                    if ((*cm).regTypes[r].typeIdx >= (*out).nameCount) {
                        rd.hadError = true;
                    }
                }
            }

            (*cm).instrCount = VexCompRead_u32(&rd);
            if ((*cm).instrCount > 65536u) {
                rd.hadError = true;
            }
            if ((*cm).instrCount > 0u && !rd.hadError) {
                (*cm).instrs = (VexCompInstr *) VexCompilerArena_alloc(
                    arena, (bytes) (*cm).instrCount * sizeof(VexCompInstr));
                for (u32 k = 0u; k < (*cm).instrCount; k++) {
                    (*cm).instrs[k].op = VexCompRead_u8(&rd);
                    (*cm).instrs[k].flags = VexCompRead_u8(&rd);
                    (*cm).instrs[k].dst = VexCompRead_u16(&rd);
                    (*cm).instrs[k].a = VexCompRead_u16(&rd);
                    (*cm).instrs[k].b = VexCompRead_u16(&rd);
                    (*cm).instrs[k].c = VexCompRead_u16(&rd);
                    (*cm).instrs[k].d = VexCompRead_u16(&rd);
                    (*cm).instrs[k].imm = (i64) VexCompRead_u64(&rd);
                }
            }
        }
    }

    if (!rd.hadError && ((*out).flags & VEX_CUNIT_HAS_DOCS) != 0u && rd.pos + 4u <= rd.len) {
        u8 d0 = VexCompRead_u8(&rd);
        u8 d1 = VexCompRead_u8(&rd);
        u8 d2 = VexCompRead_u8(&rd);
        u8 d3 = VexCompRead_u8(&rd);
        if (d0 == (u8) 'D' && d1 == (u8) 'O' && d2 == (u8) 'C' && d3 == (u8) 'S') {
            (*out).packageDoc = VexCompRead_str(&rd);
            (*out).classDoc = VexCompRead_str(&rd);
            u32 docFieldCount = VexCompRead_u32(&rd);
            for (u32 i = 0u; i < docFieldCount && !rd.hadError; i++) {
                VexStr dstr = VexCompRead_str(&rd);
                if (i < (*out).fieldCount) {
                    (*out).fields[i].docComment = dstr;
                }
            }
            u32 docMethodCount = VexCompRead_u32(&rd);
            for (u32 m = 0u; m < docMethodCount && !rd.hadError; m++) {
                VexStr dstr = VexCompRead_str(&rd);
                if (m < (*out).methodCount) {
                    (*out).methods[m].docComment = dstr;
                }
            }
        } else {
            rd.hadError = true;
        }
    }

    if (!rd.hadError && ((*out).flags & VEX_CUNIT_HAS_LINES) != 0u) {
        if (rd.len - rd.pos < 8u) {
            rd.hadError = true;
        } else {
            u8 l0 = VexCompRead_u8(&rd);
            u8 l1 = VexCompRead_u8(&rd);
            u8 l2 = VexCompRead_u8(&rd);
            u8 l3 = VexCompRead_u8(&rd);
            u32 skipLen = VexCompRead_u32(&rd);
            if (l0 == (u8) 'L' && l1 == (u8) 'I' && l2 == (u8) 'N' && l3 == (u8) 'E' &&
                (bytes) skipLen <= rd.len - rd.pos) {
                rd.pos = rd.pos + (bytes) skipLen;
            } else {
                rd.hadError = true;
            }
        }
    }

    if (!rd.hadError && ((*out).flags & VEX_CUNIT_HAS_ANNT) != 0u) {
        if (rd.len - rd.pos < 8u) {
            rd.hadError = true;
        } else {
            u8 a0 = VexCompRead_u8(&rd);
            u8 a1 = VexCompRead_u8(&rd);
            u8 a2 = VexCompRead_u8(&rd);
            u8 a3 = VexCompRead_u8(&rd);
            u32 secBytes = VexCompRead_u32(&rd);
            if (a0 == (u8) 'A' && a1 == (u8) 'N' && a2 == (u8) 'N' && a3 == (u8) 'T' &&
                secBytes >= 4u && (bytes) secBytes <= rd.len - rd.pos) {
                bytes secEnd = rd.pos + (bytes) secBytes;
                u32 acount = VexCompRead_u32(&rd);
                if ((bytes) acount > (secEnd - rd.pos) / 10u) {
                    rd.hadError = true;
                } else {
                    (*out).annotCount = acount;
                    if (acount > 0u) {
                        (*out).annots = (VexCompAnnotEntry *) VexCompilerArena_alloc(
                            arena, (bytes) acount * sizeof(VexCompAnnotEntry));
                        for (u32 i = 0u; i < acount && !rd.hadError; i++) {
                            if (secEnd - rd.pos < 10u) {
                                rd.hadError = true;
                                break;
                            }
                            VexCompAnnotEntry *ae = &(*out).annots[i];
                            memset(ae, 0, sizeof(VexCompAnnotEntry));
                            (*ae).targetKind = VexCompRead_u8(&rd);
                            (*ae).targetIdx = VexCompRead_u16(&rd);
                            (*ae).retention = VexCompRead_u8(&rd);
                            (*ae).nameIdx = VexCompRead_u16(&rd);
                            (*ae).ownerNameIdx = VexCompRead_u16(&rd);
                            (*ae).argCount = VexCompRead_u16(&rd);
                            if ((bytes) (*ae).argCount * 2u > secEnd - rd.pos) {
                                rd.hadError = true;
                                break;
                            }
                            if ((*ae).argCount > 0u) {
                                (*ae).argStrIdx = (u16 *) VexCompilerArena_alloc(
                                    arena, (bytes) (*ae).argCount * sizeof(u16));
                                for (u16 k = 0u; k < (*ae).argCount; k++) {
                                    (*ae).argStrIdx[k] = VexCompRead_u16(&rd);
                                }
                            }
                        }
                    }
                    rd.pos = secEnd;
                }
            } else {
                rd.hadError = true;
            }
        }
    }

    if (rd.hadError) {
        vex_diag_emit_raw(VEX_DIAG_ERR, path, 0u, 0u, "error: [VEXC]: truncated or malformed bytecode in '%s'\n", path);
        return false;
    }
    return true;
}

/**
 * Reconstructs a VexFile interface AST from a loaded VexCompUnit.
 * @param arena      compiler arena
 * @param unit       loaded VexCompUnit
 * @param sourcePath filesystem path of the .vexc file
 * @param alias      import alias (or empty to use className)
 * @param out        receives populated interface VexFile
 * @return true on success
 */
bool vex_compactor_to_vex_file(VexCompilerArena *arena,
                               readonly VexCompUnit *unit,
                               string sourcePath,
                               VexStr alias,
                               VexFile *out)
{
    memset(out, 0, sizeof(VexFile));
    (*out).filename = sourcePath;
    (*out).className = (*unit).className;
    (*out).packageName = (*unit).packageName;
    (*out).isFromVexc = true;
    (*out).vexcAlias = alias.len > 0u ? alias : (*unit).className;
    (*out).vexcSymbolPrefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    (*out).hasStruct = ((*unit).flags & VEX_CUNIT_HAS_STRUCT) != 0u;
    (*out).isScalar = ((*unit).flags & VEX_CUNIT_IS_SCALAR) != 0u;
    (*out).isFinal = ((*unit).flags & VEX_CUNIT_IS_FINAL) != 0u;
    (*out).isAbstract = ((*unit).flags & VEX_CUNIT_IS_ABSTRACT) != 0u;
    (*out).isPrimitive = ((*unit).flags & VEX_CUNIT_IS_PRIMITIVE) != 0u;
    (*out).inheritsStruct = ((*unit).flags & VEX_CUNIT_INHERITS_STRUCT) != 0u;
    (*out).isCloseable = ((*unit).flags & VEX_CUNIT_IS_CLOSEABLE) != 0u;
    (*out).isDocument = ((*unit).flags & VEX_CUNIT_IS_DOCUMENT) != 0u;
    (*out).packageDoc = (*unit).packageDoc;
    (*out).docComment = (*unit).classDoc;
    if ((*unit).parentTypeIdx > 0u && (*unit).parentTypeIdx < (*unit).nameCount) {
        (*out).parentName = (*unit).names[(*unit).parentTypeIdx].text;
    }

    if ((*unit).fieldCount > 0u) {
        (*out).fields = (VexField *) VexCompilerArena_alloc(arena, (bytes) (*unit).fieldCount * sizeof(VexField));
        (*out).fieldCount = (bytes) (*unit).fieldCount;
        for (u32 i = 0u; i < (*unit).fieldCount; i++) {
            memset(&(*out).fields[i], 0, sizeof(VexField));
            (*out).fields[i].name = (*unit).names[(*unit).fields[i].nameIdx].text;
            (*out).fields[i].typeName = (*unit).names[(*unit).fields[i].typeIdx].text;
            (*out).fields[i].isSlice = (*unit).fields[i].isSlice;
            (*out).fields[i].isPrivate = (*unit).fields[i].isPrivate;
            (*out).fields[i].isInternal = ((*unit).fields[i].flags & VEX_CFLD_INTERNAL) != 0u;
            (*out).fields[i].isPublic = !(*unit).fields[i].isPrivate;
            (*out).fields[i].isFinal = (*unit).fields[i].isFinal;
            (*out).fields[i].isAtomic = ((*unit).fields[i].flags & VEX_CFLD_ATOMIC) != 0u;
            (*out).fields[i].docComment = (*unit).fields[i].docComment;
            (*out).fields[i].line = 1u;
        }
    }

    if ((*unit).methodCount > 0u) {
        (*out).methods = (VexMethod *) VexCompilerArena_alloc(arena, (bytes) (*unit).methodCount * sizeof(VexMethod));
        bytes mCount = 0u;
        for (u32 m = 0u; m < (*unit).methodCount; m++) {
            readonly VexCompMethod *cm = &(*unit).methods[m];
            if (((*cm).flags & VEX_CFN_PRIVATE) != 0u || ((*cm).flags & VEX_CFN_EXTERN) != 0u) {
                continue;
            }
            VexMethod *dm = &(*out).methods[mCount];
            memset(dm, 0, sizeof(VexMethod));
            (*dm).name = (*unit).names[(*cm).nameIdx].text;
            VexStr rty = (*unit).names[(*cm).retTypeIdx].text;
            if (!VexStr_equalsC(rty, "void")) {
                (*dm).returnType = rty;
            }
            (*dm).returnIsSlice = (*cm).retIsSlice;
            (*dm).isInternal = ((*cm).flags & VEX_CFN_INTERNAL) != 0u;
            (*dm).isConstruct = ((*cm).flags & VEX_CFN_CONSTRUCT) != 0u;
            (*dm).isDeconstruct = ((*cm).flags & VEX_CFN_DECONSTRUCT) != 0u;
            (*dm).isAbstract = ((*cm).flags & VEX_CFN_ABSTRACT) != 0u;
            (*dm).isVariadic = ((*cm).flags & VEX_CFN_VARIADIC) != 0u;
            (*dm).isDiscrete = ((*cm).flags & VEX_CFN_DISCRETE) != 0u;
            (*dm).hasSelf = ((*cm).flags & VEX_CFN_HAS_SELF) != 0u;
            (*dm).docComment = (*cm).docComment;
            (*dm).line = 1u;
            if ((*cm).paramCount > 0u) {
                (*dm).params = (VexParam *) VexCompilerArena_alloc(arena, (bytes) (*cm).paramCount * sizeof(VexParam));
                (*dm).paramCount = (bytes) (*cm).paramCount;
                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    memset(&(*dm).params[p], 0, sizeof(VexParam));
                    (*dm).params[p].name = (*unit).names[(*cm).params[p].nameIdx].text;
                    (*dm).params[p].typeName = (*unit).names[(*cm).params[p].typeIdx].text;
                    bool isVar = ((*cm).params[p].flags & VEX_CPARAM_VARIADIC) != 0u;
                    (*dm).params[p].isVariadic = isVar;
                    (*dm).params[p].isSlice = !isVar && (*cm).params[p].isSlice;
                    (*dm).params[p].isSelf = (*cm).params[p].isSelf;
                    (*dm).params[p].isBounded = ((*cm).params[p].flags & VEX_CPARAM_BOUNDED) != 0u;
                    (*dm).params[p].line = 1u;
                }
            }
            mCount = mCount + 1u;
        }
        (*out).methodCount = mCount;
    }
    return true;
}

static string VexComp_nameKindStr(u8 kind)
{
    switch (kind) {
        case VEX_CNAME_STR:       return "STR";
        case VEX_CNAME_TYPE:      return "TYPE";
        case VEX_CNAME_OBJ:       return "OBJ";
        case VEX_CNAME_FIELD:     return "FIELD";
        case VEX_CNAME_EXTERN_FN: return "EXTERN_FN";
        case VEX_CNAME_FN:        return "FN";
        default:                  return "UNK";
    }
}

static string VexComp_opName(u8 op)
{
    switch (op) {
        case VEX_OP_NOP:               return "NOP";
        case VEX_OP_CONST_I64:         return "CONST_I64";
        case VEX_OP_CONST_F64:         return "CONST_F64";
        case VEX_OP_CONST_STR:         return "CONST_STR";
        case VEX_OP_CONST_BOOL:        return "CONST_BOOL";
        case VEX_OP_CONST_NULL:        return "CONST_NULL";
        case VEX_OP_MOV:               return "MOV";
        case VEX_OP_ADD:               return "ADD";
        case VEX_OP_SUB:               return "SUB";
        case VEX_OP_MUL:               return "MUL";
        case VEX_OP_DIV:               return "DIV";
        case VEX_OP_MOD:               return "MOD";
        case VEX_OP_BAND:              return "BAND";
        case VEX_OP_BOR:               return "BOR";
        case VEX_OP_BXOR:              return "BXOR";
        case VEX_OP_SHL:               return "SHL";
        case VEX_OP_SHR:               return "SHR";
        case VEX_OP_NEG:               return "NEG";
        case VEX_OP_NOT:               return "NOT";
        case VEX_OP_BNOT:              return "BNOT";
        case VEX_OP_BIT_WINDOW:        return "BIT_WINDOW";
        case VEX_OP_CMP_EQ:            return "CMP_EQ";
        case VEX_OP_CMP_NEQ:           return "CMP_NEQ";
        case VEX_OP_CMP_LT:            return "CMP_LT";
        case VEX_OP_CMP_LTE:           return "CMP_LTE";
        case VEX_OP_CMP_GT:            return "CMP_GT";
        case VEX_OP_CMP_GTE:           return "CMP_GTE";
        case VEX_OP_AND:               return "AND";
        case VEX_OP_OR:                return "OR";
        case VEX_OP_CAST:              return "CAST";
        case VEX_OP_BITCAST:           return "BITCAST";
        case VEX_OP_GET_FIELD:         return "GET_FIELD";
        case VEX_OP_SET_FIELD:         return "SET_FIELD";
        case VEX_OP_ALLOC_OBJ:         return "ALLOC_OBJ";
        case VEX_OP_DECONSTRUCT:       return "DECONSTRUCT";
        case VEX_OP_ALLOC_SLICE:       return "ALLOC_SLICE";
        case VEX_OP_INDEX_GET:         return "INDEX_GET";
        case VEX_OP_INDEX_SET:         return "INDEX_SET";
        case VEX_OP_SLICE_SUB:         return "SLICE_SUB";
        case VEX_OP_SLICE_LEN:         return "SLICE_LEN";
        case VEX_OP_GET_MODVAR:        return "GET_MODVAR";
        case VEX_OP_SET_MODVAR:        return "SET_MODVAR";
        case VEX_OP_SECURE_ALLOC:      return "SECURE_ALLOC";
        case VEX_OP_SECURE_READ:       return "SECURE_READ";
        case VEX_OP_SECURE_WRITE:      return "SECURE_WRITE";
        case VEX_OP_SECURE_WIPE:       return "SECURE_WIPE";
        case VEX_OP_RANGE_MAKE:        return "RANGE_MAKE";
        case VEX_OP_CALL_LOCAL:        return "CALL_LOCAL";
        case VEX_OP_CALL_EXTERN:       return "CALL_EXTERN";
        case VEX_OP_CALL_CLASS:        return "CALL_CLASS";
        case VEX_OP_CALL_BUILTIN:      return "CALL_BUILTIN";
        case VEX_OP_ARG:               return "ARG";
        case VEX_OP_CALL_CAP:          return "CALL_CAP";
        case VEX_OP_GPU_FROM_DISCRETE: return "GPU_FROM_DISCRETE";
        case VEX_OP_CALL_INDIRECT:     return "CALL_INDIRECT";
        case VEX_OP_CONST_FN:          return "CONST_FN";
        case VEX_OP_RANGE_START:       return "RANGE_START";
        case VEX_OP_RANGE_END:         return "RANGE_END";
        case VEX_OP_LABEL:             return "LABEL";
        case VEX_OP_JMP:               return "JMP";
        case VEX_OP_BR_IF_FALSE:       return "BR_IF_FALSE";
        case VEX_OP_RET:               return "RET";
        case VEX_OP_RET_VOID:          return "RET_VOID";
        case VEX_OP_TRAP:              return "TRAP";
        default:                       return "OP_UNK";
    }
}

/**
 * Prints a human-readable disassembly of a VexCompUnit (class, deps, names, layout, modvars, shaders, opcodes).
 * @param unit loaded VexCompUnit
 * @param out  destination stream
 */
fn vex_compactor_dump(readonly VexCompUnit *unit, FILE *out)
{
    fprintf(out, "class: \"%.*s\" (package: \"%.*s\", prefix: \"%.*s\", abi: 0x%016llx, version: %u.%u, caps: 0x%llx, structSize: %u, align: %u, pad: %u)\n",
            (i32) (*unit).className.len, (*unit).className.data ? (*unit).className.data : "",
            (i32) (*unit).packageName.len, (*unit).packageName.data ? (*unit).packageName.data : "",
            (i32) (*unit).symbolPrefix.len, (*unit).symbolPrefix.data ? (*unit).symbolPrefix.data : "",
            (unsigned long long) (*unit).abiHash,
            (*unit).versionMajor, (*unit).versionMinor,
            (unsigned long long) (*unit).requiredCaps,
            (*unit).structSize, (*unit).structAlign, (*unit).structPadding);

    fprintf(out, "\ndeps:\n");
    if ((*unit).depCount == 0u) {
        fprintf(out, "  (none)\n");
    } else {
        for (u32 i = 0u; i < (*unit).depCount; i++) {
            string dk = (*unit).deps[i].kind == (u8) VEX_CDEP_VEXC
                            ? "vexc"
                            : ((*unit).deps[i].kind == (u8) VEX_CDEP_SHIM ? "shim" : "foreign");
            fprintf(out, "  #%u %-7s \"%.*s\"",
                    i, dk, (i32) (*unit).deps[i].path.len, (*unit).deps[i].path.data);
            if ((*unit).deps[i].alias.len > 0u) {
                fprintf(out, " :: %.*s", (i32) (*unit).deps[i].alias.len, (*unit).deps[i].alias.data);
            }
            fputc('\n', out);
        }
    }

    if ((*unit).fieldCount > 0u) {
        fprintf(out, "\nfields:\n");
        for (u32 i = 0u; i < (*unit).fieldCount; i++) {
            readonly VexCompField *fl = &(*unit).fields[i];
            VexStr fnm = (*fl).nameIdx < (*unit).nameCount ? (*unit).names[(*fl).nameIdx].text : VexStr_fromC("?");
            VexStr fty = (*fl).typeIdx < (*unit).nameCount ? (*unit).names[(*fl).typeIdx].text : VexStr_fromC("?");
            fprintf(out, "  #%u %.*s %.*s (offset=%u, size=%u, align=%u, len=%u)\n",
                    i, (i32) fty.len, fty.data, (i32) fnm.len, fnm.data,
                    (*fl).offsetBytes, (*fl).sizeBytes, (*fl).alignBytes, (*fl).arrayLen);
        }
    }

    fprintf(out, "\nmodvars:\n");
    if ((*unit).modVarCount == 0u) {
        fprintf(out, "  (none)\n");
    } else {
        for (u32 i = 0u; i < (*unit).modVarCount; i++) {
            readonly VexCompModVar *mv = &(*unit).modVars[i];
            VexStr mnm = (*mv).nameIdx < (*unit).nameCount ? (*unit).names[(*mv).nameIdx].text : VexStr_fromC("?");
            VexStr mty = (*mv).typeIdx < (*unit).nameCount ? (*unit).names[(*mv).typeIdx].text : VexStr_fromC("?");
            fprintf(out, "  #%u %.*s %.*s = %lld\n",
                    i, (i32) mty.len, mty.data, (i32) mnm.len, mnm.data, (long long) (*mv).initImm);
        }
    }

    fprintf(out, "\nshaders:\n");
    if ((*unit).shaderCount == 0u) {
        fprintf(out, "  (none)\n");
    } else {
        for (u32 i = 0u; i < (*unit).shaderCount; i++) {
            readonly VexCompShader *sh = &(*unit).shaders[i];
            VexStr sym = (*sh).symNameIdx < (*unit).nameCount ? (*unit).names[(*sh).symNameIdx].text : VexStr_fromC("?");
            fprintf(out, "  #%u \"%.*s\" (slices=%u, uniforms=%u/%uB, msl=%zuB, glsl=%zuB, spv=%uB)\n",
                    i, (i32) sym.len, sym.data, (*sh).sliceBufCount,
                    (*sh).hasUniforms, (*sh).uniformSizeBytes,
                    (*sh).mslSrc.len, (*sh).glslSrc.len, (*sh).spvByteLen);
        }
    }

    fprintf(out, "\nnames:\n");
    for (u32 i = 0u; i < (*unit).nameCount; i++) {
        fprintf(out, "  #%u %-9s \"%.*s\"\n",
                i, VexComp_nameKindStr((*unit).names[i].kind),
                (i32) (*unit).names[i].text.len,
                (*unit).names[i].text.data ? (*unit).names[i].text.data : "");
    }

    fprintf(out, "\nopcodes:\n");
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        VexStr mname = (*unit).names[(*cm).nameIdx].text;
        VexStr rtype = (*unit).names[(*cm).retTypeIdx].text;
        fprintf(out, "  %s%s%.*s %.*s(",
                ((*cm).flags & VEX_CFN_EXPORT) != 0u ? "#export " : "",
                ((*cm).flags & VEX_CFN_EXTERN) != 0u ? "#extern " : "",
                (i32) rtype.len, rtype.data,
                (i32) mname.len, mname.data);
        for (u16 p = 0u; p < (*cm).paramCount; p++) {
            if (p > 0u) {
                fputs(", ", out);
            }
            VexStr pty = (*unit).names[(*cm).params[p].typeIdx].text;
            VexStr pnm = (*unit).names[(*cm).params[p].nameIdx].text;
            fprintf(out, "%s%.*s %.*s",
                    ((*cm).params[p].flags & VEX_CPARAM_BOUNDED) != 0u ? "#bounded " : "",
                    (i32) pty.len, pty.data, (i32) pnm.len, pnm.data);
        }
        fprintf(out, ") [regs=%u, ops=%u, caps=0x%llx, proofs=%u/%u%s]:\n",
                (*cm).regCount, (*cm).instrCount,
                (unsigned long long) (*cm).requiredCaps,
                (*cm).provedSafeCount, (*cm).checkCount,
                ((*cm).flags & VEX_CFN_SCRUB_FRAME) != 0u ? ", SCRUB_FRAME" : "");
        for (u32 k = 0u; k < (*cm).instrCount; k++) {
            readonly VexCompInstr *ins = &(*cm).instrs[k];
            fprintf(out, "    %04u: %02x %04x %04x %04x  %-16s",
                    k, (*ins).op, (*ins).dst, (*ins).a, (*ins).b, VexComp_opName((*ins).op));
            if ((*ins).op == (u8) VEX_OP_CONST_I64) {
                fprintf(out, " r%u, %lld", (*ins).dst, (long long) (*ins).imm);
            } else if ((*ins).op == (u8) VEX_OP_CONST_STR && (*ins).a < (*unit).nameCount) {
                VexStr s = (*unit).names[(*ins).a].text;
                fprintf(out, " r%u, #%u (\"%.*s\")", (*ins).dst, (*ins).a, (i32) s.len, s.data);
            } else if ((*ins).op == (u8) VEX_OP_CALL_BUILTIN || (*ins).op == (u8) VEX_OP_CALL_CLASS) {
                VexStr on = (*ins).a < (*unit).nameCount ? (*unit).names[(*ins).a].text : VexStr_fromC("?");
                VexStr mn = (*ins).b < (*unit).nameCount ? (*unit).names[(*ins).b].text : VexStr_fromC("?");
                fprintf(out, " r%u, %.*s.%.*s(%u args)", (*ins).dst,
                        (i32) on.len, on.data, (i32) mn.len, mn.data, (*ins).d);
            } else if ((*ins).op == (u8) VEX_OP_CALL_LOCAL || (*ins).op == (u8) VEX_OP_CALL_EXTERN) {
                VexStr fnName = (*ins).a < (*unit).nameCount ? (*unit).names[(*ins).a].text : VexStr_fromC("?");
                fprintf(out, " r%u, %.*s(%u args)", (*ins).dst,
                        (i32) fnName.len, fnName.data, (*ins).c);
            } else if ((*ins).op == (u8) VEX_OP_CALL_INDIRECT) {
                fprintf(out, " r%u, r%u(%u args)", (*ins).dst, (*ins).a, (*ins).c);
            } else if ((*ins).op == (u8) VEX_OP_CONST_FN) {
                VexStr fnName = VexStr_fromC("?");
                if ((u32) (*ins).b < (*unit).methodCount) {
                    u16 ni = (*unit).methods[(*ins).b].nameIdx;
                    if (ni < (*unit).nameCount) {
                        fnName = (*unit).names[ni].text;
                    }
                }
                fprintf(out, " r%u, #%u (%.*s)", (*ins).dst, (*ins).b,
                        (i32) fnName.len, fnName.data);
            } else if ((*ins).op == (u8) VEX_OP_ARG) {
                fprintf(out, " arg%u, r%u", (*ins).dst, (*ins).a);
            } else if ((*ins).op == (u8) VEX_OP_RET) {
                fprintf(out, " r%u", (*ins).a);
            } else if ((*ins).op == (u8) VEX_OP_LABEL || (*ins).op == (u8) VEX_OP_JMP) {
                fprintf(out, " L%u", (*ins).dst);
            } else if ((*ins).op == (u8) VEX_OP_BR_IF_FALSE) {
                fprintf(out, " r%u, L%u", (*ins).a, (*ins).dst);
            } else if ((*ins).op != (u8) VEX_OP_RET_VOID && (*ins).op != (u8) VEX_OP_NOP) {
                fprintf(out, " r%u, r%u, r%u", (*ins).dst, (*ins).a, (*ins).b);
            }
            fputc('\n', out);
        }
    }
}

static fn VexComp_printDocBlock(VexStr doc, string indent, FILE *out)
{
    if (doc.len == 0u || !doc.data) {
        return;
    }
    bytes pos = 0u;
    while (pos < doc.len) {
        bytes nl = pos;
        while (nl < doc.len && doc.data[nl] != '\n') {
            nl = nl + 1u;
        }
        fprintf(out, "%s%.*s\n", indent, (i32) (nl - pos), doc.data + pos);
        pos = nl < doc.len ? nl + 1u : doc.len;
    }
}

/**
 * Prints embedded package, class, field, and method Javadoc documentation.
 * @param unit loaded VexCompUnit
 * @param out  destination stream
 */
fn vex_compactor_print_docs(readonly VexCompUnit *unit, FILE *out)
{
    if (((*unit).flags & VEX_CUNIT_HAS_DOCS) == 0u) {
        fprintf(out, "(no documentation embedded)\n");
        return;
    }
    bool printedAny = false;
    if (((*unit).flags & VEX_CUNIT_IS_DOCUMENT) != 0u || (*unit).packageDoc.len > 0u) {
        fprintf(out, "package %.*s\n",
                (i32) (*unit).packageName.len,
                (*unit).packageName.data ? (*unit).packageName.data : "(root)");
        if ((*unit).packageDoc.len > 0u) {
            VexComp_printDocBlock((*unit).packageDoc, "  ", out);
        }
        fputc('\n', out);
        printedAny = true;
    }
    if ((*unit).className.len > 0u) {
        fprintf(out, "class %.*s", (i32) (*unit).className.len, (*unit).className.data);
        if ((*unit).packageName.len > 0u) {
            fprintf(out, " (package %.*s)", (i32) (*unit).packageName.len, (*unit).packageName.data);
        }
        fputc('\n', out);
        if ((*unit).classDoc.len > 0u) {
            VexComp_printDocBlock((*unit).classDoc, "  ", out);
            printedAny = true;
        }
        for (u32 i = 0u; i < (*unit).fieldCount; i++) {
            readonly VexCompField *fl = &(*unit).fields[i];
            if ((*fl).docComment.len == 0u) {
                continue;
            }
            VexStr fnm = (*fl).nameIdx < (*unit).nameCount ? (*unit).names[(*fl).nameIdx].text : VexStr_fromC("?");
            VexStr fty = (*fl).typeIdx < (*unit).nameCount ? (*unit).names[(*fl).typeIdx].text : VexStr_fromC("?");
            fprintf(out, "\n  field %.*s%s %.*s\n",
                    (i32) fty.len, fty.data, (*fl).isSlice ? "[]" : "",
                    (i32) fnm.len, fnm.data);
            VexComp_printDocBlock((*fl).docComment, "    ", out);
            printedAny = true;
        }
        for (u32 m = 0u; m < (*unit).methodCount; m++) {
            readonly VexCompMethod *cm = &(*unit).methods[m];
            if ((*cm).docComment.len == 0u) {
                continue;
            }
            VexStr mnm = (*cm).nameIdx < (*unit).nameCount ? (*unit).names[(*cm).nameIdx].text : VexStr_fromC("?");
            VexStr rty = (*cm).retTypeIdx < (*unit).nameCount ? (*unit).names[(*cm).retTypeIdx].text : VexStr_fromC("void");
            fprintf(out, "\n  %.*s%s %.*s(",
                    (i32) rty.len, rty.data, (*cm).retIsSlice ? "[]" : "",
                    (i32) mnm.len, mnm.data);
            for (u16 p = 0u; p < (*cm).paramCount; p++) {
                if (p > 0u) {
                    fputs(", ", out);
                }
                VexStr pty = (*unit).names[(*cm).params[p].typeIdx].text;
                VexStr pnm = (*unit).names[(*cm).params[p].nameIdx].text;
                string pSuf = ((*cm).params[p].flags & VEX_CPARAM_VARIADIC) != 0u
                                  ? "..."
                                  : ((*cm).params[p].isSlice ? "[]" : "");
                fprintf(out, "%.*s%s %.*s",
                        (i32) pty.len, pty.data, pSuf,
                        (i32) pnm.len, pnm.data);
            }
            fputs(")\n", out);
            VexComp_printDocBlock((*cm).docComment, "    ", out);
            printedAny = true;
        }
    }
    if (!printedAny) {
        fprintf(out, "(no documentation embedded)\n");
    }
}
