param(
    [Parameter(Mandatory = $true)]
    [string]$SourceDirectory
)

$ErrorActionPreference = 'Stop'

function Patch-Text([string]$Path, [string]$Old, [string]$New) {
    $path = (Resolve-Path -LiteralPath $Path).Path
    $source = [IO.File]::ReadAllText($path).Replace("`r`n", "`n")
    $old = $Old.Replace("`r`n", "`n")
    $new = $New.Replace("`r`n", "`n")
    if ($source.Contains($new)) { return }
    if (!$source.Contains($old) -or $source.IndexOf($old) -ne $source.LastIndexOf($old)) {
        throw "Unexpected Radeon Rays scene source: $path"
    }
    [IO.File]::WriteAllText($path, $source.Replace($old, $new), [Text.UTF8Encoding]::new($false))
}

# Keep scene descriptors alive with the scene's registered device pointer.
$device_ptr = Join-Path $SourceDirectory 'dx/device_ptr.h'
Patch-Text $device_ptr '    ID3D12Resource*           Get() const override { return buffer; }' @'
    ID3D12Resource*           Get() const override { return buffer; }

    void SetSceneHeap(const Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>& heap, uint32_t count)
    {
        scene_heap_ = heap;
        scene_instance_count_ = count;
    }
    const Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>& GetSceneHeap() const { return scene_heap_; }
    uint32_t GetSceneInstanceCount() const { return scene_instance_count_; }
'@
Patch-Text $device_ptr '    size_t offset = 0;' @'
    size_t offset = 0;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> scene_heap_;
    uint32_t scene_instance_count_ = 0;
'@

# The shaders already index an unbounded array. Each live TLAS has its own heap
# with precisely one descriptor per instance, rather than sharing an overlapping range.
Patch-Text (Join-Path $SourceDirectory 'dx/scene_trace.cpp') `
    'ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxInstances, 0);' `
    'ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0);'
Patch-Text (Join-Path $SourceDirectory 'dx/hlbvh_top_level_builder.cpp') `
    'range.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxInstances, 0);' `
    'range.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0);'
