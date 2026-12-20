/* OpenXR host for A Link Between Screens, VR stages 0 and 1 (docs\F4-OPENXR-DESIGN.md): an OpenXR session beside the flat game; the
 * game's own two eye pictures (the top screen's left and right images, un-rotated by video.c's hi_screen) are copied into two
 * swapchains and shown on world-locked quad layers.
 *
 * Ported from PilotwingsResortVR (F:\PilotwingsResort\PilotwingsResortVR, GPL-3.0), file recomp/runtime/vr_xr.c at commit
 * 07683f2a4cd443b47a79cc9eed28b72a856f7268. Same author as this fork. This file is GPL-3.0-or-later like the rest of the fork.
 * Changes from the source: switch PWR_ALBW_VR (stage number, 1 = quads); the session always uses its own VkQueue (queue index 1 of
 * the graphics family; the "shared queue" mode, the COLORTEST/SWAPFMT/lock-span diagnostics and the 400x240 constants are gone);
 * the quad's height comes from the eye image's own size; the XR-queue lock is video.c's video_xr_lock (the game's queue lock,
 * without its stage labels); statistics once every 300 XR frames.
 * The OpenXR headers are vendored in externals/openxr (Khronos, Apache-2.0 OR MIT).
 *
 * Switch: environment PWR_ALBW_VR=1 (or a higher stage number: only stage 1 exists yet). Unset or 0: nothing in this file runs
 * (no DLL load, no thread, no Vulkan extension, no log line).
 * Loader: no link dependency. If openxr_loader.dll sits beside the exe it is used; otherwise the active runtime is read from
 * HKLM\SOFTWARE\Khronos\OpenXR\1 (ActiveRuntime, or env XR_RUNTIME_JSON), its library_path is loaded and
 * xrNegotiateLoaderRuntimeInterface gives the getInstanceProcAddr.
 * Locks: xr_queue_lock (xq_mx) is held around every XR call that may use the runtime's queue: session begin/end, xrBeginFrame,
 * xrEndFrame, swapchain create/destroy/acquire/wait/release. When swapchains are made or destroyed the game's queue lock
 * (video_xr_lock) is taken first (order: video, then xr; never the reverse). The game's 60 Hz loop is never paced by the XR thread.
 * Log lines go to stderr (the session log), prefixed "vr:". */
#include "vr_xr.h"
#define XR_NO_PROTOTYPES
#define XR_USE_GRAPHICS_API_VULKAN
#include "openxr.h"
#include "openxr_platform.h"
#include "openxr_loader_negotiation.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern void video_xr_lock(void);     /* video.c: the game's queue lock, no stage labels */
extern void video_xr_unlock(void);
extern unsigned g_gsp_top_swaps, g_vid_presented;

#define PFN_LIST(X) \
    X(xrEnumerateInstanceExtensionProperties) X(xrCreateInstance) X(xrDestroyInstance) X(xrGetInstanceProperties) \
    X(xrResultToString) X(xrGetSystem) X(xrGetSystemProperties) X(xrEnumerateViewConfigurationViews) \
    X(xrEnumerateEnvironmentBlendModes) X(xrCreateSession) X(xrDestroySession) X(xrCreateReferenceSpace) X(xrDestroySpace) \
    X(xrPollEvent) X(xrBeginSession) X(xrEndSession) X(xrRequestExitSession) X(xrWaitFrame) X(xrBeginFrame) X(xrEndFrame) \
    X(xrLocateSpace) X(xrEnumerateSwapchainFormats) X(xrCreateSwapchain) X(xrDestroySwapchain) X(xrEnumerateSwapchainImages) \
    X(xrAcquireSwapchainImage) X(xrWaitSwapchainImage) X(xrReleaseSwapchainImage) \
    X(xrGetVulkanGraphicsRequirements2KHR) X(xrCreateVulkanInstanceKHR) X(xrGetVulkanGraphicsDevice2KHR) X(xrCreateVulkanDeviceKHR)
#define X(n) static PFN_##n n;
PFN_LIST(X)
#undef X
static PFN_xrGetInstanceProcAddr xr_gipa;

static XrInstance g_inst;
static XrSystemId g_sys;
static XrSession g_sess;
static XrSpace g_space, g_head_space;   /* LOCAL (or STAGE) space; VIEW space for the initial head pose */
static XrEnvironmentBlendMode g_blend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
static XrGraphicsRequirementsVulkan2KHR g_req;
static int g_loaded, g_active;   /* g_active: set once init succeeded, cleared on abort */
static pthread_t g_thr;
static volatile int g_thr_started, g_stop, g_running;   /* g_running: xrBeginSession done, not yet stopping */

static int g_gv;    /* main thread only: it holds the game's queue lock (swapchains made or destroyed) */
static int g_xh;    /* main thread only: it holds xr_queue_lock */
static pthread_mutex_t xq_mx = PTHREAD_MUTEX_INITIALIZER;   /* xr_queue_lock */
static void xq_lock(void) { pthread_mutex_lock(&xq_mx); }
static void xq_unlock(void) { pthread_mutex_unlock(&xq_mx); }

static void vlog(const char *fmt, ...) {
    char b[768]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    fprintf(stderr, "vr: %s\n", b);
}
static const char *rs(XrResult r) {
    static __thread char buf[XR_MAX_RESULT_STRING_SIZE + 16];
    char s[XR_MAX_RESULT_STRING_SIZE]; s[0] = 0;
    if (xrResultToString && g_inst && xrResultToString(g_inst, r, s) == XR_SUCCESS && s[0]) snprintf(buf, sizeof buf, "%s (%d)", s, (int)r);
    else snprintf(buf, sizeof buf, "XrResult %d", (int)r);
    return buf;
}
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* PWR_ALBW_VR: 0 or unset = off; 1 = stage 1 (quads). Higher stages are not built yet: they run as stage 1. */
int vr_xr_enabled(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_VR"); v = e && atoi(e) >= 1 ? 1 : 0; }
    return v;
}

