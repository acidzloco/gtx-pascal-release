// dxasm-noatl: assemble DXIL LLVM text (.ll) into a validated, signed DXIL container.
//   dxasm-noatl <in.ll> <out.dxil>
// Same job as dxasm.cpp from the meshemu repo, but without ATL (this machine's VS Build Tools has no atlbase.h):
// raw COM pointers and a minimal IDxcBlob for the input text.
#include <windows.h>
#include <dxcapi.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static std::wstring exeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

// Just enough of IDxcBlob for IDxcAssembler::AssembleToContainer.
struct TextBlob : IDxcBlob {
    std::vector<char> data;
    std::atomic<ULONG> refs{1};
    explicit TextBlob(std::vector<char>&& d) : data(std::move(d)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDxcBlob)) {
            *ppv = static_cast<IDxcBlob*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = --refs;
        if (!n) delete this;
        return n;
    }
    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return data.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return data.size(); }
};

static void printResultErrors(IDxcOperationResult* r, const char* what) {
    IDxcBlobEncoding* err = nullptr;
    if (r && SUCCEEDED(r->GetErrorBuffer(&err)) && err && err->GetBufferSize() > 1)
        fprintf(stderr, "%s: %.*s\n", what, (int)err->GetBufferSize(), (const char*)err->GetBufferPointer());
    if (err) err->Release();
}

// Validate an existing container in place (diagnostic: is our validator the same generation as the shader?).
static int validateExisting(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { fprintf(stderr, "cannot read %s\n", path); return 1; }
    std::vector<char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::wstring dir = exeDir();
    HMODULE dxil = LoadLibraryW((dir + L"dxil.dll").c_str());
    if (!dxil) { fprintf(stderr, "dxil.dll missing\n"); return 1; }
    auto dxilCreate = (DxcCreateInstanceProc)GetProcAddress(dxil, "DxcCreateInstance");
    IDxcValidator* val = nullptr;
    if (FAILED(dxilCreate(CLSID_DxcValidator, __uuidof(IDxcValidator), (void**)&val)) || !val) {
        fprintf(stderr, "validator create failed\n");
        return 1;
    }
    TextBlob* blob = new TextBlob(std::move(data));
    IDxcOperationResult* vres = nullptr;
    HRESULT hr = val->Validate(blob, DxcValidatorFlags_InPlaceEdit, &vres);
    HRESULT vst = E_FAIL;
    if (vres) vres->GetStatus(&vst);
    printResultErrors(vres, "validate");
    fprintf(stderr, "validate %s: hr=0x%08x status=0x%08x -> %s\n", path, hr, vst, SUCCEEDED(vst) ? "OK" : "REFUSED");
    blob->Release();
    val->Release();
    return SUCCEEDED(vst) ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--validate") return validateExisting(argv[2]);
    if (argc != 3) {
        fprintf(stderr, "usage: dxasm-noatl <in.ll> <out.dxil> | --validate <in.dxil>\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    std::vector<char> text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.empty()) {
        fprintf(stderr, "empty %s\n", argv[1]);
        return 1;
    }

    std::wstring dir = exeDir();
    HMODULE comp = LoadLibraryW((dir + L"dxcompiler.dll").c_str());
    HMODULE dxil = LoadLibraryW((dir + L"dxil.dll").c_str());
    if (!comp || !dxil) {
        fprintf(stderr, "dxcompiler.dll / dxil.dll not found next to this exe (%ls)\n", dir.c_str());
        return 1;
    }
    auto compCreate = (DxcCreateInstanceProc)GetProcAddress(comp, "DxcCreateInstance");
    auto dxilCreate = (DxcCreateInstanceProc)GetProcAddress(dxil, "DxcCreateInstance");
    if (!compCreate || !dxilCreate) {
        fprintf(stderr, "DxcCreateInstance missing\n");
        return 1;
    }

    IDxcAssembler* as = nullptr;
    IDxcValidator* val = nullptr;
    if (FAILED(compCreate(CLSID_DxcAssembler, __uuidof(IDxcAssembler), (void**)&as)) || !as ||
        FAILED(dxilCreate(CLSID_DxcValidator, __uuidof(IDxcValidator), (void**)&val)) || !val) {
        fprintf(stderr, "DxcCreateInstance(Assembler/Validator) failed\n");
        return 1;
    }

    TextBlob* blob = new TextBlob(std::move(text));
    IDxcOperationResult* res = nullptr;
    HRESULT hr = as->AssembleToContainer(blob, &res);
    blob->Release();
    if (FAILED(hr) || !res) {
        printResultErrors(res, "assemble");
        fprintf(stderr, "AssembleToContainer failed 0x%08x\n", hr);
        return 1;
    }
    HRESULT st = E_FAIL;
    if (FAILED(res->GetStatus(&st)) || FAILED(st)) {
        printResultErrors(res, "assemble");
        fprintf(stderr, "assemble status 0x%08x\n", st);
        return 1;
    }
    IDxcBlob* container = nullptr;
    if (FAILED(res->GetResult(&container)) || !container) {
        fprintf(stderr, "no container\n");
        return 1;
    }
    res->Release();

    IDxcOperationResult* vres = nullptr;
    hr = val->Validate(container, DxcValidatorFlags_InPlaceEdit, &vres);
    HRESULT vst = E_FAIL;
    if (FAILED(hr) || !vres || FAILED(vres->GetStatus(&vst)) || FAILED(vst)) {
        printResultErrors(vres, "validate");
        fprintf(stderr, "validation failed 0x%08x / 0x%08x\n", hr, vst);
        return 1;
    }
    vres->Release();

    std::ofstream out(argv[2], std::ios::binary);
    out.write((const char*)container->GetBufferPointer(), (std::streamsize)container->GetBufferSize());
    if (!out) {
        fprintf(stderr, "cannot write %s\n", argv[2]);
        return 1;
    }
    container->Release();
    as->Release();
    val->Release();
    fprintf(stderr, "assembled %s (%zu bytes)\n", argv[2], (size_t)container->GetBufferSize());
    return 0;
}
