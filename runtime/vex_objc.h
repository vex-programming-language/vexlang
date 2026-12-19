#ifndef VEXLANG_OBJC_H
#define VEXLANG_OBJC_H

#include "vex_runtime.h"

#if defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);
extern id objc_retain(id obj);
extern void objc_release(id obj);
extern void *MTLCreateSystemDefaultDevice(void);

/**
 * ABI-compatible CGRect layout (origin + size in f64).
 * @field x origin x coordinate
 * @field y origin y coordinate
 * @field w width
 * @field h height
 */
typedef struct VexObjCRect {
    f64 x;
    f64 y;
    f64 w;
    f64 h;
} VexObjCRect;

/**
 * ABI-compatible CGSize layout (width + height in f64).
 * @field w width
 * @field h height
 */
typedef struct VexObjCSize {
    f64 w;
    f64 h;
} VexObjCSize;

/**
 * ABI-compatible MTLClearColor layout (RGBA channels in f64).
 * @field r red channel
 * @field g green channel
 * @field b blue channel
 * @field a alpha channel
 */
typedef struct VexObjCClearColor {
    f64 r;
    f64 g;
    f64 b;
    f64 a;
} VexObjCClearColor;

static inline u64 vex_objc_get_class(string name)
{
    if (!name.ptr) {
        return 0u;
    }
    return (u64) (uintptr_t) objc_getClass(vex_str_cstr(vex_ctx_temp(), name));
}

static inline u64 vex_objc_sel(string name)
{
    if (!name.ptr) {
        return 0u;
    }
    return (u64) (uintptr_t) sel_registerName(vex_str_cstr(vex_ctx_temp(), name));
}

static inline u64 vex_objc_pool_push(void)
{
    return (u64) (uintptr_t) objc_autoreleasePoolPush();
}

static inline fn vex_objc_pool_pop(u64 pool)
{
    if (pool != 0u) {
        objc_autoreleasePoolPop((void*) (uintptr_t) pool);
    }
}

static inline u64 vex_objc_retain(u64 obj)
{
    if (obj == 0u) {
        return 0u;
    }
    return (u64) (uintptr_t) objc_retain((id) (uintptr_t) obj);
}

static inline fn vex_objc_release(u64 obj)
{
    if (obj != 0u) {
        objc_release((id) (uintptr_t) obj);
    }
}

static inline u64 vex_objc_default_metal_device(void)
{
    return (u64) (uintptr_t) MTLCreateSystemDefaultDevice();
}

static inline u64 vex_objc_ns_string(string utf8Str)
{
    Class cls = objc_getClass("NSString");
    SEL sel = sel_registerName("stringWithUTF8String:");
    typedef id (*VexObjCStrFn)(id, SEL, const char *);
    VexObjCStrFn call = (VexObjCStrFn) objc_msgSend;
    const char *cstr = utf8Str.ptr ? vex_str_cstr(vex_ctx_temp(), utf8Str) : "";
    return (u64) (uintptr_t) call((id) cls, sel, cstr);
}

static inline u64 vex_objc_send0(u64 target, u64 sel)
{
    if (target == 0u || sel == 0u) {
        return 0u;
    }
    typedef u64 (*VexObjCSend0Fn)(id, SEL);
    VexObjCSend0Fn call = (VexObjCSend0Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel);
}

static inline u64 vex_objc_send1(u64 target, u64 sel, u64 a0)
{
    if (target == 0u || sel == 0u) {
        return 0u;
    }
    typedef u64 (*VexObjCSend1Fn)(id, SEL, u64);
    VexObjCSend1Fn call = (VexObjCSend1Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, a0);
}

static inline u64 vex_objc_send2(u64 target, u64 sel, u64 a0, u64 a1)
{
    if (target == 0u || sel == 0u) {
        return 0u;
    }
    typedef u64 (*VexObjCSend2Fn)(id, SEL, u64, u64);
    VexObjCSend2Fn call = (VexObjCSend2Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, a0, a1);
}

static inline u64 vex_objc_send3(u64 target, u64 sel, u64 a0, u64 a1, u64 a2)
{
    if (target == 0u || sel == 0u) {
        return 0u;
    }
    typedef u64 (*VexObjCSend3Fn)(id, SEL, u64, u64, u64);
    VexObjCSend3Fn call = (VexObjCSend3Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, a0, a1, a2);
}

static inline u64 vex_objc_send4(u64 target, u64 sel, u64 a0, u64 a1, u64 a2, u64 a3)
{
    if (target == 0u || sel == 0u) {
        return 0u;
    }
    typedef u64 (*VexObjCSend4Fn)(id, SEL, u64, u64, u64, u64);
    VexObjCSend4Fn call = (VexObjCSend4Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, a0, a1, a2, a3);
}

static inline bool vex_objc_send_bool0(u64 target, u64 sel)
{
    if (target == 0u || sel == 0u) {
        return false;
    }
    typedef bool (*VexObjCSendBool0Fn)(id, SEL);
    VexObjCSendBool0Fn call = (VexObjCSendBool0Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel);
}

static inline bool vex_objc_send_bool1(u64 target, u64 sel, u64 a0)
{
    if (target == 0u || sel == 0u) {
        return false;
    }
    typedef bool (*VexObjCSendBool1Fn)(id, SEL, u64);
    VexObjCSendBool1Fn call = (VexObjCSendBool1Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, a0);
}

static inline f64 vex_objc_send_f64(u64 target, u64 sel)
{
    if (target == 0u || sel == 0u) {
        return 0.0;
    }
    typedef f64 (*VexObjCSendF64Fn)(id, SEL);
    VexObjCSendF64Fn call = (VexObjCSendF64Fn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel);
}

