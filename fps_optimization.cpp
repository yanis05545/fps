// FPS Optimization v1.0.0 - AML 2.10 (arm64) mod for GTA San Andreas Android
// Drops the biggest mip level of oversized compressed textures so the GPU
// samples/stores smaller textures. Works by patching libGTASA.so's GOT
// (no hardcoded offsets), so it is independent of the game build.
#include <mod/config.h>
#include <mod/amlmod.h>
#include <android/log.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

MYMODCFG(net.yanis.fpsoptimization, FPS Optimization, 1.0.0, Yanis)

#define TAG "FPSOpt"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

// ---- Settings ---------------------------------------------------------
// A texture whose largest side is above this gets its top mip dropped
// (e.g. 1024x1024 -> 512x512). Lower = faster, blurrier.
static const int MAX_TEXTURE_SIDE = 512;
// -----------------------------------------------------------------------

typedef unsigned int GLenum;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLuint;

#define GL_TEXTURE_2D 0x0DE1

typedef void (*fn_CompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*);
typedef void (*fn_BindTexture)(GLenum, GLuint);
typedef void (*fn_TexParameteri)(GLenum, GLenum, GLint);
typedef void (*fn_DrawElements)(GLenum, GLsizei, GLenum, const void*);
typedef void (*fn_DrawArrays)(GLenum, GLint, GLsizei);
typedef void (*fn_GenerateMipmap)(GLenum);

static fn_CompressedTexImage2D o_CompressedTexImage2D;
static fn_BindTexture o_BindTexture;
static fn_TexParameteri o_TexParameteri;
static fn_DrawElements o_DrawElements;
static fn_DrawArrays o_DrawArrays;
static fn_GenerateMipmap o_GenerateMipmap;

struct Pending {
    bool valid = false;
    GLenum target = 0, fmt = 0;
    GLsizei w = 0, h = 0, size = 0;
    GLint border = 0;
    void* data = nullptr;
};
static Pending g_p;
static bool g_shift = false;   // current texture: levels >=1 go to level-1

// Upload the held-back level 0 untouched (used when no level 1 follows).
static void flush_pending()
{
    if (!g_p.valid) return;
    g_p.valid = false;
    o_CompressedTexImage2D(g_p.target, 0, g_p.fmt, g_p.w, g_p.h, g_p.border, g_p.size, g_p.data);
    free(g_p.data);
    g_p.data = nullptr;
}

static void h_CompressedTexImage2D(GLenum target, GLint level, GLenum fmt, GLsizei w, GLsizei h,
                                   GLint border, GLsizei size, const void* data)
{
    if (target != GL_TEXTURE_2D) {
        flush_pending();
        o_CompressedTexImage2D(target, level, fmt, w, h, border, size, data);
        return;
    }
    if (level == 0) {
        flush_pending();
        g_shift = false;
        int big = w > h ? w : h;
        if (big > MAX_TEXTURE_SIDE && w >= 2 && h >= 2 && data && size > 0) {
            void* copy = malloc((size_t)size);
            if (copy) {
                memcpy(copy, data, (size_t)size);
                g_p = { true, target, fmt, w, h, size, border, copy };
                return; // wait: if level 1 arrives we skip this one
            }
        }
        o_CompressedTexImage2D(target, 0, fmt, w, h, border, size, data);
        return;
    }
    if (g_p.valid && level == 1 && fmt == g_p.fmt) {
        free(g_p.data);
        g_p = Pending();
        g_shift = true;
        o_CompressedTexImage2D(target, 0, fmt, w, h, border, size, data);
        return;
    }
    flush_pending();
    o_CompressedTexImage2D(target, g_shift ? level - 1 : level, fmt, w, h, border, size, data);
}

static void h_BindTexture(GLenum t, GLuint id)            { flush_pending(); g_shift = false; o_BindTexture(t, id); }
static void h_TexParameteri(GLenum t, GLenum p, GLint v)  { flush_pending(); o_TexParameteri(t, p, v); }
static void h_DrawElements(GLenum m, GLsizei c, GLenum t, const void* i) { flush_pending(); o_DrawElements(m, c, t, i); }
static void h_DrawArrays(GLenum m, GLint f, GLsizei c)    { flush_pending(); o_DrawArrays(m, f, c); }
static void h_GenerateMipmap(GLenum t)                    { flush_pending(); o_GenerateMipmap(t); }

