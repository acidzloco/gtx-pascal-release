// meshemu d3d12.dll proxy: emulates mesh shader pipelines on GPUs without mesh shader support.
// ABI v7: the mesh shader runs as the vertex shader, the compute pass writes only indices (see docs/DESIGN.md).
#include <windows.h>
#include <d3d12.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <unordered_set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <thread>
#include <condition_variable>
#include <deque>
#include <vector>

#include "nullvs.h"
#include "clampargs.h"
#include <cctype>
#include <algorithm>

// ---------------------------------------------------------------------------------------------
// Export forwarding
// ---------------------------------------------------------------------------------------------

extern "C" void* p_tbl[18] = {};
extern "C" unsigned char X_DRED[256] = {};  // D3D12DeviceRemovedExtendedData is a data export

static const char* const kExports[18] = {
    MAKEINTRESOURCEA(99),
    "SetAppCompatStringPointer",
    "D3D12GetDebugInterface",
    "D3D12CoreCreateLayeredDevice",
    "D3D12CoreGetLayeredDeviceSize",
    "D3D12CoreRegisterLayers",
    "D3D12CreateRootSignatureDeserializer",
    "D3D12CreateVersionedRootSignatureDeserializer",
    "D3D12DeviceRemovedExtendedData",
    "D3D12EnableExperimentalFeatures",
    "D3D12GetInterface",
    "D3D12PIXEventsReplaceBlock",
    "D3D12PIXGetThreadInfo",
    "D3D12PIXNotifyWakeFromFenceSignal",
    "D3D12PIXReportCounter",
    "D3D12SerializeRootSignature",
    "D3D12SerializeVersionedRootSignature",
    "GetBehaviorValue",
};

static HMODULE g_real;
static PFN_D3D12_CREATE_DEVICE g_realCreateDevice;
static PFN_D3D12_CREATE_VERSIONED_ROOT_SIGNATURE_DESERIALIZER g_realCreateRsDeserializer;
static PFN_D3D12_SERIALIZE_VERSIONED_ROOT_SIGNATURE g_realSerializeRs;

// ---------------------------------------------------------------------------------------------
// Logging / paths
// ---------------------------------------------------------------------------------------------

static std::wstring g_dir;  // <dll dir>\meshemu\  .
static FILE* g_log;
static std::mutex g_logMu;

static void Log(const char* fmt, ...) {
    if (!g_log) return;
    std::lock_guard<std::mutex> lk(g_logMu);
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d [%5lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

// Log the first `limit` occurrences of a message keyed by a static counter.
#define LOG_N(limit, ...)                                  \
    do {                                                   \
        static std::atomic<int> _n{0};                     \
        if (_n.fetch_add(1) < (limit)) Log(__VA_ARGS__);   \
    } while (0)

// ---------------------------------------------------------------------------------------------
// Hitch meter: a freeze the player feels is a gap in the app thread's own command recording, and the
// proxy sees every thunked list call (ThunkPre) plus every DispatchMesh / ExecuteIndirect / SetPipelineState.
// A gap of at least MESHEMU_HITCH_MS (default 250) between two calls is one freeze; the line repeats once
// a second. At 15 fps a frame is 66 ms and a 2-3 frame GPU wait is normal, so a threshold under ~4 frames
// would count every slow frame as a freeze. A build inside a draw, a driver lock held by a build thread and
// a fence wait all show up here, which is why this is the number to compare before and after a change
// ("freeze berapa kali per minit").
// ---------------------------------------------------------------------------------------------

static std::atomic<uint64_t> g_skippedDispatchMesh{0}, g_skippedIndirect{0};  // defined here: the hitch line reads them
static std::atomic<ULONGLONG> g_beatLast{0}, g_beatCalls{0};
static std::atomic<ULONGLONG> g_hitchWin{0}, g_hitchAll{0}, g_hitchTicksWin{0}, g_hitchTicksWinMax{0},
    g_hitchTicksAll{0};
// Per-thread gaps: the global counter above only sees a stall when *every* thread is quiet, so a 3 s build on
// one title thread is masked by another thread still recording (measured 11 gaps against 132 builds in one
// run). A thread's own gap is the one the player feels.
static std::atomic<ULONGLONG> g_thrWin{0}, g_thrAll{0}, g_thrWinMax{0}, g_thrAllMax{0};
static std::atomic<ULONGLONG> g_thrParked{0};  // per-thread gaps over kParkedMs: a thread that woke up after
                                              // being idle, not a stall the player felt (measured 62.9 s of it
                                              // during loading, from threads that record once a minute)
constexpr ULONGLONG kParkedMs = 5000;
static thread_local ULONGLONG t_beatLast = 0;
static ULONGLONG g_hitchMs = 250;
static std::atomic<bool> g_beatStarted{false};

static void HitchMonitor() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    ULONGLONG t0 = GetTickCount64();
    for (;;) {
        Sleep(1000);
        ULONGLONG calls = g_beatCalls.exchange(0);
        ULONGLONG n = g_hitchWin.exchange(0), sum = g_hitchTicksWin.exchange(0);
        ULONGLONG win = g_hitchTicksWinMax.exchange(0);
        ULONGLONG tn = g_thrWin.exchange(0), tw = g_thrWinMax.exchange(0);
        Log("hitch: %llu s, %llu list calls/s, gap >=%llu ms: all-threads %llu this second (%llu ms, longest %llu ms)"
            " total %llu longest %llu ms; per-thread %llu this second longest %llu ms, total %llu longest %llu ms;"
            " parked %llu; skipped mesh direct %llu indirect %llu",
            (GetTickCount64() - t0) / 1000, (unsigned long long)calls, (unsigned long long)g_hitchMs,
            (unsigned long long)n, (unsigned long long)sum, (unsigned long long)win,
            (unsigned long long)g_hitchAll.load(), (unsigned long long)g_hitchTicksAll.load(),
            (unsigned long long)tn, (unsigned long long)tw,
            (unsigned long long)g_thrAll.load(), (unsigned long long)g_thrAllMax.load(),
            (unsigned long long)g_thrParked.load(),
            (unsigned long long)g_skippedDispatchMesh.load(), (unsigned long long)g_skippedIndirect.load());
    }
}

// Called on the app thread at every point the app submits or records work.
static inline void Beat() {
    ULONGLONG now = GetTickCount64();
    // Two app threads can exchange out of timestamp order, so `prev` can be the newer stamp: `now > prev`
    // keeps the unsigned difference from underflowing into a fake multi-year freeze (seen in a real run:
    // total 11 with longest 18446744073709551601 ms).
    ULONGLONG prev = g_beatLast.exchange(now, std::memory_order_relaxed);
    ULONGLONG thPrev = t_beatLast;
    t_beatLast = now;
    g_beatCalls.fetch_add(1, std::memory_order_relaxed);
    auto bump = [](std::atomic<ULONGLONG>& n, std::atomic<ULONGLONG>& mx, ULONGLONG gap) {
        n.fetch_add(1, std::memory_order_relaxed);
        ULONGLONG w = mx.load(std::memory_order_relaxed);
        while (gap > w && !mx.compare_exchange_weak(w, gap)) {}
    };
    if (prev && now > prev && now - prev >= g_hitchMs) {
        ULONGLONG gap = now - prev;
        bump(g_hitchAll, g_hitchTicksAll, gap);
        g_hitchWin.fetch_add(1, std::memory_order_relaxed);
        g_hitchTicksWin.fetch_add(gap, std::memory_order_relaxed);
        ULONGLONG w = g_hitchTicksWinMax.load(std::memory_order_relaxed);
        while (gap > w && !g_hitchTicksWinMax.compare_exchange_weak(w, gap)) {}
    }
    if (thPrev && now > thPrev && now - thPrev >= kParkedMs) {
        g_thrParked.fetch_add(1, std::memory_order_relaxed);
    } else if (thPrev && now > thPrev && now - thPrev >= g_hitchMs) {
        bump(g_thrAll, g_thrAllMax, now - thPrev);
        g_thrWin.fetch_add(1, std::memory_order_relaxed);
        ULONGLONG w = g_thrWinMax.load(std::memory_order_relaxed);
        while (now - thPrev > w && !g_thrWinMax.compare_exchange_weak(w, now - thPrev)) {}
    }
    if (!g_beatStarted.load(std::memory_order_acquire)) {
        bool expected = false;
        if (g_beatStarted.compare_exchange_strong(expected, true)) std::thread(HitchMonitor).detach();
    }
}

static bool ReadFileBytes(const std::wstring& path, std::vector<char>& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n);
    size_t got = fread(out.data(), 1, n, f);
    fclose(f);
    return got == (size_t)n;
}

// Writes the file unless it already exists; returns true if it was created.
static bool WriteFileBytes(const std::wstring& path, const void* data, size_t n) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    fwrite(data, 1, n, f);
    fclose(f);
    return true;
}

static std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// --- Driver pipeline blobs (cache\pso\) ---------------------------------------------------------
// GetCachedBlob() is the driver's compiled state for a pipeline: creating from it skips the compile. In the
// measured first launch the emulated pipelines cost 44 s of cs + 129 s of graphics compiles, all of it during
// loading. The key has to cover the render state as well as the shaders, because one (ms, ps) pair can be
// created with several blend/depth/RT variants and a blob only matches the stream it came from. A blob the
// driver refuses (driver update, changed state) falls back to a normal compile and is rewritten, so the cache
// heals itself instead of pinning an old driver's blobs forever.
static std::atomic<uint64_t> g_blobCsHit{0}, g_blobGfxHit{0}, g_blobStale{0}, g_csDedup{0}, g_blobWritten{0};
static std::atomic<uint64_t> g_blobCsStale{0}, g_blobGfxStale{0};  // per kind: a blob the driver refused
static bool g_noPsoBlob = false;  // MESHEMU_NO_PSO_BLOB=1: ignore the cache (bisect a suspected bad blob)

static std::wstring BlobPath(const std::string& key, bool compute) {
    CreateDirectoryW((g_dir + L"cache").c_str(), nullptr);
    CreateDirectoryW((g_dir + L"cache\\pso").c_str(), nullptr);
    return g_dir + L"cache\\pso\\" + Widen(key) + (compute ? L".cs.blob" : L".gfx.blob");
}

static uint64_t FnvBytes(uint64_t h, const void* p, size_t n) {
    const unsigned char* c = (const unsigned char*)p;
    for (size_t i = 0; i < n; i++) {
        h ^= c[i];
        h *= 1099511628211ull;
    }
    return h;
}

static std::string Hex16(uint64_t v) {
    char b[20];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)v);
    return b;
}

// State hash of a pipeline stream plus the bary-GS flag (definition below: it needs SubObjSize). A stream
// carries the root signature as a pointer, so hashing it raw would make every run's key different.
static std::string StateHash(const std::vector<char>& state, ID3D12RootSignature* rs, bool gs);

static bool ReadBlob(const std::string& key, bool compute, std::vector<char>& out) {
    return ReadFileBytes(BlobPath(key, compute), out) && !out.empty();
}

static void WriteBlob(const std::string& key, bool compute, ID3D12PipelineState* pso) {
    if (!pso) return;
    ID3DBlob* blob = nullptr;
    if (FAILED(pso->GetCachedBlob(&blob)) || !blob) return;
    // Two build threads can be converting the same pair, and a reader must never see a half-written blob (that
    // read fails as "stale" and costs a full recompile): write a temp file, then replace atomically.
    std::wstring path = BlobPath(key, compute),
                 tmp = path + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    if (WriteFileBytes(tmp, blob->GetBufferPointer(), blob->GetBufferSize()) &&
        MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        g_blobWritten.fetch_add(1, std::memory_order_relaxed);
    else
        DeleteFileW(tmp.c_str());
    blob->Release();
}

// DXIL containers carry a 16-byte digest at offset 4; use it as the shader's identity.
static std::string ShaderId(const D3D12_SHADER_BYTECODE& bc) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    const unsigned char* p = (const unsigned char*)bc.pShaderBytecode;
    if (!p || bc.BytecodeLength < 20) return "none";
    for (int i = 4; i < 20; i++) {
        s += hex[p[i] >> 4];
        s += hex[p[i] & 15];
    }
    return s;
}

// ---------------------------------------------------------------------------------------------
// Vtable hooking. A slot can be hooked on several distinct vtables (e.g. debug-layer wrappers),
// so originals are looked up by the object's vtable.
// ---------------------------------------------------------------------------------------------

// D3D12Core without a debug layer or DRED gives every command list its own vtable inside the object, so the
// upstream scheme (originals for at most 8 vtables, then silently no hook) left every list after the 8th unhooked:
// LARP's DispatchMesh then reached a GPU without mesh shaders and the list failed to Close (T1, 7 Dec 2026).
// Now every object is hooked. The originals are the same functions in every table, so one is kept per slot; a
// table whose original differs is remembered by address (and logged).
struct SlotTab {
    std::atomic<void*> fn0{nullptr};
    std::atomic<bool> mixed{false};
    std::shared_mutex mu;
    std::unordered_map<void**, void*> per;  // tables whose original differs from fn0
};

static std::mutex g_hookMu;

static void* OrigFor(SlotTab& t, void* self) {
    if (!t.mixed.load(std::memory_order_acquire)) return t.fn0.load(std::memory_order_acquire);
    void** vt = *(void***)self;
    std::shared_lock<std::shared_mutex> lk(t.mu);
    auto it = t.per.find(vt);
    return it != t.per.end() ? it->second : t.fn0.load(std::memory_order_acquire);
}

static std::atomic<uint64_t> g_hookedTables{0};

static void HookSlot(SlotTab& t, void* obj, int slot, void* hook) {
    void** vt = *(void***)obj;
    std::lock_guard<std::mutex> lk(g_hookMu);
    void* cur = vt[slot];
    if (cur == hook) return;
    void* f0 = t.fn0.load(std::memory_order_acquire);
    if (!f0) {
        t.fn0.store(cur, std::memory_order_release);
    } else if (cur == f0) {
        if (t.mixed.load(std::memory_order_acquire)) {  // a table at a reused address: drop its old entry
            std::unique_lock<std::shared_mutex> wl(t.mu);
            t.per.erase(vt);
        }
    } else {
        std::unique_lock<std::shared_mutex> wl(t.mu);
        t.per[vt] = cur;
        t.mixed.store(true, std::memory_order_release);
        LOG_N(16, "T1: slot %d of table %p has another original (%p, first was %p)", slot, (void*)vt, cur, f0);
    }
    DWORD old;
    VirtualProtect(&vt[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
    vt[slot] = hook;
    VirtualProtect(&vt[slot], sizeof(void*), old, &old);
    g_hookedTables.fetch_add(1, std::memory_order_relaxed);
}

#define ORIG(tab, self, Type) ((Type)OrigFor(tab, self))

// Slot indices (from the SDK headers, see vtidx.c).
enum DevSlot {
    kDevCreateCommandAllocator = 9,
    kDevCreateGraphicsPipelineState = 10,
    kDevCreateComputePipelineState = 11,
    kDevCreateCommandList = 12,
    kDevCheckFeatureSupport = 13,
    kDevCreateRootSignature = 16,
    kDevCreateCommandSignature = 41,
    kDevCreatePipelineLibrary = 44,
    kDevCreatePipelineState = 47,
    kDevCreateCommandList1 = 51,
};
enum ClSlot {
    kClClose = 9,
    kClReset = 10,
    kClClearState = 11,
    kClDrawInstanced = 12,
    kClDispatch = 14,
    kClCopyBufferRegion = 15,
    kClEndQuery = 53,
    kClResolveQueryData = 54,
    kClDrawIndexedInstanced = 13,
    kClIASetPrimitiveTopology = 20,
    kClIASetIndexBuffer = 43,
    kClResourceBarrier = 26,
    kClSetPipelineState = 25,
    kClSetComputeRootSignature = 29,
    kClSetGraphicsRootSignature = 30,
    kClSetComputeRootDescriptorTable = 31,
    kClSetGraphicsRootDescriptorTable = 32,
    kClSetComputeRoot32BitConstant = 33,
    kClSetGraphicsRoot32BitConstant = 34,
    kClSetComputeRoot32BitConstants = 35,
    kClSetGraphicsRoot32BitConstants = 36,
    kClSetComputeRootCbv = 37,
    kClSetGraphicsRootCbv = 38,
    kClSetComputeRootSrv = 39,
    kClSetGraphicsRootSrv = 40,
    kClSetComputeRootUav = 41,
    kClSetGraphicsRootUav = 42,
    kClExecuteIndirect = 59,
    kClDispatchMesh = 79,
};
enum { kAllocReset = 8 };
enum { kLibStorePipeline = 8, kLibLoadPipeline = 13 };

static SlotTab t_devCreateGraphicsPipelineState, t_devCreateComputePipelineState;
static SlotTab t_devCreateCommandAllocator, t_devCreateCommandList, t_devCheckFeatureSupport,
    t_devCreateRootSignature, t_devCreateCommandSignature, t_devCreatePipelineLibrary, t_devCreatePipelineState,
    t_devCreateCommandList1;
static SlotTab t_clClose, t_clReset, t_clClearState, t_clSetPipelineState, t_clSetComputeRootSignature,
    t_clSetGraphicsRootSignature, t_clSetRoot[12], t_clExecuteIndirect, t_clDispatchMesh, t_clIASetPrimitiveTopology,
    t_clIASetIndexBuffer;
static SlotTab t_allocReset, t_libStorePipeline, t_libLoadPipeline;

// ---------------------------------------------------------------------------------------------
// Root signatures
// ---------------------------------------------------------------------------------------------

constexpr UINT kEmuSpace = 999;
constexpr UINT kEmuOffDwords = 3;

struct RsInfo {
    UINT numParams = 0;   // as seen by the app
    int emuUav = -1;      // index of appended root UAV (u0, space 999)
    int emuArgs = -1;     // index of appended root SRV (t1, space 999): dispatch size {x, y, z} for the CS
    int emuSrv = -1;      // index of appended root SRV (t0, space 999): scratch as read by the VS
    int emuOff = -1;      // index of appended root constants (b0, space 999): group offset {ox, oy, oz} (ABI v10)
    // Same parameter layout with mesh/ALL params visible to compute and other stage-only params turned into
    // placeholders, so graphics root arguments can be replayed by index for the mesh-as-compute dispatch.
    ID3D12RootSignature* compute = nullptr;
    // FNV-1a of the serialized signatures: the pointer changes every run, the contents do not, so a pipeline
    // blob key has to use these instead of the pointer.
    uint64_t hash = 0;         // the signature the app gets
    uint64_t computeHash = 0;  // the compute variant the cs pipeline is built with
};

static std::shared_mutex g_rsMu;
static std::unordered_map<ID3D12RootSignature*, RsInfo> g_rs;

static RsInfo* FindRs(ID3D12RootSignature* rs) {
    std::shared_lock<std::shared_mutex> lk(g_rsMu);
    auto it = g_rs.find(rs);
    return it == g_rs.end() ? nullptr : &it->second;
}

static uint64_t RsContentHash(ID3D12RootSignature* rs) {
    RsInfo* i = rs ? FindRs(rs) : nullptr;
    return i ? i->hash : 0;
}

static UINT RootCost(const D3D12_ROOT_PARAMETER1& p) {
    switch (p.ParameterType) {
    case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: return 1;
    case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS: return p.Constants.Num32BitValues;
    default: return 2;
    }
}

static D3D12_SHADER_VISIBILITY RemapVis(D3D12_SHADER_VISIBILITY v, bool& changed) {
    if (v == D3D12_SHADER_VISIBILITY_MESH) { changed = true; return D3D12_SHADER_VISIBILITY_VERTEX; }
    if (v == D3D12_SHADER_VISIBILITY_AMPLIFICATION) { changed = true; return D3D12_SHADER_VISIBILITY_HULL; }
    return v;
}

constexpr UINT kPlaceholderSpace = 10000;

static ID3DBlob* Serialize(const D3D12_ROOT_SIGNATURE_DESC1& d) {
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC nd = {};
    nd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    nd.Desc_1_1 = d;
    ID3DBlob* out = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = g_realSerializeRs(&nd, &out, &err);
    if (FAILED(hr)) {
        Log("root signature serialize failed %08x: %s", hr, err ? (const char*)err->GetBufferPointer() : "");
        if (err) err->Release();
        return nullptr;
    }
    return out;
}

// Returns rewritten serialized graphics and compute root signatures, or nullptr to use the original.
static ID3DBlob* RewriteRootSignature(const void* blob, SIZE_T len, RsInfo& info, ID3DBlob** computeBlob) {
    *computeBlob = nullptr;
    ID3D12VersionedRootSignatureDeserializer* des = nullptr;
    if (FAILED(g_realCreateRsDeserializer(blob, len, IID_PPV_ARGS(&des)))) return nullptr;
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* vd = nullptr;
    if (FAILED(des->GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION_1_1, &vd))) {
        des->Release();
        return nullptr;
    }
    const D3D12_ROOT_SIGNATURE_DESC1& d = vd->Desc_1_1;
    info.numParams = d.NumParameters;
    if (d.Flags & D3D12_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE) {
        des->Release();
        return nullptr;
    }

    bool mesh = false;
    std::vector<D3D12_ROOT_PARAMETER1> params(d.pParameters, d.pParameters + d.NumParameters);
    std::vector<D3D12_STATIC_SAMPLER_DESC> samplers(d.pStaticSamplers, d.pStaticSamplers + d.NumStaticSamplers);

    // Compute variant (built from the original visibilities).
    std::vector<D3D12_ROOT_PARAMETER1> cparams(params);
    std::vector<D3D12_DESCRIPTOR_RANGE1> placeholderRanges(params.size());
    std::vector<D3D12_STATIC_SAMPLER_DESC> csamplers;
    for (UINT i = 0; i < cparams.size(); i++) {
        auto& p = cparams[i];
        if (p.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL || p.ShaderVisibility == D3D12_SHADER_VISIBILITY_MESH) {
            p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            continue;
        }
        p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        switch (p.ParameterType) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            auto& r = placeholderRanges[i];
            r = p.DescriptorTable.NumDescriptorRanges ? p.DescriptorTable.pDescriptorRanges[0] : D3D12_DESCRIPTOR_RANGE1{};
            r.NumDescriptors = 1;
            r.BaseShaderRegister = 0;
            r.RegisterSpace = kPlaceholderSpace + i;
            r.OffsetInDescriptorsFromTableStart = 0;
            p.DescriptorTable = {1, &r};
            break;
        }
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            p.Constants.ShaderRegister = 0;
            p.Constants.RegisterSpace = kPlaceholderSpace + i;
            break;
        default:
            p.Descriptor.ShaderRegister = 0;
            p.Descriptor.RegisterSpace = kPlaceholderSpace + i;
        }
    }
    for (auto& s : samplers)
        if (s.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL || s.ShaderVisibility == D3D12_SHADER_VISIBILITY_MESH) {
            csamplers.push_back(s);
            csamplers.back().ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }

    UINT cost = 0;
    for (auto& p : params) {
        p.ShaderVisibility = RemapVis(p.ShaderVisibility, mesh);
        cost += RootCost(p);
    }
    for (auto& s : samplers) s.ShaderVisibility = RemapVis(s.ShaderVisibility, mesh);
    if (!mesh) {
        des->Release();
        return nullptr;
    }

    D3D12_ROOT_SIGNATURE_FLAGS flags = d.Flags & ~(D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS |
                                                   D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS);
    if (cost + 3 * 2 + kEmuOffDwords <= 64) {
        D3D12_ROOT_PARAMETER1 uav = {};
        uav.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        uav.Descriptor = {0, kEmuSpace, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
        uav.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        info.emuUav = (int)params.size();
        params.push_back(uav);
        cparams.push_back(uav);
        D3D12_ROOT_PARAMETER1 srv = uav;
        srv.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        info.emuSrv = (int)params.size();
        params.push_back(srv);
        cparams.push_back(srv);
        D3D12_ROOT_PARAMETER1 argsSrv = srv;
        argsSrv.Descriptor.ShaderRegister = 1;
        info.emuArgs = (int)params.size();
        params.push_back(argsSrv);
        cparams.push_back(argsSrv);
        D3D12_ROOT_PARAMETER1 off = {};
        off.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        off.Constants = {0, kEmuSpace, kEmuOffDwords};
        off.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        info.emuOff = (int)params.size();
        params.push_back(off);
        cparams.push_back(off);
        D3D12_ROOT_SIGNATURE_FLAGS cflags = d.Flags & (D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                                                        D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED);
        *computeBlob = Serialize({(UINT)cparams.size(), cparams.data(), (UINT)csamplers.size(), csamplers.data(), cflags});
    } else {
        Log("root signature too large for emulation params (%u dwords)", cost);
    }

    ID3DBlob* out = Serialize({(UINT)params.size(), params.data(), (UINT)samplers.size(), samplers.data(), flags});
    des->Release();
    return out;
}

