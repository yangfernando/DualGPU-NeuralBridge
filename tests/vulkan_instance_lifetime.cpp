// Standalone loader regression. Run with tests/run_vulkan_lifetime.bat.
#include "../src/common/vk_minimal.h"
#include <cstdio>
#include <vector>

int main() {
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    auto loader = LoadLibraryW(L"vulkan-1.dll");
    if (!loader) return 1;
    auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    if (!get) return 2;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
    if (!create) return 3;
    const char* layer = "VK_LAYER_DGNB_xproc_bridge";
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    ci.enabledLayerCount = 1;
    ci.ppEnabledLayerNames = &layer;
    for (unsigned cycle = 1; cycle <= 3; ++cycle) {
        VkInstance instance{};
        if (create(&ci, nullptr, &instance) != VK_SUCCESS) return 4;
        if (!GetModuleHandleW(L"xproc_vk_layer.dll")) return 5;
        auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get(instance, "vkEnumeratePhysicalDevices"));
        auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(get(instance, "vkDestroyInstance"));
        uint32_t count = 0;
        if (!enumerate || !destroy || enumerate(instance, &count, nullptr) != VK_SUCCESS || !count) return 6;
        std::vector<VkPhysicalDevice> devices(count);
        if (enumerate(instance, &count, devices.data()) != VK_SUCCESS) return 7;
        destroy(instance, nullptr);
        if (!GetModuleHandleW(L"xproc_vk_layer.dll")) return 8;
        printf("Instance %u destroyed, enumerated %u devices\n", cycle, count);
    }
    return 0;
}