/* ---------------- loading the runtime ---------------- */
#ifdef _WIN32
typedef HMODULE lib_t;
static lib_t lib_open(const char *p) { return LoadLibraryExA(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH); }
static void *lib_sym(lib_t l, const char *n) { return (void *)GetProcAddress(l, n); }
#else
typedef void *lib_t;
static lib_t lib_open(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(lib_t l, const char *n) { return dlsym(l, n); }
#endif

/* "library_path" value of a runtime manifest (unescapes \\ \/ \"); returns 0 on success */
static int json_library_path(const char *json, char *out, size_t cap) {
    const char *p = strstr(json, "\"library_path\"");
    if (!p) return -1;
    p = strchr(p + 14, ':'); if (!p) return -1;
    p = strchr(p, '"'); if (!p) return -1;
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
    return n ? 0 : -1;
}

static int load_runtime(void) {
    char dllpath[1024] = "", exedir[1024] = "";
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, exedir, sizeof exedir);
    if (n > 0 && n < sizeof exedir) { char *s = strrchr(exedir, '\\'); if (s) *s = 0; } else exedir[0] = 0;
    if (exedir[0]) {
        snprintf(dllpath, sizeof dllpath, "%s\\openxr_loader.dll", exedir);
        DWORD at = GetFileAttributesA(dllpath);
        if (at != INVALID_FILE_ATTRIBUTES) {
            lib_t l = lib_open(dllpath);
            xr_gipa = l ? (PFN_xrGetInstanceProcAddr)lib_sym(l, "xrGetInstanceProcAddr") : NULL;
            if (xr_gipa) { vlog("loader: using openxr_loader.dll beside the exe: %s", dllpath); return 0; }
            vlog("loader: %s exists but did not load or has no xrGetInstanceProcAddr (error %lu); trying the active runtime", dllpath, (unsigned long)GetLastError());
        }
    }
#endif
    char json[1024] = "";
    const char *env = getenv("XR_RUNTIME_JSON");
    if (env && *env) { snprintf(json, sizeof json, "%s", env); vlog("loader: runtime manifest from XR_RUNTIME_JSON: %s", json); }
#ifdef _WIN32
    else {
        HKEY k; DWORD sz = sizeof json - 1, type = 0;
        LONG e = RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1", 0, KEY_READ | KEY_WOW64_64KEY, &k);
        if (e == ERROR_SUCCESS) {
            e = RegQueryValueExA(k, "ActiveRuntime", NULL, &type, (BYTE *)json, &sz);
            RegCloseKey(k);
            if (e == ERROR_SUCCESS && type == REG_SZ) json[sz < sizeof json ? sz : sizeof json - 1] = 0; else json[0] = 0;
        }
        if (!json[0]) { vlog("loader: FAILED: no ActiveRuntime in HKLM\\SOFTWARE\\Khronos\\OpenXR\\1 (registry error %ld)", (long)e); return -1; }
        vlog("loader: ActiveRuntime manifest: %s", json);
    }
#else
    else { vlog("loader: FAILED: set XR_RUNTIME_JSON (no registry on this platform)"); return -1; }
#endif
    FILE *f = fopen(json, "rb");
    if (!f) { vlog("loader: FAILED: cannot open manifest %s", json); return -1; }
    char *buf = calloc(1, 65536); size_t rd = fread(buf, 1, 65535, f); fclose(f); (void)rd;
    char lp[1024];
    int pe = json_library_path(buf, lp, sizeof lp);
    free(buf);
    if (pe) { vlog("loader: FAILED: no runtime.library_path in %s", json); return -1; }
    int absolute = lp[0] == '/' || lp[0] == '\\' || (lp[0] && lp[1] == ':');
    if (absolute) snprintf(dllpath, sizeof dllpath, "%s", lp);
    else {
        char dir[1024]; snprintf(dir, sizeof dir, "%s", json);
        char *s = strrchr(dir, '\\'), *s2 = strrchr(dir, '/'); if (s2 > s) s = s2;
        if (s) *s = 0; else strcpy(dir, ".");
        snprintf(dllpath, sizeof dllpath, "%s\\%s", dir, lp);
    }
    lib_t l = lib_open(dllpath);
    if (!l) {
#ifdef _WIN32
        vlog("loader: FAILED: LoadLibrary(%s) error %lu", dllpath, (unsigned long)GetLastError());
#else
        vlog("loader: FAILED: dlopen(%s)", dllpath);
#endif
        return -1;
    }
    PFN_xrNegotiateLoaderRuntimeInterface neg = (PFN_xrNegotiateLoaderRuntimeInterface)lib_sym(l, "xrNegotiateLoaderRuntimeInterface");
    if (!neg) { vlog("loader: FAILED: %s has no xrNegotiateLoaderRuntimeInterface", dllpath); return -1; }
    XrNegotiateLoaderInfo li; memset(&li, 0, sizeof li);
    li.structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO; li.structVersion = XR_LOADER_INFO_STRUCT_VERSION; li.structSize = sizeof li;
    li.minInterfaceVersion = 1; li.maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    li.minApiVersion = XR_MAKE_VERSION(1, 0, 0); li.maxApiVersion = XR_MAKE_VERSION(1, 0x3ff, 0xfff);
    XrNegotiateRuntimeRequest rq; memset(&rq, 0, sizeof rq);
    rq.structType = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST; rq.structVersion = XR_RUNTIME_INFO_STRUCT_VERSION; rq.structSize = sizeof rq;
    XrResult r = neg(&li, &rq);
    if (r != XR_SUCCESS || !rq.getInstanceProcAddr) { vlog("loader: FAILED: xrNegotiateLoaderRuntimeInterface in %s returned %d", dllpath, (int)r); return -1; }
    xr_gipa = rq.getInstanceProcAddr;
    vlog("loader: negotiated with the runtime DLL %s (interface version %u, API %u.%u.%u)", dllpath, rq.runtimeInterfaceVersion,
         XR_VERSION_MAJOR(rq.runtimeApiVersion), XR_VERSION_MINOR(rq.runtimeApiVersion), XR_VERSION_PATCH(rq.runtimeApiVersion));
    return 0;
}