static HRESULT STDMETHODCALLTYPE Hk_CreateRootSignature(ID3D12Device* self, UINT nodeMask, const void* blob,
                                                        SIZE_T len, REFIID riid, void** out) {
    auto orig = ORIG(t_devCreateRootSignature, self, decltype(&Hk_CreateRootSignature));
    RsInfo info;
    ID3DBlob* cb = nullptr;
    ID3DBlob* nb = RewriteRootSignature(blob, len, info, &cb);
    HRESULT hr = nb ? orig(self, nodeMask, nb->GetBufferPointer(), nb->GetBufferSize(), riid, out)
                    : orig(self, nodeMask, blob, len, riid, out);
    info.hash = nb ? FnvBytes(1469598103934665603ull, nb->GetBufferPointer(), nb->GetBufferSize())
                   : FnvBytes(1469598103934665603ull, blob, len);
    if (cb) {
        HRESULT chr = orig(self, nodeMask, cb->GetBufferPointer(), cb->GetBufferSize(), IID_PPV_ARGS(&info.compute));
        if (SUCCEEDED(chr)) info.computeHash = FnvBytes(1469598103934665603ull, cb->GetBufferPointer(), cb->GetBufferSize());
        if (FAILED(chr)) {
            Log("compute variant root signature failed %08x", chr);
            info.compute = nullptr;
        }
        cb->Release();
    }
    if (nb) {
        LOG_N(50, "rewrote mesh root signature (%u params, emu uav %d srv %d args %d off %d, compute %p) -> %08x",
              info.numParams, info.emuUav, info.emuSrv, info.emuArgs, info.emuOff, info.compute, hr);
        nb->Release();
    }
    if (SUCCEEDED(hr) && out && *out) {
        ID3D12RootSignature* rs = nullptr;
        if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(IID_PPV_ARGS(&rs)))) {
            std::unique_lock<std::shared_mutex> lk(g_rsMu);
            g_rs[rs] = info;
            rs->Release();
        }
    }
    return hr;
}

// ---------------------------------------------------------------------------------------------
// Pipeline state streams
// ---------------------------------------------------------------------------------------------

template <typename T>
struct alignas(void*) SubObj {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
    T inner;
};

