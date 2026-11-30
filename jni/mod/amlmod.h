#pragma once
#include <stdint.h>
#include <stddef.h>
#include <sys/mman.h>

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096
#endif

struct ModInfo {
    ModInfo(const char* guid, const char* name, const char* ver, const char* author)
        : szGUID(guid), szName(name), szVersion(ver), szAuthor(author) {}
    const char* szGUID;
    const char* szName;
    const char* szVersion;
    const char* szAuthor;
};

class IAML {
public:
    virtual const char* GetCurrentGame() = 0;
    virtual const char* GetConfigPath() = 0;
    virtual const char* GetDataPath() = 0;
    virtual const char* GetAndroidDataPath() = 0;
    virtual uintptr_t   GetLib(const char* szLib) = 0;
    virtual uintptr_t   GetAddr(uintptr_t handle, const char* szSym) = 0;
    virtual void*       GetSym(void* handle, const char* szSym) = 0;
    virtual void*       GetSym(uintptr_t handle, const char* szSym) = 0;
    virtual void        Hook(void* handle, void* fnAddress, void** orgFnAddress = nullptr) = 0;
    virtual void        HookPLT(void* handle, void* fnAddress, void** orgFnAddress = nullptr) = 0;
    virtual int         Unprot(uintptr_t handle, size_t len = PAGE_SIZE) = 0;
    virtual void        Write(uintptr_t dest, uintptr_t src, size_t size) = 0;
    virtual void        Read(uintptr_t src, uintptr_t dest, size_t size) = 0;
    virtual int         PlaceNOP(uintptr_t addr, size_t count = 1) = 0;
    virtual int         PlaceJMP(uintptr_t addr, uintptr_t dest) = 0;
    virtual int         PlaceRET(uintptr_t addr) = 0;
    virtual void*       GetLibHandle(const char* szLib) = 0;
};

extern IAML* aml;

#define MYMOD(guid, name, ver, author) \
    IAML* aml = nullptr; \
    static ModInfo modinfoLocal(#guid, #name, #ver, #author); \
    ModInfo* modinfo = &modinfoLocal; \
    extern "C" ModInfo* __GetModInfo() { return modinfo; }

#define SET_TO(var, val) *(void**)(&var) = (void*)(val)
#define DECL_HOOKv(name, ...) void (*name)(__VA_ARGS__); void HookOf_##name(__VA_ARGS__)
#define HOOK(name, addr) aml->Hook((void*)(addr), (void*)(HookOf_##name), (void**)(&name))
