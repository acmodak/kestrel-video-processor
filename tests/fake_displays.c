// SPDX-License-Identifier: GPL-3.0-or-later
// LD_PRELOAD for the smoke tests: two displays for VK_KHR_display on a machine
// that has none. Their surfaces are headless ones (VK_EXT_headless_surface).
//   FAKE_DISPLAYS  a file with one display name per line; read at each call, so
//                  a display can be unplugged while Kestrel runs. Plane i can
//                  show any display.
// It stops the program when one plane is used for two displays at once.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define MAX 4
static char names[MAX][64];
static VkSurfaceKHR on_plane[MAX];
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

static void *real(const char *n) { return dlsym(RTLD_NEXT, n); }
static VkDisplayKHR handle(int i) { return (VkDisplayKHR)(uintptr_t)(0x100 + i); }

static VkResult create_instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out)
{
    const char *ext[32];
    uint32_t n = 0;
    for (uint32_t i = 0; i < ci->enabledExtensionCount && n < 31; i++)
        if (strcmp(ci->ppEnabledExtensionNames[i], VK_KHR_DISPLAY_EXTENSION_NAME)) // played by this file
            ext[n++] = ci->ppEnabledExtensionNames[i];
    ext[n++] = VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME;
    VkInstanceCreateInfo c = *ci;
    c.enabledExtensionCount = n;
    c.ppEnabledExtensionNames = ext;
    return ((PFN_vkCreateInstance)real("vkCreateInstance"))(&c, a, out);
}

PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance i, const char *name)
{
    if (!strcmp(name, "vkCreateInstance"))
        return (PFN_vkVoidFunction)create_instance;
    return ((PFN_vkGetInstanceProcAddr)real("vkGetInstanceProcAddr"))(i, name);
}

// The displays plugged in now, as slots that keep their number.
static int plugged(int *slots)
{
    int n = 0;
    char line[64];
    FILE *f = fopen(getenv("FAKE_DISPLAYS"), "r");
    while (f && n < MAX && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!*line)
            continue;
        int s = 0;
        while (s < MAX - 1 && names[s][0] && strcmp(names[s], line))
            s++;
        strcpy(names[s], line);
        slots[n++] = s;
    }
    if (f)
        fclose(f);
    return n;
}

VkResult vkGetPhysicalDeviceDisplayPropertiesKHR(VkPhysicalDevice d, uint32_t *n, VkDisplayPropertiesKHR *p)
{
    (void)d;
    pthread_mutex_lock(&m);
    int s[MAX], k = plugged(s);
    for (int i = 0; p && i < k && i < (int)*n; i++) {
        memset(&p[i], 0, sizeof p[i]);
        p[i].display = handle(s[i]);
        p[i].displayName = names[s[i]];
    }
    *n = (uint32_t)k;
    pthread_mutex_unlock(&m);
    return VK_SUCCESS;
}

VkResult vkGetDisplayModePropertiesKHR(VkPhysicalDevice d, VkDisplayKHR x, uint32_t *n, VkDisplayModePropertiesKHR *p)
{
    static const uint32_t w[] = {640, 640, 1920, 3840}, h[] = {360, 360, 1080, 2160}, hz[] = {23976, 59940, 60000, 60000};
    (void)d;
    for (uint32_t i = 0; p && i < 4 && i < *n; i++) {
        p[i].displayMode = (VkDisplayModeKHR)((uintptr_t)x * 16 + i);
        p[i].parameters.visibleRegion = (VkExtent2D){w[i], h[i]};
        p[i].parameters.refreshRate = hz[i];
    }
    *n = 4;
    return VK_SUCCESS;
}

VkResult vkGetPhysicalDeviceDisplayPlanePropertiesKHR(VkPhysicalDevice d, uint32_t *n, VkDisplayPlanePropertiesKHR *p)
{
    (void)d;
    for (uint32_t i = 0; p && i < MAX && i < *n; i++)
        memset(&p[i], 0, sizeof p[i]); // like a driver that does not say what is shown where
    *n = MAX;
    return VK_SUCCESS;
}

VkResult vkGetDisplayPlaneSupportedDisplaysKHR(VkPhysicalDevice d, uint32_t plane, uint32_t *n, VkDisplayKHR *p)
{
    (void)d;
    (void)plane;
    for (int i = 0; p && i < MAX && i < (int)*n; i++)
        p[i] = handle(i);
    *n = MAX;
    return VK_SUCCESS;
}

VkResult vkCreateDisplayPlaneSurfaceKHR(VkInstance i, const VkDisplaySurfaceCreateInfoKHR *ci,
                                        const VkAllocationCallbacks *a, VkSurfaceKHR *out)
{
    PFN_vkCreateHeadlessSurfaceEXT make =
        (PFN_vkCreateHeadlessSurfaceEXT)vkGetInstanceProcAddr(i, "vkCreateHeadlessSurfaceEXT");
    VkHeadlessSurfaceCreateInfoEXT h = {.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    pthread_mutex_lock(&m);
    if (on_plane[ci->planeIndex]) {
        fprintf(stderr, "fake displays: plane %u used twice\n", ci->planeIndex);
        abort();
    }
    VkResult r = make(i, &h, a, out);
    if (r == VK_SUCCESS)
        on_plane[ci->planeIndex] = *out;
    fprintf(stderr, "fake displays: display %d on plane %u, %ux%u\n",
            (int)((uintptr_t)ci->displayMode / 16 - 0x100), ci->planeIndex, ci->imageExtent.width, ci->imageExtent.height);
    pthread_mutex_unlock(&m);
    return r;
}

void vkDestroySurfaceKHR(VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a)
{
    pthread_mutex_lock(&m);
    for (int k = 0; k < MAX; k++)
        if (on_plane[k] == s)
            on_plane[k] = VK_NULL_HANDLE;
    pthread_mutex_unlock(&m);
    ((PFN_vkDestroySurfaceKHR)real("vkDestroySurfaceKHR"))(i, s, a);
}