static int load_global_procs(void) {   /* before the instance exists */
    if (xr_gipa(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction *)&xrEnumerateInstanceExtensionProperties) != XR_SUCCESS ||
        xr_gipa(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction *)&xrCreateInstance) != XR_SUCCESS) {
        vlog("init: FAILED: runtime has no xrCreateInstance / xrEnumerateInstanceExtensionProperties"); return -1;
    }
    return 0;
}
static int load_instance_procs(void) {
    int bad = 0;
#define X(n) if (strcmp(#n, "xrEnumerateInstanceExtensionProperties") && strcmp(#n, "xrCreateInstance") && \
                 xr_gipa(g_inst, #n, (PFN_xrVoidFunction *)&n) != XR_SUCCESS) { vlog("init: FAILED: runtime has no %s", #n); bad = 1; }
    PFN_LIST(X)
#undef X
    return bad ? -1 : 0;
}

/* ---------------- the instance ---------------- */
void vr_xr_abort(void) {
    if (g_inst && xrDestroyInstance) xrDestroyInstance(g_inst);
    g_inst = XR_NULL_HANDLE; g_active = 0;
    vlog("abort: OpenXR host given up, the game continues flat");
}

static void list_switches(void) {   /* F0 lesson 10: stale switches confounded runs */
    char b[1024]; size_t o = 0; b[0] = 0;
    for (char **e = environ; e && *e; e++)
        if (!strncmp(*e, "PWR_ALBW_VR", 11) && o < sizeof b - 160) o += (size_t)snprintf(b + o, sizeof b - o, "%s%s", o ? " " : "", *e);
    vlog("switches: %s", o ? b : "(none)");
}

int vr_xr_init(void) {
    if (!vr_xr_enabled()) return -1;
    if (g_active) return 0;
    list_switches();
    vlog("PWR_ALBW_VR on: starting the OpenXR host (stage 1: session, the game's eye images on quad layers); PWR_ALBW_VR_IGNORE_VKMAX=%s",
         getenv("PWR_ALBW_VR_IGNORE_VKMAX") && !strcmp(getenv("PWR_ALBW_VR_IGNORE_VKMAX"), "1") ? "1 (on)" : "off");
    if (!g_loaded) { if (load_runtime() || load_global_procs()) { vlog("init: FAILED: no OpenXR runtime; the game continues flat"); return -1; } g_loaded = 1; }
    uint32_t ne = 0; int have = 0;
    XrResult r = xrEnumerateInstanceExtensionProperties(NULL, 0, &ne, NULL);
    if (r == XR_SUCCESS && ne) {
        XrExtensionProperties *ep = calloc(ne, sizeof *ep);
        for (uint32_t i = 0; i < ne; i++) ep[i].type = XR_TYPE_EXTENSION_PROPERTIES;
        if (xrEnumerateInstanceExtensionProperties(NULL, ne, &ne, ep) == XR_SUCCESS)
            for (uint32_t i = 0; i < ne; i++) if (!strcmp(ep[i].extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME)) have = 1;
        free(ep);
    }
    vlog("init: runtime lists %u instance extensions; %s %s", ne, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, have ? "present" : "MISSING");
    if (!have) { vlog("init: FAILED (XrResult of the extension list: %s); the game continues flat", rs(r)); return -1; }
    const char *exts[] = { XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME };
    XrInstanceCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.type = XR_TYPE_INSTANCE_CREATE_INFO;
    snprintf(ci.applicationInfo.applicationName, sizeof ci.applicationInfo.applicationName, "albsVR");
    ci.applicationInfo.applicationVersion = 1;
    snprintf(ci.applicationInfo.engineName, sizeof ci.applicationInfo.engineName, "albs-vr");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = 1; ci.enabledExtensionNames = exts;
    r = xrCreateInstance(&ci, &g_inst);
    if (r != XR_SUCCESS) { vlog("init: FAILED xrCreateInstance: %s; the game continues flat", rs(r)); g_inst = XR_NULL_HANDLE; return -1; }
    if (load_instance_procs()) { vr_xr_abort(); return -1; }
    XrInstanceProperties ip = { XR_TYPE_INSTANCE_PROPERTIES };
    r = xrGetInstanceProperties(g_inst, &ip);
    vlog("init: xrCreateInstance OK; runtime \"%s\" %u.%u.%u (xrGetInstanceProperties: %s)", ip.runtimeName,
         XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion), rs(r));
    XrSystemGetInfo si = { XR_TYPE_SYSTEM_GET_INFO }; si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    r = xrGetSystem(g_inst, &si, &g_sys);
    if (r != XR_SUCCESS) { vlog("init: FAILED xrGetSystem (HMD): %s; the game continues flat", rs(r)); vr_xr_abort(); return -1; }
    XrSystemProperties sp = { XR_TYPE_SYSTEM_PROPERTIES };
    r = xrGetSystemProperties(g_inst, g_sys, &sp);
    vlog("init: xrGetSystem OK; system \"%s\" (xrGetSystemProperties: %s)", r == XR_SUCCESS ? sp.systemName : "?", rs(r));
    g_req.type = XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR;
    r = xrGetVulkanGraphicsRequirements2KHR(g_inst, g_sys, &g_req);
    if (r != XR_SUCCESS) { vlog("init: FAILED xrGetVulkanGraphicsRequirements2KHR: %s; the game continues flat", rs(r)); vr_xr_abort(); return -1; }
    vlog("init: runtime accepts Vulkan %u.%u.%u to %u.%u.%u", XR_VERSION_MAJOR(g_req.minApiVersionSupported), XR_VERSION_MINOR(g_req.minApiVersionSupported),
         XR_VERSION_PATCH(g_req.minApiVersionSupported), XR_VERSION_MAJOR(g_req.maxApiVersionSupported), XR_VERSION_MINOR(g_req.maxApiVersionSupported),
         XR_VERSION_PATCH(g_req.maxApiVersionSupported));
    uint32_t nv = 0;
    r = xrEnumerateViewConfigurationViews(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &nv, NULL);
    if (r == XR_SUCCESS && nv) {
        XrViewConfigurationView *v = calloc(nv, sizeof *v);
        for (uint32_t i = 0; i < nv; i++) v[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
        r = xrEnumerateViewConfigurationViews(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, nv, &nv, v);
        if (r == XR_SUCCESS)
            for (uint32_t i = 0; i < nv; i++)
                vlog("init: stereo view %u: recommended %ux%u, max %ux%u, recommended samples %u, max swapchain samples %u", i, v[i].recommendedImageRectWidth,
                     v[i].recommendedImageRectHeight, v[i].maxImageRectWidth, v[i].maxImageRectHeight, v[i].recommendedSwapchainSampleCount, v[i].maxSwapchainSampleCount);
        free(v);
    }
    if (r != XR_SUCCESS || !nv) vlog("init: xrEnumerateViewConfigurationViews(stereo): %s, %u views", rs(r), nv);
    uint32_t nb = 0; XrEnvironmentBlendMode bm[8];
    r = xrEnumerateEnvironmentBlendModes(g_inst, g_sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &nb, bm);
    if (r == XR_SUCCESS && nb) {
        int op = 0; char s[128] = ""; size_t o = 0;
        for (uint32_t i = 0; i < nb && o < 100; i++) { o += (size_t)snprintf(s + o, sizeof s - o, "%s%d", i ? "," : "", (int)bm[i]); if (bm[i] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE) op = 1; }
        g_blend = op ? XR_ENVIRONMENT_BLEND_MODE_OPAQUE : bm[0];
        vlog("init: blend modes [%s] (1=opaque 2=additive 3=alpha); using %d", s, (int)g_blend);
    } else vlog("init: xrEnumerateEnvironmentBlendModes: %s (%u modes); using opaque", rs(r), nb);
    g_active = 1;
    vlog("init: done");
    return 0;
}

/* ---------------- Vulkan through the runtime ---------------- */
VkResult vr_xr_create_vk_instance(const VkInstanceCreateInfo *ci, VkInstance *out) {
    if (!g_active) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t ours = ci->pApplicationInfo ? ci->pApplicationInfo->apiVersion : VK_API_VERSION_1_0;
    uint64_t o = VK_VERSION_MAJOR(ours) * 1000000ull + VK_VERSION_MINOR(ours) * 1000ull;   /* a Vulkan version: VK_ macros, not XR_ (bit layouts differ) */
    uint64_t mn = XR_VERSION_MAJOR(g_req.minApiVersionSupported) * 1000000ull + XR_VERSION_MINOR(g_req.minApiVersionSupported) * 1000ull;
    uint64_t mx = XR_VERSION_MAJOR(g_req.maxApiVersionSupported) * 1000000ull + XR_VERSION_MINOR(g_req.maxApiVersionSupported) * 1000ull;
    int ok = o >= mn && o <= mx;
    vlog("vulkan: our apiVersion %u.%u.%u vs runtime range %u.%u to %u.%u: %s", VK_VERSION_MAJOR(ours), VK_VERSION_MINOR(ours), VK_VERSION_PATCH(ours),
         XR_VERSION_MAJOR(g_req.minApiVersionSupported), XR_VERSION_MINOR(g_req.minApiVersionSupported), XR_VERSION_MAJOR(g_req.maxApiVersionSupported),
         XR_VERSION_MINOR(g_req.maxApiVersionSupported), ok ? "inside" : "OUTSIDE (falling back to flat)");
    if (!ok) {
        const char *e = getenv("PWR_ALBW_VR_IGNORE_VKMAX");
        if (e && !strcmp(e, "1") && o > mx) vlog("vulkan: above the runtime's max; PWR_ALBW_VR_IGNORE_VKMAX=1: trying anyway");   /* only the upper bound is waived */
        else return VK_ERROR_INCOMPATIBLE_DRIVER;
    }
    XrVulkanInstanceCreateInfoKHR xi; memset(&xi, 0, sizeof xi);
    xi.type = XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR; xi.systemId = g_sys; xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr; xi.vulkanCreateInfo = ci;
    VkResult vr = VK_SUCCESS;
    XrResult r = xrCreateVulkanInstanceKHR(g_inst, &xi, out, &vr);
    vlog("vulkan: xrCreateVulkanInstanceKHR: %s, VkResult %d", rs(r), (int)vr);
    if (r != XR_SUCCESS) return vr != VK_SUCCESS ? vr : VK_ERROR_INITIALIZATION_FAILED;
    return vr;
}

VkPhysicalDevice vr_xr_graphics_device(VkInstance inst) {
    if (!g_active) return NULL;
    XrVulkanGraphicsDeviceGetInfoKHR gi; memset(&gi, 0, sizeof gi);
    gi.type = XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR; gi.systemId = g_sys; gi.vulkanInstance = inst;
    VkPhysicalDevice pd = NULL;
    XrResult r = xrGetVulkanGraphicsDevice2KHR(g_inst, &gi, &pd);
    if (r != XR_SUCCESS || !pd) { vlog("vulkan: FAILED xrGetVulkanGraphicsDevice2KHR: %s (device %p)", rs(r), (void *)pd); return NULL; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    vlog("vulkan: xrGetVulkanGraphicsDevice2KHR: %s, physical device \"%s\" (Vulkan %u.%u.%u)", rs(r), pp.deviceName,
         VK_VERSION_MAJOR(pp.apiVersion), VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion));
    return pd;
}

VkResult vr_xr_create_vk_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *out) {
    if (!g_active) return VK_ERROR_INITIALIZATION_FAILED;
    XrVulkanDeviceCreateInfoKHR di; memset(&di, 0, sizeof di);
    di.type = XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR; di.systemId = g_sys; di.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    di.vulkanPhysicalDevice = phys; di.vulkanCreateInfo = ci;
    VkResult vr = VK_SUCCESS;
    XrResult r = xrCreateVulkanDeviceKHR(g_inst, &di, out, &vr);
    vlog("vulkan: xrCreateVulkanDeviceKHR: %s, VkResult %d", rs(r), (int)vr);
    if (r != XR_SUCCESS) return vr != VK_SUCCESS ? vr : VK_ERROR_INITIALIZATION_FAILED;
    return vr;
}