static size_t SubObjSize(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t) {
    switch (t) {
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: return sizeof(SubObj<ID3D12RootSignature*>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS: return sizeof(SubObj<D3D12_SHADER_BYTECODE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: return sizeof(SubObj<D3D12_STREAM_OUTPUT_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: return sizeof(SubObj<D3D12_BLEND_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: return sizeof(SubObj<UINT>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: return sizeof(SubObj<D3D12_RASTERIZER_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: return sizeof(SubObj<D3D12_DEPTH_STENCIL_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: return sizeof(SubObj<D3D12_INPUT_LAYOUT_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE: return sizeof(SubObj<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY: return sizeof(SubObj<D3D12_PRIMITIVE_TOPOLOGY_TYPE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: return sizeof(SubObj<D3D12_RT_FORMAT_ARRAY>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: return sizeof(SubObj<DXGI_FORMAT>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: return sizeof(SubObj<DXGI_SAMPLE_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: return sizeof(SubObj<UINT>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO: return sizeof(SubObj<D3D12_CACHED_PIPELINE_STATE>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: return sizeof(SubObj<D3D12_PIPELINE_STATE_FLAGS>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: return sizeof(SubObj<D3D12_DEPTH_STENCIL_DESC1>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: return sizeof(SubObj<D3D12_VIEW_INSTANCING_DESC>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2: return sizeof(SubObj<D3D12_DEPTH_STENCIL_DESC2>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1: return sizeof(SubObj<D3D12_RASTERIZER_DESC1>);
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2: return sizeof(SubObj<D3D12_RASTERIZER_DESC2>);
    default: return 0;
    }
}
// Walks the stream's subobjects and hashes them, substituting the root signature's content hash for its
// pointer: same contents on another object (or in another run) then produce the same key, and a signature whose
// layout actually changed produces a new one.
static std::string StateHash(const std::vector<char>& state, ID3D12RootSignature* rs, bool gs) {
    uint64_t h = 1469598103934665603ull;
    size_t off = 0;
    while (off + 8 <= state.size()) {
        auto t = *(const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*)(state.data() + off);
        size_t sz = SubObjSize(t);
        if (!sz || off + sz > state.size()) {
            h = FnvBytes(h, state.data() + off, state.size() - off);  // unknown layout: hash the rest raw
            off = state.size();
            break;
        }
        if (t == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE) {
            uint64_t sub = RsContentHash(rs);
            h = FnvBytes(h, &t, sizeof t);
            h = FnvBytes(h, &sub, sizeof sub);
        } else {
            h = FnvBytes(h, state.data() + off, sz);
        }
        off += sz;
    }
    h = FnvBytes(h, &gs, sizeof gs);
    return Hex16(h);
}


struct StreamView {
    struct Item {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
        const char* ptr;
        size_t size;
    };
    std::vector<Item> items;
    bool ok = true;

    explicit StreamView(const D3D12_PIPELINE_STATE_STREAM_DESC* d) {
        const char* p = (const char*)d->pPipelineStateSubobjectStream;
        size_t off = 0;
        while (off < d->SizeInBytes) {
            auto t = *(const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*)(p + off);
            size_t sz = SubObjSize(t);
            if (!sz) {
                ok = false;
                return;
            }
            items.push_back({t, p + off, sz});
            off += sz;
        }
    }
    const Item* find(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t) const {
        for (auto& i : items)
            if (i.type == t) return &i;
        return nullptr;
    }
    const D3D12_SHADER_BYTECODE* shader(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t) const {
        auto i = find(t);
        if (!i) return nullptr;
        auto bc = &((const SubObj<D3D12_SHADER_BYTECODE>*)i->ptr)->inner;
        return bc->pShaderBytecode && bc->BytecodeLength ? bc : nullptr;
    }
};

struct StreamBuilder {
    std::vector<char> buf;
    void raw(const char* p, size_t n) { buf.insert(buf.end(), p, p + n); }
    template <typename T>
    void add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t, const T& v) {
        SubObj<T> s = {};
        s.type = t;
        s.inner = v;
        raw((const char*)&s, sizeof(s));
    }
    D3D12_PIPELINE_STATE_STREAM_DESC desc() { return {buf.size(), buf.data()}; }
};

// ---------------------------------------------------------------------------------------------
// Emulated mesh pipelines
// ---------------------------------------------------------------------------------------------

static ID3D12Device* g_emu_dev();

// The app always gets a null pipeline (placeholder VS, no PS) for a mesh PSO; the emulation uses its own
// cs/gfx pipelines, built as soon as converted shaders exist in the cache (possibly long after creation).
struct EmuPso {
    std::atomic<bool> ready{false};     // cs + gfx built
    std::atomic<bool> building{false};
    std::atomic<ULONGLONG> nextTry{0};
    std::atomic<bool> noPrecache{false};  // the precached conversion failed here: wait for the per-pair one
    bool amplification = false;
    ID3D12PipelineState* cs = nullptr;  // converted mesh shader
    ID3D12PipelineState* gfx = nullptr; // generated VS + original PS
    ID3D12RootSignature* rs = nullptr;
    ID3D12RootSignature* computeRs = nullptr;  // compute variant of rs (see RsInfo)
    UINT maxPrims = 0;
    UINT maxGroups = 0;                 // groups that fit in scratch (see converter, ABI v2)
    UINT idxRegion = 0;                 // bytes of the index region at the start of scratch
    UINT idxGroupBytes = 0, vtxGroupBytes = 0;  // per group (MESHEMU_BATCH); 0 = layout not understood, never batched
    int emuUav = -1, emuSrv = -1, emuArgs = -1, emuOff = -1;  // root parameter indices in rs
    std::string ms, ps;
    std::vector<char> baseStream;       // app subobjects minus MS/AS/PS/VS/CACHED_PSO/topology
    std::vector<char> psBytes;
};

static std::shared_mutex g_psoMu;
static std::unordered_map<ID3D12PipelineState*, EmuPso*> g_emuPso;

static EmuPso* FindEmu(ID3D12PipelineState* pso) {
    if (!pso) return nullptr;
    std::shared_lock<std::shared_mutex> lk(g_psoMu);
    auto it = g_emuPso.find(pso);
    return it == g_emuPso.end() ? nullptr : it->second;
}

// ---------------------------------------------------------------------------------------------
// Background shader conversion: meshemu\tools\meshemu-conv.exe (or convert.py) dump -> cache whenever a new
// pipeline is dumped, after a once-per-session precache of the game's pak (precache\).
// ---------------------------------------------------------------------------------------------

static std::mutex g_convMu;
static bool g_convRunning = false, g_convPending = false;

static bool HaveConvExe() {
    return GetFileAttributesW((g_dir + L"tools\\meshemu-conv.exe").c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Runs the converter with output appended to convert.log: tools\meshemu-conv.exe <args>, or without it
// `python -I tools\convert.py <args>` (same arguments). Returns the exit code (~0u if it could not run).
static DWORD RunConvertTool(const std::wstring& args, DWORD priority) {
    std::wstring tools = g_dir + L"tools\\";
    std::wstring cmd;
    if (HaveConvExe()) {
        cmd = L"\"" + tools + L"meshemu-conv.exe\" " + args;
    } else {
        std::wstring script = tools + L"convert.py";
        if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) {
            LOG_N(1, "no tools\\meshemu-conv.exe or tools\\convert.py next to the proxy; automatic conversion disabled");
            return ~0u;
        }
        cmd = L"python -I \"" + script + L"\" " + args;
    }
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE logf = CreateFileW((g_dir + L"convert.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = logf;
    PROCESS_INFORMATION pi = {};
    DWORD code = ~0u;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | priority, nullptr, tools.c_str(),
                       &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        Log("could not start the converter (%lu): %ls", GetLastError(), cmd.c_str());
    }
    if (logf != INVALID_HANDLE_VALUE) CloseHandle(logf);
    return code;
}

static void RunConverter() {
    ULONGLONG t0 = GetTickCount64();
    DWORD code = RunConvertTool(L"\"" + g_dir + L"dump\" \"" + g_dir + L"cache\"", BELOW_NORMAL_PRIORITY_CLASS);
    if (code != ~0u)
        Log("converter finished (exit %lu, %llu ms)", code, (unsigned long long)(GetTickCount64() - t0));
}

// --- Native 16-bit lowering for the game's own shaders -------------------------------------------
// GPUs without Native16BitShaderOps (e.g. Pascal) reject pipelines whose shaders use 16-bit types. The game's
// use is limited to 16-bit-float typed loads, which convert.py --lower16 rewrites as 32-bit loads. Lowered
// shaders are cached in cache\lower16\<id>.dxil.

static UINT64 ShaderFeatureFlags(const D3D12_SHADER_BYTECODE& bc);

constexpr UINT64 kNeedsNative16 = 0x40000;  // D3D_SHADER_REQUIRES_NATIVE_16BIT_OPS
static std::atomic<int> g_native16{-1};       // device support (-1 unknown)
static std::mutex g_lower16Mu;

static bool Needs16(const D3D12_SHADER_BYTECODE* bc) {
    return bc && bc->pShaderBytecode && bc->BytecodeLength && (ShaderFeatureFlags(*bc) & kNeedsNative16);
}

static bool Lower16(const D3D12_SHADER_BYTECODE& bc, std::vector<char>& out) {
    std::lock_guard<std::mutex> lk(g_lower16Mu);
    std::string id = ShaderId(bc);
    if (ReadFileBytes(g_dir + L"precache\\lower16\\" + Widen(id) + L".dxil", out)) return true;
    std::wstring dst = g_dir + L"cache\\lower16\\" + Widen(id) + L".dxil";
    if (ReadFileBytes(dst, out)) return true;
    CreateDirectoryW((g_dir + L"cache\\lower16").c_str(), nullptr);
    CreateDirectoryW((g_dir + L"dump\\lower16").c_str(), nullptr);
    std::wstring src = g_dir + L"dump\\lower16\\" + Widen(id) + L".dxil";
    WriteFileBytes(src, bc.pShaderBytecode, bc.BytecodeLength);
    ULONGLONG t0 = GetTickCount64();
    bool ok = RunConvertTool(L"--lower16 \"" + src + L"\" \"" + dst + L"\"", NORMAL_PRIORITY_CLASS) == 0 &&
              ReadFileBytes(dst, out);
    Log("lowered native 16-bit shader %s: %s (%llu ms)", id.c_str(), ok ? "ok" : "FAILED, see convert.log",
        (unsigned long long)(GetTickCount64() - t0));
    return ok;
}

// --- attributeAtVertex lowering (pascal) ---------------------------------------------------------
// 167 of the title's pixel shaders read an attribute per vertex (dx.op.attributeAtVertex, opcode 137). LARP
// strips the Barycentrics flag so Pascal accepts those pipelines (dxil.dll reports "Flags declared=1075314704,
// actual=1079509008" on the container it emits), but GP102 has no per-vertex attribute fetch: the first draw
// reads address 0 and the device is removed. tools\aav_fix.py rewrites the calls as dx.op.loadInput and
// re-signs with Microsoft's validator. The shader already recomputes the interpolation from SV_Barycentrics,
// so the per-vertex terms become zero and the result is the hardware-interpolated value (flat until the
// interpolation-mode flip lands, but correct enough to stop the fault).
// The container carries no plain ASCII, so the proxy decides by shader id from tools\aav_ids.txt, never by
// scanning bytes. A failure leaves the original shader in place and is remembered (cache\noaav\<id>.failed).
static std::once_flag g_aavOnce;
static std::unordered_set<std::string> g_aavIds;
static bool AavWanted(const std::string& id) {
    std::call_once(g_aavOnce, [] {
        std::vector<char> t;
        if (!ReadFileBytes(g_dir + L"tools\\aav_ids.txt", t)) return;
        std::string s(t.begin(), t.end()), cur;
        for (char c : s) {
            if (c == '\n' || c == '\r' || c == ' ') {
                if (cur.size() == 32) g_aavIds.insert(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        if (cur.size() == 32) g_aavIds.insert(cur);
        Log("aav: %zu shader ids listed in tools\\aav_ids.txt", g_aavIds.size());
    });
    return g_aavIds.count(id) != 0;
}

// Lowered shader for `id`, from cache or by running tools\aav_fix.py. False = keep the original.
static bool LowerAav(const std::string& id, const std::vector<char>& ps, std::vector<char>& out) {
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    std::wstring dst = g_dir + L"cache\\noaav\\" + Widen(id) + L".dxil";
    if (ReadFileBytes(dst, out) && !out.empty()) return true;
    std::wstring bad = g_dir + L"cache\\noaav\\" + Widen(id) + L".failed";
    if (GetFileAttributesW(bad.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    CreateDirectoryW((g_dir + L"cache\\noaav").c_str(), nullptr);
    std::wstring in = g_dir + L"cache\\noaav\\" + Widen(id) + L".in.dxil";
    if (!WriteFileBytes(in, ps.data(), ps.size())) {
        if (GetFileAttributesW(in.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    }
    std::wstring tools = g_dir + L"tools\\";
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE logf = CreateFileW((g_dir + L"convert.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    // `python` in the game's environment is not guaranteed (this rig's PATH only carries one inside the agent's
    // venv), so try the system launcher first and fall back.
    bool ok = false;
    ULONGLONG t0 = GetTickCount64();
    for (const wchar_t* interp : {L"py -3", L"python"}) {
        std::wstring cmd = std::wstring(interp) + L" -I \"" + tools + L"aav_fix.py\" \"" + in + L"\" \"" + dst + L"\"";
        STARTUPINFOW si = {sizeof(si)};
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = si.hStdError = logf;
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                            nullptr, tools.c_str(), &si, &pi)) {
            LOG_N(3, "aav: could not start %ls (%lu)", interp, GetLastError());
            continue;
        }
        WaitForSingleObject(pi.hProcess, 30000);
        DWORD code = ~0u;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        ok = code == 0 && ReadFileBytes(dst, out) && !out.empty();
        Log("aav: %s %s via %ls (%llu ms)", ok ? "lowered" : "FAILED", id.c_str(), interp,
            (unsigned long long)(GetTickCount64() - t0));
        if (ok) break;
        DeleteFileW(dst.c_str());
    }
    if (logf != INVALID_HANDLE_VALUE) CloseHandle(logf);
    if (!ok) {
        DeleteFileW(dst.c_str());
        WriteFileBytes(bad, "", 0);
    }
    DeleteFileW(in.c_str());
    return ok;
}

// Precache (meshemu-conv.exe only): every mesh shader in the game's pak that runs in VS mode is converted
// ahead of time into precache\<ms>.cs10.dxil/.vs10.dxil/.meta10, which do not depend on the pixel shader, so
// BuildEmu finds pipelines the game has never created before. --lower16 on GPUs without native 16-bit ops
// also fills precache\lower16\. The exe skips the scan when the pak and the exe are unchanged (stamp.txt).
static void RunPrecache() {
    if (!HaveConvExe()) return;
    ULONGLONG t0 = GetTickCount64();
    std::wstring meshemu = g_dir.substr(0, g_dir.size() - 1);  // no trailing '\' before the quote; the exe walks up
    DWORD code = RunConvertTool(L"precache \"" + meshemu + L"\" \"" + g_dir + L"precache\"" +
                                    (g_native16.load() == 0 ? L" --lower16" : L""),
                                BELOW_NORMAL_PRIORITY_CLASS);
    if (code != ~0u)
        Log("precache finished (exit %lu, %llu ms)", code, (unsigned long long)(GetTickCount64() - t0));
}

static void RequestConvert() {
    std::lock_guard<std::mutex> lk(g_convMu);
    if (g_convRunning) {
        g_convPending = true;
        return;
    }
    g_convRunning = true;
    std::thread([] {
        static std::once_flag precache;
        std::call_once(precache, RunPrecache);
        for (;;) {
            RunConverter();
            std::lock_guard<std::mutex> lk(g_convMu);
            if (!g_convPending) {
                g_convRunning = false;
                return;
            }
            g_convPending = false;
        }
    }).detach();
}

static void DumpMeshPipeline(const StreamView& sv, const std::string& ms, const std::string& ps, const std::string& as) {
    std::wstring dump = g_dir + L"dump\\";
    auto save = [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t, const std::string& id, const wchar_t* ext) {
        if (auto bc = sv.shader(t)) WriteFileBytes(dump + Widen(id) + ext, bc->pShaderBytecode, bc->BytecodeLength);
    };
    save(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, ms, L".ms.dxil");
    save(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, ps, L".ps.dxil");
    save(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, as, L".as.dxil");
    // A precached mesh shader needs no per-pair conversion; BuildEmu writes the .pair if its pipeline fails.
    if (as == "none" && GetFileAttributesW((g_dir + L"precache\\" + Widen(ms) + L".vs10.dxil").c_str()) != INVALID_FILE_ATTRIBUTES)
        return;
    std::string pair = ms + "_" + ps + (as != "none" ? "_" + as : "") + ".pair";
    if (WriteFileBytes(dump + Widen(pair), "", 0)) RequestConvert();
}

// ---------------------------------------------------------------------------------------------
// Barycentrics GS (Pascal fix, 10 Dec 2026). LARP rewrites SV_Barycentrics to a LARPBARY input on GPUs without
// barycentrics and, for VS pipelines, adds a GS that writes it; its pixel shaders may also read per-vertex
// attributes with attributeAtVertex, which on Pascal only works behind a GS. The converted VS here leaves
// LARPBARY at 0 and the pair has no GS: wrong weights, and an SM fault at address 0 (GTX 1080 Ti, Aftermath:
// fragment @ +0x578). For a pixel shader that reads LARPBARY, the emulated pipeline gets LARP's own
// barycentrics GS (larp_shader::emit::barycentrics_emulation_gs, via tools\larp-bary-gs.exe): VS outputs in at
// their registers, the PS's inputs out at its registers, LARPBARY = (1,0,0), (0,1,0), (0,0,1) at the corners.
// Kept in cache\gs\<vs id>_<ps id>.gs12.dxil. MESHEMU_NO_BARY_GS=1 turns it off.
// ---------------------------------------------------------------------------------------------

static bool g_noBaryGs = false;
static std::mutex g_gsMu;

static bool PsReadsLarpBary(const std::vector<char>& ps) {
    static const char kName[] = "LARPBARY";
    const size_t n = sizeof(kName) - 1;
    if (ps.size() < n) return false;
    for (size_t i = 0; i + n <= ps.size(); i++)
        if (memcmp(ps.data() + i, kName, n) == 0) return true;
    return false;
}

// A DXIL signature element (ISG1/OSG1 part: u32 count, u32 offset, then 32-byte elements).
struct SigEl {
    std::string name;
    UINT index = 0, sv = 0, reg = 0;
};

static bool ParseSig(const std::vector<char>& dxil, const char fourcc[4], std::vector<SigEl>& out) {
    out.clear();
    auto u32 = [&](size_t o) -> UINT {
        UINT v = 0;
        if (o + 4 <= dxil.size()) memcpy(&v, dxil.data() + o, 4);
        return v;
    };
    if (dxil.size() < 32 || memcmp(dxil.data(), "DXBC", 4) != 0) return false;
    UINT parts = u32(28);
    for (UINT i = 0; i < parts; i++) {
        size_t po = u32(32 + 4 * i);
        if (po + 8 > dxil.size() || memcmp(dxil.data() + po, fourcc, 4) != 0) continue;
        size_t d = po + 8;  // part data
        UINT count = u32(d), first = u32(d + 4);
        for (UINT k = 0; k < count; k++) {
            size_t e = d + first + 32 * k;
            if (e + 32 > dxil.size()) return false;
            SigEl el;
            size_t no = d + u32(e + 4);
            while (no < dxil.size() && dxil[no]) el.name += (char)toupper((unsigned char)dxil[no++]);
            el.index = u32(e + 8);
            el.sv = u32(e + 12);
            el.reg = u32(e + 20);
            out.push_back(el);
        }
        return true;
    }
    return false;
}

static const SigEl* FindSig(const std::vector<SigEl>& sig, const std::string& name, UINT index) {
    for (auto& e : sig)
        if (e.index == index && e.name == name) return &e;
    return nullptr;
}

// GS inputs at the VS's output registers, and every PS input the GS gives at the PS's register.
static bool CheckGsLinks(const std::vector<char>& gs, const std::vector<char>& vs, const std::vector<char>& ps,
                         std::string& why) {
    std::vector<SigEl> vsOut, psIn, gin, gout;
    if (!ParseSig(vs, "OSG1", vsOut) || !ParseSig(ps, "ISG1", psIn) || !ParseSig(gs, "ISG1", gin) ||
        !ParseSig(gs, "OSG1", gout)) {
        why = "signatures unreadable";
        return false;
    }
    char b[200];
    for (auto& e : gin) {
        const SigEl* v = FindSig(vsOut, e.name, e.index);
        if (!v || v->reg != e.reg) {
            snprintf(b, sizeof b, "GS input %s%u at %u, VS has %d", e.name.c_str(), e.index, e.reg, v ? (int)v->reg : -1);
            why = b;
            return false;
        }
    }
    for (auto& e : psIn) {
        const SigEl* g = FindSig(gout, e.name, e.index);
        if (!g) continue;  // rasteriser values (SV_IsFrontFace, ...)
        if (g->reg != e.reg) {
            snprintf(b, sizeof b, "PS input %s%u at %u, GS gives %u", e.name.c_str(), e.index, e.reg, g->reg);
            why = b;
            return false;
        }
    }
    return true;
}

// Runs tools\larp-bary-gs.exe <vs> <ps> <out> (output to convert.log). Returns the exit code (~0u if not run).
static DWORD RunBaryGsTool(const std::wstring& vs, const std::wstring& ps, const std::wstring& out) {
    std::wstring tools = g_dir + L"tools\\";
    std::wstring exe = tools + L"larp-bary-gs.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG_N(1, "no tools\\larp-bary-gs.exe next to the proxy: pipelines whose pixel shader reads LARPBARY are skipped");
        return ~0u;
    }
    std::wstring cmd = L"\"" + exe + L"\" \"" + vs + L"\" \"" + ps + L"\" \"" + out + L"\"";
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE logf = CreateFileW((g_dir + L"convert.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = logf;
    PROCESS_INFORMATION pi = {};
    DWORD code = ~0u;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, tools.c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 30000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        Log("could not start larp-bary-gs (%lu): %ls", GetLastError(), cmd.c_str());
    }
    if (logf != INVALID_HANDLE_VALUE) CloseHandle(logf);
    return code;
}

// The bary GS for the pair (by VS id and PS id), from the cache or built now.
static bool GetBaryGs(const EmuPso* e, const std::vector<char>& vsBytes, std::vector<char>& gs) {
    std::string vsId = ShaderId(D3D12_SHADER_BYTECODE{vsBytes.data(), vsBytes.size()});
    std::string psId = ShaderId(D3D12_SHADER_BYTECODE{e->psBytes.data(), e->psBytes.size()});
    std::string key = vsId + "_" + psId;
    std::wstring dir = g_dir + L"cache\\gs\\";
    std::wstring path = dir + Widen(key) + L".gs12.dxil";
    std::lock_guard<std::mutex> lk(g_gsMu);
    static std::unordered_set<std::string> s_failed;  // GSes that could not be made: not retried
    if (s_failed.count(key)) return false;
    std::string why;
    if (ReadFileBytes(path, gs) && CheckGsLinks(gs, vsBytes, e->psBytes, why)) return true;
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring tmp = dir + L"tmp_" + std::to_wstring(GetCurrentThreadId());
    ULONGLONG t0 = GetTickCount64();
    bool ok = WriteFileBytes(tmp + L".vs", vsBytes.data(), vsBytes.size()) &&
              WriteFileBytes(tmp + L".ps", e->psBytes.data(), e->psBytes.size());
    DWORD code = ok ? RunBaryGsTool(tmp + L".vs", tmp + L".ps", tmp + L".gs") : ~0u;
    ok = code == 0 && ReadFileBytes(tmp + L".gs", gs);
    DeleteFileW((tmp + L".vs").c_str());
    DeleteFileW((tmp + L".ps").c_str());
    DeleteFileW((tmp + L".gs").c_str());
    if (!ok) {
        s_failed.insert(key);
        LOG_N(50, "bary GS for ms=%s ps=%s not made (larp-bary-gs exit %ld, see convert.log)", e->ms.c_str(),
              e->ps.c_str(), (long)code);
        return false;
    }
    if (!CheckGsLinks(gs, vsBytes, e->psBytes, why)) {
        s_failed.insert(key);
        LOG_N(50, "bary GS for ms=%s ps=%s does not link: %s", e->ms.c_str(), e->ps.c_str(), why.c_str());
        return false;
    }
    WriteFileBytes(path, gs.data(), gs.size());
    LOG_N(600, "bary GS built for ms=%s ps=%s (%s), %llu ms", e->ms.c_str(), e->ps.c_str(), key.c_str(),
          (unsigned long long)(GetTickCount64() - t0));
    return true;
}

// Build the emulation pipelines for e from the cache. Returns false (with reason) if not possible yet.
static bool BuildEmu(EmuPso* e, ID3D12Device2* dev, const char** why) {
    ULONGLONG tb0 = GetTickCount64(), tbCs = 0, tbGs = 0, tbGfx = 0;
    std::vector<char> csBytes, vsBytes, metaBytes;
    std::wstring cache = g_dir + L"cache\\";
    if (e->amplification) { *why = "amplification shader"; return false; }
    std::wstring pair = cache + Widen(e->ms + "_" + e->ps), pre = g_dir + L"precache\\" + Widen(e->ms);
    bool precached = false;
    if (!ReadFileBytes(pair + L".cs10.dxil", csBytes) || !ReadFileBytes(pair + L".vs10.dxil", vsBytes) ||
        !ReadFileBytes(pair + L".meta10", metaBytes)) {
        // No per-pair conversion (yet): the precached one for the mesh shader (.vs10 is written last).
        if (e->noPrecache || !ReadFileBytes(pre + L".vs10.dxil", vsBytes) || !ReadFileBytes(pre + L".cs10.dxil", csBytes) ||
            !ReadFileBytes(pre + L".meta10", metaBytes)) {
            *why = "not converted";
            return false;
        }
        precached = true;
    }
    // A precached conversion skips convert.py's VS/PS linkage check; if its pipeline fails, convert the pair.
    auto precacheFailed = [&] {
        if (!precached) return;
        e->noPrecache = true;
        if (WriteFileBytes(g_dir + L"dump\\" + Widen(e->ms + "_" + e->ps) + L".pair", "", 0)) RequestConvert();
    };
    RsInfo* ri = e->rs ? FindRs(e->rs) : nullptr;
    if (!ri || ri->emuUav < 0 || !ri->compute) { *why = "root signature has no emulation params"; return false; }
    unsigned mv = 0, mp = 0, rowBytes = 0, maxGroups = 0, idxRegion = 0;
    metaBytes.push_back(0);
    if (sscanf(metaBytes.data(), "%u %u %u %u %u", &mv, &mp, &rowBytes, &maxGroups, &idxRegion) != 5 || !maxGroups) {
        *why = "bad meta";
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC cd = {};
    cd.pRootSignature = ri->compute;
    cd.CS = {csBytes.data(), csBytes.size()};
    ID3D12PipelineState *cs = nullptr, *gfx = nullptr;
    static std::mutex s_badMu; static std::unordered_set<std::string> s_badPso; std::string psoKey = e->ms + ":" + e->ps;
    { std::lock_guard<std::mutex> lk(s_badMu); if (s_badPso.count(psoKey)) { *why = "graphics PSO failed before"; return false; } }
    // The cs is per converted shader, NOT per mesh shader id: one mesh shader has one .cs10 per pixel shader it is
    // paired with, and those differ in vertex layout (measured on this rig: ms 000d4ff5f161 -> cs 7ada50a3cab0 with
    // rowBytes 16 / idxRegion 115,043,328 and cs cd4b8452eb21 with rowBytes 40 / idxRegion 61,945,344). Sharing one
    // cs across layouts writes vertices where the VS does not read them: broken surfaces and out-of-bounds scratch,
    // which removes the device. Key on the cs digest, so identical conversions still dedupe and different ones never
    // collide.
    ULONGLONG tc = GetTickCount64();
    HRESULT hr = E_FAIL;
    {
        static std::mutex csMu;
        static std::unordered_map<std::string, ID3D12PipelineState*> csCache;
        std::lock_guard<std::mutex> lk(csMu);
        std::string csId = ShaderId(cd.CS);
        std::string csKey = csId + "@" + Hex16(ri->computeHash);
        auto it = csCache.find(csKey);
        if (it != csCache.end()) {
            cs = it->second;
            cs->AddRef();
            g_csDedup.fetch_add(1, std::memory_order_relaxed);
        } else {
            // Same identity as the in-memory cache: the cs digest plus the compute signature's contents (the cs
            // pipeline is built against that signature, so its layout belongs in the key too).
            std::string csBlobKey = csId + "_cs_" + Hex16(ri->computeHash);
            std::vector<char> blob;
            bool haveBlob = !g_noPsoBlob && ReadBlob(csBlobKey, true, blob);
            if (haveBlob) {
                cd.CachedPSO.pCachedBlob = blob.data();
                cd.CachedPSO.CachedBlobSizeInBytes = blob.size();
                hr = dev->CreateComputePipelineState(&cd, IID_PPV_ARGS(&cs));
            }
            if (!cs) {
                if (haveBlob) {
                    g_blobStale.fetch_add(1, std::memory_order_relaxed);
                    g_blobCsStale.fetch_add(1, std::memory_order_relaxed);
                    LOG_N(5, "cs blob for ms=%s refused %08x; compiling", e->ms.c_str(), hr);
                }
                cd.CachedPSO = {};
                hr = dev->CreateComputePipelineState(&cd, IID_PPV_ARGS(&cs));
                if (SUCCEEDED(hr) && cs && !g_noPsoBlob) WriteBlob(csBlobKey, true, cs);
            } else {
                g_blobCsHit.fetch_add(1, std::memory_order_relaxed);
            }
            if (cs) {
                cs->AddRef();  // the cache's own reference: a later failure path releases the caller's
                csCache[csKey] = cs;
            }
        }
    }
    tbCs = GetTickCount64() - tc;
    if (!cs) {
        Log("CreateComputePipelineState for ms=%s%s failed %08x", e->ms.c_str(), precached ? " (precached)" : "", hr);
        precacheFailed();
        *why = "compute PSO failed";
        return false;
    }
    // attributeAtVertex lowering for the 167 shaders that use it (see LowerAav): the pair's PS is replaced
    // before the pipeline is built, and the blob key carries _aav so the old bytes never come back from cache.
    bool psAav = false;
    if (!e->psBytes.empty() && AavWanted(e->ps)) {
        std::vector<char> fixed;
        if (LowerAav(e->ps, e->psBytes, fixed)) {
            e->psBytes = fixed;
            psAav = true;
        }
    }
    StreamBuilder b;
    b.raw(e->baseStream.data(), e->baseStream.size());
    if (!e->psBytes.empty())
        b.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE{e->psBytes.data(), e->psBytes.size()});
    b.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, D3D12_SHADER_BYTECODE{vsBytes.data(), vsBytes.size()});
    // Pascal: a pixel shader that reads LARPBARY needs the bary GS; without it the pair is not drawn at all
    // (a missing draw beats a device removal).
    std::vector<char> gsBytes;
    if (!g_noBaryGs && PsReadsLarpBary(e->psBytes)) {
        ULONGLONG tg = GetTickCount64();
        bool gsOk = GetBaryGs(e, vsBytes, gsBytes);
        tbGs = GetTickCount64() - tg;
        if (!gsOk) {
            cs->Release();
            *why = "bary GS unavailable";
            return false;
        }
        b.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS, D3D12_SHADER_BYTECODE{gsBytes.data(), gsBytes.size()});
    }
    b.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    // The blob key covers the render state (baseStream) and whether the bary GS is in the stream: one (ms, ps)
    // pair can have several state variants, and a blob only matches the stream it was compiled from.
    std::string gfxKey =
        e->ms + "_" + e->ps + "_" + StateHash(e->baseStream, e->rs, !gsBytes.empty()) + (psAav ? "_aav" : "");
    std::vector<char> gfxBlob;
    bool haveGfxBlob = !g_noPsoBlob && ReadBlob(gfxKey, false, gfxBlob);
    StreamBuilder bBlob = b;
    if (haveGfxBlob)
        bBlob.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO,
                  D3D12_CACHED_PIPELINE_STATE{gfxBlob.data(), (SIZE_T)gfxBlob.size()});
    auto createGfx = [&](StreamBuilder& sb) {
        auto d = sb.desc();
        return ORIG(t_devCreatePipelineState, dev,
                    HRESULT(STDMETHODCALLTYPE*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**))(
            dev, &d, IID_PPV_ARGS(&gfx));
    };
    ULONGLONG tf = GetTickCount64();
    hr = createGfx(bBlob);
    if (SUCCEEDED(hr)) {
        if (haveGfxBlob)
            g_blobGfxHit.fetch_add(1, std::memory_order_relaxed);
        else if (!g_noPsoBlob)
            WriteBlob(gfxKey, false, gfx);
    } else if (haveGfxBlob) {
        // A blob the driver refuses (driver update, changed state) must not pin the cache: compile, rewrite.
        g_blobStale.fetch_add(1, std::memory_order_relaxed);
        g_blobGfxStale.fetch_add(1, std::memory_order_relaxed);
        LOG_N(20, "gfx blob for ms=%s ps=%s refused %08x; compiling", e->ms.c_str(), e->ps.c_str(), hr);
        gfx = nullptr;
        hr = createGfx(b);
        if (SUCCEEDED(hr) && gfx && !g_noPsoBlob) WriteBlob(gfxKey, false, gfx);
    }
    if (FAILED(hr)) {
        // A precached conversion skips convert.py's VS/PS linkage check, so this failure is the
        // expected one; the per-pair conversion requested below is its repair. Do not lock the
        // key out first, or the late build is refused before it has had a chance to run.
        if (!precached) {
            std::lock_guard<std::mutex> lk(s_badMu);
            s_badPso.insert(psoKey);
        }
        Log("emulated graphics PSO for ms=%s ps=%s%s failed %08x", e->ms.c_str(), e->ps.c_str(),
            precached ? " (precached)" : "", hr);
        cs->Release();
        precacheFailed();
        *why = "graphics PSO failed";
        return false;
    }
    tbGfx = GetTickCount64() - tf;
    if (GetTickCount64() - tb0 >= 100)
        LOG_N(400, "slow build %llu ms (cs %llu, bary gs %llu, graphics %llu) ms=%s ps=%s%s",
              GetTickCount64() - tb0, tbCs, tbGs, tbGfx, e->ms.c_str(), e->ps.c_str(), gsBytes.empty() ? "" : " +gs");
    if (precached) LOG_N(50, "ms=%s ps=%s: precached conversion", e->ms.c_str(), e->ps.c_str());
    e->maxPrims = mp;
    e->maxGroups = maxGroups;
    e->idxRegion = idxRegion;
    // Scratch layout (ABI v10, see the cs prologue): indices at g * mp * 12, vertices at idxRegion + g * mv * rowBytes,
    // DrawIndexed arguments at kScratchCap. Batching places several draws at shifted bases, so it needs the per-group
    // sizes; a layout that does not add up is never batched.
    {
        unsigned long long ig = 12ull * mp, vg = (unsigned long long)mv * rowBytes;
        bool sane = ig && vg && ig * maxGroups <= idxRegion && idxRegion + vg * maxGroups <= (256ull << 20);
        e->idxGroupBytes = sane ? (UINT)ig : 0;
        e->vtxGroupBytes = sane ? (UINT)vg : 0;
        if (!sane) LOG_N(20, "ms=%s ps=%s: scratch layout mv=%u mp=%u row=%u groups=%u idx=%u not understood; not batched",
                         e->ms.c_str(), e->ps.c_str(), mv, mp, rowBytes, maxGroups, idxRegion);
    }
    e->emuSrv = ri->emuSrv;
    e->emuUav = ri->emuUav;
    e->emuArgs = ri->emuArgs;
    e->emuOff = ri->emuOff;
    e->computeRs = ri->compute;
    e->cs = cs;
    e->gfx = gfx;
    e->ready.store(true, std::memory_order_release);
    {
        static std::atomic<uint64_t> built{0};
        uint64_t k = built.fetch_add(1, std::memory_order_relaxed) + 1;
        if ((k & 0x7f) == 0)
            Log("pso cache: %llu pipelines built; cs blob %llu, cs dedupe %llu, gfx blob %llu, stale %llu "
                "(cs %llu gfx %llu), written %llu",
                (unsigned long long)k, (unsigned long long)g_blobCsHit.load(), (unsigned long long)g_csDedup.load(),
                (unsigned long long)g_blobGfxHit.load(), (unsigned long long)g_blobStale.load(),
                (unsigned long long)g_blobCsStale.load(), (unsigned long long)g_blobGfxStale.load(),
                (unsigned long long)g_blobWritten.load());
    }
    return true;
}

// Called at draw time for pipelines that are not ready: retry every few seconds (the background converter
// may have produced the shaders since).
// Async builds (default; MESHEMU_SYNC_BUILD=1 for the old way). Building an emulated pipeline compiles a cs and a
// graphics pipeline in the driver, 0.3-3.3 s for the big ones on a GTX 1080 Ti, and it ran inside the app's
// CreatePipelineState or its first draw: LARP logged "a draw or dispatch waited for its pipeline in play" for that
// long, a freeze on the highway. Now a pool of background threads builds; until a pipeline is ready its draws are
// skipped (brief pop-in instead of a freeze).
static bool g_syncBuild = false;
static std::mutex g_buildMu;
static std::condition_variable g_buildCv;
static std::deque<EmuPso*> g_buildQ;
static std::atomic<int> g_buildThreads{0};
static void BuildWorker();

static void QueueBuild(EmuPso* e) {
    bool expected = false;
    if (!e->building.compare_exchange_strong(expected, true)) return;  // queued or building already
    {
        std::lock_guard<std::mutex> lk(g_buildMu);
        g_buildQ.push_back(e);
    }
    if (g_buildThreads.load() == 0) {
        int want = 2;
        int zero = 0;
        if (g_buildThreads.compare_exchange_strong(zero, want))
            for (int i = 0; i < want; i++) std::thread(BuildWorker).detach();
    }
    g_buildCv.notify_one();
}

static void BuildWorker() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        EmuPso* e;
        {
            std::unique_lock<std::mutex> lk(g_buildMu);
            g_buildCv.wait(lk, [] { return !g_buildQ.empty(); });
            e = g_buildQ.front();
            g_buildQ.pop_front();
        }
        ULONGLONG t0 = GetTickCount64();
        bool ok = false;
        const char* why = "";
        ID3D12Device2* d2 = nullptr;
        if (g_emu_dev() && SUCCEEDED(g_emu_dev()->QueryInterface(IID_PPV_ARGS(&d2)))) {
            ok = BuildEmu(e, d2, &why);
            d2->Release();
        } else {
            why = "no device yet";
        }
        ULONGLONG ms = GetTickCount64() - t0;
        if (ok && ms >= 100) LOG_N(300, "async build of ms=%s ps=%s took %llu ms", e->ms.c_str(), e->ps.c_str(), ms);
        if (!ok) e->nextTry = GetTickCount64() + 3000;
        e->building = false;
    }
}

static bool TryLateBuild(EmuPso* e) {
    if (!g_syncBuild) {
        if (GetTickCount64() >= e->nextTry.load()) QueueBuild(e);
        return false;
    }
    ULONGLONG now = GetTickCount64();
    if (now < e->nextTry.load()) return false;
    bool expected = false;
    if (!e->building.compare_exchange_strong(expected, true)) return false;
    e->nextTry = now + 3000;
    bool ok = false;
    ID3D12Device2* d2 = nullptr;
    if (g_emu_dev() && SUCCEEDED(g_emu_dev()->QueryInterface(IID_PPV_ARGS(&d2)))) {
        const char* why = "";
        ok = BuildEmu(e, d2, &why);
        if (ok) Log("late-built emulation for ms=%s ps=%s", e->ms.c_str(), e->ps.c_str());
        d2->Release();
    }
    e->building = false;
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Diagnostics: pipelines the game creates that the driver rejects (e.g. shaders needing a GPU feature the
// card lacks). Logged with each shader's required-feature flags; the shaders are saved to dump\failed\.
// ---------------------------------------------------------------------------------------------

// D3D_SHADER_REQUIRES_* flags from the container's SFI0 part (0 if absent).
static UINT64 ShaderFeatureFlags(const D3D12_SHADER_BYTECODE& bc) {
    const unsigned char* p = (const unsigned char*)bc.pShaderBytecode;
    if (!p || bc.BytecodeLength < 32 || memcmp(p, "DXBC", 4) != 0) return 0;
    UINT32 parts = *(const UINT32*)(p + 28);
    for (UINT32 i = 0; i < parts && 32 + 4 * (i + 1) <= bc.BytecodeLength; i++) {
        UINT32 off = *(const UINT32*)(p + 32 + 4 * i);
        if (off + 16 > bc.BytecodeLength) continue;
        if (memcmp(p + off, "SFI0", 4) == 0) return *(const UINT64*)(p + off + 8);
    }
    return 0;
}

static void ReportFailedShader(std::string& line, const char* stage, const D3D12_SHADER_BYTECODE* bc) {
    if (!bc || !bc->pShaderBytecode || !bc->BytecodeLength) return;
    std::string id = ShaderId(*bc);
    char buf[160];
    snprintf(buf, sizeof(buf), " %s=%s(flags %llx)", stage, id.c_str(), (unsigned long long)ShaderFeatureFlags(*bc));
    line += buf;
    std::wstring dir = g_dir + L"dump\\failed\\";
    CreateDirectoryW(dir.c_str(), nullptr);
    WriteFileBytes(dir + Widen(id) + L"." + Widen(stage) + L".dxil", bc->pShaderBytecode, bc->BytecodeLength);
}

static void ReportFailedStream(const StreamView& sv, HRESULT hr) {
    static const struct { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t; const char* name; } stages[] = {
        {D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, "vs"}, {D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS, "hs"},
        {D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS, "ds"}, {D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS, "gs"},
        {D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, "ps"}, {D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS, "cs"}};
    std::string line;
    for (auto& s : stages) ReportFailedShader(line, s.name, sv.shader(s.t));
    LOG_N(300, "game pipeline creation failed %08x (stream):%s", hr, line.c_str());
}

// Copies the stream with every shader that needs native 16-bit ops replaced by its lowered version (kept alive
// in `keep`). Returns false if there was nothing to lower.
static bool LowerStream16(const StreamView& sv, StreamBuilder& b, std::vector<std::vector<char>>& keep) {
    bool any = false;
    keep.reserve(16);
    for (auto& it : sv.items) {
        switch (it.type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS: {
            auto bc = &((const SubObj<D3D12_SHADER_BYTECODE>*)it.ptr)->inner;
            if (Needs16(bc)) {
                keep.emplace_back();
                if (Lower16(*bc, keep.back())) {
                    b.add(it.type, D3D12_SHADER_BYTECODE{keep.back().data(), keep.back().size()});
                    any = true;
                    continue;
                }
            }
            break;
        }
        default: break;
        }
        b.raw(it.ptr, it.size);
    }
    return any;
}

static HRESULT STDMETHODCALLTYPE Hk_CreateGraphicsPipelineState(ID3D12Device* self, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* d,
                                                                REFIID riid, void** out) {
    auto orig = ORIG(t_devCreateGraphicsPipelineState, self, decltype(&Hk_CreateGraphicsPipelineState));
    // Proactive: Pascal ACCEPTS these pipelines and faults at draw time, so this cannot wait for FAILED.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC aav = {};
    std::vector<char> aavFixed;  // must outlive orig(): aav.PS points into it
    if (d && d->PS.pShaderBytecode && d->PS.BytecodeLength) {
        std::string id = ShaderId(d->PS);
        if (AavWanted(id)) {
            std::vector<char> src((const char*)d->PS.pShaderBytecode,
                                  (const char*)d->PS.pShaderBytecode + d->PS.BytecodeLength);
            if (LowerAav(id, src, aavFixed)) {
                aav = *d;
                aav.PS = {aavFixed.data(), aavFixed.size()};
                aav.CachedPSO = {};  // a blob of the old PS would just be rejected (or worse, accepted)
                d = &aav;
            }
        }
    }
    HRESULT hr = orig(self, d, riid, out);
    if (FAILED(hr) && d) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC nd = *d;
        std::vector<char> low[5];
        D3D12_SHADER_BYTECODE* bcs[5] = {&nd.VS, &nd.HS, &nd.DS, &nd.GS, &nd.PS};
        bool any = false;
        for (int i = 0; i < 5; i++)
            if (Needs16(bcs[i]) && Lower16(*bcs[i], low[i])) {
                *bcs[i] = {low[i].data(), low[i].size()};
                any = true;
            }
        if (any) {
            hr = orig(self, &nd, riid, out);
            LOG_N(300, "game graphics pipeline retried with 16-bit-lowered shaders -> %08x", hr);
            if (SUCCEEDED(hr)) return hr;
        }
        std::string line;
        ReportFailedShader(line, "vs", &d->VS);
        ReportFailedShader(line, "hs", &d->HS);
        ReportFailedShader(line, "ds", &d->DS);
        ReportFailedShader(line, "gs", &d->GS);
        ReportFailedShader(line, "ps", &d->PS);
        LOG_N(300, "game pipeline creation failed %08x (graphics):%s", hr, line.c_str());
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hk_CreateComputePipelineState(ID3D12Device* self, const D3D12_COMPUTE_PIPELINE_STATE_DESC* d,
                                                               REFIID riid, void** out) {
    auto orig = ORIG(t_devCreateComputePipelineState, self, decltype(&Hk_CreateComputePipelineState));
    HRESULT hr = orig(self, d, riid, out);
    if (FAILED(hr) && d) {
        std::vector<char> low;
        if (Needs16(&d->CS) && Lower16(d->CS, low)) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC nd = *d;
            nd.CS = {low.data(), low.size()};
            hr = orig(self, &nd, riid, out);
            LOG_N(300, "compute pipeline retried with a 16-bit-lowered shader -> %08x", hr);
            if (SUCCEEDED(hr)) return hr;
        }
        std::string line;
        ReportFailedShader(line, "cs", &d->CS);
        LOG_N(300, "compute pipeline creation failed %08x:%s", hr, line.c_str());
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hk_CreatePipelineState(ID3D12Device2* self, const D3D12_PIPELINE_STATE_STREAM_DESC* desc,
                                                        REFIID riid, void** out) {
    auto orig = ORIG(t_devCreatePipelineState, self, decltype(&Hk_CreatePipelineState));
    StreamView sv(desc);
    if (!sv.ok) {
        LOG_N(20, "CreatePipelineState: unknown subobject type, passing through");
        return orig(self, desc, riid, out);
    }
    auto msBc = sv.shader(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS);
    if (!msBc) {
        // A VS+PS pipeline whose pixel shader reads an attribute per vertex: swap in the lowered PS and drop any
        // cached blob (the layer's blob belongs to the unlowered shader). Pascal accepts the original and faults
        // at the first draw, so this runs before the first attempt, not as a retry.
        if (auto ps = sv.shader(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS)) {
            std::string psId = ShaderId(*ps);
            if (AavWanted(psId)) {
                std::vector<char> src((const char*)ps->pShaderBytecode,
                                      (const char*)ps->pShaderBytecode + ps->BytecodeLength), fixed;
                if (LowerAav(psId, src, fixed)) {
                    StreamBuilder aavStream;
                    for (auto& item : sv.items) {
                        if (item.type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS)
                            aavStream.add(item.type, D3D12_SHADER_BYTECODE{fixed.data(), fixed.size()});
                        else if (item.type != D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO)
                            aavStream.raw(item.ptr, item.size);
                    }
                    auto ad = aavStream.desc();
                    HRESULT ahr = orig(self, &ad, riid, out);
                    LOG_N(50, "aav: VS+PS pipeline with lowered ps=%s -> %08x", psId.c_str(), ahr);
                    if (SUCCEEDED(ahr)) return ahr;
                }
            }
        }
        HRESULT hr = orig(self, desc, riid, out);
        if (FAILED(hr)) {
            StreamBuilder b;
            std::vector<std::vector<char>> keep;
            if (LowerStream16(sv, b, keep)) {
                auto nd = b.desc();
                HRESULT hr2 = orig(self, &nd, riid, out);
                LOG_N(300, "game pipeline retried with 16-bit-lowered shaders -> %08x", hr2);
                if (SUCCEEDED(hr2)) return hr2;
            }
            ReportFailedStream(sv, hr);
        }
        return hr;
    }

    auto psBc = sv.shader(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS);
    auto asBc = sv.shader(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS);
    auto e = new EmuPso;
    e->ms = ShaderId(*msBc);
    e->ps = psBc ? ShaderId(*psBc) : "none";
    e->amplification = asBc != nullptr;
    std::string as = asBc ? ShaderId(*asBc) : "none";
    DumpMeshPipeline(sv, e->ms, e->ps, as);
    if (auto rsItem = sv.find(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE)) {
        e->rs = ((const SubObj<ID3D12RootSignature*>*)rsItem->ptr)->inner;
        if (e->rs) e->rs->AddRef();  // kept for late builds
    }
    if (psBc) e->psBytes.assign((const char*)psBc->pShaderBytecode, (const char*)psBc->pShaderBytecode + psBc->BytecodeLength);
    if (psBc && g_native16.load() == 0 && Needs16(psBc)) {
        std::vector<char> low;
        if (Lower16(*psBc, low)) e->psBytes = low;  // the emulated pipeline pairs it with our VS
    }

    // Null pipeline for the app; base stream kept for building the emulated one.
    StreamBuilder base;
    for (auto& it : sv.items) {
        switch (it.type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
            break;
        default:
            base.raw(it.ptr, it.size);
        }
    }
    e->baseStream = base.buf;
    StreamBuilder b;
    b.raw(base.buf.data(), base.buf.size());
    b.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, D3D12_SHADER_BYTECODE{kNullVs, sizeof(kNullVs)});
    b.add(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    auto nd = b.desc();
    HRESULT hr = orig(self, &nd, riid, out);

    const char* why = "";
    bool have = false;
    if (SUCCEEDED(hr) && g_syncBuild) have = BuildEmu(e, self, &why);
    else if (SUCCEEDED(hr)) why = "queued (async build)";
    LOG_N(400, "mesh PSO ms=%s ps=%s as=%s -> %s%s %08x", e->ms.c_str(), e->ps.c_str(), as.c_str(),
          have ? "emulated" : "null: ", why, hr);
    if (SUCCEEDED(hr) && out && *out) {
        ID3D12PipelineState* pso = nullptr;
        if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(IID_PPV_ARGS(&pso)))) {
            {
                std::unique_lock<std::shared_mutex> lk(g_psoMu);
                g_emuPso[pso] = e;
            }
            pso->Release();
            if (!g_syncBuild) QueueBuild(e);
        }
    } else {
        delete e;
    }
    return hr;
}

// ---------------------------------------------------------------------------------------------
// Pipeline libraries: never serve or store emulated mesh pipelines.
// ---------------------------------------------------------------------------------------------

static HRESULT STDMETHODCALLTYPE Hk_LibLoadPipeline(ID3D12PipelineLibrary1* self, LPCWSTR name,
                                                    const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID riid, void** out) {
    StreamView sv(desc);
    if (sv.ok && sv.shader(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS)) return E_INVALIDARG;  // forced cache miss
    return ORIG(t_libLoadPipeline, self, decltype(&Hk_LibLoadPipeline))(self, name, desc, riid, out);
}

static HRESULT STDMETHODCALLTYPE Hk_LibStorePipeline(ID3D12PipelineLibrary* self, LPCWSTR name, ID3D12PipelineState* pso) {
    if (FindEmu(pso)) return S_OK;
    return ORIG(t_libStorePipeline, self, decltype(&Hk_LibStorePipeline))(self, name, pso);
}

static HRESULT STDMETHODCALLTYPE Hk_CreatePipelineLibrary(ID3D12Device1* self, const void* blob, SIZE_T len, REFIID riid,
                                                          void** out) {
    HRESULT hr = ORIG(t_devCreatePipelineLibrary, self, decltype(&Hk_CreatePipelineLibrary))(self, blob, len, riid, out);
    if (SUCCEEDED(hr) && out && *out) {
        ID3D12PipelineLibrary1* lib = nullptr;
        if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(IID_PPV_ARGS(&lib)))) {
            HookSlot(t_libLoadPipeline, lib, kLibLoadPipeline, (void*)&Hk_LibLoadPipeline);
            HookSlot(t_libStorePipeline, lib, kLibStorePipeline, (void*)&Hk_LibStorePipeline);
            lib->Release();
        }
    }
    return hr;
}

// ---------------------------------------------------------------------------------------------
// Command signatures
// ---------------------------------------------------------------------------------------------

static std::shared_mutex g_sigMu;
// Mesh command signatures -> argument stride; 0 = layout we cannot emulate (skip).
static std::unordered_map<ID3D12CommandSignature*, UINT> g_meshSigs;

static HRESULT STDMETHODCALLTYPE Hk_CreateCommandSignature(ID3D12Device* self, const D3D12_COMMAND_SIGNATURE_DESC* desc,
                                                           ID3D12RootSignature* rs, REFIID riid, void** out) {
    auto orig = ORIG(t_devCreateCommandSignature, self, decltype(&Hk_CreateCommandSignature));
    HRESULT hr = orig(self, desc, rs, riid, out);
    bool mesh = false;
    for (UINT i = 0; i < desc->NumArgumentDescs; i++)
        mesh |= desc->pArgumentDescs[i].Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
    if (mesh && FAILED(hr)) {
        // Runtimes or drivers without mesh shader support may reject DISPATCH_MESH. The signature is only a
        // key for Hk_ClExecuteIndirect and never executed, so stand in a DISPATCH one with the same layout.
        std::vector<D3D12_INDIRECT_ARGUMENT_DESC> args(desc->pArgumentDescs, desc->pArgumentDescs + desc->NumArgumentDescs);
        for (auto& a : args)
            if (a.Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH) a.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        D3D12_COMMAND_SIGNATURE_DESC d2 = *desc;
        d2.pArgumentDescs = args.data();
        HRESULT hr2 = orig(self, &d2, rs, riid, out);
        LOG_N(5, "mesh command signature rejected (%08x); DISPATCH stand-in -> %08x", hr, hr2);
        hr = hr2;
    }
    if (mesh) {
        LOG_N(50, "mesh command signature: %u args, stride %u -> %08x", desc->NumArgumentDescs, desc->ByteStride, hr);
        if (SUCCEEDED(hr) && out && *out) {
            ID3D12CommandSignature* sig = nullptr;
            if (SUCCEEDED(((IUnknown*)*out)->QueryInterface(IID_PPV_ARGS(&sig)))) {
                bool simple = desc->NumArgumentDescs == 1;
                std::unique_lock<std::shared_mutex> lk(g_sigMu);
                g_meshSigs[sig] = simple ? desc->ByteStride : 0;
                sig->Release();
            }
        }
    }
    return hr;
}

// ---------------------------------------------------------------------------------------------
// Command lists
// ---------------------------------------------------------------------------------------------

struct RootArg {
    enum Kind : uint8_t { None, Table, Consts, Cbv, Srv, Uav } kind = None;
    UINT64 value = 0;            // GPU handle / GPU VA
    std::vector<UINT> consts;    // root constants
};

struct BindState {
    ID3D12RootSignature* rs = nullptr;
    std::vector<RootArg> args;
    void reset(ID3D12RootSignature* r) {
        rs = r;
        args.clear();
    }
    RootArg& at(UINT i) {
        if (args.size() <= i) args.resize(i + 1);
        return args[i];
    }
};

// MESHEMU_BATCH: a direct DispatchMesh waiting to be recorded. Its cs and draw use scratch at `base`.
struct BatchItem {
    EmuPso* e = nullptr;
    UINT snap = 0;  // the app's graphics root arguments at the call: ClState::snaps[snap]
    UINT n[3] = {}, o[3] = {};
    D3D12_GPU_VIRTUAL_ADDRESS dims = 0;  // direct: the sizes in the upload ring; indirect: the cut copy in g_emu.args
    UINT64 base = 0;
    bool indirect = false;
    D3D12_GPU_VIRTUAL_ADDRESS src = 0;   // indirect: the app's argument record
    UINT64 argsOff = 0;                  // indirect: offset of the cut copy in g_emu.args
    UINT cap = 0;                        // indirect: groups that fit at base
    bool hasStencil = false;
    UINT stencil = 0;
};

struct ClState {
    ID3D12PipelineState* pso = nullptr;
    EmuPso* emu = nullptr;  // the pso's emulation, cached at SetPipelineState (FindEmu took a shared lock per draw)
    std::vector<BatchItem> batch;
    std::vector<std::pair<UINT64, UINT64>> used;  // scratch ranges [a, b) the batch occupies
    UINT64 nextBase = 0;  // where AllocBase looks first: just past the last draw it placed
    // Snapshots of gfx for the held draws: a new one only when gfx changed since the last (gfxVer), and the slots
    // are reused between batches, so a run of draws with the same arguments costs no copies or allocations.
    std::vector<BindState> snaps;
    UINT nSnaps = 0;
    uint64_t gfxVer = 1, snapVer = 0;
    D3D12_RESOURCE_STATES argsState = D3D12_RESOURCE_STATE_COMMON;  // g_emu.args in this list
    bool hasStencil = false;
    UINT stencil = 0;
    D3D12_PRIMITIVE_TOPOLOGY topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool hasIb = false;
    D3D12_INDEX_BUFFER_VIEW ib = {};
    BindState gfx, cmp;
    // States of the emulation buffers in this command list (buffers decay to COMMON between submissions).
    D3D12_RESOURCE_STATES scratchState = D3D12_RESOURCE_STATE_COMMON;
    // T1 instrumentation: list type, the last 64 hooked calls / emulation events, per-recording counts.
    int type = -1;
    uint16_t ring[64] = {};
    uint32_t ringN = 0;
    uint32_t emuDirect = 0, emuIndirect = 0, skipped = 0, calls = 0;
    void trace(uint16_t code) { ring[ringN++ & 63] = code; calls++; }
    void reset(ID3D12PipelineState* p) {
        ringN = 0; emuDirect = emuIndirect = skipped = calls = 0;
        pso = p;
        emu = FindEmu(p);
        topo = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        hasIb = false;
        gfx.reset(nullptr);
        cmp.reset(nullptr);
        scratchState = D3D12_RESOURCE_STATE_COMMON;
        batch.clear();
        used.clear();
        nextBase = 0;
        nSnaps = 0;
        snapVer = 0;
        gfxVer++;
        argsState = D3D12_RESOURCE_STATE_COMMON;
        hasStencil = false;
    }
};

static std::shared_mutex g_clMu;
static std::unordered_map<void*, ClState*> g_cl;

static ClState* Cl(void* list) {
    thread_local void* lastList = nullptr;
    thread_local ClState* lastState = nullptr;
    if (list == lastList) return lastState;
    ClState* s;
    {
        std::shared_lock<std::shared_mutex> lk(g_clMu);
        auto it = g_cl.find(list);
        s = it == g_cl.end() ? nullptr : it->second;
    }
    if (!s) {
        std::unique_lock<std::shared_mutex> lk(g_clMu);
        auto& slot = g_cl[list];
        if (!slot) slot = new ClState;
        s = slot;
    }
    lastList = list;
    lastState = s;
    return s;
}

using List = ID3D12GraphicsCommandList6;

static HRESULT STDMETHODCALLTYPE Hk_ClReset(List* self, ID3D12CommandAllocator* alloc, ID3D12PipelineState* pso) {
    Cl(self)->reset(pso);
    Cl(self)->trace(10);
    return ORIG(t_clReset, self, decltype(&Hk_ClReset))(self, alloc, pso);
}

static void FlushIfPending(List* self, int why);
static void FlushBatch(List* self, ClState* s, int why);
static void STDMETHODCALLTYPE Hk_ClClearState(List* self, ID3D12PipelineState* pso) {
    FlushIfPending(self, 11);
    ClState* cs = Cl(self);
    cs->trace(11);
    // ClearState resets bindings, not resource states: keep what the emulation buffers are in.
    D3D12_RESOURCE_STATES ss = cs->scratchState, as = cs->argsState;
    cs->reset(pso);
    cs->scratchState = ss;
    cs->argsState = as;
    ORIG(t_clClearState, self, decltype(&Hk_ClClearState))(self, pso);
}

static void STDMETHODCALLTYPE Hk_ClSetPipelineState(List* self, ID3D12PipelineState* pso) {
    Beat();
    Cl(self)->pso = pso;
    Cl(self)->emu = FindEmu(pso);
    Cl(self)->trace(25);
    ORIG(t_clSetPipelineState, self, decltype(&Hk_ClSetPipelineState))(self, pso);
}

static void STDMETHODCALLTYPE Hk_ClSetComputeRootSignature(List* self, ID3D12RootSignature* rs) {
    // Setting the root signature that is already set keeps its arguments (D3D12): only a new one starts afresh.
    if (Cl(self)->cmp.rs != rs) Cl(self)->cmp.reset(rs);
    Cl(self)->trace(29);
    ORIG(t_clSetComputeRootSignature, self, decltype(&Hk_ClSetComputeRootSignature))(self, rs);
}

static void STDMETHODCALLTYPE Hk_ClSetGraphicsRootSignature(List* self, ID3D12RootSignature* rs) {
    if (Cl(self)->gfx.rs != rs) Cl(self)->gfx.reset(rs);
    Cl(self)->gfxVer++;
    Cl(self)->trace(30);
    ORIG(t_clSetGraphicsRootSignature, self, decltype(&Hk_ClSetGraphicsRootSignature))(self, rs);
}

// Root argument setters: slot 31..42 alternate compute/graphics.
#define ROOT_SETTER(Name, slot, isGfx, Params, Record, Call)                                       \
    static void STDMETHODCALLTYPE Name Params {                                                    \
        BindState& bs = isGfx ? Cl(self)->gfx : Cl(self)->cmp;                                     \
        if (isGfx) Cl(self)->gfxVer++;                                                             \
        Cl(self)->trace(slot);                                                                     \
        Record;                                                                                    \
        ((decltype(&Name))OrigFor(t_clSetRoot[slot - 31], self))Call;                              \
    }

#define TABLE_REC { auto& a = bs.at(i); a.kind = RootArg::Table; a.value = h.ptr; }
#define C1_REC { auto& a = bs.at(i); a.kind = RootArg::Consts; if (a.consts.size() <= off) a.consts.resize(off + 1); a.consts[off] = v; }
#define CN_REC { auto& a = bs.at(i); a.kind = RootArg::Consts; if (a.consts.size() < off + n) a.consts.resize(off + n); memcpy(a.consts.data() + off, p, n * 4); }
#define VA_REC(K) { auto& a = bs.at(i); a.kind = RootArg::K; a.value = va; }

ROOT_SETTER(Hk_CSetTable, 31, false, (List* self, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h), TABLE_REC, (self, i, h))
ROOT_SETTER(Hk_GSetTable, 32, true, (List* self, UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h), TABLE_REC, (self, i, h))
ROOT_SETTER(Hk_CSetC1, 33, false, (List* self, UINT i, UINT v, UINT off), C1_REC, (self, i, v, off))
ROOT_SETTER(Hk_GSetC1, 34, true, (List* self, UINT i, UINT v, UINT off), C1_REC, (self, i, v, off))
ROOT_SETTER(Hk_CSetCN, 35, false, (List* self, UINT i, UINT n, const void* p, UINT off), CN_REC, (self, i, n, p, off))
ROOT_SETTER(Hk_GSetCN, 36, true, (List* self, UINT i, UINT n, const void* p, UINT off), CN_REC, (self, i, n, p, off))
ROOT_SETTER(Hk_CSetCbv, 37, false, (List* self, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va), VA_REC(Cbv), (self, i, va))
ROOT_SETTER(Hk_GSetCbv, 38, true, (List* self, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va), VA_REC(Cbv), (self, i, va))
ROOT_SETTER(Hk_CSetSrv, 39, false, (List* self, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va), VA_REC(Srv), (self, i, va))
ROOT_SETTER(Hk_GSetSrv, 40, true, (List* self, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va), VA_REC(Srv), (self, i, va))
ROOT_SETTER(Hk_CSetUav, 41, false, (List* self, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va), VA_REC(Uav), (self, i, va))
ROOT_SETTER(Hk_GSetUav, 42, true, (List* self, UINT i, D3D12_GPU_VIRTUAL_ADDRESS va), VA_REC(Uav), (self, i, va))

static void STDMETHODCALLTYPE Hk_ClIASetPrimitiveTopology(List* self, D3D12_PRIMITIVE_TOPOLOGY t) {
    Cl(self)->topo = t;
    Cl(self)->trace(20);
    ORIG(t_clIASetPrimitiveTopology, self, decltype(&Hk_ClIASetPrimitiveTopology))(self, t);
}

static SlotTab t_clOMSetStencilRef;
static void STDMETHODCALLTYPE Hk_ClOMSetStencilRef(List* self, UINT ref) {
    ClState* s = Cl(self);
    s->trace(24);
    s->hasStencil = true;
    s->stencil = ref;
    ORIG(t_clOMSetStencilRef, self, decltype(&Hk_ClOMSetStencilRef))(self, ref);
}

static void STDMETHODCALLTYPE Hk_ClIASetIndexBuffer(List* self, const D3D12_INDEX_BUFFER_VIEW* v) {
    ClState* s = Cl(self);
    s->trace(43);
    s->hasIb = v != nullptr;
    if (v) s->ib = *v;
    ORIG(t_clIASetIndexBuffer, self, decltype(&Hk_ClIASetIndexBuffer))(self, v);
}

static void STDMETHODCALLTYPE Hk_ClExecuteIndirect(List* self, ID3D12CommandSignature* sig, UINT maxCount,
                                                   ID3D12Resource* args, UINT64 argsOff, ID3D12Resource* count,
                                                   UINT64 countOff);

// ---------------------------------------------------------------------------------------------
// Emulation resources (one set per process; the game has a single device)
// ---------------------------------------------------------------------------------------------

constexpr UINT64 kScratchCap = 256ull << 20;  // usable scratch (must match convert.py); groups beyond it are dropped
constexpr UINT64 kScratchTrash = 1ull << 20;  // writes of dropped groups land here
static UINT64 g_batchSpan = 192ull << 20;      // MESHEMU_BATCH: extra scratch so batched draws get bases up to this
                                               // (MESHEMU_BATCH_MB, default 192)
constexpr UINT kArgsSlots = 1 << 16;          // MESHEMU_BATCH: cut copies of indirect argument records (16 bytes each)
constexpr UINT64 kItemBudget = 8ull << 20;    // MESHEMU_BATCH: scratch bytes an indirect draw may use (caps its groups)
constexpr UINT64 kDrawArgs = kScratchCap;    // DrawIndexed arguments written by the converted CS (ABI v3)
constexpr UINT kUploadSlots = 1 << 16;         // dispatch sizes for direct DispatchMesh calls (16 bytes each); was 4096,
                                               // fewer than one frame of draws here (~7000), so sizes were overwritten
constexpr UINT kStatSlots = 1 << 15;           // draw-size samples (DrawIndexed args copied back)
constexpr UINT kProfQueries = 1 << 16;         // timestamp ring: 4 slots per emulated draw (3 used)
constexpr UINT kProfWindow = 8192;             // draws per profile report

static bool g_batch = false;  // MESHEMU_BATCH=1 (direct + indirect), 2 (direct only), 3 (indirect only); see FlushBatch
static bool g_batchDirect = true, g_batchIndirect = true;
struct EmuDev {
    std::mutex mu;
    bool tried = false, ok = false;
    ID3D12Device* dev = nullptr;
    ID3D12Resource* scratch = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS scratchVA = 0;
    ID3D12CommandSignature* dispatchSig = nullptr;     // {DISPATCH}, stride 12: the game's own arguments
    ID3D12CommandSignature* drawIndexedSig = nullptr;  // {DRAW_INDEXED}
    ID3D12Resource* upload = nullptr;                  // upload heap, persistently mapped
    UINT* uploadPtr = nullptr;
    std::atomic<UINT> uploadHead{0};
    ID3D12Resource* stats = nullptr;                   // readback heap
    const D3D12_DRAW_INDEXED_ARGUMENTS* statsPtr = nullptr;
    std::atomic<UINT> statsHead{0};
    UINT statsMaxPrims[kStatSlots] = {};
    UINT statsMaxGroups[kStatSlots] = {};
    // Profiling (meshemu\profile.txt): 3 timestamps per emulated draw: start, after cs, after draw.
    bool profile = false;
    ID3D12QueryHeap* qheap = nullptr;
    ID3D12Resource* qrb = nullptr;      // readback, 8 bytes per query
    const UINT64* qptr = nullptr;
    double ticksPerUs = 1000.0;
    std::atomic<UINT64> profDraws{0};
    // MESHEMU_BATCH: indirect argument records, cut to the draw's scratch room by clampargs.hlsl.
    ID3D12Resource* args = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS argsVA = 0;
    std::atomic<UINT> argsHead{0};
    ID3D12RootSignature* clampRs = nullptr;
    ID3D12PipelineState* clampPso = nullptr;
};
static EmuDev g_emu;
static ID3D12Device* g_emu_dev() { return g_emu.dev; }

static ID3D12Resource* MakeHeapBuffer(ID3D12Device* d, D3D12_HEAP_TYPE heap, UINT64 size, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES hp = {heap};
    D3D12_RESOURCE_DESC rd = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                              D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
    ID3D12Resource* r = nullptr;
    HRESULT hr = d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r));
    if (FAILED(hr)) Log("CreateCommittedResource(heap %d, %llu bytes) failed %08x", heap, (unsigned long long)size, hr);
    return r;
}

static ID3D12Resource* MakeBuffer(ID3D12Device* d, UINT64 size) {
    D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC rd = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                              D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ID3D12Resource* r = nullptr;
    HRESULT hr = d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&r));
    if (FAILED(hr)) Log("CreateCommittedResource(%llu MB) failed %08x", (unsigned long long)(size >> 20), hr);
    return r;
}

static bool EmuInit(List* list) {
    std::lock_guard<std::mutex> lk(g_emu.mu);
    if (g_emu.tried) return g_emu.ok;
    g_emu.tried = true;
    ID3D12Device* d = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&d)))) return false;
    g_emu.dev = d;
    g_emu.scratch = MakeBuffer(d, kScratchCap + kScratchTrash + g_batchSpan);
    g_emu.upload = MakeHeapBuffer(d, D3D12_HEAP_TYPE_UPLOAD, kUploadSlots * 16, D3D12_RESOURCE_STATE_GENERIC_READ);
    g_emu.stats = MakeHeapBuffer(d, D3D12_HEAP_TYPE_READBACK, kStatSlots * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS),
                                 D3D12_RESOURCE_STATE_COPY_DEST);
    if (!g_emu.scratch || !g_emu.upload || !g_emu.stats) return false;
    g_emu.scratch->SetName(L"meshemu scratch");
    g_emu.scratchVA = g_emu.scratch->GetGPUVirtualAddress();
    D3D12_RANGE none = {0, 0};
    g_emu.upload->Map(0, &none, (void**)&g_emu.uploadPtr);
    g_emu.stats->Map(0, nullptr, (void**)&g_emu.statsPtr);

    g_emu.profile = GetFileAttributesW((g_dir + L"profile.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (g_emu.profile) {
        D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kProfQueries, 0};
        ID3D12CommandQueue* q = nullptr;
        D3D12_COMMAND_QUEUE_DESC cqd = {D3D12_COMMAND_LIST_TYPE_DIRECT};
        UINT64 freq = 0;
        if (SUCCEEDED(d->CreateCommandQueue(&cqd, IID_PPV_ARGS(&q)))) {
            q->GetTimestampFrequency(&freq);
            q->Release();
        }
        g_emu.qrb = MakeHeapBuffer(d, D3D12_HEAP_TYPE_READBACK, kProfQueries * 8ull, D3D12_RESOURCE_STATE_COPY_DEST);
        if (freq && g_emu.qrb && SUCCEEDED(d->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_emu.qheap)))) {
            g_emu.qrb->Map(0, nullptr, (void**)&g_emu.qptr);
            g_emu.ticksPerUs = freq / 1e6;
            Log("profiling enabled (timestamp frequency %llu Hz)", (unsigned long long)freq);
        } else {
            g_emu.profile = false;
            Log("profiling requested but timestamp queries unavailable");
        }
    }

    HRESULT hr;
    D3D12_INDIRECT_ARGUMENT_DESC xa = {D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
    D3D12_COMMAND_SIGNATURE_DESC xsd = {12, 1, &xa, 0};
    if (FAILED(hr = d->CreateCommandSignature(&xsd, nullptr, IID_PPV_ARGS(&g_emu.dispatchSig)))) {
        Log("dispatch command signature failed %08x", hr);
        return false;
    }
    D3D12_INDIRECT_ARGUMENT_DESC da = {D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED};
    D3D12_COMMAND_SIGNATURE_DESC dsd = {sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), 1, &da, 0};
    if (FAILED(hr = d->CreateCommandSignature(&dsd, nullptr, IID_PPV_ARGS(&g_emu.drawIndexedSig)))) {
        Log("draw-indexed command signature failed %08x", hr);
        return false;
    }
    if (g_batch) {
        g_emu.args = MakeBuffer(d, kArgsSlots * 16ull);
        if (g_emu.args) {
            g_emu.args->SetName(L"meshemu batch args");
            g_emu.argsVA = g_emu.args->GetGPUVirtualAddress();
        }
        if (g_emu.args && SUCCEEDED(hr = d->CreateRootSignature(0, kClampArgsCs, sizeof(kClampArgsCs), IID_PPV_ARGS(&g_emu.clampRs)))) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC cd = {};
            cd.pRootSignature = g_emu.clampRs;
            cd.CS = {kClampArgsCs, sizeof(kClampArgsCs)};
            if (FAILED(hr = d->CreateComputePipelineState(&cd, IID_PPV_ARGS(&g_emu.clampPso)))) g_emu.clampPso = nullptr;
        }
        Log("batch: indirect draws %s (clamp pipeline %08x), scratch +%llu MB", g_emu.clampPso ? "batched" : "NOT batched",
            hr, (unsigned long long)(g_batchSpan >> 20));
    }
    g_emu.ok = true;
    Log("emulation resources ready: scratch %llu MB", (unsigned long long)(kScratchCap >> 20));
    return true;
}

// Original (unhooked) command list calls.
#define CL_ORIG(tab, fn) ((decltype(&fn))OrigFor(tab, self))
static inline void* ClVt(List* self, int slot) { return (*(void***)self)[slot]; }

static void Barriers(List* self, UINT n, const D3D12_RESOURCE_BARRIER* b) {
    // ResourceBarrier is not hooked, so the vtable entry is the runtime's.
    using Fn = void(STDMETHODCALLTYPE*)(List*, UINT, const D3D12_RESOURCE_BARRIER*);
    ((Fn)ClVt(self, kClResourceBarrier))(self, n, b);
}

static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
    D3D12_RESOURCE_BARRIER x = {};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
    return x;
}

static D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* r) {
    D3D12_RESOURCE_BARRIER x = {};
    x.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    x.UAV.pResource = r;
    return x;
}

static void SetPso(List* self, ID3D12PipelineState* p) { CL_ORIG(t_clSetPipelineState, Hk_ClSetPipelineState)(self, p); }

constexpr D3D12_RESOURCE_STATES kScratchRead = D3D12_RESOURCE_STATE_INDEX_BUFFER |
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT |
    D3D12_RESOURCE_STATE_COPY_SOURCE;

// Move scratch to the given state (tracked per command list); a UAV barrier when it stays UAV.
static void ToStates(List* self, ClState* s, D3D12_RESOURCE_STATES scratch) {
    D3D12_RESOURCE_BARRIER b;
    if (s->scratchState != scratch) {
        b = Transition(g_emu.scratch, s->scratchState, scratch);
        s->scratchState = scratch;
    } else if (scratch == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        b = UavBarrier(g_emu.scratch);
    } else {
        return;
    }
    Barriers(self, 1, &b);
}

// Bind graphics root arguments as compute root arguments (same root signature).
static bool SameArg(const RootArg& a, const RootArg& b);  // defined with the graphics-side diffing below

static void SetComputeArg(List* self, UINT i, const RootArg& a) {
    switch (a.kind) {
    case RootArg::Table:
        ((decltype(&Hk_CSetTable))OrigFor(t_clSetRoot[0], self))(self, i, D3D12_GPU_DESCRIPTOR_HANDLE{a.value});
        break;
    case RootArg::Consts:
        ((decltype(&Hk_CSetCN))OrigFor(t_clSetRoot[4], self))(self, i, (UINT)a.consts.size(), a.consts.data(), 0);
        break;
    case RootArg::Cbv: ((decltype(&Hk_CSetCbv))OrigFor(t_clSetRoot[6], self))(self, i, a.value); break;
    case RootArg::Srv: ((decltype(&Hk_CSetSrv))OrigFor(t_clSetRoot[8], self))(self, i, a.value); break;
    case RootArg::Uav: ((decltype(&Hk_CSetUav))OrigFor(t_clSetRoot[10], self))(self, i, a.value); break;
    default: break;
    }
}

static void BindAsCompute(List* self, ID3D12RootSignature* rs, const BindState& b) {
    CL_ORIG(t_clSetComputeRootSignature, Hk_ClSetComputeRootSignature)(self, rs);
    for (UINT i = 0; i < b.args.size(); i++) SetComputeArg(self, i, b.args[i]);
}

// Compute-side twin of ApplyGfx: set the compute signature only when it changes and each root argument only when it
// differs from the one last bound. The old path replayed all ~20 arguments on every draw, because GTA VI changes at
// least one per-object constant or CBV per draw, so the snapshot pointer differs even when the signature does not —
// which also kept the group-offset const-skip from ever being able to skip. The four emulated slots (uav, srv, args,
// offsets) are written by the draw loop itself and are never replayed from a snapshot. `offKnown` is cleared only
// when the signature is actually re-set, because a new signature starts with undefined arguments.
static void ApplyComputeFor(List* self, EmuPso* e, ID3D12RootSignature*& curRs, const BindState*& curSnap,
                           const BindState& to) {
    bool all = curRs != e->computeRs;
    if (all) CL_ORIG(t_clSetComputeRootSignature, Hk_ClSetComputeRootSignature)(self, e->computeRs);
    for (UINT i = 0; i < to.args.size(); i++) {
        if ((int)i == e->emuUav || (int)i == e->emuSrv || (int)i == e->emuArgs || (int)i == e->emuOff) continue;
        const RootArg& a = to.args[i];
        if (a.kind == RootArg::None) continue;
        if (all || !curSnap || i >= curSnap->args.size() || !SameArg(curSnap->args[i], a)) SetComputeArg(self, i, a);
    }
    curRs = e->computeRs;
    curSnap = &to;
}

static void RestoreAfterEmu(List* self, ClState* s) {
    SetPso(self, s->pso);
    if (s->hasIb) CL_ORIG(t_clIASetIndexBuffer, Hk_ClIASetIndexBuffer)(self, &s->ib);
    if (s->cmp.rs) BindAsCompute(self, s->cmp.rs, s->cmp);
    if (s->topo != D3D_PRIMITIVE_TOPOLOGY_UNDEFINED)
        CL_ORIG(t_clIASetPrimitiveTopology, Hk_ClIASetPrimitiveTopology)(self, s->topo);
}

static std::atomic<uint64_t> g_emulatedIndirect{0}, g_emulatedDirect{0};

static bool EmuReady(List* self, ClState* s, EmuPso* e) {
    if (!e || !EmuInit(self)) return false;
    if (!e->ready.load(std::memory_order_acquire) && !TryLateBuild(e)) return false;
    if (s->gfx.rs != e->rs) {
        LOG_N(20, "mesh draw with root signature %p but PSO expects %p; skipping", s->gfx.rs, e->rs);
        return false;
    }
    return true;
}

// --- GPU timestamp profiling ------------------------------------------------------------------------

static void ProfReport(UINT64 firstDraw) {
    // Draws [firstDraw, firstDraw + kProfWindow) were recorded at least kProfWindow draws ago: long done on the GPU.
    double cs = 0, draw = 0, clamp = 0;
    UINT64 lo = ~0ull, hi = 0;
    UINT n = 0;
    for (UINT64 i = firstDraw; i < firstDraw + kProfWindow; i++) {
        const UINT64* q = g_emu.qptr + (i * 4) % kProfQueries;
        if (!q[0] || q[1] < q[0] || q[2] < q[1]) continue;
        cs += double(q[1] - q[0]);
        draw += double(q[2] - q[1]);
        if (q[3] >= q[0] && q[3] <= q[1]) clamp += double(q[3] - q[0]);  // batches with indirect draws
        if (q[0] < lo) lo = q[0];
        if (q[2] > hi) hi = q[2];
        n++;
    }
    if (!n || hi <= lo) return;
    double span = double(hi - lo) / g_emu.ticksPerUs / 1000.0, csMs = cs / g_emu.ticksPerUs / 1000.0,
           drawMs = draw / g_emu.ticksPerUs / 1000.0;
    double clampMs = clamp / g_emu.ticksPerUs / 1000.0;
    Log("profile: %u %s over %.1f ms of GPU time: emulation %.1f ms (%.0f%%) = cs %.1f ms (of which arg clamp %.1f ms) + "
        "draw %.1f ms; per %s cs %.1f us, draw %.1f us",
        n, g_batch ? "batches" : "draws", span, csMs + drawMs, 100.0 * (csMs + drawMs) / span, csMs, clampMs, drawMs,
        g_batch ? "batch" : "draw", 1000.0 * csMs / n, 1000.0 * drawMs / n);
}

static UINT64 ProfBegin(List* self) {
    if (!g_emu.profile) return ~0ull;
    UINT64 d = g_emu.profDraws.fetch_add(1);
    UINT slot = (UINT)((d * 4) % kProfQueries);
    UINT64* q = (UINT64*)g_emu.qptr + slot;
    q[0] = q[1] = q[2] = q[3] = 0;  // invalid until the GPU resolves them
    using EndQueryFn = void(STDMETHODCALLTYPE*)(List*, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT);
    ((EndQueryFn)ClVt(self, kClEndQuery))(self, g_emu.qheap, D3D12_QUERY_TYPE_TIMESTAMP, slot);
    if (d % kProfWindow == 0 && d >= 2 * kProfWindow) ProfReport(d - 2 * kProfWindow);
    return slot;
}

static void ProfMark(List* self, UINT64 slot, UINT i) {
    if (slot == ~0ull) return;
    using EndQueryFn = void(STDMETHODCALLTYPE*)(List*, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT);
    ((EndQueryFn)ClVt(self, kClEndQuery))(self, g_emu.qheap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)slot + i);
    if (i == 2) {
        using ResolveFn = void(STDMETHODCALLTYPE*)(List*, ID3D12QueryHeap*, D3D12_QUERY_TYPE, UINT, UINT, ID3D12Resource*, UINT64);
        ((ResolveFn)ClVt(self, kClResolveQueryData))(self, g_emu.qheap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)slot,
                                                     g_batch ? 4 : 3, g_emu.qrb, slot * 8);
    }
}

// Copy this draw's DrawIndexed arguments (scratch must be readable) to the stats ring; logged periodically.
static void SampleDrawSize(List* self, EmuPso* e) {
    if (!g_emu.profile) return;
    UINT slot = g_emu.statsHead.fetch_add(1) % kStatSlots;
    g_emu.statsMaxPrims[slot] = e->maxPrims;
    g_emu.statsMaxGroups[slot] = e->maxGroups;
    using CopyFn = void(STDMETHODCALLTYPE*)(List*, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64);
    ((CopyFn)ClVt(self, kClCopyBufferRegion))(self, g_emu.stats, slot * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS),
                                              g_emu.scratch, kDrawArgs, sizeof(D3D12_DRAW_INDEXED_ARGUMENTS));
    if (slot != kStatSlots - 1) return;
    // Whole ring written once: summarize (entries are a frame or two stale at most).
    UINT n = 0, maxG = 0, full = 0;
    double sumG = 0, sumFrac = 0;
    for (UINT i = 0; i < kStatSlots; i++) {
        UINT mp = g_emu.statsMaxPrims[i];
        if (!mp) continue;
        UINT groups = g_emu.statsPtr[i].IndexCountPerInstance / (mp * 3);
        n++;
        sumG += groups;
        sumFrac += (double)groups / g_emu.statsMaxGroups[i];
        if (groups > maxG) maxG = groups;
        if (groups >= g_emu.statsMaxGroups[i]) full++;
    }
    if (n)
        Log("draw sizes over last %u emulated draws: avg %.0f groups, max %u, avg %.2f%% of capacity, %u hit the cap",
            n, sumG / n, maxG, 100.0 * sumFrac / n, full);
}

static bool g_skipAll = false;  // MESHEMU_SKIP=1: record no emulation at all (bisect)
// MESHEMU_WATCH_PS / MESHEMU_SKIP_PS: comma-separated pixel shader ids (ShaderId, 32 hex). A watched pair logs the
// app's graphics root arguments at each emulated draw (first 300); a skipped pair draws nothing (A/B test for a fault).
static std::string g_watchPs, g_skipPs;

static bool InList(const std::string& list, const std::string& id) {
    if (list.empty() || id.empty()) return false;
    size_t p = 0;
    while (p <= list.size()) {
        size_t c = list.find(',', p);
        if (c == std::string::npos) c = list.size();
        if (list.compare(p, c - p, id) == 0) return true;
        p = c + 1;
    }
    return false;
}

static void WatchArgs(ClState* s, EmuPso* e, const char* path, UINT64 n) {
    if (!InList(g_watchPs, e->ps)) return;
    static std::atomic<int> calls{0};
    if (calls.fetch_add(1) >= 300) return;
    RsInfo* ri = FindRs(e->rs);
    UINT np = ri ? ri->numParams : (UINT)s->gfx.args.size();
    static const char* kind[] = {"-", "T", "C", "CBV", "SRV", "UAV"};
    std::string line;
    char buf[64];
    int bad = 0;
    for (UINT i = 0; i < np; i++) {
        const RootArg* a = i < s->gfx.args.size() ? &s->gfx.args[i] : nullptr;
        if (!a || a->kind == RootArg::None) {
            snprintf(buf, sizeof buf, " %u:UNSET", i);
            bad++;
        } else if (a->kind == RootArg::Consts) {
            // The values, not just the count: a crash at address 0 in the first draw is decided by what the
            // constants hold, and the count said nothing about that.
            snprintf(buf, sizeof buf, " %u:C[%zu]=", i, a->consts.size());
            line += buf;
            for (size_t k = 0; k < a->consts.size() && k < 10; k++) {
                snprintf(buf, sizeof buf, "%08x%s", a->consts[k], k + 1 < a->consts.size() ? "," : "");
                line += buf;
            }
            bool allZero = true;
            for (UINT v : a->consts) allZero &= (v == 0);
            if (a->consts.empty() || allZero) bad++;
            continue;
        } else {
            snprintf(buf, sizeof buf, " %u:%s=%llx", i, kind[a->kind], (unsigned long long)a->value);
            if (!a->value) bad++;
        }
        line += buf;
    }
    Log("WATCH %s ms=%s ps=%s rs=%p n=%llu params=%u prims=%u groups=%u emu(uav %d srv %d args %d off %d) "
        "zero_or_unset=%d:%s", path, e->ms.c_str(), e->ps.c_str(), (void*)e->rs, (unsigned long long)n, np,
        e->maxPrims, e->maxGroups, e->emuUav, e->emuSrv, e->emuArgs, e->emuOff, bad, line.c_str());
}

// ---------------------------------------------------------------------------------------------
// MESHEMU_BATCH=1 (10 Dec 2026). Every emulated draw was cs -> barrier -> draw on one scratch buffer: on Pascal each
// switch between compute and graphics and each barrier drains the GPU, and ~7000 mesh draws a frame made the
// emulation ~55% of the GPU's time (profile: 17 us cs + 7 us draw per draw, mostly waiting). Now direct DispatchMesh
// calls are held per list, each at its own scratch base (the converted shaders address scratch relative to the root
// UAV/SRV, so a shifted base is a separate copy of the layout), and recorded together when the list does anything
// else: all their cs, one barrier, all their draws. Every command-list method that is not tracked state goes through
// a thunk (stubs.asm) that flushes first, so the order the app sees is kept.
// ---------------------------------------------------------------------------------------------

static thread_local bool tls_inFlush = false;
constexpr UINT kBatchMax = 256;
static SlotTab t_clGen[96];
static std::atomic<uint64_t> g_flushes{0}, g_batchedDraws{0}, g_flushBySlot[96];
static std::atomic<uint64_t> g_qpcFlush{0}, g_qpcRecord{0};  // CPU time in FlushBatch / holding draws (QPC ticks)
// A batch that fills up mid-loop flushes inside the recording window, so those flush ticks land in the hold
// measurement too; they are counted apart here or the host can never tell which half to attack.
static std::atomic<uint64_t> g_qpcNested{0};
// Per-call cost inside FlushBatch (MESHEMU_PROF_CALLS=1): which of the ~4 D3D12 calls per draw carries the
// 3.3 us decides whether merging them into one ExecuteIndirect is worth a shader ABI change at all.
static bool g_profCalls = false;
static std::atomic<uint64_t> g_pcUav{0}, g_pcSrv{0}, g_pcCn{0}, g_pcDispatch{0}, g_pcEi{0}, g_pcIb{0}, g_pcDraw{0},
    g_pcGfxSrv{0}, g_pcGfxCn{0};
// The calls above only account for ~1.1 us of the reported 3.5 us/draw, so the phases between them are measured too:
// the indirect arg-clamp pass (3 root sets + a dispatch per indirect draw), the barrier sets, the snapshot replay
// (ApplyGfx), the PSO switches and the restore at the end.
static std::atomic<uint64_t> g_pcClampCn{0}, g_pcClampSrv{0}, g_pcClampUav{0}, g_pcClampDispatch{0}, g_pcStates{0},
    g_pcApplyGfx{0}, g_pcRestore{0}, g_pcPso{0}, g_nApplyGfx{0}, g_nSetPso{0}, g_pcBindCs{0};

template <typename F>
static inline void Timed(std::atomic<uint64_t>& acc, F&& fn) {
    if (!g_profCalls) {
        fn();
        return;
    }
    uint64_t q = Qpc();
    fn();
    acc.fetch_add(Qpc() - q, std::memory_order_relaxed);
}
static inline uint64_t Qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)t.QuadPart;
}

static bool SameArg(const RootArg& a, const RootArg& b) {
    return a.kind == b.kind && a.value == b.value && a.consts == b.consts;
}

static void SetGfxArg(List* self, UINT i, const RootArg& a) {
    switch (a.kind) {
    case RootArg::Table:
        ((decltype(&Hk_GSetTable))OrigFor(t_clSetRoot[1], self))(self, i, D3D12_GPU_DESCRIPTOR_HANDLE{a.value});
        break;
    case RootArg::Consts:
        ((decltype(&Hk_GSetCN))OrigFor(t_clSetRoot[5], self))(self, i, (UINT)a.consts.size(), a.consts.data(), 0);
        break;
    case RootArg::Cbv: ((decltype(&Hk_GSetCbv))OrigFor(t_clSetRoot[7], self))(self, i, a.value); break;
    case RootArg::Srv: ((decltype(&Hk_GSetSrv))OrigFor(t_clSetRoot[9], self))(self, i, a.value); break;
    case RootArg::Uav: ((decltype(&Hk_GSetUav))OrigFor(t_clSetRoot[11], self))(self, i, a.value); break;
    default: break;
    }
}

// Binds `to` on the graphics root; `from` is what is bound now (nullptr: unknown, set everything).
static void ApplyGfx(List* self, const BindState* from, const BindState& to) {
    if (!to.rs) return;
    bool all = !from || from->rs != to.rs;
    if (all) CL_ORIG(t_clSetGraphicsRootSignature, Hk_ClSetGraphicsRootSignature)(self, to.rs);
    for (UINT i = 0; i < to.args.size(); i++) {
        const RootArg& a = to.args[i];
        if (a.kind == RootArg::None) continue;
        if (all || i >= from->args.size() || !SameArg(from->args[i], a)) SetGfxArg(self, i, a);
    }
}

// The snapshot of the app's graphics arguments for a draw being held (shared with the previous draw if unchanged).
static UINT TakeSnap(ClState* s) {
    if (s->nSnaps && s->snapVer == s->gfxVer) return s->nSnaps - 1;
    if (s->snaps.size() <= s->nSnaps) s->snaps.emplace_back();
    BindState& d = s->snaps[s->nSnaps];
    d.rs = s->gfx.rs;
    d.args.resize(s->gfx.args.size());
    for (size_t i = 0; i < s->gfx.args.size(); i++) {  // element-wise: keeps the consts vectors' capacity
        d.args[i].kind = s->gfx.args[i].kind;
        d.args[i].value = s->gfx.args[i].value;
        d.args[i].consts.assign(s->gfx.args[i].consts.begin(), s->gfx.args[i].consts.end());
    }
    s->snapVer = s->gfxVer;
    return s->nSnaps++;
}

static bool Overlaps(const ClState* s, UINT64 a, UINT64 len) {
    for (auto& r : s->used)
        if (a < r.second && r.first < a + len) return true;
    return false;
}

// A scratch base for `groups` groups of e that collides with nothing already in the batch (index range, vertex range,
// DrawIndexed arguments). Fails when the batch has no room left below g_batchSpan.
static bool AllocBase(ClState* s, const EmuPso* e, UINT64 groups, UINT64& out) {
    const UINT64 seg[3][2] = {{0, groups * e->idxGroupBytes},
                              {e->idxRegion, groups * e->vtxGroupBytes},
                              {kDrawArgs, 32}};
    // Start just past the previous draw, stepping by this draw's largest range: draws of one program then never
    // collide, and the overlap check below (against every range in the batch) rarely moves b.
    UINT64 step = (std::max)((std::max)(seg[0][1], seg[1][1]), (UINT64)32);
    step = (step + 255) & ~255ull;
    UINT64 b = s->nextBase;
    for (int guard = 0; guard < 4096; guard++) {
        bool moved = false;
        for (auto& sg : seg) {
            if (!sg[1]) continue;
            for (auto& r : s->used) {
                UINT64 a = b + sg[0];
                if (a < r.second && r.first < a + sg[1]) {
                    UINT64 nb = r.second > sg[0] ? r.second - sg[0] : 0;
                    nb = (nb + 255) & ~255ull;
                    if (nb <= b) nb = b + 256;
                    b = nb;
                    moved = true;
                    break;
                }
            }
            if (moved) break;
        }
        if (b > g_batchSpan) return false;
        if (!moved) {
            for (auto& sg : seg)
                if (sg[1]) s->used.push_back({b + sg[0], b + sg[0] + sg[1]});
            out = b;
            s->nextBase = b + step;
            return true;
        }
    }
    return false;
}

// Records the held draws: every cs, one barrier, every draw; then the app's state as it was.
static void FlushBatch(List* self, ClState* s, int why) {
    if (s->batch.empty()) return;
    bool outer = tls_inFlush;
    tls_inFlush = true;
    uint64_t qpc0 = Qpc();
    g_flushes.fetch_add(1, std::memory_order_relaxed);
    g_batchedDraws.fetch_add(s->batch.size(), std::memory_order_relaxed);
    if (why >= 0 && why < 96) g_flushBySlot[why].fetch_add(1, std::memory_order_relaxed);
    using DispatchFn = void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT);
    using DrawIdxFn = void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT, INT, UINT);

    auto ei = ORIG(t_clExecuteIndirect, self, decltype(&Hk_ClExecuteIndirect));
    constexpr D3D12_RESOURCE_STATES kArgsRead =
        D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    UINT64 prof = ProfBegin(self);
    bool anyIndirect = false;
    for (auto& it : s->batch) anyIndirect |= it.indirect;
    if (!anyIndirect) ProfMark(self, prof, 3);  // no clamp phase: its timestamp = the start
    if (anyIndirect) {
        // Cut copies of the app's argument records: one tiny dispatch each, no barriers between them.
        if (s->argsState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            D3D12_RESOURCE_BARRIER b = Transition(g_emu.args, s->argsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            Barriers(self, 1, &b);
            s->argsState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        SetPso(self, g_emu.clampPso);
        CL_ORIG(t_clSetComputeRootSignature, Hk_ClSetComputeRootSignature)(self, g_emu.clampRs);
        auto clCn = (decltype(&Hk_CSetC1))OrigFor(t_clSetRoot[2], self);
        auto clSrv = (decltype(&Hk_CSetSrv))OrigFor(t_clSetRoot[8], self);
        auto clUav = (decltype(&Hk_CSetUav))OrigFor(t_clSetRoot[10], self);
        auto clDispatch = (DispatchFn)ClVt(self, kClDispatch);
        for (auto& it : s->batch) {
            if (!it.indirect) continue;
            Timed(g_pcClampCn, [&] { clCn(self, 0, it.cap, 0); });
            Timed(g_pcClampSrv, [&] { clSrv(self, 1, it.src); });
            Timed(g_pcClampUav, [&] { clUav(self, 2, g_emu.argsVA + it.argsOff); });
            Timed(g_pcClampDispatch, [&] { clDispatch(self, 1, 1, 1); });
        }
        D3D12_RESOURCE_BARRIER b = Transition(g_emu.args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kArgsRead);
        Barriers(self, 1, &b);
        s->argsState = kArgsRead;
        ProfMark(self, prof, 3);
    }
    Timed(g_pcStates, [&] { ToStates(self, s, D3D12_RESOURCE_STATE_UNORDERED_ACCESS); });
    ID3D12PipelineState* curCs = nullptr;
    // Bind a compute root signature only when it or its snapshot changes (the graphics loop below has always
    // skipped ApplyGfx the same way). Re-setting the same signature keeps its arguments, so the per-draw UAV /
    // SRV / constants written every iteration stay valid; re-binding cost ~20 calls per draw otherwise.
    ID3D12RootSignature* curCsRs = nullptr;
    const BindState* curCsSnap = nullptr;
    // The group-offset constants are (0,0,0) for every draw that is not split into chunks, which is most of them.
    // The root argument keeps its value, so a repeat of the same triple needs no call at all; a rebind of the
    // compute signature can overwrite it, so `offKnown` drops on every rebind.
    bool offKnown = false;
    UINT lastOff[3] = {~0u, ~0u, ~0u};
    // The originals are looked up once per flush: OrigFor is an atomic load plus, on a mixed vtable, a shared lock,
    // and it was being redone for every root argument of every draw.
    auto csUav = (decltype(&Hk_CSetUav))OrigFor(t_clSetRoot[10], self);
    auto csSrv = (decltype(&Hk_CSetSrv))OrigFor(t_clSetRoot[8], self);
    auto csCn = (decltype(&Hk_CSetCN))OrigFor(t_clSetRoot[4], self);
    for (auto& it : s->batch) {
        EmuPso* e = it.e;
        if (e->cs != curCs) {
            Timed(g_pcPso, [&] { SetPso(self, curCs = e->cs); });
            g_nSetPso.fetch_add(1, std::memory_order_relaxed);
        }
        const BindState& cs = s->snaps[it.snap];
        bool rsChanged = curCsRs != e->computeRs;
        if (rsChanged || &cs != curCsSnap) {
            Timed(g_pcBindCs, [&] { ApplyComputeFor(self, e, curCsRs, curCsSnap, cs); });
            if (rsChanged) offKnown = false;
        }
        Timed(g_pcUav, [&] { csUav(self, e->emuUav, g_emu.scratchVA + it.base); });
        Timed(g_pcSrv, [&] { csSrv(self, e->emuArgs, it.dims); });
        if (!offKnown || lastOff[0] != it.o[0] || lastOff[1] != it.o[1] || lastOff[2] != it.o[2]) {
            Timed(g_pcCn, [&] { csCn(self, e->emuOff, kEmuOffDwords, it.o, 0); });
            lastOff[0] = it.o[0];
            lastOff[1] = it.o[1];
            lastOff[2] = it.o[2];
            offKnown = true;
        }
        if (it.indirect)
            Timed(g_pcEi, [&] { ei(self, g_emu.dispatchSig, 1, g_emu.args, it.argsOff, nullptr, 0); });
        else
            Timed(g_pcDispatch, [&] { ((DispatchFn)ClVt(self, kClDispatch))(self, it.n[0], it.n[1], it.n[2]); });
    }
    ProfMark(self, prof, 1);

    Timed(g_pcStates, [&] { ToStates(self, s, kScratchRead); });
    CL_ORIG(t_clIASetPrimitiveTopology, Hk_ClIASetPrimitiveTopology)(self, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const BindState* bound = &s->gfx;
    ID3D12PipelineState* curGfx = nullptr;
    using StencilFn = void(STDMETHODCALLTYPE*)(List*, UINT);
    bool stencilKnown = s->hasStencil;
    UINT stencilNow = s->stencil;
    auto stencilFn = (StencilFn)OrigFor(t_clOMSetStencilRef, self);
    auto ibFn = (decltype(&Hk_ClIASetIndexBuffer))OrigFor(t_clIASetIndexBuffer, self);
    auto gSrv = (decltype(&Hk_GSetSrv))OrigFor(t_clSetRoot[9], self);
    auto gCn = (decltype(&Hk_GSetCN))OrigFor(t_clSetRoot[5], self);
    // Same const-skip as the compute loop, on the graphics slot: the offsets stay (0,0,0) for a run of draws, and
    // an ApplyGfx or a PSO rebind can overwrite the argument, so the memo drops whenever either happens.
    bool gOffKnown = false;
    UINT gLastOff[3] = {~0u, ~0u, ~0u};
    for (auto& it : s->batch) {
        EmuPso* e = it.e;
        const BindState& g = s->snaps[it.snap];
        if (&g != bound) {
            Timed(g_pcApplyGfx, [&] { ApplyGfx(self, bound, g); });
            g_nApplyGfx.fetch_add(1, std::memory_order_relaxed);
            gOffKnown = false;
        }
        bound = &g;
        if (it.hasStencil && (!stencilKnown || stencilNow != it.stencil)) {
            stencilFn(self, it.stencil);
            stencilKnown = true;
            stencilNow = it.stencil;
        }
        if (e->gfx != curGfx) {
            Timed(g_pcPso, [&] { SetPso(self, curGfx = e->gfx); });
            g_nSetPso.fetch_add(1, std::memory_order_relaxed);
            gOffKnown = false;
        }
        D3D12_GPU_VIRTUAL_ADDRESS va = g_emu.scratchVA + it.base;
        D3D12_INDEX_BUFFER_VIEW ibv = {va, e->idxRegion, DXGI_FORMAT_R32_UINT};
        Timed(g_pcIb, [&] { ibFn(self, &ibv); });
        Timed(g_pcGfxSrv, [&] { gSrv(self, e->emuSrv, va); });
        Timed(g_pcGfxSrv, [&] { gSrv(self, e->emuArgs, it.dims); });
        if (!gOffKnown || gLastOff[0] != it.o[0] || gLastOff[1] != it.o[1] || gLastOff[2] != it.o[2]) {
            Timed(g_pcGfxCn, [&] { gCn(self, e->emuOff, kEmuOffDwords, it.o, 0); });
            gLastOff[0] = it.o[0];
            gLastOff[1] = it.o[1];
            gLastOff[2] = it.o[2];
            gOffKnown = true;
        }
        if (it.indirect) {
            // The cs wrote the DrawIndexed arguments at base + kDrawArgs; the cut record is the count (x == 0: none).
            Timed(g_pcEi, [&] { ei(self, g_emu.drawIndexedSig, 1, g_emu.scratch, it.base + kDrawArgs, g_emu.args, it.argsOff); });
        } else {
            UINT draw = it.n[0] * it.n[1] * it.n[2] * e->maxPrims * 3;
            Timed(g_pcDraw, [&] { ((DrawIdxFn)ClVt(self, kClDrawIndexedInstanced))(self, draw, 1, 0, 0, 0); });
        }
    }
    ProfMark(self, prof, 2);
    Timed(g_pcApplyGfx, [&] { ApplyGfx(self, bound, s->gfx); });
    g_nApplyGfx.fetch_add(1, std::memory_order_relaxed);
    if (s->hasStencil && (!stencilKnown || stencilNow != s->stencil)) ((StencilFn)OrigFor(t_clOMSetStencilRef, self))(self, s->stencil);
    Timed(g_pcRestore, [&] { RestoreAfterEmu(self, s); });
    s->batch.clear();
    s->used.clear();
    s->nextBase = 0;
    s->nSnaps = 0;
    s->snapVer = 0;

    g_qpcFlush.fetch_add(Qpc() - qpc0, std::memory_order_relaxed);
    uint64_t f = g_flushes.load(std::memory_order_relaxed);
    if ((f & 0x3fff) == 0) {
        std::vector<std::pair<uint64_t, int>> top;
        for (int i = 0; i < 96; i++)
            if (uint64_t c = g_flushBySlot[i].load(std::memory_order_relaxed)) top.push_back({c, i});
        std::sort(top.rbegin(), top.rend());
        std::string t;
        for (size_t i = 0; i < top.size() && i < 8; i++) t += " " + std::to_string(top[i].second) + ":" + std::to_string(top[i].first);
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        double us = 1e6 / double(fq.QuadPart), nd = double(g_batchedDraws.load());
        Log("batch: %llu flushes, %llu draws, avg %.2f draws/flush; cpu per draw: hold %.2f us, flush %.2f us; "
            "flushed by slot (slot:count)%s", (unsigned long long)f, (unsigned long long)g_batchedDraws.load(),
            nd / f, (g_qpcRecord.load() - g_qpcNested.load()) * us / nd, g_qpcFlush.load() * us / nd, t.c_str());
        if (g_profCalls)
            Log("calls us/draw: uav %.2f srv %.2f cn %.2f dispatch %.2f ei %.2f ib %.2f gfxSrv %.2f gfxCn %.2f draw %.2f",
                g_pcUav.load() * us / nd, g_pcSrv.load() * us / nd, g_pcCn.load() * us / nd,
                g_pcDispatch.load() * us / nd, g_pcEi.load() * us / nd, g_pcIb.load() * us / nd,
                g_pcGfxSrv.load() * us / nd, g_pcGfxCn.load() * us / nd, g_pcDraw.load() * us / nd);
        if (g_profCalls)
            Log("phases us/draw: clamp cn %.2f srv %.2f uav %.2f dispatch %.2f | states %.2f applyGfx %.2f (%.2f/flush) "
                "restore %.2f pso %.2f (%.2f/flush) bindCs %.2f",
                g_pcClampCn.load() * us / nd, g_pcClampSrv.load() * us / nd, g_pcClampUav.load() * us / nd,
                g_pcClampDispatch.load() * us / nd, g_pcStates.load() * us / nd, g_pcApplyGfx.load() * us / nd,
                double(g_nApplyGfx.load()) / f, g_pcRestore.load() * us / nd, g_pcPso.load() * us / nd,
                double(g_nSetPso.load()) / f, g_pcBindCs.load() * us / nd);
    }
    tls_inFlush = outer;
}

static void FlushIfPending(List* self, int why) {
    if (!g_batch || tls_inFlush) return;
    ClState* s = Cl(self);
    if (!s->batch.empty()) FlushBatch(self, s, why);
}

// Called by every thunk before the original method runs.
extern "C" void* ThunkPre(void* self, int slot) {
    Beat();
    if (!tls_inFlush) {
        ClState* s = Cl(self);
        if (!s->batch.empty()) FlushBatch((List*)self, s, slot);
    }
    return OrigFor(t_clGen[slot], self);
}
extern "C" void* thunk_tbl[96];

static void STDMETHODCALLTYPE Hk_ClDispatchMesh(List* self, UINT x, UINT y, UINT z) {
    Beat();
    ClState* s = Cl(self);
    s->trace(79);
    EmuPso* e = s->emu;
    if (g_skipAll || !EmuReady(self, s, e)) {
        s->skipped++;
        s->trace(203);
        if ((g_skippedDispatchMesh.fetch_add(1) & 0xffff) == 0)
            Log("DispatchMesh skipped (%s pipeline), total %llu", e ? "null" : "unknown",
                (unsigned long long)g_skippedDispatchMesh.load());
        return;
    }
    if (InList(g_skipPs, e->ps)) {
        s->skipped++;
        LOG_N(20, "SKIP_PS DispatchMesh ms=%s ps=%s", e->ms.c_str(), e->ps.c_str());
        return;
    }
    WatchArgs(s, e, "direct", (UINT64)x * y * z);
    UINT64 groups = (UINT64)x * y * z;
    if (!groups) return;
    g_emulatedDirect.fetch_add(1);
    s->emuDirect++;
    s->trace(200);

    // A dispatch larger than scratch holds (maxGroups) is split into chunks of whole xy slices, x rows or x
    // runs, each its own cs + draw with chunk-local group ids; the group offset constants (ABI v10) give the
    // game's code its original SV_GroupID.
    UINT64 mg = e->maxGroups;
    UINT cx = x, cy = y, cz = z;
    if (groups > mg) {
        if ((UINT64)x * y <= mg) cz = (UINT)(mg / ((UINT64)x * y));
        else if (x <= mg) cy = (UINT)(mg / x), cz = 1;
        else cx = (UINT)mg, cy = cz = 1;
        LOG_N(50, "DispatchMesh %ux%ux%u exceeds scratch (%u groups): split into %llu chunks of %ux%ux%u", x, y, z,
              e->maxGroups, (unsigned long long)((x + cx - 1) / cx) * ((y + cy - 1) / cy) * ((z + cz - 1) / cz),
              cx, cy, cz);
    }
    if (g_batch && g_batchDirect && e->vtxGroupBytes) {
        uint64_t q0 = Qpc();
        for (UINT oz = 0; oz < z; oz += cz)
            for (UINT oy = 0; oy < y; oy += cy)
                for (UINT ox = 0; ox < x; ox += cx) {
                    BatchItem it;
                    it.e = e;
                    it.n[0] = (std::min)(cx, x - ox);
                    it.n[1] = (std::min)(cy, y - oy);
                    it.n[2] = (std::min)(cz, z - oz);
                    it.o[0] = ox;
                    it.o[1] = oy;
                    it.o[2] = oz;
                    UINT64 g = (UINT64)it.n[0] * it.n[1] * it.n[2];
                    if (s->batch.size() >= kBatchMax || !AllocBase(s, e, g, it.base)) {
                        {
                            uint64_t qf = Qpc();
                            FlushBatch(self, s, 200);
                            g_qpcNested.fetch_add(Qpc() - qf, std::memory_order_relaxed);
                        }
                        if (!AllocBase(s, e, g, it.base)) it.base = 0;  // alone in the batch: base 0 always fits
                    }
                    UINT slot = g_emu.uploadHead.fetch_add(1) % kUploadSlots;
                    UINT* dims = g_emu.uploadPtr + slot * 4;
                    dims[0] = it.n[0];
                    dims[1] = it.n[1];
                    dims[2] = it.n[2];
                    it.dims = g_emu.upload->GetGPUVirtualAddress() + slot * 16;
                    it.snap = TakeSnap(s);
                    it.hasStencil = s->hasStencil;
                    it.stencil = s->stencil;
                    s->batch.push_back(std::move(it));
                }
        g_qpcRecord.fetch_add(Qpc() - q0, std::memory_order_relaxed);
        return;
    }
    FlushIfPending(self, 201);
    using DispatchFn = void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT);
    using DrawIdxFn = void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT, INT, UINT);
    for (UINT oz = 0; oz < z; oz += cz)
        for (UINT oy = 0; oy < y; oy += cy)
            for (UINT ox = 0; ox < x; ox += cx) {
                UINT n[3] = {(std::min)(cx, x - ox), (std::min)(cy, y - oy), (std::min)(cz, z - oz)};
                UINT o[3] = {ox, oy, oz};
                UINT slot = g_emu.uploadHead.fetch_add(1) % kUploadSlots;
                UINT* dims = g_emu.uploadPtr + slot * 4;
                dims[0] = n[0];
                dims[1] = n[1];
                dims[2] = n[2];
                D3D12_GPU_VIRTUAL_ADDRESS dimsVA = g_emu.upload->GetGPUVirtualAddress() + slot * 16;

                UINT64 prof = ProfBegin(self);
                ToStates(self, s, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                SetPso(self, e->cs);
                BindAsCompute(self, e->computeRs, s->gfx);
                ((decltype(&Hk_CSetUav))OrigFor(t_clSetRoot[10], self))(self, e->emuUav, g_emu.scratchVA);
                ((decltype(&Hk_CSetSrv))OrigFor(t_clSetRoot[8], self))(self, e->emuArgs, dimsVA);
                ((decltype(&Hk_CSetCN))OrigFor(t_clSetRoot[4], self))(self, e->emuOff, kEmuOffDwords, o, 0);
                ((DispatchFn)ClVt(self, kClDispatch))(self, n[0], n[1], n[2]);
                ProfMark(self, prof, 1);

                ToStates(self, s, kScratchRead);
                SetPso(self, e->gfx);
                CL_ORIG(t_clIASetPrimitiveTopology, Hk_ClIASetPrimitiveTopology)(self, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                D3D12_INDEX_BUFFER_VIEW ibv = {g_emu.scratchVA, e->idxRegion, DXGI_FORMAT_R32_UINT};
                CL_ORIG(t_clIASetIndexBuffer, Hk_ClIASetIndexBuffer)(self, &ibv);
                ((decltype(&Hk_GSetSrv))OrigFor(t_clSetRoot[9], self))(self, e->emuSrv, g_emu.scratchVA);
                // ABI v7: a mesh shader run as the VS reads the dispatch size to split SV_VertexID into group
                // coordinates (chunk-local; v10 adds the offset).
                ((decltype(&Hk_GSetSrv))OrigFor(t_clSetRoot[9], self))(self, e->emuArgs, dimsVA);
                ((decltype(&Hk_GSetCN))OrigFor(t_clSetRoot[5], self))(self, e->emuOff, kEmuOffDwords, o, 0);
                UINT draw = n[0] * n[1] * n[2] * e->maxPrims * 3;
                ((DrawIdxFn)ClVt(self, kClDrawIndexedInstanced))(self, draw, 1, 0, 0, 0);
                ProfMark(self, prof, 2);
            }
    RestoreAfterEmu(self, s);
    s->trace(201);
}

// ExecuteIndirect(DISPATCH_MESH) without a count buffer: each command is
//   [scratch -> UAV]  cs via ExecuteIndirect({DISPATCH}) on the game's own argument record
//   [scratch -> read] ExecuteIndirect(DRAW_INDEXED) from the arguments the cs wrote; the game's record is the
//                     count buffer, so a command with x == 0 (no groups, nothing written) draws nothing.
// The group count is only known on the GPU, so unlike direct draws these are not split: groups beyond
// maxGroups are still dropped (their writes land in scratch's trash range).
static const UINT kNoOffset[kEmuOffDwords] = {};
static void EmulateIndirect(List* self, ClState* s, EmuPso* e, UINT argStride, UINT maxCount, ID3D12Resource* args,
                            UINT64 argsOff) {
    auto ei = ORIG(t_clExecuteIndirect, self, decltype(&Hk_ClExecuteIndirect));
    D3D12_GPU_VIRTUAL_ADDRESS argsVA = args->GetGPUVirtualAddress() + argsOff;
    if (g_batch && g_batchIndirect && g_emu.clampPso && e->vtxGroupBytes) {
        // Held like direct draws; the group count is only on the GPU, so each gets room for `cap` groups and a cut
        // copy of its record (clampargs.hlsl) drives both its cs and its draw.
        uint64_t q0 = Qpc();
        UINT64 per = (UINT64)e->idxGroupBytes + e->vtxGroupBytes;
        UINT cap = (UINT)(std::min)((UINT64)e->maxGroups, (std::max)((UINT64)64, kItemBudget / per));
        for (UINT k = 0; k < maxCount; k++) {
            g_emulatedIndirect.fetch_add(1);
            BatchItem it;
            it.e = e;
            it.indirect = true;
            it.cap = cap;
            it.src = argsVA + (UINT64)k * argStride;
            if (s->batch.size() >= kBatchMax || !AllocBase(s, e, cap, it.base)) {
                {
                    uint64_t qf = Qpc();
                    FlushBatch(self, s, 202);
                    g_qpcNested.fetch_add(Qpc() - qf, std::memory_order_relaxed);
                }
                if (!AllocBase(s, e, cap, it.base)) it.base = 0;
            }
            it.argsOff = (UINT64)(g_emu.argsHead.fetch_add(1) % kArgsSlots) * 16;
            it.dims = g_emu.argsVA + it.argsOff;
            it.snap = TakeSnap(s);
            it.hasStencil = s->hasStencil;
            it.stencil = s->stencil;
            s->batch.push_back(std::move(it));
        }
        g_qpcRecord.fetch_add(Qpc() - q0, std::memory_order_relaxed);
        return;
    }
    FlushIfPending(self, 59);
    for (UINT k = 0; k < maxCount; k++) {
        g_emulatedIndirect.fetch_add(1);
        UINT64 off = argsOff + (UINT64)k * argStride;
        UINT64 prof = ProfBegin(self);
        ToStates(self, s, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        SetPso(self, e->cs);
        BindAsCompute(self, e->computeRs, s->gfx);
        ((decltype(&Hk_CSetUav))OrigFor(t_clSetRoot[10], self))(self, e->emuUav, g_emu.scratchVA);
        ((decltype(&Hk_CSetSrv))OrigFor(t_clSetRoot[8], self))(self, e->emuArgs, argsVA + (UINT64)k * argStride);
        ((decltype(&Hk_CSetCN))OrigFor(t_clSetRoot[4], self))(self, e->emuOff, kEmuOffDwords, kNoOffset, 0);
        ei(self, g_emu.dispatchSig, 1, args, off, nullptr, 0);
        ProfMark(self, prof, 1);

        ToStates(self, s, kScratchRead);
        SampleDrawSize(self, e);
        SetPso(self, e->gfx);
        CL_ORIG(t_clIASetPrimitiveTopology, Hk_ClIASetPrimitiveTopology)(self, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D12_INDEX_BUFFER_VIEW ibv = {g_emu.scratchVA, e->idxRegion, DXGI_FORMAT_R32_UINT};
        CL_ORIG(t_clIASetIndexBuffer, Hk_ClIASetIndexBuffer)(self, &ibv);
        ((decltype(&Hk_GSetSrv))OrigFor(t_clSetRoot[9], self))(self, e->emuSrv, g_emu.scratchVA);
        ((decltype(&Hk_GSetSrv))OrigFor(t_clSetRoot[9], self))(self, e->emuArgs, argsVA + (UINT64)k * argStride);
        ((decltype(&Hk_GSetCN))OrigFor(t_clSetRoot[5], self))(self, e->emuOff, kEmuOffDwords, kNoOffset, 0);
        ei(self, g_emu.drawIndexedSig, 1, g_emu.scratch, kDrawArgs, args, off);
        ProfMark(self, prof, 2);
    }
    RestoreAfterEmu(self, s);
}

static void STDMETHODCALLTYPE Hk_ClExecuteIndirect(List* self, ID3D12CommandSignature* sig, UINT maxCount,
                                                   ID3D12Resource* args, UINT64 argsOff, ID3D12Resource* count,
                                                   UINT64 countOff) {
    bool mesh = false;
    UINT stride = 0;
    {
        std::shared_lock<std::shared_mutex> lk(g_sigMu);
        auto it = g_meshSigs.find(sig);
        if (it != g_meshSigs.end()) {
            mesh = true;
            stride = it->second;
        }
    }
    Cl(self)->trace(mesh ? 202 : 59);
    if (!mesh) {
        FlushIfPending(self, 59);
        ORIG(t_clExecuteIndirect, self, decltype(&Hk_ClExecuteIndirect))(self, sig, maxCount, args, argsOff, count, countOff);
        return;
    }
    ClState* s = Cl(self);
    Beat();
    EmuPso* e = s->emu;
    if (count) LOG_N(10, "ExecuteIndirect(DispatchMesh) with a count buffer is not supported; skipped");
    if (!g_skipAll && stride && maxCount && maxCount <= 64 && !count && EmuReady(self, s, e)) {
        if (InList(g_skipPs, e->ps)) {
            s->skipped++;
            LOG_N(20, "SKIP_PS ExecuteIndirect ms=%s ps=%s", e->ms.c_str(), e->ps.c_str());
            return;
        }
        WatchArgs(s, e, "indirect", maxCount);
        s->emuIndirect++;
        LOG_N(30, "ExecuteIndirect(DispatchMesh) emulated: ms=%s maxCount=%u", e->ms.c_str(), maxCount);
        EmulateIndirect(self, s, e, stride, maxCount, args, argsOff);
        if ((g_emulatedIndirect.load() & 0x3fff) == 0)
            Log("emulated ExecuteIndirect: %llu, skipped: %llu", (unsigned long long)g_emulatedIndirect.load(),
                (unsigned long long)g_skippedIndirect.load());
        return;
    }
    s->skipped++;
    s->trace(204);
    if ((g_skippedIndirect.fetch_add(1) & 0xfff) == 0)
        Log("ExecuteIndirect(DispatchMesh) skipped (%s), total %llu", !e ? "unknown pipeline" : !e->ready ? "null pipeline" : "other",
            (unsigned long long)g_skippedIndirect.load());
}

static const char* CodeName(uint16_t c) {
    switch (c) {
    case 10: return "Reset"; case 11: return "ClearState"; case 20: return "IASetTopology"; case 25: return "SetPipelineState";
    case 29: return "SetComputeRS"; case 30: return "SetGraphicsRS"; case 31: return "CTable"; case 32: return "GTable";
    case 33: return "CConst"; case 34: return "GConst"; case 35: return "CConsts"; case 36: return "GConsts";
    case 37: return "CCbv"; case 38: return "GCbv"; case 39: return "CSrv"; case 40: return "GSrv"; case 41: return "CUav";
    case 42: return "GUav"; case 43: return "IASetIB"; case 59: return "ExecuteIndirect"; case 79: return "DispatchMesh";
    case 200: return "[emu direct begin]"; case 201: return "[emu direct end]"; case 202: return "ExecuteIndirect(mesh)";
    case 203: return "[mesh skipped]"; case 204: return "[mesh EI skipped]";
    default: return "?";
    }
}

static HRESULT STDMETHODCALLTYPE Hk_ClClose(List* self) {
    FlushIfPending(self, 9);
    {
        // The scratch buffer is shared by every list and each list starts tracking it as COMMON: leave it there.
        ClState* s = Cl(self);
        if (g_emu.scratch && s->scratchState != D3D12_RESOURCE_STATE_COMMON) {
            D3D12_RESOURCE_BARRIER b = Transition(g_emu.scratch, s->scratchState, D3D12_RESOURCE_STATE_COMMON);
            Barriers(self, 1, &b);
            s->scratchState = D3D12_RESOURCE_STATE_COMMON;
        }
        if (g_emu.args && s->argsState != D3D12_RESOURCE_STATE_COMMON) {
            D3D12_RESOURCE_BARRIER b = Transition(g_emu.args, s->argsState, D3D12_RESOURCE_STATE_COMMON);
            Barriers(self, 1, &b);
            s->argsState = D3D12_RESOURCE_STATE_COMMON;
        }
    }
    HRESULT hr = ORIG(t_clClose, self, decltype(&Hk_ClClose))(self);
    if (FAILED(hr)) {
        ClState* s = Cl(self);
        std::string ring;
        uint32_t n = s->ringN < 64 ? s->ringN : 64;
        for (uint32_t i = s->ringN - n; i < s->ringN; i++) {
            ring += CodeName(s->ring[i & 63]);
            ring += i + 1 < s->ringN ? ", " : "";
        }
        EmuPso* e = FindEmu(s->pso);
        Log("T1: Close FAILED %08x on list %p (vtable %p, type %d): %u hooked calls since Reset, %u emulated direct, "
            "%u emulated indirect, %u mesh skipped; pso %p (%s), gfx rs %p, cmp rs %p, scratch state %x; last %u: %s",
            hr, self, *(void**)self, s->type, s->calls, s->emuDirect, s->emuIndirect, s->skipped, s->pso,
            e ? (e->ready ? "emulated mesh, ready" : "emulated mesh, not ready") : "not a mesh pso", s->gfx.rs, s->cmp.rs,
            s->scratchState, n, ring.c_str());
    }
    return hr;
}

static void HookCommandList(void* obj, int type) {
    ID3D12GraphicsCommandList6* l = nullptr;
    if (FAILED(((IUnknown*)obj)->QueryInterface(IID_PPV_ARGS(&l)))) return;
    {
        // One line per distinct (type, vtable): which tables the hooks land on, and whether the app's pointer and
        // the List6 pointer agree (they must, or calls through one are not seen through the other).
        static std::mutex mu;
        static std::unordered_set<std::string> seen;
        char key[96];
        snprintf(key, sizeof(key), "%d:%p:%p", type, *(void**)obj, *(void**)l);
        std::lock_guard<std::mutex> lk(mu);
        if (type >= 0 && seen.size() < 16 && seen.insert(key).second)
            Log("T1: hooking list type %d: app pointer %p (vtable %p), List6 pointer %p (vtable %p)%s", type, obj,
                *(void**)obj, (void*)l, *(void**)l, (void*)l == obj ? "" : "  <-- DIFFERENT POINTERS");
    }
    HookSlot(t_clClose, l, kClClose, (void*)&Hk_ClClose);
    HookSlot(t_clReset, l, kClReset, (void*)&Hk_ClReset);
    HookSlot(t_clClearState, l, kClClearState, (void*)&Hk_ClClearState);
    HookSlot(t_clSetPipelineState, l, kClSetPipelineState, (void*)&Hk_ClSetPipelineState);
    HookSlot(t_clSetComputeRootSignature, l, kClSetComputeRootSignature, (void*)&Hk_ClSetComputeRootSignature);
    HookSlot(t_clSetGraphicsRootSignature, l, kClSetGraphicsRootSignature, (void*)&Hk_ClSetGraphicsRootSignature);
    void* setters[12] = {(void*)&Hk_CSetTable, (void*)&Hk_GSetTable, (void*)&Hk_CSetC1, (void*)&Hk_GSetC1,
                         (void*)&Hk_CSetCN,    (void*)&Hk_GSetCN,    (void*)&Hk_CSetCbv, (void*)&Hk_GSetCbv,
                         (void*)&Hk_CSetSrv,   (void*)&Hk_GSetSrv,   (void*)&Hk_CSetUav, (void*)&Hk_GSetUav};
    for (int i = 0; i < 12; i++) HookSlot(t_clSetRoot[i], l, 31 + i, setters[i]);
    HookSlot(t_clIASetPrimitiveTopology, l, kClIASetPrimitiveTopology, (void*)&Hk_ClIASetPrimitiveTopology);
    HookSlot(t_clIASetIndexBuffer, l, kClIASetIndexBuffer, (void*)&Hk_ClIASetIndexBuffer);
    HookSlot(t_clExecuteIndirect, l, kClExecuteIndirect, (void*)&Hk_ClExecuteIndirect);
    HookSlot(t_clDispatchMesh, l, kClDispatchMesh, (void*)&Hk_ClDispatchMesh);
    if (g_batch) {
        // Every other method that records work or state the held draws depend on flushes them first. Not thunked:
        // IUnknown/object methods (0-8), the methods hooked above (tracked state), IASetVertexBuffers (44: the
        // emulated draws read no vertex buffers) and the PIX markers (56-58).
        int maxSlot = 79;
        const IID* more[4] = {&__uuidof(ID3D12GraphicsCommandList7), &__uuidof(ID3D12GraphicsCommandList8),
                              &__uuidof(ID3D12GraphicsCommandList9), &__uuidof(ID3D12GraphicsCommandList10)};
        const int last[4] = {80, 81, 83, 85};
        for (int i = 0; i < 4; i++) {
            IUnknown* q = nullptr;
            if (FAILED(l->QueryInterface(*more[i], (void**)&q))) break;
            q->Release();
            maxSlot = last[i];
        }
        static std::atomic<bool> said{false};
        if (!said.exchange(true)) Log("batch: command-list thunks on slots 12..%d", maxSlot);
        HookSlot(t_clOMSetStencilRef, l, 24, (void*)&Hk_ClOMSetStencilRef);
        for (int slot = 12; slot <= maxSlot; slot++) {
            bool tracked = slot == 20 || slot == 24 || slot == 25 || (slot >= 29 && slot <= 44) || (slot >= 56 && slot <= 59) || slot == 79;
            if (!tracked) HookSlot(t_clGen[slot], l, slot, thunk_tbl[slot]);
        }
    }
    l->Release();
}

static HRESULT STDMETHODCALLTYPE Hk_CreateCommandList(ID3D12Device* self, UINT node, D3D12_COMMAND_LIST_TYPE type,
                                                      ID3D12CommandAllocator* alloc, ID3D12PipelineState* pso,
                                                      REFIID riid, void** out) {
    HRESULT hr = ORIG(t_devCreateCommandList, self, decltype(&Hk_CreateCommandList))(self, node, type, alloc, pso, riid, out);
    if (SUCCEEDED(hr) && out && *out && type != D3D12_COMMAND_LIST_TYPE_COPY) {
        HookCommandList(*out, type);
        Cl(*out)->reset(pso);
        Cl(*out)->type = type;
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hk_CreateCommandList1(ID3D12Device4* self, UINT node, D3D12_COMMAND_LIST_TYPE type,
                                                       D3D12_COMMAND_LIST_FLAGS flags, REFIID riid, void** out) {
    HRESULT hr = ORIG(t_devCreateCommandList1, self, decltype(&Hk_CreateCommandList1))(self, node, type, flags, riid, out);
    if (SUCCEEDED(hr) && out && *out && type != D3D12_COMMAND_LIST_TYPE_COPY) {
        HookCommandList(*out, type);
        Cl(*out)->type = type;
    }
    return hr;
}

// Set once a feature level 12_2 device request had to be served at 12_1 (no DX12 Ultimate hardware).
static std::atomic<bool> g_spoof122{false};

// Report what the game needs to pick its mesh shader path: mesh shader tier 1 (emulated) and, on 12_1
// hardware, feature level 12_2. This replaces patching ff7rebirth_.exe.
static HRESULT STDMETHODCALLTYPE Hk_CheckFeatureSupport(ID3D12Device* self, D3D12_FEATURE f, void* data, UINT size) {
    HRESULT hr = ORIG(t_devCheckFeatureSupport, self, decltype(&Hk_CheckFeatureSupport))(self, f, data, size);
    if (f == D3D12_FEATURE_D3D12_OPTIONS7 && SUCCEEDED(hr) && size >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS7)) {
        auto o7 = (D3D12_FEATURE_DATA_D3D12_OPTIONS7*)data;
        if (o7->MeshShaderTier == D3D12_MESH_SHADER_TIER_NOT_SUPPORTED) {
            o7->MeshShaderTier = D3D12_MESH_SHADER_TIER_1;
            LOG_N(5, "CheckFeatureSupport(OPTIONS7): reporting MeshShaderTier 1 (emulated)");
        }
    }
    if (f == D3D12_FEATURE_FEATURE_LEVELS && g_spoof122 && size >= sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS)) {
        auto fl = (D3D12_FEATURE_DATA_FEATURE_LEVELS*)data;
        D3D_FEATURE_LEVEL best = SUCCEEDED(hr) ? fl->MaxSupportedFeatureLevel : (D3D_FEATURE_LEVEL)0;
        for (UINT i = 0; i < fl->NumFeatureLevels; i++)
            if (fl->pFeatureLevelsRequested[i] == D3D_FEATURE_LEVEL_12_2 && best < D3D_FEATURE_LEVEL_12_2)
                best = D3D_FEATURE_LEVEL_12_2;
        if (best == D3D_FEATURE_LEVEL_12_2) {
            fl->MaxSupportedFeatureLevel = best;
            LOG_N(5, "CheckFeatureSupport(FEATURE_LEVELS): reporting 12_2 (was %08x)", hr);
            hr = S_OK;
        }
    }
    return hr;
}

static void HookDevice(void* obj) {
    ID3D12Device4* d = nullptr;
    if (FAILED(((IUnknown*)obj)->QueryInterface(IID_PPV_ARGS(&d)))) {
        Log("device does not implement ID3D12Device4; not hooking");
        return;
    }
    HookSlot(t_devCreateCommandList, d, kDevCreateCommandList, (void*)&Hk_CreateCommandList);
    HookSlot(t_devCreateCommandList1, d, kDevCreateCommandList1, (void*)&Hk_CreateCommandList1);
    HookSlot(t_devCheckFeatureSupport, d, kDevCheckFeatureSupport, (void*)&Hk_CheckFeatureSupport);
    HookSlot(t_devCreateRootSignature, d, kDevCreateRootSignature, (void*)&Hk_CreateRootSignature);
    HookSlot(t_devCreateCommandSignature, d, kDevCreateCommandSignature, (void*)&Hk_CreateCommandSignature);
    HookSlot(t_devCreatePipelineLibrary, d, kDevCreatePipelineLibrary, (void*)&Hk_CreatePipelineLibrary);
    HookSlot(t_devCreatePipelineState, d, kDevCreatePipelineState, (void*)&Hk_CreatePipelineState);
    HookSlot(t_devCreateGraphicsPipelineState, d, kDevCreateGraphicsPipelineState, (void*)&Hk_CreateGraphicsPipelineState);
    HookSlot(t_devCreateComputePipelineState, d, kDevCreateComputePipelineState, (void*)&Hk_CreateComputePipelineState);

    // What the GPU lacks that game shaders may need (the patch only fills in mesh shaders).
    static std::once_flag once;
    std::call_once(once, [d] {
        // Older runtimes reject shader models they do not know, so step down until one is accepted.
        D3D12_FEATURE_DATA_SHADER_MODEL sm = {D3D_SHADER_MODEL_6_8};
        while (sm.HighestShaderModel && FAILED(d->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))))
            sm.HighestShaderModel = sm.HighestShaderModel > D3D_SHADER_MODEL_6_0   ? (D3D_SHADER_MODEL)(sm.HighestShaderModel - 1)
                                    : sm.HighestShaderModel == D3D_SHADER_MODEL_6_0 ? D3D_SHADER_MODEL_5_1
                                                                                     : (D3D_SHADER_MODEL)0;
        if (sm.HighestShaderModel < D3D_SHADER_MODEL_6_6)
            Log("WARNING: shader model %x < 6.6; the game and the patch need 6.6 (Windows 10 too old, or the game's "
                "D3D12 Agility SDK did not load)", sm.HighestShaderModel);
        D3D12_FEATURE_DATA_D3D12_OPTIONS4 o4 = {};
        d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &o4, sizeof(o4));
        g_native16 = o4.Native16BitShaderOpsSupported ? 1 : 0;
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5 = {};
        d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5));
        D3D12_FEATURE_DATA_D3D12_OPTIONS6 o6 = {};
        d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o6, sizeof(o6));
        Log("GPU: shader model %x, native 16-bit ops %d, raytracing tier %x, VRS tier %d", sm.HighestShaderModel,
            o4.Native16BitShaderOpsSupported, o5.RaytracingTier, o6.VariableShadingRateTier);
    });
    d->Release();
}

