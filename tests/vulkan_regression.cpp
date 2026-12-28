// From an x64 MSVC prompt in the repository after build_all.bat:
// cl /nologo /EHsc /MT tests\vulkan_regression.cpp /Fo:obj\vk_test.obj /Fe:obj\vk_test.exe user32.lib
// obj\vk_test.exe
// Test internal state transitions without registering a layer or starting a worker.
#include "../src/core/xproc_vk_layer.cpp"
#include <cassert>

static_assert(VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2 == 1000145003, "VkDeviceQueueInfo2");
static_assert(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO == 1000072000, "external buffer");
static_assert(VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR == 1000073002, "Win32 memory");

static unsigned markerCount;
static bool failMarker;

static VkResult VKAPI_CALL SubmitMarker(VkQueue, uint32_t count, const VkSubmitInfo* submit, VkFence) {
    ++markerCount;
    assert(count == 1 && submit->signalSemaphoreCount == 1);
    auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(submit->pNext);
    assert(timeline->pSignalSemaphoreValues[0] == g_capDoneSeq + 1);
    if (g_capDoneSeq) {
        assert(submit->waitSemaphoreCount == 1);
        assert(submit->pWaitSemaphores[0] == g_vkCapReadySem);
        assert(timeline->pWaitSemaphoreValues[0] == g_capDoneSeq);
    }
    return failMarker ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static void TestSubmissions(DeviceInfo& dev) {
    XProcSharedMemory shm{};
    shm.bridgeActive = 1;
    g_shm = &shm;
    g_activeDev = &dev;
    g_ready = true;
    g_vkCapReadySem = 1;
    dev.nextQueueSubmit = SubmitMarker;
    VkCommandBuffer batch[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        auto& cap = g_capRing[i];
        cap.valid = true;
        cap.recordCmdBuf = batch[i] = reinterpret_cast<VkCommandBuffer>(&cap);
    }
    auto q1 = reinterpret_cast<VkQueue>(&dev);
    auto q2 = reinterpret_cast<VkQueue>(&shm);
    OnQueueSubmittedCmdBuffers(&dev, q1, 2, batch);
    assert(markerCount == 1 && g_capDoneSeq == 1);
    assert(g_capRing[0].submitted && g_capRing[1].submitted);
    assert(g_capRing[0].gpuDoneVal == 1 && g_capRing[1].gpuDoneVal == 1);
    assert(!g_capRing[2].submitted);
    OnQueueSubmittedCmdBuffers(&dev, q2, 1, batch + 2);
    assert(g_capRing[2].submitted && g_capRing[2].gpuDoneVal == 2);
    failMarker = true;
    OnQueueSubmittedCmdBuffers(&dev, q2, 1, batch + 3);
    assert(markerCount == 3 && g_capDoneSeq == 2);
    assert(!g_capRing[3].valid && g_capRing[3].gpuDoneVal == UINT64_MAX);
    g_ready = false;
    g_activeDev = nullptr;
    g_shm = nullptr;
}

static void TestImages(DeviceInfo& dev) {
    auto cb = reinterpret_cast<VkCommandBuffer>(&dev);
    NVSDK_NGX_ImageViewInfo_VK iv{};
    iv.Image = 7;
    iv.Format = VK_FORMAT_R32_SFLOAT;
    iv.Width = 32;
    iv.Height = 16;
    iv.SubresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageLayout layout{};
    auto known = [&]() { return CaptureLayout(&dev, cb, iv, VK_IMAGE_ASPECT_COLOR_BIT, layout); };
    VkImageMemoryBarrier barrier{};
    barrier.image = iv.Image;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.subresourceRange = iv.SubresourceRange;
    TrackTransitions(&dev, cb, 1, &barrier);
    assert(!known()); // untracked usage
    dev.images[iv.Image] = {iv.Format, {32, 16, 1}, 1};
    assert(!known()); // no transition yet
    TrackTransitions(&dev, cb, 1, &barrier);
    assert(known() && layout == VK_IMAGE_LAYOUT_GENERAL);
    VkImageMemoryBarrier2 next{};
    next.image = iv.Image;
    next.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    next.subresourceRange = iv.SubresourceRange;
    TrackTransitions(&dev, cb, 1, &next);
    assert(known() && layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    dev.images[iv.Image].serial++;
    assert(!known()); // handle reused
    TrackTransitions(&dev, cb, 1, &next);
    ForgetRecording(&dev, cb);
    assert(!known());
}

static void TestPersistentInputs() {
    DeviceInfo dev{};
    auto init = reinterpret_cast<VkCommandBuffer>(&dev);
    NVSDK_NGX_ImageViewInfo_VK iv{};
    auto draw = reinterpret_cast<VkCommandBuffer>(&iv);
    iv.Image = 9;
    iv.Width = 3840;
    iv.Height = 2160;
    iv.SubresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageLayout layout{};
    auto known = [&]() { return CaptureLayout(&dev, draw, iv, VK_IMAGE_ASPECT_COLOR_BIT, layout); };
    VkImageMemoryBarrier barrier{};
    barrier.image = iv.Image;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.subresourceRange = iv.SubresourceRange;
    auto submit = [&]() { OnQueueSubmittedCmdBuffers(&dev, nullptr, 1, &init); };
    for (auto format : {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R16G16_SFLOAT}) {
        iv.Format = format;
        auto& image = dev.images[iv.Image];
        image = {format, {3840, 2160, 1}, ++dev.imageSerial, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, true};
        dev.longshot = false;
        TrackTransitions(&dev, init, 1, &barrier);
        assert(!known()); // only recorded
        submit();
        assert(!known()); // other applications
        dev.longshot = true;
        submit();
        ForgetRecording(&dev, init);
        assert(known() && layout == VK_IMAGE_LAYOUT_GENERAL);
        iv.SubresourceRange.baseMipLevel = 1;
        assert(!known());
        iv.SubresourceRange.baseMipLevel = 0;
        image.usage = 0;
        assert(!known());
        image.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        TrackTransitions(&dev, init, 1, &barrier);
        image.serial = ++dev.imageSerial;
        image.submittedGeneral = false;
        submit();
        assert(!known()); // old submission for a recycled handle
        TrackTransitions(&dev, init, 1, &barrier);
        submit();
        assert(known());
        auto other = barrier;
        other.dstQueueFamilyIndex = 1;
        TrackTransitions(&dev, init, 1, &other);
        assert(!known()); // ownership transfer
        other.dstQueueFamilyIndex = 0;
        other.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        TrackTransitions(&dev, draw, 1, &other);
        assert(known() && layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        ForgetRecording(&dev, draw);
        assert(!known());
    }
}

int main() {
    InitializeCriticalSection(&g_capCs);
    InitializeCriticalSection(&g_vkMapCs);
    DeviceInfo dev{};
    TestImages(dev);
    TestPersistentInputs();
    TestSubmissions(dev);
    DeleteCriticalSection(&g_vkMapCs);
    DeleteCriticalSection(&g_capCs);
    puts("PASS: Vulkan image tracking, batch capture, queue ordering and failure handling");
}