/* ---------------- the eye images on quad layers ---------------- */
#define FMT_SRGB 43    /* VK_FORMAT_R8G8B8A8_SRGB: the source is R8G8B8A8_UNORM, copied raw (F0 lesson 9: sRGB with a raw copy is right) */
static struct {
    int cfg_done, swapeyes; float quad_w, quad_dist;
    XrSwapchain sc[2]; XrSwapchainImageVulkan2KHR *imgs[2]; uint32_t nimg[2]; int64_t fmt; uint32_t w, h;
    int st[2]; uint32_t idx[2];   /* main thread: 0 not acquired, 1 acquired (wait pending), 2 acquired and waited for */
    int made, dead, released_once[2]; double made_t;   /* under xr_queue_lock */
    int pose_ok, pose_fallback; XrPosef pose; double pose_t0;   /* XR thread */
    int offered_logged, first_layers_logged;
    pthread_mutex_t mx;   /* the counters below */
    unsigned copies[2], skips[VR_SKIP_N], layer_frames, releases_total, layer_total;
    double iw_sum, iw_max; unsigned iw_n;
    double xw_sum, xw_max, fw_sum, fw_max; unsigned xw_n, fw_n, fw_to;   /* main thread: xr_queue_lock wait; release fence wait */
    double tm[3][3];   /* XR thread: sum, max, count of xrWaitFrame, xrBeginFrame, xrEndFrame (the call itself, ms) */
} P = { .mx = PTHREAD_MUTEX_INITIALIZER };

static void pic_cfg(void) {
    if (P.cfg_done) return;
    P.cfg_done = 1;
    const char *e = getenv("PWR_ALBW_VR_SWAPEYES"); P.swapeyes = e && !strcmp(e, "1");
    P.quad_dist = 2.0f; P.quad_w = 1.4f;
    e = getenv("PWR_ALBW_VR_QUAD");   /* <distance m>,<width m> */
    if (e && *e) {
        char *end; double d = strtod(e, &end);
        if (d > 0.2 && d < 50) P.quad_dist = (float)d;
        if (*end == ',') { double w = strtod(end + 1, NULL); if (w > 0.05 && w < 50) P.quad_w = (float)w; }
    }
}
int vr_xr_pic_enabled(void) { return g_active && g_running && !P.dead; }