extern "C" HRESULT WINAPI Proxy_D3D12CreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL fl, REFIID riid, void** out) {
    HRESULT hr = g_realCreateDevice(adapter, fl, riid, out);
    if (FAILED(hr) && fl == D3D_FEATURE_LEVEL_12_2) {
        // DX12 Ultimate requested on 12_1 hardware: the only 12_2 feature the game cannot do without is
        // mesh shaders, which we emulate.
        HRESULT hr121 = g_realCreateDevice(adapter, D3D_FEATURE_LEVEL_12_1, riid, out);
        LOG_N(20, "D3D12CreateDevice(12_2) failed %08x, retried at 12_1 -> %08x", hr, hr121);
        if (hr == E_INVALIDARG)
            LOG_N(1, "WARNING: the D3D12 runtime does not know feature level 12_2. Windows is older than 10 version 2004 "
                     "or the game's D3D12 Agility SDK did not load; update Windows");
        if (SUCCEEDED(hr121)) {
            g_spoof122 = true;
            hr = hr121;
        }
    }
    LOG_N(20, "D3D12CreateDevice(fl=%x, out=%p) -> %08x", fl, out, hr);
    if (SUCCEEDED(hr) && out && *out) {
        HookDevice(*out);
        static std::once_flag once;
        std::call_once(once, RequestConvert);  // convert anything dumped by earlier sessions
    }
    return hr;
}