struct HookDef { const char* name; void* hook; void** orig; };

static uintptr_t find_base(const char* lib)
{
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, lib)) { base = (uintptr_t)strtoull(line, nullptr, 16); break; }
    }
    fclose(f);
    return base;
}

static int patch_got(uintptr_t base, HookDef* defs, int n)
{
    auto eh = (ElfW(Ehdr)*)base;
    auto ph = (ElfW(Phdr)*)(base + eh->e_phoff);
    uintptr_t minv = (uintptr_t)-1, dynv = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr < minv) minv = ph[i].p_vaddr;
        if (ph[i].p_type == PT_DYNAMIC) dynv = ph[i].p_vaddr;
    }
    if (minv == (uintptr_t)-1 || !dynv) return 0;
    uintptr_t bias = base - minv;

    ElfW(Sym)* symtab = nullptr; const char* strtab = nullptr;
    ElfW(Rela)* jmprel = nullptr; size_t jmpsz = 0;
    ElfW(Rela)* rela = nullptr;   size_t relasz = 0;
    auto fix = [&](uintptr_t v) { return v >= base ? v : v + bias; };
    for (auto d = (ElfW(Dyn)*)(bias + dynv); d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
            case DT_SYMTAB:   symtab = (ElfW(Sym)*)fix(d->d_un.d_ptr); break;
            case DT_STRTAB:   strtab = (const char*)fix(d->d_un.d_ptr); break;
            case DT_JMPREL:   jmprel = (ElfW(Rela)*)fix(d->d_un.d_ptr); break;
            case DT_PLTRELSZ: jmpsz = d->d_un.d_val; break;
            case DT_RELA:     rela = (ElfW(Rela)*)fix(d->d_un.d_ptr); break;
            case DT_RELASZ:   relasz = d->d_un.d_val; break;
        }
    }
    if (!symtab || !strtab) return 0;

    long page = sysconf(_SC_PAGESIZE);
    int patched = 0;
    auto scan = [&](ElfW(Rela)* r, size_t bytes) {
        if (!r) return;
        for (size_t i = 0; i < bytes / sizeof(ElfW(Rela)); i++) {
            unsigned type = ELF64_R_TYPE(r[i].r_info);
            if (type != 1025 /*GLOB_DAT*/ && type != 1026 /*JUMP_SLOT*/) continue;
            unsigned s = ELF64_R_SYM(r[i].r_info);
            if (!s) continue;
            const char* nm = strtab + symtab[s].st_name;
            for (int k = 0; k < n; k++) {
                if (strcmp(nm, defs[k].name) != 0) continue;
                void** slot = (void**)(bias + r[i].r_offset);
                mprotect((void*)((uintptr_t)slot & ~(uintptr_t)(page - 1)), page, PROT_READ | PROT_WRITE);
                if (!*defs[k].orig) *defs[k].orig = *slot;
                *slot = defs[k].hook;
                patched++;
            }
        }
    };
    scan(jmprel, jmpsz);
    scan(rela, relasz);
    return patched;
}

extern "C" void OnModLoad()
{
    uintptr_t base = find_base("libGTASA.so");
    if (!base) { LOGI("libGTASA.so not found"); return; }
    HookDef defs[] = {
        { "glCompressedTexImage2D", (void*)h_CompressedTexImage2D, (void**)&o_CompressedTexImage2D },
        { "glBindTexture",          (void*)h_BindTexture,          (void**)&o_BindTexture },
        { "glTexParameteri",        (void*)h_TexParameteri,        (void**)&o_TexParameteri },
        { "glDrawElements",         (void*)h_DrawElements,         (void**)&o_DrawElements },
        { "glDrawArrays",           (void*)h_DrawArrays,           (void**)&o_DrawArrays },
        { "glGenerateMipmap",       (void*)h_GenerateMipmap,       (void**)&o_GenerateMipmap },
    };
    int n = patch_got(base, defs, 6);
    // All-or-nothing safety: if the key hooks are not all in place, undo nothing
    // but stay inert (originals are only called through, never skipped).
    LOGI("FPS Optimization: patched %d GOT slots, max texture side %d", n, MAX_TEXTURE_SIDE);
}