Patch-Text (Join-Path $SourceDirectory 'dx/kernels/build_hlbvh_fallback.hlsl') `
    '    Aabb local_aabb = GetNodeAabb(node, true);' @'
    Aabb local_aabb = CreateEmptyAabb();
    GrowAabb(node.aabb0_min_or_v0, local_aabb);
    GrowAabb(node.aabb0_max_or_v1, local_aabb);
    GrowAabb(node.aabb1_min_or_v2, local_aabb);
    if (node.child0 != INVALID_IDX)
    {
        GrowAabb(node.aabb1_max_or_v3, local_aabb);
    }
'@

$fallback = Join-Path $SourceDirectory 'dx/fallback_intersector.cpp'
Patch-Text $fallback '#include "dx/geometry_trace.h"' @'
#include "dx/device_ptr.h"
#include "dx/geometry_trace.h"
'@
Patch-Text $fallback @'
        D3D12_DESCRIPTOR_HEAP_DESC descriptor_heap_desc = {};
        descriptor_heap_desc.NumDescriptors             = 4096;
        descriptor_heap_desc.Type                       = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        descriptor_heap_desc.Flags                      = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        descriptor_heap_desc.NodeMask                   = 0;
        device->CreateDescriptorHeap(&descriptor_heap_desc, IID_PPV_ARGS(&descriptor_heap_));
        descriptor_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
'@ @'
        // Each scene owns its descriptor heap.
        descriptor_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
'@
Patch-Text $fallback @'
    ComPtr<ID3D12DescriptorHeap> descriptor_heap_;
    UINT                         descriptors_allocated_ = 0;
    UINT                         descriptor_size_;
    std::mutex                   handle_cache_mutex_;
    struct SceneHandle
    {
        CD3DX12_CPU_DESCRIPTOR_HANDLE cpu_handle;
        CD3DX12_GPU_DESCRIPTOR_HANDLE gpu_handle;
        std::size_t                   geometry_count;
    };
    std::unordered_map<DevicePtrBase*, SceneHandle> handle_cache_;
'@ @'
    UINT descriptor_size_;
    std::mutex scene_mutex_;
'@
Patch-Text $fallback '    Logger::Get().Debug("Dx12Intersector::GetScenePreBuildInfo()");' @'
    Logger::Get().Debug("Dx12Intersector::GetScenePreBuildInfo()");
    if (instance_count == 0 || instance_count > kMaxInstances)
    {
        throw std::invalid_argument("Invalid scene instance count");
    }
'@
Patch-Text $fallback '    Logger::Get().Debug("Recording scene build with {} instances", instance_count);' @'
    Logger::Get().Debug("Recording scene build with {} instances", instance_count);
    auto* scene = dynamic_cast<DevicePtr*>(scene_buffer);
    if (!scene || !instances || instance_count == 0 || instance_count > kMaxInstances)
    {
        throw std::invalid_argument("Invalid scene build input");
    }
'@
Patch-Text $fallback @'
    auto                          desc_index   = impl_->descriptors_allocated_++;
    CD3DX12_CPU_DESCRIPTOR_HANDLE cpu_handle(
        impl_->descriptor_heap_->GetCPUDescriptorHandleForHeapStart(), desc_index, impl_->descriptor_size_);
'@ @'
    D3D12_DESCRIPTOR_HEAP_DESC descriptor_heap_desc = {};
    descriptor_heap_desc.NumDescriptors = instance_count;
    descriptor_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    descriptor_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> scene_heap;
    ThrowIfFailed(impl_->device_->CreateDescriptorHeap(&descriptor_heap_desc, IID_PPV_ARGS(&scene_heap)),
                  "Cannot create scene descriptor heap");
    CD3DX12_CPU_DESCRIPTOR_HANDLE cpu_handle(scene_heap->GetCPUDescriptorHandleForHeapStart());
'@
Patch-Text $fallback @'
    auto gpu_instance_handle = CD3DX12_GPU_DESCRIPTOR_HANDLE(
        impl_->descriptor_heap_->GetGPUDescriptorHandleForHeapStart(), desc_index, impl_->descriptor_size_);
    {
        std::scoped_lock lock(impl_->handle_cache_mutex_);
        impl_->handle_cache_[scene_buffer] = {cpu_handle, gpu_instance_handle, instance_count};
    }
'@ @'
    auto gpu_instance_handle = CD3DX12_GPU_DESCRIPTOR_HANDLE(scene_heap->GetGPUDescriptorHandleForHeapStart());
    {
        std::scoped_lock lock(impl_->scene_mutex_);
        scene->SetSceneHeap(scene_heap, instance_count);
    }
'@
Patch-Text $fallback @'
                               gpu_instance_handle,
                               instance_count,
                               impl_->descriptor_heap_,
                               scratch_addr,
'@ @'
                               gpu_instance_handle,
                               instance_count,
                               scene_heap,
                               scratch_addr,
'@
Patch-Text $fallback @'
        std::scoped_lock lock(impl_->handle_cache_mutex_);
        // trace scene
        if (impl_->handle_cache_.count(scene_buffer))
        {
            auto                      gpu_handle     = impl_->handle_cache_.at(scene_buffer).gpu_handle;
            auto                      instance_count = impl_->handle_cache_.at(scene_buffer).geometry_count;
'@ @'
        std::scoped_lock lock(impl_->scene_mutex_);
        // A retained device pointer owns the per-scene descriptor heap.
        auto* scene = dynamic_cast<DevicePtr*>(scene_buffer);
        if (scene && scene->GetSceneHeap())
        {
            const auto& scene_heap = scene->GetSceneHeap();
            auto gpu_handle = CD3DX12_GPU_DESCRIPTOR_HANDLE(scene_heap->GetGPUDescriptorHandleForHeapStart());
            auto instance_count = scene->GetSceneInstanceCount();
'@
Patch-Text $fallback @'
                                gpu_handle,
                                impl_->descriptor_heap_,
                                ray_count,
'@ @'
                                gpu_handle,
                                scene_heap,
                                ray_count,
'@

# Advertise the retained-scene ABI so Boreal can keep the flat fallback for older runtimes.
$api = Join-Path $SourceDirectory 'radeonrays.cpp'
$source = [IO.File]::ReadAllText($api)
if (!$source.Contains('rrBorealScenePatchVersion')) {
    [IO.File]::AppendAllText($api, "`nextern `"C`" __declspec(dllexport) uint32_t rrBorealScenePatchVersion() { return 1; }`n")
}
