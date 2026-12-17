#include "../include/bifrost/bifrost.h"
#include "../include/bifrost/xxh3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* SPIR-V Core Constants & Opcodes */
#define SPV_MAGIC                      0x07230203U
#define SPV_CACHE_MAGIC_V2             0x3256505352464942ULL /* "BIFRSPV2" */

#define SPV_OP_EXT_INST                12U
#define SPV_OP_ENTRY_POINT             15U
#define SPV_OP_TYPE_VOID               19U
#define SPV_OP_TYPE_FLOAT              22U
#define SPV_OP_TYPE_VECTOR             23U
#define SPV_OP_TYPE_MATRIX             24U
#define SPV_OP_TYPE_ARRAY              28U
#define SPV_OP_TYPE_RUNTIME_ARRAY      29U
#define SPV_OP_TYPE_STRUCT             30U
#define SPV_OP_TYPE_POINTER            32U
#define SPV_OP_FUNCTION                54U
#define SPV_OP_FUNCTION_END            56U
#define SPV_OP_FUNCTION_CALL           57U
#define SPV_OP_VARIABLE                59U
#define SPV_OP_LOAD                    61U
#define SPV_OP_STORE                   62U
#define SPV_OP_ACCESS_CHAIN            65U
#define SPV_OP_IN_BOUNDS_ACCESS_CHAIN  66U
#define SPV_OP_DECORATE                71U
#define SPV_OP_MEMBER_DECORATE         72U
#define SPV_OP_GROUP_DECORATE          73U
#define SPV_OP_GROUP_MEMBER_DECORATE   74U
#define SPV_OP_DECORATION_GROUP        75U
#define SPV_OP_VECTOR_SHUFFLE          79U
#define SPV_OP_COMPOSITE_CONSTRUCT     80U
#define SPV_OP_COMPOSITE_EXTRACT       81U
#define SPV_OP_COMPOSITE_INSERT        82U

/* Texture / Image coordinate consumers */
#define SPV_OP_IMAGE_SAMPLE_IMPLICIT_LOD              87U
#define SPV_OP_IMAGE_SAMPLE_EXPLICIT_LOD              88U
#define SPV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD         89U
#define SPV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD         90U
#define SPV_OP_IMAGE_SAMPLE_PROJ_IMPLICIT_LOD         91U
#define SPV_OP_IMAGE_SAMPLE_PROJ_EXPLICIT_LOD         92U
#define SPV_OP_IMAGE_SAMPLE_PROJ_DREF_IMPLICIT_LOD    93U
#define SPV_OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD    94U
#define SPV_OP_IMAGE_FETCH                            95U
#define SPV_OP_IMAGE_GATHER                           96U
#define SPV_OP_IMAGE_DREF_GATHER                      97U
#define SPV_OP_IMAGE_READ                             98U
#define SPV_OP_IMAGE_WRITE                            99U

/* FP32 Arithmetic & Derivative Opcodes */
#define SPV_OP_FNEGATE                 127U
#define SPV_OP_FADD                    129U
#define SPV_OP_FSUB                    131U
#define SPV_OP_FMUL                    133U
#define SPV_OP_FDIV                    136U
#define SPV_OP_FREM                    139U
#define SPV_OP_FMOD                    140U
#define SPV_OP_VECTOR_TIMES_SCALAR     142U
#define SPV_OP_MATRIX_TIMES_SCALAR     143U
#define SPV_OP_VECTOR_TIMES_MATRIX     144U
#define SPV_OP_MATRIX_TIMES_VECTOR     145U
#define SPV_OP_MATRIX_TIMES_MATRIX     146U
#define SPV_OP_DOT                     148U
#define SPV_OP_SELECT                  169U
#define SPV_OP_DPDX                    207U
#define SPV_OP_DPDY                    208U
#define SPV_OP_FWIDTH                  209U
#define SPV_OP_DPDX_FINE               210U
#define SPV_OP_DPDY_FINE               211U
#define SPV_OP_FWIDTH_FINE             212U
#define SPV_OP_DPDX_COARSE             213U
#define SPV_OP_DPDY_COARSE             214U
#define SPV_OP_FWIDTH_COARSE           215U
#define SPV_OP_PHI                     245U

#define SPV_EXEC_MODEL_FRAGMENT        4U

#define SPV_DEC_RELAXED_PRECISION      0U
#define SPV_DEC_BUILTIN                11U
#define SPV_DEC_NO_PERSPECTIVE         13U
#define SPV_DEC_NO_CONTRACTION         42U

