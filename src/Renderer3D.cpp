#include "Dx11library/Renderer3D.hpp"
#include "Dx11library/Camera3D.hpp"

#include "Dx11Internal.hpp"

#include <d3dcompiler.h>
#include <string.h>
#include <cmath>

namespace library
{

    namespace
    {

        // Vertex with 3D position, UV and colour.
        struct Vertex3D
        {
            float x, y, z, u, v, r, g, b, a;
        };

        // Constants passed to the vertex shader every draw call.
        struct Constants3D
        {
            float projection[16]; // column-major 4×4
        };

        const char kShader3DSource[] =
            "cbuffer Constants : register(b0) { float4x4 projection; };\n"
            "struct Input  { float3 position : POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };\n"
            "struct Output { float4 position : SV_POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };\n"
            "Output VS(Input i) {\n"
            "  Output o;\n"
            "  o.position = mul(projection, float4(i.position, 1.0));\n"
            "  o.uv    = i.uv;\n"
            "  o.color = i.color;\n"
            "  return o;\n"
            "}\n"
            "Texture2D    image        : register(t0);\n"
            "SamplerState imageSampler : register(s0);\n"
            "float4 PS(Output i) : SV_TARGET { return image.Sample(imageSampler, i.uv) * i.color; }\n";

        // Build a column-major left-handed screen-centered perspective matrix.
        // Maps screen-pixel coords at Z=0 (with camera Z=0) to D3D11 clip space
        // ([0, width] -> [-1, 1], [0, height] -> [1, -1], Z in [0, 1]) so they
        // match Renderer2D pixel-for-pixel.
        void BuildProjection(float out[16],
                             float width, float height,
                             float focalLength, float eyeZ,
                             float nearZ, float farZ)
        {
            memset(out, 0, sizeof(float) * 16);

            const float invDepth = 1.0f / (farZ - nearZ);

            // Column 0
            out[0] = 2.0f * focalLength / width;
            // Column 1
            out[5] = -2.0f * focalLength / height;
            // Column 2
            out[10] = farZ * invDepth;
            out[11] = 1.0f;
            // Column 3
            out[12] = -focalLength;
            out[13] = focalLength;
            out[14] = farZ * (eyeZ - nearZ) * invDepth;
            out[15] = eyeZ;
        }

    } // anonymous namespace

    Renderer3D::Renderer3D()
        : vertexShader_(0), pixelShader_(0), inputLayout_(0),
          vertexBuffer_(0), constantBuffer_(0), sampler_(0),
          blendState_(0), depthStencilState_(0), fovDegrees_(60.0f),
          camera_(0)
    {
    }

    Renderer3D::~Renderer3D() { Shutdown(); }

    bool Renderer3D::Initialize(ID3D11Device *device)
    {
        Shutdown();
        if (!device)
            return false;

        ID3DBlob *vertexCode = 0;
        ID3DBlob *pixelCode = 0;
        ID3DBlob *errors = 0;
        HRESULT result = D3DCompile(kShader3DSource, strlen(kShader3DSource), 0, 0, 0,
                                    "VS", "vs_4_0", 0, 0, &vertexCode, &errors);
        detail::SafeRelease(errors);
        if (SUCCEEDED(result))
            result = D3DCompile(kShader3DSource, strlen(kShader3DSource), 0, 0, 0,
                                "PS", "ps_4_0", 0, 0, &pixelCode, &errors);
        detail::SafeRelease(errors);

        if (SUCCEEDED(result))
            result = device->CreateVertexShader(vertexCode->GetBufferPointer(),
                                                vertexCode->GetBufferSize(), 0, &vertexShader_);
        if (SUCCEEDED(result))
            result = device->CreatePixelShader(pixelCode->GetBufferPointer(),
                                               pixelCode->GetBufferSize(), 0, &pixelShader_);

        // Input layout: POSITION float3, TEXCOORD float2, COLOR float4
        D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        if (SUCCEEDED(result))
            result = device->CreateInputLayout(elements, ARRAYSIZE(elements),
                                               vertexCode->GetBufferPointer(),
                                               vertexCode->GetBufferSize(), &inputLayout_);

        // Vertex buffer (4 vertices per quad)
        D3D11_BUFFER_DESC bufferDesc;
        ZeroMemory(&bufferDesc, sizeof(bufferDesc));
        bufferDesc.ByteWidth = sizeof(Vertex3D) * 4;
        bufferDesc.Usage = D3D11_USAGE_DYNAMIC;
        bufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (SUCCEEDED(result))
            result = device->CreateBuffer(&bufferDesc, 0, &vertexBuffer_);

        // Constant buffer
        bufferDesc.ByteWidth = sizeof(Constants3D);
        bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(result))
            result = device->CreateBuffer(&bufferDesc, 0, &constantBuffer_);

        if (SUCCEEDED(result) && !detail::CreatePointClampSampler(device, &sampler_))
            result = E_FAIL;

        if (SUCCEEDED(result) && !detail::CreateAlphaBlendState(device, &blendState_))
            result = E_FAIL;