static void tm_add(int k, double v) { double *t = P.tm[k]; t[0] += v; if (v > t[1]) t[1] = v; t[2] += 1.0; }   /* XR thread only */
static void stat_add_d(double *sum, double *mx, unsigned *n, double v) {
    pthread_mutex_lock(&P.mx); *sum += v; if (v > *mx) *mx = v; (*n)++; pthread_mutex_unlock(&P.mx);
}
void vr_xr_pic_skip(int reason) {
    if (reason < 0 || reason >= VR_SKIP_N) return;
    pthread_mutex_lock(&P.mx); P.skips[reason]++; pthread_mutex_unlock(&P.mx);
}
void vr_xr_pic_note_source(int eye, uint32_t addr, uint32_t w, uint32_t h) {   /* main thread */
    static struct { int init; uint32_t addr, w, h; } last[2]; static int n;
    if (eye < 0 || eye > 1) return;
    if (last[eye].init && last[eye].addr == addr && last[eye].w == w && last[eye].h == h) return;
    last[eye].init = 1; last[eye].addr = addr; last[eye].w = w; last[eye].h = h;
    if (n++ >= 24) return;
    char hi[64]; if (w) snprintf(hi, sizeof hi, "image %ux%u", w, h); else snprintf(hi, sizeof hi, "no per-eye image");
    vlog("eye source: %s eye framebuffer 0x%08x, %s (aspect %.3f)%s", eye ? "right" : "left", addr, hi, h ? (double)w / (double)h : 0.0,
         eye && last[0].init && addr == last[0].addr ? " (same address as the left eye)" : "");
}