#define SPV_BUILTIN_POSITION           0U
#define SPV_BUILTIN_FRAG_COORD         15U
#define SPV_BUILTIN_POINT_COORD        16U
#define SPV_BUILTIN_FRAG_DEPTH         22U

#define REACH_FRAG_BIT                 1U
#define REACH_OTHER_BIT                2U

typedef struct IdVec {
    uint32_t* data;
    size_t count;
    size_t cap;
} IdVec;

static void idvec_free(IdVec* v) {
    free(v->data);
    v->data = NULL;
    v->count = v->cap = 0;
}

static bool idvec_contains(const IdVec* v, uint32_t id) {
    for (size_t i = 0; i < v->count; i++) {
        if (v->data[i] == id) return true;
    }
    return false;
}

static bool idvec_push_unique(IdVec* v, uint32_t id) {
    if (idvec_contains(v, id)) return true;
    if (v->count == v->cap) {
        size_t ncap = (v->cap == 0) ? 64 : (v->cap * 2);
        uint32_t* nd = (uint32_t*)realloc(v->data, ncap * sizeof(uint32_t));
        if (!nd) return false;
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->count++] = id;
    return true;
}

typedef struct FuncNode {
    uint32_t func_id;
    size_t start_pc;
    size_t end_pc;
    uint32_t reach_mask;
    IdVec callees;
} FuncNode;

static FuncNode* find_func_node(FuncNode* funcs, size_t cnt, uint32_t id) {
    for (size_t i = 0; i < cnt; i++) {
        if (funcs[i].func_id == id) return &funcs[i];
    }
    return NULL;
}

static bool is_annotation_or_header_op(uint32_t op) {
    if (op < SPV_OP_TYPE_VOID) return true;
    if (op >= SPV_OP_DECORATE && op <= SPV_OP_DECORATION_GROUP) return true;
    if (op == 330U /* OpModuleProcessed */ ||
        op == 331U /* OpExecutionModeId */ ||
        op == 332U /* OpDecorateId */ ||
        op == 5632U /* OpDecorateString */ ||
        op == 5633U /* OpMemberDecorateString */) {
        return true;
    }
    return false;
}

static bool is_derivative_op(uint32_t op) {
    return (op >= SPV_OP_DPDX && op <= SPV_OP_FWIDTH_COARSE);
}

static bool is_highp_sensitive_glsl_ext(uint32_t ext_op) {
    /* GLSL.std.450 Pow(26), Exp(27), Log(28), Exp2(29), Log2(30), Sqrt(31), InverseSqrt(32), Length(66), Distance(67), Normalize(69) */
    return (ext_op >= 26U && ext_op <= 32U) || ext_op == 66U || ext_op == 67U || ext_op == 69U;
}

/*
 * SSA Dataflow & Call-Graph-Scoped Valhall SPIR-V Patcher (`v1.0.0`):
 *  1. Stability Pass (`inject_barriers`): Finds float/vector/matrix `OpSelect` instructions (and
 *     their float arithmetic operands) and attaches `NoContraction` to prevent speculative folding
 *     bugs in ARM Mali r32p0/r38p1 compilers, without fixed 512-instruction limits.
 *  2. Safe Valhall FP16 Occupancy Pass (`apply_fp16_relaxed`):
 *     - Scopes `RelaxedPrecision` strictly to functions reachable EXCLUSIVELY from `Fragment`
 *       entrypoints (never corrupting Vertex/Compute entrypoints in multi-entrypoint modules!).
 *     - Performs backward & forward SSA taint analysis to preserve full 32-bit `highp` on:
 *       * Texture/Image sample, gather, fetch, and Dref coordinates (and all math feeding UVs!)
 *       * `FragCoord`, `Position`, `FragDepth`, `NoPerspective` varyings, and `OpStore` to depth
 *       * Screen-space derivatives (`dFdx`, `dFdy`, `fwidth`), `OpFDiv`/`FMod`, and `Pow`/`Exp`/`Log`/`Normalize`
 */
