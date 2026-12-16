#include "Shader/ShaderCompiler.h"

#include "Shader/Generated/BuiltInShaders.inl"
#include "Contract/ContractFailure.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

#pragma comment(lib, "d3dcompiler.lib")


namespace PhantomCore
{
namespace
{
    struct ShaderSource final
    {
        BuiltInShader shader;
        std::string_view name;
        std::string_view source;
    };
    // Each built-in shader's file name and its source, embedded at build time (Generated/BuiltInShaders.inl).
    constexpr std::array<ShaderSource, 4> ShaderSources{{
        {BuiltInShader::UnlitVertexColorInstanced, "UnlitVertexColorInstanced.hlsl", UnlitVertexColorInstanced},
        {BuiltInShader::UnlitVertexColorTextureArrayInstanced, "UnlitVertexColorTextureArrayInstanced.hlsl",
         UnlitVertexColorTextureArrayInstanced},
        {BuiltInShader::Text, "Text.hlsl", Text},
        {BuiltInShader::Visual2DRectangle, "Visual2DRectangle.hlsl", Visual2DRectangle},
    }};

    [[nodiscard]] const ShaderSource& GetShaderSource(const BuiltInShader shader)
    {
        const auto found = std::ranges::find(ShaderSources, shader, &ShaderSource::shader);
        if (found == ShaderSources.end())
            FailContract("The requested built-in shader is unknown.");
        return *found;
    }
}

Microsoft::WRL::ComPtr<ID3DBlob> CompileShader(
    const BuiltInShader shader,
    const char* entryPoint,
    const char* target)
{
    const ShaderSource& source = GetShaderSource(shader);
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
    flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

    Microsoft::WRL::ComPtr<ID3DBlob> byteCode;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    const HRESULT result = D3DCompile(
        source.source.data(),
        source.source.size(),
        source.name.data(),
        nullptr,
        nullptr,
        entryPoint,
        target,
        flags,
        0,
        byteCode.ReleaseAndGetAddressOf(),
        errors.ReleaseAndGetAddressOf());

    if (FAILED(result) && errors != nullptr)
    {
        // The built-in source did not compile: a bug in it, named with the compiler's diagnostics.
        const std::string details(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
        FailContract("Shader compilation failed for " + std::string(source.name) + ":\n" + details);
    }
    if (FAILED(result))
        // style-allow(throw): a real error (2-A): the compiler failed without diagnostics; Engine::Run reports it.
        throw std::runtime_error(
            "Shader compilation failed for " + std::string(source.name) + ":\nNo compiler diagnostics were returned.");

    return byteCode;
}

} // namespace PhantomCore