/* xr_queue_lock held (and the game's queue lock when called from the main thread outside the dance's reach) */
static void pic_destroy_locked(void) {
    int dance = !g_gv, had = g_xh;   /* no game queue lock yet: take it first (lock order video, xr); xr_queue_lock may or may not be held */
    if (dance) { if (had) xq_unlock(); video_xr_lock(); xq_lock(); }
    for (int e = 0; e < 2; e++) {
        if (!P.sc[e]) continue;
        if (P.st[e] == 1) { XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = 100000000; XrResult r = xrWaitSwapchainImage(P.sc[e], &wi); if (r != XR_SUCCESS) vlog("teardown: xrWaitSwapchainImage(%d): %s", e, rs(r)); else P.st[e] = 2; }
        if (P.st[e] >= 1) { XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO }; XrResult r = xrReleaseSwapchainImage(P.sc[e], &ri); if (r != XR_SUCCESS) vlog("teardown: xrReleaseSwapchainImage(%d): %s", e, rs(r)); }
        P.st[e] = 0;
        XrResult r = xrDestroySwapchain(P.sc[e]); vlog("swapchain: xrDestroySwapchain(%d): %s", e, rs(r));
        P.sc[e] = XR_NULL_HANDLE; free(P.imgs[e]); P.imgs[e] = NULL; P.nimg[e] = 0;
    }
    P.made = 0; P.released_once[0] = P.released_once[1] = 0; P.pose_ok = 0;
    if (dance) { if (!had) xq_unlock(); video_xr_unlock(); }
}
static void pic_kill_locked(const char *call, XrResult r) {
    vlog("FAILED %s: %s; the headset picture path is disabled, empty frames only, the flat game continues", call, rs(r));
    P.dead = 1; pic_destroy_locked();
}
static const char *fmt_name(int64_t f) {
    switch (f) { case 37: return "R8G8B8A8_UNORM"; case 43: return "R8G8B8A8_SRGB"; case 44: return "B8G8R8A8_UNORM"; case 50: return "B8G8R8A8_SRGB";
                 case 64: return "A2B10G10R10_UNORM"; case 91: return "R16G16B16A16_UNORM"; case 97: return "R16G16B16A16_SFLOAT"; case 124: return "D16_UNORM";
                 case 126: return "D32_SFLOAT"; case 129: return "D24_UNORM_S8_UINT"; case 130: return "D32_SFLOAT_S8_UINT"; default: return "?"; }
}
/* the game's queue lock and xr_queue_lock held (or the dance of pic_destroy_locked); 0 = ok */
static int pic_create_locked(uint32_t w, uint32_t h) {
    uint32_t nf = 0; XrResult r = xrEnumerateSwapchainFormats(g_sess, 0, &nf, NULL);
    if (r != XR_SUCCESS || !nf) { pic_kill_locked("xrEnumerateSwapchainFormats", r); return -1; }
    int64_t *fm = calloc(nf, sizeof *fm);
    r = xrEnumerateSwapchainFormats(g_sess, nf, &nf, fm);
    if (r != XR_SUCCESS) { free(fm); pic_kill_locked("xrEnumerateSwapchainFormats(2)", r); return -1; }
    int have_srgb = 0;
    if (!P.offered_logged) {
        P.offered_logged = 1; char b[700]; size_t o = 0; b[0] = 0;
        for (uint32_t i = 0; i < nf && o < sizeof b - 48; i++) o += (size_t)snprintf(b + o, sizeof b - o, "%s%lld(%s)", i ? ", " : "", (long long)fm[i], fmt_name(fm[i]));
        vlog("swapchain: runtime offers %u formats: %s", nf, b);
    }
    for (uint32_t i = 0; i < nf; i++) if (fm[i] == FMT_SRGB) have_srgb = 1;
    free(fm);
    if (!have_srgb) {
        vlog("swapchain: FAILED: the runtime offers no R8G8B8A8_SRGB (43) format (a raw copy into BGRA would swap channels); the headset picture path is disabled");
        P.dead = 1; return -1;
    }
    P.fmt = FMT_SRGB;
    for (int e = 0; e < 2; e++) {
        XrSwapchainCreateInfo ci = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT; ci.format = P.fmt; ci.sampleCount = 1;
        ci.width = w; ci.height = h; ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
        r = xrCreateSwapchain(g_sess, &ci, &P.sc[e]);
        if (r != XR_SUCCESS) { P.sc[e] = XR_NULL_HANDLE; pic_kill_locked(e ? "xrCreateSwapchain(1)" : "xrCreateSwapchain(0)", r); return -1; }
        uint32_t n = 0; r = xrEnumerateSwapchainImages(P.sc[e], 0, &n, NULL);
        if (r != XR_SUCCESS || !n) { pic_kill_locked("xrEnumerateSwapchainImages", r); return -1; }
        P.imgs[e] = calloc(n, sizeof *P.imgs[e]);
        for (uint32_t i = 0; i < n; i++) P.imgs[e][i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR;
        r = xrEnumerateSwapchainImages(P.sc[e], n, &n, (XrSwapchainImageBaseHeader *)P.imgs[e]);
        if (r != XR_SUCCESS) { pic_kill_locked("xrEnumerateSwapchainImages(2)", r); return -1; }
        P.nimg[e] = n;
        vlog("swapchain %d: %ux%u (the eye image's own size), format %lld (%s), %u images", e, w, h, (long long)P.fmt, fmt_name(P.fmt), n);
    }
    P.w = w; P.h = h; P.made = 1; P.made_t = now_s(); P.st[0] = P.st[1] = 0;
    return 0;
}

static void xq_lock_timed(void) {   /* main thread */
    double t = now_s(); xq_lock(); g_xh = 1; stat_add_d(&P.xw_sum, &P.xw_max, &P.xw_n, (now_s() - t) * 1000.0);
}
static void xqh_unlock(void) { g_xh = 0; xq_unlock(); }
void vr_xr_note_fence_wait(double ms, int timed_out) {
    static int logged;
    pthread_mutex_lock(&P.mx); P.fw_sum += ms; if (ms > P.fw_max) P.fw_max = ms; P.fw_n++; if (timed_out) P.fw_to++; pthread_mutex_unlock(&P.mx);
    if (timed_out && logged++ < 10) vlog("release fence wait timed out (%.1f ms); releasing the swapchain images anyway", ms);
}

/* the game's queue lock (only when swapchains are made or destroyed) and xr_queue_lock held by the caller */
static int pic_acquire_body(uint32_t w, uint32_t h, VkImage out[2]) {
    if (P.dead || !g_sess) return -1;
    if (P.made && (P.w != w || P.h != h)) { vlog("eye image size changed %ux%u -> %ux%u: new swapchains", P.w, P.h, w, h); pic_destroy_locked(); }
    if (!P.made && pic_create_locked(w, h)) return -1;
    for (int e = 0; e < 2; e++) {
        if (P.st[e] == 0) {
            XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            XrResult r = xrAcquireSwapchainImage(P.sc[e], &ai, &P.idx[e]);
            if (r != XR_SUCCESS) { vr_xr_pic_skip(VR_SKIP_ACQUIRE_FAIL); pic_kill_locked(e ? "xrAcquireSwapchainImage(1)" : "xrAcquireSwapchainImage(0)", r); return -1; }
            P.st[e] = 1;
        }
        if (P.st[e] == 1) {
            XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = 100000000;
            double t2 = now_s(); XrResult r = xrWaitSwapchainImage(P.sc[e], &wi);
            stat_add_d(&P.iw_sum, &P.iw_max, &P.iw_n, (now_s() - t2) * 1000.0);
            if (r == XR_TIMEOUT_EXPIRED) { vr_xr_pic_skip(VR_SKIP_WAIT_TIMEOUT); return -1; }   /* stays acquired, waited for again next frame */
            if (r != XR_SUCCESS) { pic_kill_locked(e ? "xrWaitSwapchainImage(1)" : "xrWaitSwapchainImage(0)", r); return -1; }
            P.st[e] = 2;
        }
    }
    for (int e = 0; e < 2; e++) out[e] = P.imgs[e][P.idx[e]].image;
    return 0;
}

int vr_xr_pic_acquire(uint32_t w, uint32_t h, VkImage out[2]) {   /* main thread, scan lock held */
    pic_cfg();
    int big = !P.made || P.w != w || P.h != h;   /* swapchains will be (re)made: the game's queue lock too, taken first */
    if (big) { video_xr_lock(); g_gv = 1; }
    xq_lock_timed();
    int rc = pic_acquire_body(w, h, out);
    xqh_unlock();
    if (g_gv) { g_gv = 0; video_xr_unlock(); }
    return rc;
}

void vr_xr_pic_release(void) {   /* main thread, after the submit and the fence wait */
    xq_lock_timed();
    for (int e = 0; e < 2 && P.made; e++) {
        if (P.st[e] != 2) continue;
        XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        XrResult r = xrReleaseSwapchainImage(P.sc[e], &ri);
        if (r != XR_SUCCESS) { pic_kill_locked(e ? "xrReleaseSwapchainImage(1)" : "xrReleaseSwapchainImage(0)", r); break; }
        P.st[e] = 0; P.released_once[e] = 1;
        pthread_mutex_lock(&P.mx); P.copies[e]++; P.releases_total++; pthread_mutex_unlock(&P.mx);
    }
    xqh_unlock();
}

/* XR thread: the quad pose, once, ahead of the initial head position (yaw only, level) */
static void pic_latch_pose(XrTime t) {
    if (P.pose_ok) return;
    XrPosef pz; memset(&pz, 0, sizeof pz); pz.orientation.w = 1.0f;
    double hx = 0, hy = 0, hz = 0, th = 0; int got = 0;
    if (g_head_space) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrResult r = xrLocateSpace(g_head_space, g_space, t, &loc);
        if (XR_SUCCEEDED(r) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
            double x = loc.pose.orientation.x, y = loc.pose.orientation.y, z = loc.pose.orientation.z, w = loc.pose.orientation.w;
            double fx = -2 * (x * z + w * y), fz = -(1 - 2 * (x * x + y * y)), n = sqrt(fx * fx + fz * fz);
            if (n < 1e-4) { fx = 0; fz = -1; } else { fx /= n; fz /= n; }
            th = atan2(-fx, -fz); hx = loc.pose.position.x + P.quad_dist * fx; hy = loc.pose.position.y; hz = loc.pose.position.z + P.quad_dist * fz; got = 1;
        }
    }
    if (!got) {
        if (P.pose_t0 == 0) P.pose_t0 = now_s();
        if (now_s() - P.pose_t0 < 3.0) return;   /* keep trying for 3 s */
        hz = -P.quad_dist; P.pose_fallback = 1;
    }
    pz.position.x = (float)hx; pz.position.y = (float)hy; pz.position.z = (float)hz;
    pz.orientation.x = 0; pz.orientation.y = (float)sin(th / 2); pz.orientation.z = 0; pz.orientation.w = (float)cos(th / 2);
    P.pose = pz; P.pose_ok = 1;
    vlog("quad pose %s: position (%.2f, %.2f, %.2f) in LOCAL space, yaw %.1f deg, width %.2f m, height %.2f m (from the eye image %ux%u), distance %.2f m",
         got ? "latched ahead of the initial head position" : "FALLBACK (head pose not available)", hx, hy, hz, th * 57.29578, P.quad_w,
         P.w ? P.quad_w * (float)P.h / (float)P.w : 0.f, P.w, P.h, P.quad_dist);
}
/* xr_queue_lock held; fills quads/lp, returns the layer count (0: nothing to show yet) */
static int pic_build_layers(XrCompositionLayerQuad quads[2], const XrCompositionLayerBaseHeader *lp[2]) {
    if (P.dead || !P.made || !P.released_once[0] || !P.released_once[1] || !P.pose_ok) return 0;
    if (now_s() - P.made_t < 1.0) return 0;   /* SteamVR first-layer delay (TTT: 1000 ms after the swapchains were made) */
    float hgt = P.quad_w * (float)P.h / (float)P.w;   /* the eye image's own shape, not a constant */
    for (int i = 0; i < 2; i++) {
        XrCompositionLayerQuad *q = &quads[i]; memset(q, 0, sizeof *q);
        q->type = XR_TYPE_COMPOSITION_LAYER_QUAD; q->space = g_space; q->pose = P.pose;
        q->size.width = P.quad_w; q->size.height = hgt;
        q->subImage.imageRect.offset.x = 0; q->subImage.imageRect.offset.y = 0;
        q->subImage.imageRect.extent.width = (int32_t)P.w; q->subImage.imageRect.extent.height = (int32_t)P.h; q->subImage.imageArrayIndex = 0;
        q->eyeVisibility = i ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT; q->subImage.swapchain = P.sc[P.swapeyes ? 1 - i : i];
        lp[i] = (const XrCompositionLayerBaseHeader *)q;
    }
    return 2;
}