uint32_t* bifrost_patch_spirv_words_ex(
    const uint32_t* words,
    size_t word_count,
    bool inject_barriers,
    bool apply_fp16_relaxed,
    size_t* out_word_count,
    uint32_t* out_barriers_added,
    uint32_t* out_fp16_added,
    uint32_t* out_tainted_skipped) {
    if (out_barriers_added) *out_barriers_added = 0;
    if (out_fp16_added) *out_fp16_added = 0;
    if (out_tainted_skipped) *out_tainted_skipped = 0;
    if (out_word_count) *out_word_count = word_count;

    if (!words || word_count < 6 || words[0] != SPV_MAGIC) return NULL;
    if (!inject_barriers && !apply_fp16_relaxed) return NULL;

    uint32_t id_bound = words[3];
    if (id_bound == 0 || id_bound > (1U << 22U)) return NULL;

    /* Per-SSA-ID bitflags (`O(1)` lookup across arbitrary Uber-shader sizes!) */
    enum {
        ID_IS_FP32_TYPE      = 1U << 0,
        ID_IS_FP32_VAL       = 1U << 1,
        ID_IS_FP32_ARITH     = 1U << 2,
        ID_ALREADY_NOCONTR   = 1U << 3,
        ID_ALREADY_RELAXED   = 1U << 4,
        ID_TAINTED_HIGHP     = 1U << 5
    };
    uint8_t* id_flags = (uint8_t*)calloc(id_bound, sizeof(uint8_t));
    if (!id_flags) return NULL;

    size_t annotation_insert_offset = 0;
    IdVec frag_entries = {0}, other_entries = {0};
    IdVec add_nocontract = {0}, add_relaxed = {0};

    size_t func_cap = 16, func_cnt = 0;
    FuncNode* funcs = (FuncNode*)calloc(func_cap, sizeof(FuncNode));
    if (!funcs) {
        free(id_flags);
        return NULL;
    }

    /* Pass 1: Structural scan — entrypoints, annotations, FP32 types, functions, call graph & direct taint seeds */
    size_t pc = 5;
    FuncNode* cur_fn = NULL;
    bool malformed = false;

    while (pc < word_count) {
        uint32_t w0 = words[pc];
        uint32_t wc = w0 >> 16U;
        uint32_t op = w0 & 0xFFFFU;
        if (wc == 0 || pc + wc > word_count) {
            malformed = true;
            break;
        }

        if (annotation_insert_offset == 0 && !is_annotation_or_header_op(op)) {
            annotation_insert_offset = pc;
        }

        if (op == SPV_OP_ENTRY_POINT && wc >= 3) {
            uint32_t model = words[pc + 1];
            uint32_t fn_id = words[pc + 2];
            if (model == SPV_EXEC_MODEL_FRAGMENT) idvec_push_unique(&frag_entries, fn_id);
            else idvec_push_unique(&other_entries, fn_id);
        } else if (op == SPV_OP_DECORATE && wc >= 3) {
            uint32_t target = words[pc + 1];
            uint32_t dec = words[pc + 2];
            if (target < id_bound) {
                if (dec == SPV_DEC_RELAXED_PRECISION) id_flags[target] |= ID_ALREADY_RELAXED;
                else if (dec == SPV_DEC_NO_CONTRACTION) id_flags[target] |= ID_ALREADY_NOCONTR;
                else if (dec == SPV_DEC_NO_PERSPECTIVE) id_flags[target] |= ID_TAINTED_HIGHP;
                else if (dec == SPV_DEC_BUILTIN && wc >= 4) {
                    uint32_t bi = words[pc + 3];
                    if (bi == SPV_BUILTIN_POSITION || bi == SPV_BUILTIN_FRAG_COORD ||
                        bi == SPV_BUILTIN_FRAG_DEPTH || bi == SPV_BUILTIN_POINT_COORD) {
                        id_flags[target] |= ID_TAINTED_HIGHP;
                    }
                }
            }
        } else if (op == SPV_OP_TYPE_FLOAT && wc >= 3 && words[pc + 2] == 32U) {
            if (words[pc + 1] < id_bound) id_flags[words[pc + 1]] |= ID_IS_FP32_TYPE;
        } else if ((op == SPV_OP_TYPE_VECTOR || op == SPV_OP_TYPE_MATRIX) && wc >= 4) {
            uint32_t res_id = words[pc + 1], elem_t = words[pc + 2];
            if (res_id < id_bound && elem_t < id_bound && (id_flags[elem_t] & ID_IS_FP32_TYPE)) {
                id_flags[res_id] |= ID_IS_FP32_TYPE;
            }
        } else if (op == SPV_OP_TYPE_POINTER && wc >= 4) {
            /* If pointer wraps a tainted type/variable later, OpLoad propagates taint */
        } else if (op == SPV_OP_FUNCTION && wc >= 5) {
            if (func_cnt == func_cap) {
                size_t ncap = func_cap * 2;
                FuncNode* nf = (FuncNode*)realloc(funcs, ncap * sizeof(FuncNode));
                if (!nf) { malformed = true; break; }
                memset(nf + func_cap, 0, (ncap - func_cap) * sizeof(FuncNode));
                funcs = nf;
                func_cap = ncap;
            }
            cur_fn = &funcs[func_cnt++];
            cur_fn->func_id = words[pc + 2];
            cur_fn->start_pc = pc;
            cur_fn->end_pc = word_count;
        } else if (op == SPV_OP_FUNCTION_END) {
            if (cur_fn) {
                cur_fn->end_pc = pc + wc;
                cur_fn = NULL;
            }
        } else if (op == SPV_OP_FUNCTION_CALL && wc >= 4 && cur_fn) {
            idvec_push_unique(&cur_fn->callees, words[pc + 3]);
        }

        /* Track FP32 SSA values, arithmetic producers, and direct highp taint sinks */
        if (cur_fn && wc >= 3) {
            if (op == SPV_OP_FADD || op == SPV_OP_FSUB || op == SPV_OP_FMUL || op == SPV_OP_FDIV ||
                op == SPV_OP_FREM || op == SPV_OP_FMOD || op == SPV_OP_FNEGATE ||
                op == SPV_OP_VECTOR_TIMES_SCALAR || op == SPV_OP_MATRIX_TIMES_SCALAR ||
                op == SPV_OP_VECTOR_TIMES_MATRIX || op == SPV_OP_MATRIX_TIMES_VECTOR ||
                op == SPV_OP_MATRIX_TIMES_MATRIX || op == SPV_OP_DOT) {
                uint32_t rt = words[pc + 1], rid = words[pc + 2];
                if (rt < id_bound && rid < id_bound && (id_flags[rt] & ID_IS_FP32_TYPE)) {
                    id_flags[rid] |= (ID_IS_FP32_VAL | ID_IS_FP32_ARITH);
                    if (op == SPV_OP_FDIV || op == SPV_OP_FREM || op == SPV_OP_FMOD ||
                        op == SPV_OP_VECTOR_TIMES_MATRIX || op == SPV_OP_MATRIX_TIMES_VECTOR ||
                        op == SPV_OP_MATRIX_TIMES_MATRIX) {
                        id_flags[rid] |= ID_TAINTED_HIGHP;
                    }
                }
            } else if (op == SPV_OP_SELECT && wc == 6) {
                uint32_t rt = words[pc + 1], rid = words[pc + 2];
                if (rt < id_bound && rid < id_bound && (id_flags[rt] & ID_IS_FP32_TYPE)) {
                    id_flags[rid] |= ID_IS_FP32_VAL;
                }
            } else if (is_derivative_op(op)) {
                uint32_t rid = words[pc + 2];
                if (rid < id_bound) id_flags[rid] |= ID_TAINTED_HIGHP;
                for (uint32_t k = 3; k < wc; k++) {
                    if (words[pc + k] < id_bound) id_flags[words[pc + k]] |= ID_TAINTED_HIGHP;
                }
            } else if (op == SPV_OP_EXT_INST && wc >= 5) {
                uint32_t rid = words[pc + 2], ext_op = words[pc + 4];
                if (is_highp_sensitive_glsl_ext(ext_op)) {
                    if (rid < id_bound) id_flags[rid] |= ID_TAINTED_HIGHP;
                    for (uint32_t k = 5; k < wc; k++) {
                        if (words[pc + k] < id_bound) id_flags[words[pc + k]] |= ID_TAINTED_HIGHP;
                    }
                }
            } else if (op >= SPV_OP_IMAGE_SAMPLE_IMPLICIT_LOD && op <= SPV_OP_IMAGE_DREF_GATHER && wc >= 5) {
                /* Coordinate operand is at words[pc + 4]; Dref (if Dref op) is at words[pc + 5] */
                uint32_t rid = words[pc + 2];
                uint32_t coord_id = words[pc + 4];
                if (coord_id < id_bound) id_flags[coord_id] |= ID_TAINTED_HIGHP;
                if (op == SPV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD ||
                    op == SPV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD ||
                    op == SPV_OP_IMAGE_SAMPLE_PROJ_DREF_IMPLICIT_LOD ||
                    op == SPV_OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD ||
                    op == SPV_OP_IMAGE_DREF_GATHER) {
                    /* Depth/shadow comparison result & Dref value must stay highp! */
                    if (rid < id_bound) id_flags[rid] |= ID_TAINTED_HIGHP;
                    if (wc >= 6 && words[pc + 5] < id_bound) id_flags[words[pc + 5]] |= ID_TAINTED_HIGHP;
                }
                /* Also taint explicit Lod / Grad operands after ImageOperands mask */
                for (uint32_t k = 6; k < wc; k++) {
                    if (words[pc + k] < id_bound) id_flags[words[pc + k]] |= ID_TAINTED_HIGHP;
                }
            } else if ((op == SPV_OP_IMAGE_READ || op == SPV_OP_IMAGE_WRITE) && wc >= 4) {
                uint32_t coord_id = (op == SPV_OP_IMAGE_WRITE) ? words[pc + 2] : words[pc + 4];
                if (coord_id < id_bound) id_flags[coord_id] |= ID_TAINTED_HIGHP;
            } else if (op == SPV_OP_STORE && wc >= 3) {
                uint32_t ptr_id = words[pc + 1], val_id = words[pc + 2];
                if (ptr_id < id_bound && val_id < id_bound && (id_flags[ptr_id] & ID_TAINTED_HIGHP)) {
                    id_flags[val_id] |= ID_TAINTED_HIGHP;
                }
            }
        }

        pc += wc;
    }

    if (malformed || annotation_insert_offset == 0) {
        for (size_t i = 0; i < func_cnt; i++) idvec_free(&funcs[i].callees);
        free(funcs);
        idvec_free(&frag_entries); idvec_free(&other_entries);
        idvec_free(&add_nocontract); idvec_free(&add_relaxed);
        free(id_flags);
        return NULL;
    }

    /* Pass 2: Propagate Entrypoint Call-Graph Reachability */
    for (size_t i = 0; i < frag_entries.count; i++) {
        FuncNode* fn = find_func_node(funcs, func_cnt, frag_entries.data[i]);
        if (fn) fn->reach_mask |= REACH_FRAG_BIT;
    }
    for (size_t i = 0; i < other_entries.count; i++) {
        FuncNode* fn = find_func_node(funcs, func_cnt, other_entries.data[i]);
        if (fn) fn->reach_mask |= REACH_OTHER_BIT;
    }
    bool cg_changed = true;
    while (cg_changed) {
        cg_changed = false;
        for (size_t i = 0; i < func_cnt; i++) {
            uint32_t m = funcs[i].reach_mask;
            if (m == 0) continue;
            for (size_t c = 0; c < funcs[i].callees.count; c++) {
                FuncNode* target = find_func_node(funcs, func_cnt, funcs[i].callees.data[c]);
                if (target && (target->reach_mask & m) != m) {
                    target->reach_mask |= m;
                    cg_changed = true;
                }
            }
        }
    }

    /* Pass 3: Fixed-point SSA Taint Propagation (forward from FragCoord/Position & backward from UV/Depth sinks!) */
    if (apply_fp16_relaxed) {
        for (int iter = 0; iter < 8; iter++) {
            bool taint_changed = false;
            for (size_t f = 0; f < func_cnt; f++) {
                if (funcs[f].reach_mask != REACH_FRAG_BIT) continue;
                size_t fpc = funcs[f].start_pc;
                while (fpc < funcs[f].end_pc) {
                    uint32_t w0 = words[fpc];
                    uint32_t wc = w0 >> 16U;
                    uint32_t op = w0 & 0xFFFFU;

                    /* Forward taint: if pointer/composite/load reads a tainted variable (FragCoord, NoPerspective), result is tainted */
                    if ((op == SPV_OP_LOAD || op == SPV_OP_ACCESS_CHAIN || op == SPV_OP_IN_BOUNDS_ACCESS_CHAIN ||
                         op == SPV_OP_COMPOSITE_EXTRACT || op == SPV_OP_VECTOR_SHUFFLE) && wc >= 4) {
                        uint32_t rid = words[fpc + 2];
                        uint32_t src0 = words[fpc + 3];
                        if (rid < id_bound && src0 < id_bound) {
                            if ((id_flags[src0] & ID_TAINTED_HIGHP) && !(id_flags[rid] & ID_TAINTED_HIGHP)) {
                                id_flags[rid] |= ID_TAINTED_HIGHP;
                                taint_changed = true;
                            }
                            /* Backward taint through local variables/pointers: if loaded UV/depth value is tainted, taint its pointer! */
                            if ((op == SPV_OP_LOAD || op == SPV_OP_ACCESS_CHAIN || op == SPV_OP_IN_BOUNDS_ACCESS_CHAIN) &&
                                (id_flags[rid] & ID_TAINTED_HIGHP) && !(id_flags[src0] & ID_TAINTED_HIGHP)) {
                                id_flags[src0] |= ID_TAINTED_HIGHP;
                                taint_changed = true;
                            }
                        }
                    }

                    /* Backward taint through OpStore: if destination variable/pointer is tainted (UV local or FragDepth), taint stored value! */
                    if (op == SPV_OP_STORE && wc >= 3) {
                        uint32_t ptr_id = words[fpc + 1];
                        uint32_t val_id = words[fpc + 2];
                        if (ptr_id < id_bound && val_id < id_bound &&
                            (id_flags[ptr_id] & ID_TAINTED_HIGHP) && !(id_flags[val_id] & ID_TAINTED_HIGHP)) {
                            id_flags[val_id] |= ID_TAINTED_HIGHP;
                            taint_changed = true;
                        }
                    }

                    /* Backward taint: if an arithmetic / construct / shuffle / select / phi produces a tainted UV/Depth value,
                       ALL its SSA operands must remain highp FP32! */
                    if ((op == SPV_OP_FADD || op == SPV_OP_FSUB || op == SPV_OP_FMUL || op == SPV_OP_FDIV ||
                         op == SPV_OP_FREM || op == SPV_OP_FMOD || op == SPV_OP_FNEGATE ||
                         op == SPV_OP_VECTOR_TIMES_SCALAR || op == SPV_OP_MATRIX_TIMES_SCALAR ||
                         op == SPV_OP_VECTOR_TIMES_MATRIX || op == SPV_OP_MATRIX_TIMES_VECTOR ||
                         op == SPV_OP_MATRIX_TIMES_MATRIX || op == SPV_OP_DOT ||
                         op == SPV_OP_COMPOSITE_CONSTRUCT || op == SPV_OP_COMPOSITE_INSERT ||
                         op == SPV_OP_COMPOSITE_EXTRACT || op == SPV_OP_VECTOR_SHUFFLE ||
                         op == SPV_OP_SELECT || op == SPV_OP_PHI) && wc >= 4) {
                        uint32_t rid = words[fpc + 2];
                        if (rid < id_bound && (id_flags[rid] & ID_TAINTED_HIGHP)) {
                            uint32_t op_end = wc;
                            if (op == SPV_OP_COMPOSITE_EXTRACT) op_end = 4;
                            else if (op == SPV_OP_COMPOSITE_INSERT || op == SPV_OP_VECTOR_SHUFFLE) op_end = 5;
                            uint32_t step = (op == SPV_OP_PHI) ? 2U : 1U;
                            for (uint32_t k = 3; k < op_end; k += step) {
                                uint32_t arg = words[fpc + k];
                                if (arg < id_bound && !(id_flags[arg] & ID_TAINTED_HIGHP)) {
                                    id_flags[arg] |= ID_TAINTED_HIGHP;
                                    taint_changed = true;
                                }
                            }
                        }
                    }

                    fpc += wc;
                }
            }
            if (!taint_changed) break;
        }
    }

    /* Pass 4: Collect safe NoContraction barriers and Fragment-exclusive non-tainted RelaxedPrecision IDs */
    uint32_t tainted_skipped = 0;
    for (size_t f = 0; f < func_cnt; f++) {
        bool frag_only = (funcs[f].reach_mask == REACH_FRAG_BIT);
        size_t fpc = funcs[f].start_pc;
        while (fpc < funcs[f].end_pc) {
            uint32_t w0 = words[fpc];
            uint32_t wc = w0 >> 16U;
            uint32_t op = w0 & 0xFFFFU;

            if (inject_barriers && op == SPV_OP_SELECT && wc == 6) {
                uint32_t rt = words[fpc + 1], rid = words[fpc + 2];
                if (rt < id_bound && rid < id_bound && (id_flags[rt] & ID_IS_FP32_TYPE)) {
                    if (!(id_flags[rid] & ID_ALREADY_NOCONTR)) {
                        idvec_push_unique(&add_nocontract, rid);
                    }
                    /* Also decorate float arithmetic operands feeding OpSelect for strict SPIR-V FMA folding safety */
                    for (uint32_t k = 4; k <= 5; k++) {
                        uint32_t op_id = words[fpc + k];
                        if (op_id < id_bound &&
                            (id_flags[op_id] & ID_IS_FP32_ARITH) &&
                            !(id_flags[op_id] & ID_ALREADY_NOCONTR)) {
                            idvec_push_unique(&add_nocontract, op_id);
                        }
                    }
                }
            }

            if (apply_fp16_relaxed && frag_only && wc >= 3 &&
                (op == SPV_OP_FMUL || op == SPV_OP_FADD || op == SPV_OP_FSUB ||
                 op == SPV_OP_FNEGATE || op == SPV_OP_VECTOR_TIMES_SCALAR ||
                 op == SPV_OP_DOT || op == SPV_OP_IMAGE_SAMPLE_IMPLICIT_LOD ||
                 op == SPV_OP_IMAGE_SAMPLE_EXPLICIT_LOD)) {
                uint32_t rt = words[fpc + 1], rid = words[fpc + 2];
                if (rt < id_bound && rid < id_bound && (id_flags[rt] & ID_IS_FP32_TYPE)) {
                    if (id_flags[rid] & ID_TAINTED_HIGHP) {
                        tainted_skipped++;
                    } else if (!(id_flags[rid] & ID_ALREADY_RELAXED)) {
                        idvec_push_unique(&add_relaxed, rid);
                    }
                }
            }

            fpc += wc;
        }
    }

    if (out_tainted_skipped) *out_tainted_skipped = tainted_skipped;

    uint32_t* patched = NULL;
    if (add_nocontract.count > 0 || add_relaxed.count > 0) {
        size_t extra_words = (add_nocontract.count + add_relaxed.count) * 3ULL;
        size_t new_total = word_count + extra_words;
        patched = (uint32_t*)malloc(new_total * sizeof(uint32_t));
        if (patched) {
            memcpy(patched, words, annotation_insert_offset * sizeof(uint32_t));
            size_t dst = annotation_insert_offset;

            for (size_t i = 0; i < add_nocontract.count; i++) {
                patched[dst++] = (3U << 16U) | SPV_OP_DECORATE;
                patched[dst++] = add_nocontract.data[i];
                patched[dst++] = SPV_DEC_NO_CONTRACTION;
            }
            for (size_t i = 0; i < add_relaxed.count; i++) {
                patched[dst++] = (3U << 16U) | SPV_OP_DECORATE;
                patched[dst++] = add_relaxed.data[i];
                patched[dst++] = SPV_DEC_RELAXED_PRECISION;
            }

            memcpy(patched + dst, words + annotation_insert_offset,
                (word_count - annotation_insert_offset) * sizeof(uint32_t));

            if (out_word_count) *out_word_count = new_total;
            if (out_barriers_added) *out_barriers_added = (uint32_t)add_nocontract.count;
            if (out_fp16_added) *out_fp16_added = (uint32_t)add_relaxed.count;
        }
    }

    for (size_t i = 0; i < func_cnt; i++) idvec_free(&funcs[i].callees);
    free(funcs);
    idvec_free(&frag_entries); idvec_free(&other_entries);
    idvec_free(&add_nocontract); idvec_free(&add_relaxed);
    free(id_flags);
    return patched;
}