static inline fn vex_objc_send_set_f64(u64 target, u64 sel, f64 v)
{
    if (target == 0u || sel == 0u) {
        return;
    }
    typedef fn (*VexObjCSendSetF64Fn)(id, SEL, f64);
    VexObjCSendSetF64Fn call = (VexObjCSendSetF64Fn) objc_msgSend;
    call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, v);
}

static inline vec4d vex_objc_send_rect(u64 target, u64 sel)
{
    if (target == 0u || sel == 0u) {
        return (vec4d){ 0.0, 0.0, 0.0, 0.0 };
    }
    typedef VexObjCRect (*VexObjCSendRectFn)(id, SEL);
#if defined(__x86_64__)
    VexObjCSendRectFn call = (VexObjCSendRectFn) objc_msgSend_stret;
#else
    VexObjCSendRectFn call = (VexObjCSendRectFn) objc_msgSend;
#endif
    VexObjCRect r = call((id) (uintptr_t) target, (SEL) (uintptr_t) sel);
    return (vec4d){ r.x, r.y, r.w, r.h };
}

static inline fn vex_objc_send_set_size(u64 target, u64 sel, f64 w, f64 h)
{
    if (target == 0u || sel == 0u) {
        return;
    }
    VexObjCSize sz;
    sz.w = w;
    sz.h = h;
    typedef fn (*VexObjCSendSetSizeFn)(id, SEL, VexObjCSize);
    VexObjCSendSetSizeFn call = (VexObjCSendSetSizeFn) objc_msgSend;
    call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, sz);
}

static inline u64 vex_objc_send_init_rect(u64 target, u64 sel,
                                          f64 x, f64 y, f64 w, f64 h,
                                          u64 a0, u64 a1, u64 a2)
{
    if (target == 0u || sel == 0u) {
        return 0u;
    }
    VexObjCRect r;
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    typedef u64 (*VexObjCSendInitRectFn)(id, SEL, VexObjCRect, u64, u64, u64);
    VexObjCSendInitRectFn call = (VexObjCSendInitRectFn) objc_msgSend;
    return call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, r, a0, a1, a2);
}

static inline fn vex_objc_send_clear_color(u64 target, u64 sel,
                                           f64 r, f64 g, f64 b, f64 a)
{
    if (target == 0u || sel == 0u) {
        return;
    }
    VexObjCClearColor c;
    c.r = r;
    c.g = g;
    c.b = b;
    c.a = a;
    typedef fn (*VexObjCSendClearFn)(id, SEL, VexObjCClearColor);
    VexObjCSendClearFn call = (VexObjCSendClearFn) objc_msgSend;
    call((id) (uintptr_t) target, (SEL) (uintptr_t) sel, c);
}

#else

static inline u64 vex_objc_get_class(string name) { (void) name; return 0u; }
static inline u64 vex_objc_sel(string name) { (void) name; return 0u; }
static inline u64 vex_objc_pool_push(void) { return 0u; }
static inline fn vex_objc_pool_pop(u64 pool) { (void) pool; }
static inline u64 vex_objc_retain(u64 obj) { (void) obj; return 0u; }
static inline fn vex_objc_release(u64 obj) { (void) obj; }
static inline u64 vex_objc_default_metal_device(void) { return 0u; }
static inline u64 vex_objc_ns_string(string utf8Str) { (void) utf8Str; return 0u; }
static inline u64 vex_objc_send0(u64 target, u64 sel) { (void) target; (void) sel; return 0u; }
static inline u64 vex_objc_send1(u64 target, u64 sel, u64 a0) { (void) target; (void) sel; (void) a0; return 0u; }
static inline u64 vex_objc_send2(u64 target, u64 sel, u64 a0, u64 a1) { (void) target; (void) sel; (void) a0; (void) a1; return 0u; }
static inline u64 vex_objc_send3(u64 target, u64 sel, u64 a0, u64 a1, u64 a2) { (void) target; (void) sel; (void) a0; (void) a1; (void) a2; return 0u; }
static inline u64 vex_objc_send4(u64 target, u64 sel, u64 a0, u64 a1, u64 a2, u64 a3) { (void) target; (void) sel; (void) a0; (void) a1; (void) a2; (void) a3; return 0u; }
static inline bool vex_objc_send_bool0(u64 target, u64 sel) { (void) target; (void) sel; return false; }
static inline bool vex_objc_send_bool1(u64 target, u64 sel, u64 a0) { (void) target; (void) sel; (void) a0; return false; }
static inline f64 vex_objc_send_f64(u64 target, u64 sel) { (void) target; (void) sel; return 0.0; }
static inline fn vex_objc_send_set_f64(u64 target, u64 sel, f64 v) { (void) target; (void) sel; (void) v; }
static inline vec4d vex_objc_send_rect(u64 target, u64 sel) { (void) target; (void) sel; return (vec4d){ 0.0, 0.0, 0.0, 0.0 }; }
static inline fn vex_objc_send_set_size(u64 target, u64 sel, f64 w, f64 h) { (void) target; (void) sel; (void) w; (void) h; }
static inline u64 vex_objc_send_init_rect(u64 target, u64 sel, f64 x, f64 y, f64 w, f64 h, u64 a0, u64 a1, u64 a2) { (void) target; (void) sel; (void) x; (void) y; (void) w; (void) h; (void) a0; (void) a1; (void) a2; return 0u; }
static inline fn vex_objc_send_clear_color(u64 target, u64 sel, f64 r, f64 g, f64 b, f64 a) { (void) target; (void) sel; (void) r; (void) g; (void) b; (void) a; }

#endif

#endif
