#include "pch.h"
#include "Nvngx_DllProxy.h"

#include <magic_enum.hpp>
#include <misc/DeferredRelease.h>

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_Init(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                            ID3D12Device* InDevice, const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo,
                                            NVSDK_NGX_Version InSDKVersion)
{
    if (_DLSSG_D3D12_Init != nullptr)
        return _DLSSG_D3D12_Init(InApplicationId, InApplicationDataPath, InDevice, InFeatureInfo, InSDKVersion);
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_Init_Ext(unsigned long long InApplicationId,
                                                const wchar_t* InApplicationDataPath, ID3D12Device* InDevice,
                                                NVSDK_NGX_Version InSDKVersion,
                                                const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo)
{
    if (_DLSSG_D3D12_Init_Ext != nullptr)
        return _DLSSG_D3D12_Init_Ext(InApplicationId, InApplicationDataPath, InDevice, InSDKVersion, InFeatureInfo);
    if (_DLSSG_D3D12_Init != nullptr)
        return _DLSSG_D3D12_Init(InApplicationId, InApplicationDataPath, InDevice, InFeatureInfo, InSDKVersion);
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_Shutdown()
{
    if (_DLSSG_D3D12_Shutdown != nullptr)
        return _DLSSG_D3D12_Shutdown();
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_Shutdown1(ID3D12Device* InDevice)
{
    if (_DLSSG_D3D12_Shutdown1 != nullptr)
        return _DLSSG_D3D12_Shutdown1(InDevice);
    if (_DLSSG_D3D12_Shutdown != nullptr)
        return _DLSSG_D3D12_Shutdown();
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_GetScratchBufferSize(NVSDK_NGX_Feature InFeatureId,
                                                            const NVSDK_NGX_Parameter* InParameters,
                                                            size_t* OutSizeInBytes)
{
    if (_DLSSG_D3D12_GetScratchBufferSize != nullptr)
        return _DLSSG_D3D12_GetScratchBufferSize(InFeatureId, InParameters, OutSizeInBytes);
    if (OutSizeInBytes != nullptr)
        *OutSizeInBytes = 0;
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_CreateFeature(ID3D12GraphicsCommandList* InCmdList,
                                                     NVSDK_NGX_Feature InFeatureID, NVSDK_NGX_Parameter* InParameters,
                                                     NVSDK_NGX_Handle** OutHandle)
{
    if (_DLSSG_D3D12_CreateFeature != nullptr)
    {
        return _DLSSG_D3D12_CreateFeature(InCmdList, InFeatureID, InParameters, OutHandle);
    }
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_ReleaseFeature(NVSDK_NGX_Handle* InHandle)
{
    for (size_t i = 0; i < kDepthCopySlots; ++i)
    {
        DeferredRelease::Release(depthCopy[i]);
        depthCopyState[i] = D3D12_RESOURCE_STATE_COMMON;
    }
    activeDepthCopy = nullptr;

    if (_DLSSG_D3D12_ReleaseFeature != nullptr)
    {
        return _DLSSG_D3D12_ReleaseFeature(InHandle);
    }
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result
Nvngx_DllProxy::D3D12_GetFeatureRequirements(IDXGIAdapter* Adapter,
                                             const NVSDK_NGX_FeatureDiscoveryInfo* FeatureDiscoveryInfo,
                                             NVSDK_NGX_FeatureRequirement* OutSupported)
{
    if (_DLSSG_D3D12_GetFeatureRequirements != nullptr)
        return _DLSSG_D3D12_GetFeatureRequirements(Adapter, FeatureDiscoveryInfo, OutSupported);
    return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
}

static bool CreateBufferResource(ID3D12Device* device, ID3D12Resource* source, D3D12_RESOURCE_STATES initialState,
                                 ID3D12Resource** target, bool* outCreated = nullptr)
{
    if (outCreated)
        *outCreated = false;

    if (device == nullptr || source == nullptr)
        return false;

    auto inDesc = source->GetDesc();

    if (*target != nullptr)
    {
        auto bufDesc = (*target)->GetDesc();

        if (bufDesc.Width != inDesc.Width || bufDesc.Height != inDesc.Height || bufDesc.Format != inDesc.Format ||
            bufDesc.Flags != inDesc.Flags)
        {
            // DLSSG can still be reading it
            DeferredRelease::Release(*target);
        }
        else
        {
            return true;
        }
    }

    D3D12_HEAP_PROPERTIES heapProperties;
    D3D12_HEAP_FLAGS heapFlags;

    HRESULT hr = source->GetHeapProperties(&heapProperties, &heapFlags);

    if (hr != S_OK)
    {
        LOG_ERROR("GetHeapProperties result: {:X}", (UINT64) hr);
        return false;
    }

    hr = device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &inDesc, initialState, nullptr,
                                         IID_PPV_ARGS(target));

    if (hr != S_OK)
    {
        LOG_ERROR("CreateCommittedResource result: {:X}", (UINT64) hr);
        return false;
    }

    if (outCreated)
        *outCreated = true;

    LOG_DEBUG("Created new one: {}x{}", inDesc.Width, inDesc.Height);

    return true;
}

static void ResourceBarrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* resource,
                            D3D12_RESOURCE_STATES beforeState, D3D12_RESOURCE_STATES afterState)
{
    if (beforeState == afterState)
        return;

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.StateBefore = beforeState;
    barrier.Transition.StateAfter = afterState;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmdList->ResourceBarrier(1, &barrier);
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_EvaluateFeature(ID3D12GraphicsCommandList* InCmdList,
                                                       const NVSDK_NGX_Handle* InFeatureHandle,
                                                       NVSDK_NGX_Parameter* InParameters,
                                                       PFN_NVSDK_NGX_ProgressCallback InCallback)
{
    if (_DLSSG_D3D12_EvaluateFeature != nullptr)
    {
        // Frees deferred objects even when presents aren't hooked
        DeferredRelease::Collect();

        // Make a copy of the depth going to the frame generator
        // Fixes an issue with the depth being corrupted on AMD under Windows
        ID3D12Resource* dlssgDepth = nullptr;
        bool replacedDepthParam = false;

        if (Config::Instance()->NvngxFGMakeDepthCopy.value_or_default())
            InParameters->Get("DLSSG.Depth", &dlssgDepth);

        if (dlssgDepth)
        {
            uint32_t frameIndex = 1;
            InParameters->Get("DLSSG.MultiFrameIndex", &frameIndex);

            if (frameIndex <= 1 || activeDepthCopy == nullptr)
            {
                const size_t index = depthCopyIndex % kDepthCopySlots;
                ++depthCopyIndex;

                bool created = false;
                // Nukem's is expecting D3D12_RESOURCE_STATE_COPY_DEST
                if (CreateBufferResource(State::Instance().currentD3D12Device, dlssgDepth,
                                         D3D12_RESOURCE_STATE_COPY_DEST, &depthCopy[index], &created) &&
                    depthCopy[index] != nullptr)
                {
                    if (created)
                        depthCopyState[index] = D3D12_RESOURCE_STATE_COPY_DEST;
                    else
                        ResourceBarrier(InCmdList, depthCopy[index], depthCopyState[index],
                                        D3D12_RESOURCE_STATE_COPY_DEST);

                    ResourceBarrier(InCmdList, dlssgDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                    D3D12_RESOURCE_STATE_COPY_SOURCE);

                    InCmdList->CopyResource(depthCopy[index], dlssgDepth);

                    ResourceBarrier(InCmdList, dlssgDepth, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

                    depthCopyState[index] = D3D12_RESOURCE_STATE_COPY_DEST;
                    activeDepthCopy = depthCopy[index];
                }
            }

            if (activeDepthCopy != nullptr)
            {
                // cast to make sure it's void*, otherwise dlssg cries
                InParameters->Set("DLSSG.Depth", (void*) activeDepthCopy);
                replacedDepthParam = true;
            }
        }
        else if (!Config::Instance()->NvngxFGMakeDepthCopy.value_or_default())
        {
            for (size_t i = 0; i < kDepthCopySlots; ++i)
            {
                DeferredRelease::Release(depthCopy[i]);
                depthCopyState[i] = D3D12_RESOURCE_STATE_COMMON;
            }
            activeDepthCopy = nullptr;
        }

        struct ScopedDepthRestore
        {
            NVSDK_NGX_Parameter* params;
            ID3D12Resource* original;
            bool active;
            ~ScopedDepthRestore()
            {
                if (active && params != nullptr)
                    params->Set("DLSSG.Depth", (void*) original);
            }
        } depthRestore { InParameters, dlssgDepth, replacedDepthParam };

        bool showDebug = Config::Instance()->NvngxFGShowDebug.value_or_default();
        uint32_t flags = Config::Instance()->NvngxFGDispatchFlags.value_or_default();

        InParameters->Set("DLSSG.ShowDebug", showDebug);
        InParameters->Set("DLSSG.DispatchFlags", flags);

        const auto result = _DLSSG_D3D12_EvaluateFeature(InCmdList, InFeatureHandle, InParameters, InCallback);
        static thread_local int lastCount = -1;
        static thread_local NVSDK_NGX_Result lastResult = NVSDK_NGX_Result_Fail;
        static thread_local const void* lastProxy = nullptr;
        int count = 0;
        InParameters->Get("DLSSG.MultiFrameCount", &count);
        if (count != lastCount || result != lastResult || lastProxy != this)
        {
            LOG_INFO("DLSSG replacement evaluate [{}]: generatedFrames={} result={:X}",
                     State::Instance().activeFgNvngx == FGNvngxReplacement::Custom
                         ? State::Instance().activeFgNvngxCustomName
                         : std::string(magic_enum::enum_name(State::Instance().activeFgNvngx)),
                     count, static_cast<unsigned>(result));
            lastCount = count;
            lastResult = result;
            lastProxy = this;
        }
        return result;
    }

    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::D3D12_PopulateParameters_Impl(NVSDK_NGX_Parameter* InParameters)
{
    if (_DLSSG_D3D12_PopulateParameters_Impl != nullptr)
        return _DLSSG_D3D12_PopulateParameters_Impl(InParameters);
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_Init(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                             VkInstance InInstance, VkPhysicalDevice InPD, VkDevice InDevice,
                                             PFN_vkGetInstanceProcAddr InGIPA, PFN_vkGetDeviceProcAddr InGDPA,
                                             const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo,
                                             NVSDK_NGX_Version InSDKVersion)
{
    if (_DLSSG_VULKAN_Init != nullptr)
        return _DLSSG_VULKAN_Init(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InGIPA, InGDPA,
                                  InFeatureInfo, InSDKVersion);
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_Init_Ext(unsigned long long InApplicationId,
                                                 const wchar_t* InApplicationDataPath, VkInstance InInstance,
                                                 VkPhysicalDevice InPD, VkDevice InDevice,
                                                 NVSDK_NGX_Version InSDKVersion,
                                                 const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo)
{
    if (_DLSSG_VULKAN_Init_Ext != nullptr)
        return _DLSSG_VULKAN_Init_Ext(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InSDKVersion,
                                      InFeatureInfo);
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_Init_Ext2(unsigned long long InApplicationId,
                                                  const wchar_t* InApplicationDataPath, VkInstance InInstance,
                                                  VkPhysicalDevice InPD, VkDevice InDevice,
                                                  PFN_vkGetInstanceProcAddr InGIPA, PFN_vkGetDeviceProcAddr InGDPA,
                                                  NVSDK_NGX_Version InSDKVersion,
                                                  const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo)
{
    if (_DLSSG_VULKAN_Init_Ext2 != nullptr)
        return _DLSSG_VULKAN_Init_Ext2(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InGIPA,
                                       InGDPA, InSDKVersion, InFeatureInfo);
    if (_DLSSG_VULKAN_Init != nullptr)
        return _DLSSG_VULKAN_Init(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InGIPA, InGDPA,
                                  InFeatureInfo, InSDKVersion);
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_Shutdown()
{
    if (_DLSSG_VULKAN_Shutdown != nullptr)
        return _DLSSG_VULKAN_Shutdown();
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_Shutdown1(VkDevice InDevice)
{
    if (_DLSSG_VULKAN_Shutdown1 != nullptr)
        return _DLSSG_VULKAN_Shutdown1(InDevice);
    if (_DLSSG_VULKAN_Shutdown != nullptr)
        return _DLSSG_VULKAN_Shutdown();
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_GetScratchBufferSize(NVSDK_NGX_Feature InFeatureId,
                                                             const NVSDK_NGX_Parameter* InParameters,
                                                             size_t* OutSizeInBytes)
{
    if (_DLSSG_VULKAN_GetScratchBufferSize != nullptr)
        return _DLSSG_VULKAN_GetScratchBufferSize(InFeatureId, InParameters, OutSizeInBytes);
    if (OutSizeInBytes != nullptr)
        *OutSizeInBytes = 0;
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_CreateFeature(VkCommandBuffer InCmdBuffer, NVSDK_NGX_Feature InFeatureID,
                                                      NVSDK_NGX_Parameter* InParameters, NVSDK_NGX_Handle** OutHandle)
{
    if (_DLSSG_VULKAN_CreateFeature != nullptr)
    {
        return _DLSSG_VULKAN_CreateFeature(InCmdBuffer, InFeatureID, InParameters, OutHandle);
    }
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_CreateFeature1(VkDevice InDevice, VkCommandBuffer InCmdList,
                                                       NVSDK_NGX_Feature InFeatureID, NVSDK_NGX_Parameter* InParameters,
                                                       NVSDK_NGX_Handle** OutHandle)
{
    if (_DLSSG_VULKAN_CreateFeature1 != nullptr)
    {
        return _DLSSG_VULKAN_CreateFeature1(InDevice, InCmdList, InFeatureID, InParameters, OutHandle);
    }
    if (_DLSSG_VULKAN_CreateFeature != nullptr)
    {
        return _DLSSG_VULKAN_CreateFeature(InCmdList, InFeatureID, InParameters, OutHandle);
    }
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_ReleaseFeature(NVSDK_NGX_Handle* InHandle)
{
    if (_DLSSG_VULKAN_ReleaseFeature != nullptr)
    {
        return _DLSSG_VULKAN_ReleaseFeature(InHandle);
    }
    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result
Nvngx_DllProxy::VULKAN_GetFeatureRequirements(const VkInstance Instance, const VkPhysicalDevice PhysicalDevice,
                                              const NVSDK_NGX_FeatureDiscoveryInfo* FeatureDiscoveryInfo,
                                              NVSDK_NGX_FeatureRequirement* OutSupported)
{
    if (_DLSSG_VULKAN_GetFeatureRequirements != nullptr)
        return _DLSSG_VULKAN_GetFeatureRequirements(Instance, PhysicalDevice, FeatureDiscoveryInfo, OutSupported);
    return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_EvaluateFeature(VkCommandBuffer InCmdList,
                                                        const NVSDK_NGX_Handle* InFeatureHandle,
                                                        NVSDK_NGX_Parameter* InParameters,
                                                        PFN_NVSDK_NGX_ProgressCallback InCallback)
{
    if (_DLSSG_VULKAN_EvaluateFeature != nullptr)
    {
        return _DLSSG_VULKAN_EvaluateFeature(InCmdList, InFeatureHandle, InParameters, InCallback);
    }

    return NVSDK_NGX_Result_Fail;
}

NVSDK_NGX_Result Nvngx_DllProxy::VULKAN_PopulateParameters_Impl(NVSDK_NGX_Parameter* InParameters)
{
    if (_DLSSG_VULKAN_PopulateParameters_Impl != nullptr)
        return _DLSSG_VULKAN_PopulateParameters_Impl(InParameters);
    return NVSDK_NGX_Result_Fail;
}