// ---------------------------------------------------------------------------------------------
// DllMain
// ---------------------------------------------------------------------------------------------

static void Init(HMODULE self) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring dir(path);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1) + L"meshemu\\";
    g_dir = dir;
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW((dir + L"dump").c_str(), nullptr);
    CreateDirectoryW((dir + L"cache").c_str(), nullptr);
    g_log = _wfsopen((dir + L"meshemu.log").c_str(), L"w", _SH_DENYWR);

    // MESHEMU_NEXT_D3D12: chain to another d3d12 proxy (e.g. OpenShaderBridge's shim, which then loads the
    // system one) instead of the system d3d12.dll.
    wchar_t sys[MAX_PATH], next[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring realPath = std::wstring(sys) + L"\\d3d12.dll";
    if (GetEnvironmentVariableW(L"MESHEMU_NEXT_D3D12", next, MAX_PATH) && next[0]) realPath = next;
    g_real = LoadLibraryExW(realPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_real) {
        Log("failed to load %ls (%lu)", realPath.c_str(), GetLastError());
        return;
    }
    if (next[0]) Log("chained: next d3d12 is %ls", realPath.c_str());
    for (int i = 0; i < 18; i++) p_tbl[i] = (void*)GetProcAddress(g_real, kExports[i]);
    g_realCreateDevice = (PFN_D3D12_CREATE_DEVICE)GetProcAddress(g_real, "D3D12CreateDevice");
    g_realCreateRsDeserializer = (PFN_D3D12_CREATE_VERSIONED_ROOT_SIGNATURE_DESERIALIZER)p_tbl[7];
    g_realSerializeRs = (PFN_D3D12_SERIALIZE_VERSIONED_ROOT_SIGNATURE)p_tbl[16];
    wchar_t skip[8] = {};
    g_skipAll = GetEnvironmentVariableW(L"MESHEMU_SKIP", skip, 8) && skip[0] == L'1';
    char list[4096] = {};
    if (GetEnvironmentVariableA("MESHEMU_WATCH_PS", list, sizeof list) < sizeof list) g_watchPs = list;
    list[0] = 0;
    if (GetEnvironmentVariableA("MESHEMU_SKIP_PS", list, sizeof list) < sizeof list) g_skipPs = list;
    wchar_t sb[8] = {};
    // Async is opt-in (MESHEMU_ASYNC_BUILD=1): skipping draws until their pipeline is ready hung the GPU
    // (0x887A0006) at the same point twice, ~1m40 into play; LARP itself waits for its pipelines instead.
    g_syncBuild = !(GetEnvironmentVariableW(L"MESHEMU_ASYNC_BUILD", sb, 8) && sb[0] == L'1');
    wchar_t bat[8] = {};
    g_batch = GetEnvironmentVariableW(L"MESHEMU_BATCH", bat, 8) && bat[0] >= L'1' && bat[0] <= L'3';
    g_batchDirect = bat[0] != L'3';
    g_batchIndirect = bat[0] != L'2';
    wchar_t mb[16] = {};
    if (GetEnvironmentVariableW(L"MESHEMU_BATCH_MB", mb, 16)) {
        int v = _wtoi(mb);
        if (v >= 32 && v <= 2048) g_batchSpan = (UINT64)v << 20;
    }
    wchar_t nogs[8] = {};
    g_noBaryGs = GetEnvironmentVariableW(L"MESHEMU_NO_BARY_GS", nogs, 8) && nogs[0] == L'1';
    wchar_t profc[8] = {};
    g_profCalls = GetEnvironmentVariableW(L"MESHEMU_PROF_CALLS", profc, 8) && profc[0] == L'1';
    wchar_t noblob[8] = {};
    g_noPsoBlob = GetEnvironmentVariableW(L"MESHEMU_NO_PSO_BLOB", noblob, 8) && noblob[0] == L'1';
    wchar_t hit[16] = {};
    if (GetEnvironmentVariableW(L"MESHEMU_HITCH_MS", hit, 16)) {
        int v = _wtoi(hit);
        if (v >= 16 && v <= 5000) g_hitchMs = (ULONGLONG)v;
    }
    Log("meshemu loaded (T1 instrumented build + bary GS), real d3d12 at %p; MESHEMU_SKIP=%d WATCH_PS=%s SKIP_PS=%s "
        "NO_BARY_GS=%d BATCH=%d (direct %d, indirect %d) SYNC_BUILD=%d HITCH_MS=%llu", g_real, (int)g_skipAll,
        g_watchPs.c_str(), g_skipPs.c_str(), (int)g_noBaryGs, (int)g_batch, (int)g_batchDirect, (int)g_batchIndirect,
        (int)g_syncBuild, (unsigned long long)g_hitchMs);
}

BOOL WINAPI DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        Init(mod);
    }
    return TRUE;
}