/* ---------------- the XR thread ---------------- */
static const char *state_name(int s) {
    static const char *n[] = { "UNKNOWN", "IDLE", "READY", "SYNCHRONIZED", "VISIBLE", "FOCUSED", "STOPPING", "LOSS_PENDING", "EXITING" };
    return s >= 0 && s <= 8 ? n[s] : "?";
}

static void *xr_thread(void *arg) {
    (void)arg;
    int running = 0, done = 0, exit_asked = 0, fails = 0, first_end = 0;
    unsigned xr_frames = 0, xr_total = 0; double period_hz = 0, last_log = now_s(), stop_t = 0;
    unsigned last_game = g_gsp_top_swaps, last_pres = g_vid_presented;
    pic_cfg();
    while (!done) {
        if (g_stop && !exit_asked) {
            exit_asked = 1; stop_t = now_s();
            if (running) { XrResult r = xrRequestExitSession(g_sess); vlog("thread: xrRequestExitSession: %s", rs(r)); }
            else done = 1;
        }
        if (exit_asked && now_s() - stop_t > 2.0) { vlog("thread: session did not stop within 2 s, leaving"); break; }
        XrEventDataBuffer ev;
        for (;;) {
            memset(&ev, 0, sizeof ev); ev.type = XR_TYPE_EVENT_DATA_BUFFER;
            if (xrPollEvent(g_inst, &ev) != XR_SUCCESS) break;
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const XrEventDataSessionStateChanged *c = (const XrEventDataSessionStateChanged *)&ev;
                vlog("session state -> %s (%d)", state_name((int)c->state), (int)c->state);
                if (c->state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo bi = { XR_TYPE_SESSION_BEGIN_INFO }; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    xq_lock(); XrResult r = xrBeginSession(g_sess, &bi); xq_unlock();
                    vlog("xrBeginSession: %s", rs(r));
                    if (r == XR_SUCCESS) { running = 1; g_running = 1; }
                } else if (c->state == XR_SESSION_STATE_STOPPING) {
                    running = 0; g_running = 0;
                    xq_lock(); XrResult r = xrEndSession(g_sess); xq_unlock();
                    vlog("xrEndSession: %s", rs(r));
                    if (exit_asked) done = 1;
                } else if (c->state == XR_SESSION_STATE_EXITING || c->state == XR_SESSION_STATE_LOSS_PENDING) {
                    vlog("the runtime closed the session; the game continues flat");
                    running = 0; g_running = 0; done = 1;
                }
            } else vlog("event type %d", (int)ev.type);
        }
        if (done) break;
        if (!running) { struct timespec ts = { 0, 5 * 1000000L }; nanosleep(&ts, NULL); continue; }
        XrFrameWaitInfo wi = { XR_TYPE_FRAME_WAIT_INFO }; XrFrameState fs = { XR_TYPE_FRAME_STATE };
        double tw0 = now_s(); XrResult r = xrWaitFrame(g_sess, &wi, &fs); tm_add(0, (now_s() - tw0) * 1000.0);
        if (r == XR_SUCCESS) {
            XrFrameBeginInfo bi = { XR_TYPE_FRAME_BEGIN_INFO };
            xq_lock(); double tb1 = now_s(); r = xrBeginFrame(g_sess, &bi); double tb2 = now_s(); xq_unlock();
            tm_add(1, (tb2 - tb1) * 1000.0);
            if (XR_SUCCEEDED(r)) {
                XrFrameEndInfo ei = { XR_TYPE_FRAME_END_INFO }; ei.displayTime = fs.predictedDisplayTime; ei.environmentBlendMode = g_blend; ei.layerCount = 0; ei.layers = NULL;
                XrCompositionLayerQuad quads[2]; const XrCompositionLayerBaseHeader *lp[2];
                int nl = 0;
                xq_lock();   /* the swapchains change only under this lock */
                if (P.made && !P.dead && P.released_once[0] && P.released_once[1]) pic_latch_pose(fs.predictedDisplayTime);
                nl = pic_build_layers(quads, lp);
                if (nl) { ei.layerCount = (uint32_t)nl; ei.layers = lp; }
                double te1 = now_s(); r = xrEndFrame(g_sess, &ei); double te2 = now_s();
                if (nl && XR_SUCCEEDED(r)) {
                    pthread_mutex_lock(&P.mx); P.layer_frames++; P.layer_total++; pthread_mutex_unlock(&P.mx);
                    if (!P.first_layers_logged) { P.first_layers_logged = 1; vlog("first frame with %d quad layer(s) submitted (%s)", nl, P.swapeyes ? "eyes swapped" : "normal"); }
                }
                xq_unlock();
                tm_add(2, (te2 - te1) * 1000.0);
                if (XR_SUCCEEDED(r)) {
                    xr_frames++; xr_total++; fails = 0;
                    if (!first_end) { first_end = 1; vlog("first frame submitted (xrEndFrame OK, %d layers; the quads follow once the game's eye images have been copied)", nl); }
                } else vlog("FAILED xrEndFrame: %s", rs(r));
            } else vlog("FAILED xrBeginFrame: %s", rs(r));
            if (fs.predictedDisplayPeriod > 0) period_hz = 1e9 / (double)fs.predictedDisplayPeriod;
        } else vlog("FAILED xrWaitFrame: %s", rs(r));
        if (!XR_SUCCEEDED(r)) {
            if (++fails > 20) { vlog("20 XR failures in a row (last: %s): giving up on the headset, the game continues flat", rs(r)); break; }
            struct timespec ts = { 0, 10 * 1000000L }; nanosleep(&ts, NULL);
        }
        if (xr_frames >= 300) {   /* once every 300 XR frames */
            double t = now_s();
            unsigned g = g_gsp_top_swaps, p = g_vid_presented;
            unsigned cp[2], sk[VR_SKIP_N], lf, iwn, xwn, fwn, fwt; double iws, iwm, xws, xwm, fws, fwm;
            pthread_mutex_lock(&P.mx);
            cp[0] = P.copies[0]; cp[1] = P.copies[1]; memcpy(sk, P.skips, sizeof sk); lf = P.layer_frames; iwn = P.iw_n; iws = P.iw_sum; iwm = P.iw_max;
            xws = P.xw_sum; xwm = P.xw_max; xwn = P.xw_n; fws = P.fw_sum; fwm = P.fw_max; fwn = P.fw_n; fwt = P.fw_to;
            P.xw_sum = P.xw_max = P.fw_sum = P.fw_max = 0; P.xw_n = P.fw_n = P.fw_to = 0; P.iw_n = 0; P.iw_sum = P.iw_max = 0;
            memset(P.copies, 0, sizeof P.copies); memset(P.skips, 0, sizeof P.skips); P.layer_frames = 0;
            pthread_mutex_unlock(&P.mx);
            vlog("stats: %u XR frames in %.2f s (%.1f/s, headset %.1f Hz, %u with quad layers); game: %u frames presented by the window, %u top-screen swaps; "
                 "eye pairs copied to XR %u/%u (released), skipped: no-left %u no-right %u wait-timeout %u acquire-fail %u size %u%s",
                 xr_frames, t - last_log, (t - last_log) > 0 ? xr_frames / (t - last_log) : 0.0, period_hz, lf, p - last_pres, g - last_game, cp[0], cp[1],
                 sk[VR_SKIP_NO_HIRES_L], sk[VR_SKIP_NO_HIRES_R], sk[VR_SKIP_WAIT_TIMEOUT], sk[VR_SKIP_ACQUIRE_FAIL], sk[VR_SKIP_SIZE], P.dead ? " [picture path DISABLED]" : "");
            vlog("waits (ms, avg/max): xrWaitFrame %.3f/%.3f, xrBeginFrame %.3f/%.3f, xrEndFrame %.3f/%.3f | main thread: xr_queue_lock %.3f/%.3f (%u), "
                 "swapchain image wait %.3f/%.3f (%u), release fence wait %.3f/%.3f (%u, %u timeouts)",
                 P.tm[0][2] ? P.tm[0][0] / P.tm[0][2] : 0.0, P.tm[0][1], P.tm[1][2] ? P.tm[1][0] / P.tm[1][2] : 0.0, P.tm[1][1],
                 P.tm[2][2] ? P.tm[2][0] / P.tm[2][2] : 0.0, P.tm[2][1], xwn ? xws / xwn : 0.0, xwm, xwn, iwn ? iws / iwn : 0.0, iwm, iwn,
                 fwn ? fws / fwn : 0.0, fwm, fwn, fwt);
            memset(P.tm, 0, sizeof P.tm);
            xr_frames = 0; last_game = g; last_pres = p; last_log = t;
        }
    }
    g_running = 0;   /* the main thread stops using the swapchains */
    vlog("thread: exiting");
    return NULL;
}