        // Depth-stencil state — depth testing enabled so that
        // 3D quads are correctly ordered by Z.
        D3D11_DEPTH_STENCIL_DESC dsDesc;
        ZeroMemory(&dsDesc, sizeof(dsDesc));
        dsDesc.DepthEnable = TRUE;
        dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dsDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (SUCCEEDED(result))
            result = device->CreateDepthStencilState(&dsDesc, &depthStencilState_);

        detail::SafeRelease(pixelCode);
        detail::SafeRelease(vertexCode);
        if (FAILED(result))
            Shutdown();
        return SUCCEEDED(result);
    }

    void Renderer3D::Shutdown()
    {
        detail::SafeRelease(depthStencilState_);
        detail::SafeRelease(blendState_);
        detail::SafeRelease(sampler_);
        detail::SafeRelease(constantBuffer_);
        detail::SafeRelease(vertexBuffer_);
        detail::SafeRelease(inputLayout_);
        detail::SafeRelease(pixelShader_);
        detail::SafeRelease(vertexShader_);
    }

    bool Renderer3D::Draw(ID3D11DeviceContext *context, ID3D11ShaderResourceView *texture,
                          unsigned int textureWidth, unsigned int textureHeight,
                          unsigned int targetWidth, unsigned int targetHeight,
                          float x1, float y1, float z1,
                          float x2, float y2, float z2,
                          const RECT *source, const Color &color)
    {
        if (!context || !texture || !textureWidth || !textureHeight ||
            !targetWidth || !targetHeight || !vertexShader_ || !pixelShader_ ||
            !inputLayout_ || !vertexBuffer_ || !constantBuffer_ || !sampler_ ||
            !blendState_ || !depthStencilState_)
            return false;

        RECT full = {0, 0, static_cast<LONG>(textureWidth), static_cast<LONG>(textureHeight)};
        const RECT &src = source ? *source : full;
        const float u0 = static_cast<float>(src.left) / textureWidth;
        const float v0 = static_cast<float>(src.top) / textureHeight;
        const float u1 = static_cast<float>(src.right) / textureWidth;
        const float v1 = static_cast<float>(src.bottom) / textureHeight;

        const Vertex3D vertices[] = {
            {x1, y1, z1, u0, v0, color.r, color.g, color.b, color.a},
            {x2, y1, z1, u1, v0, color.r, color.g, color.b, color.a},
            {x1, y2, z2, u0, v1, color.r, color.g, color.b, color.a},
            {x2, y2, z2, u1, v1, color.r, color.g, color.b, color.a}};

        D3D11_MAPPED_SUBRESOURCE mapped;
        if (FAILED(context->Map(vertexBuffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return false;
        memcpy(mapped.pData, vertices, sizeof(vertices));
        context->Unmap(vertexBuffer_, 0);

        float clampedFov = std::isfinite(fovDegrees_) ? fovDegrees_ : 60.0f;
        if (clampedFov < 1.0f) clampedFov = 1.0f;
        else if (clampedFov > 179.0f) clampedFov = 179.0f;

        const float fovRad = clampedFov * 3.14159265f / 180.0f;
        const float halfH = static_cast<float>(targetHeight) * 0.5f;
        const float focalLength = halfH / tanf(fovRad * 0.5f);

        // Camera Z offset adjusts the eye distance (zoom).
        float eyeZ = focalLength;
        if (camera_)
        {
            eyeZ = focalLength - camera_->Z();
            if (eyeZ < 1.0f)
                eyeZ = 1.0f; // prevent degenerate near plane
        }

        const float nearZ = 1.0f;
        const float farZ = eyeZ + 10000.0f;

        float projMat[16];
        BuildProjection(projMat,
                        static_cast<float>(targetWidth),
                        static_cast<float>(targetHeight),
                        focalLength, eyeZ, nearZ, farZ);

        // Combine with the camera view matrix (position + rotation).
        Constants3D constants;
        if (camera_)
        {
            float viewMat[16];
            camera_->BuildViewMatrix(viewMat,
                                     static_cast<float>(targetWidth),
                                     static_cast<float>(targetHeight));
            detail::MatMultiply4x4(constants.projection, projMat, viewMat);
        }
        else
        {
            memcpy(constants.projection, projMat, sizeof(float) * 16);
        }

        if (FAILED(context->Map(constantBuffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return false;
        memcpy(mapped.pData, &constants, sizeof(constants));
        context->Unmap(constantBuffer_, 0);

        const UINT stride = sizeof(Vertex3D);
        const UINT offset = 0;
        const float blendFactor[] = {0, 0, 0, 0};

        context->IASetInputLayout(inputLayout_);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context->IASetVertexBuffers(0, 1, &vertexBuffer_, &stride, &offset);

        context->VSSetShader(vertexShader_, 0, 0);
        context->VSSetConstantBuffers(0, 1, &constantBuffer_);
        context->PSSetShader(pixelShader_, 0, 0);
        context->PSSetShaderResources(0, 1, &texture);
        context->PSSetSamplers(0, 1, &sampler_);

        context->OMSetBlendState(blendState_, blendFactor, 0xffffffff);
        context->OMSetDepthStencilState(depthStencilState_, 0);

        context->Draw(4, 0);
        return true;
    }

} // namespace library