uint32_t* bifrost_patch_spirv_words(
    const uint32_t* words,
    size_t word_count,
    bool inject_barriers,
    bool apply_fp16_relaxed,
    size_t* out_word_count,
    uint32_t* out_barriers_added,
    uint32_t* out_fp16_added) {
    return bifrost_patch_spirv_words_ex(
        words, word_count, inject_barriers, apply_fp16_relaxed,
        out_word_count, out_barriers_added, out_fp16_added, NULL);
}

typedef struct SpvCacheHeaderV2 {
    uint64_t magic;
    uint32_t abi_version;
    uint32_t driver_version;
    uint64_t code_bytes;
} SpvCacheHeaderV2;

VkResult bifrost_spirv_create_shader_module(
    BifrostDeviceDispatch* dev,
    const VkShaderModuleCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkShaderModule* pShaderModule) {
    if (!dev->is_mali || !pCreateInfo || !pCreateInfo->pCode || pCreateInfo->codeSize < 24 ||
        (pCreateInfo->codeSize % 4) != 0 ||
        (!g_bifrost_cfg.enable_spirv_barrier_fix && !g_bifrost_cfg.enable_spirv_fp16_opt)) {
        return dev->CreateShaderModule(dev->device, pCreateInfo, pAllocator, pShaderModule);
    }

    atomic_fetch_add(&g_bifrost_telemetry.spirv_modules_inspected, 1);

    uint64_t seed = ((uint64_t)BIFROST_CACHE_ABI_VERSION << 32) |
                    ((uint64_t)dev->driver_version << 4) |
                    (g_bifrost_cfg.enable_spirv_barrier_fix ? 1ULL : 0ULL) |
                    (g_bifrost_cfg.enable_spirv_fp16_opt ? 2ULL : 0ULL);
    uint64_t spv_hash = bifrost_xxh3_64(pCreateInfo->pCode, pCreateInfo->codeSize, seed);

    /* 1. Check Versioned ARMv8 NEON XXH3 Persistent SPIR-V Disk Cache */
    if (g_bifrost_cfg.cache_dir[0]) {
        char cpath[640];
        snprintf(cpath, sizeof(cpath), "%s/spv_%016llx.bin", g_bifrost_cfg.cache_dir, (unsigned long long)spv_hash);
        FILE* f = fopen(cpath, "rb");
        if (f) {
            SpvCacheHeaderV2 hdr;
            memset(&hdr, 0, sizeof(hdr));
            if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
                hdr.magic == SPV_CACHE_MAGIC_V2 &&
                hdr.abi_version == BIFROST_CACHE_ABI_VERSION &&
                hdr.driver_version == dev->driver_version &&
                hdr.code_bytes >= 24 &&
                (hdr.code_bytes % 4) == 0) {
                uint32_t* cached_words = (uint32_t*)malloc((size_t)hdr.code_bytes);
                if (cached_words && fread(cached_words, 1, (size_t)hdr.code_bytes, f) == (size_t)hdr.code_bytes) {
                    fclose(f);
                    f = NULL;
                    VkShaderModuleCreateInfo mod_ci = *pCreateInfo;
                    mod_ci.codeSize = (size_t)hdr.code_bytes;
                    mod_ci.pCode = cached_words;
                    VkResult res = dev->CreateShaderModule(dev->device, &mod_ci, pAllocator, pShaderModule);
                    free(cached_words);
                    if (res == VK_SUCCESS) {
                        atomic_fetch_add(&g_bifrost_telemetry.spirv_cache_hits, 1);
                        return VK_SUCCESS;
                    }
                } else {
                    free(cached_words);
                }
            }
            if (f) fclose(f);
        }
    }

    /* 2. Run SSA Taint-Analyzed Valhall SPIR-V Patcher */
    size_t new_wc = 0;
    uint32_t barriers = 0, fp16s = 0, tainted_skipped = 0;
    uint32_t* patched = bifrost_patch_spirv_words_ex(
        pCreateInfo->pCode,
        pCreateInfo->codeSize / 4ULL,
        g_bifrost_cfg.enable_spirv_barrier_fix,
        g_bifrost_cfg.enable_spirv_fp16_opt,
        &new_wc,
        &barriers,
        &fp16s,
        &tainted_skipped);

    if (tainted_skipped > 0) {
        atomic_fetch_add(&g_bifrost_telemetry.spirv_tainted_highp_preserved, tainted_skipped);
    }

    if (!patched) {
        return dev->CreateShaderModule(dev->device, pCreateInfo, pAllocator, pShaderModule);
    }

    VkShaderModuleCreateInfo mod_ci = *pCreateInfo;
    mod_ci.codeSize = new_wc * 4ULL;
    mod_ci.pCode = patched;

    VkResult res = dev->CreateShaderModule(dev->device, &mod_ci, pAllocator, pShaderModule);
    if (res != VK_SUCCESS) {
        /* Graceful fallback to unpatched SPIR-V if vendor compiler dislikes any mutation */
        free(patched);
        return dev->CreateShaderModule(dev->device, pCreateInfo, pAllocator, pShaderModule);
    }

    atomic_fetch_add(&g_bifrost_telemetry.spirv_barriers_injected, barriers);
    atomic_fetch_add(&g_bifrost_telemetry.spirv_fp16_decorations_added, fp16s);

    /* Atomic `.tmp.<pid>.<tid>` + `rename` write so multi-threaded shader compilation never races! */
    if (g_bifrost_cfg.cache_dir[0]) {
        char cpath[640];
        snprintf(cpath, sizeof(cpath), "%s/spv_%016llx.bin", g_bifrost_cfg.cache_dir, (unsigned long long)spv_hash);
        char tpath[680];
        snprintf(tpath, sizeof(tpath), "%s.tmp.%d.%lu",
            cpath, (int)getpid(), (unsigned long)(uintptr_t)pthread_self());
        FILE* f = fopen(tpath, "wb");
        if (f) {
            SpvCacheHeaderV2 hdr = {
                SPV_CACHE_MAGIC_V2,
                BIFROST_CACHE_ABI_VERSION,
                dev->driver_version,
                (uint64_t)(new_wc * 4ULL)
            };
            bool ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1) &&
                      (fwrite(patched, sizeof(uint32_t), new_wc, f) == new_wc);
            fclose(f);
            if (ok) rename(tpath, cpath);
            else unlink(tpath);
        }
    }

    free(patched);
    return VK_SUCCESS;
}