void vr_xr_start(VkInstance inst, VkPhysicalDevice phys, VkDevice dev, uint32_t qfam, uint32_t family_queues) {
    if (!g_active) return;
    XrGraphicsBindingVulkan2KHR gb; memset(&gb, 0, sizeof gb);
    gb.type = XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR; gb.instance = inst; gb.physicalDevice = phys; gb.device = dev; gb.queueFamilyIndex = qfam; gb.queueIndex = 1;
    XrSessionCreateInfo sci = { XR_TYPE_SESSION_CREATE_INFO }; sci.next = &gb; sci.systemId = g_sys;
    pic_cfg();
    video_xr_lock(); xq_lock(); XrResult r = xrCreateSession(g_inst, &sci, &g_sess); xq_unlock(); video_xr_unlock();
    if (r != XR_SUCCESS) { vlog("FAILED xrCreateSession: %s", rs(r)); g_sess = XR_NULL_HANDLE; vr_xr_abort(); return; }
    vlog("xrCreateSession OK; XR queue: family %u, index 1 (the game uses index 0; the family has %u queues); own lock xr_queue_lock", qfam, family_queues);
    XrReferenceSpaceCreateInfo rc = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; rc.poseInReferenceSpace.orientation.w = 1.0f;
    rc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    r = xrCreateReferenceSpace(g_sess, &rc, &g_space);
    if (r != XR_SUCCESS) {
        vlog("LOCAL reference space failed: %s; trying STAGE", rs(r));
        rc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE; r = xrCreateReferenceSpace(g_sess, &rc, &g_space);
        if (r != XR_SUCCESS) { vlog("FAILED STAGE reference space: %s", rs(r)); g_space = XR_NULL_HANDLE; xrDestroySession(g_sess); g_sess = XR_NULL_HANDLE; vr_xr_abort(); return; }
        vlog("reference space STAGE OK");
    } else vlog("reference space LOCAL OK");
    {   /* VIEW space for the initial head pose; a failure only means the fallback quad pose */
        XrReferenceSpaceCreateInfo hc = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; hc.poseInReferenceSpace.orientation.w = 1.0f; hc.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        XrResult hr = xrCreateReferenceSpace(g_sess, &hc, &g_head_space);
        if (hr != XR_SUCCESS) { g_head_space = XR_NULL_HANDLE; vlog("VIEW reference space failed: %s (the quad gets a fixed pose)", rs(hr)); }
        vlog("quad: width %.2f m, distance %.2f m, height from the eye image's own shape (PWR_ALBW_VR_QUAD=<distance>,<width>); swapeyes %d",
             P.quad_w, P.quad_dist, P.swapeyes);   /* the real swapchain formats and sizes are logged when they are made */
    }
    g_stop = 0;
    if (pthread_create(&g_thr, NULL, xr_thread, NULL)) {
        vlog("FAILED to start the XR thread");
        xrDestroySpace(g_space); g_space = XR_NULL_HANDLE; xrDestroySession(g_sess); g_sess = XR_NULL_HANDLE; vr_xr_abort(); return;
    }
    g_thr_started = 1;
    vlog("XR thread started (the game loop is not paced by it)");
}

void vr_xr_shutdown(void) {
    if (!g_inst) return;
    if (g_thr_started) { g_stop = 1; pthread_join(g_thr, NULL); g_thr_started = 0; vlog("shutdown: XR thread joined"); }
    g_running = 0;
    if (g_sess) { video_xr_lock(); g_gv = 1; xq_lock(); P.dead = 1; pic_destroy_locked(); xq_unlock(); g_gv = 0; video_xr_unlock(); }   /* swapchains before the session; nothing stays acquired */
    if (g_head_space) { XrResult r = xrDestroySpace(g_head_space); g_head_space = XR_NULL_HANDLE; vlog("shutdown: xrDestroySpace(view): %s", rs(r)); }
    if (g_space) { XrResult r = xrDestroySpace(g_space); g_space = XR_NULL_HANDLE; vlog("shutdown: xrDestroySpace: %s", rs(r)); }
    if (g_sess) { xq_lock(); XrResult r = xrDestroySession(g_sess); xq_unlock(); g_sess = XR_NULL_HANDLE; vlog("shutdown: xrDestroySession: %s", rs(r)); }
    XrResult r = xrDestroyInstance(g_inst); g_inst = XR_NULL_HANDLE; g_active = 0;
    vlog("shutdown: xrDestroyInstance: %s", rs(r));
}
