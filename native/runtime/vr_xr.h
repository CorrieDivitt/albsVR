/* OpenXR host for A Link Between Screens (VR stages 0 and 1): the game's own two eye pictures on world-locked quads.
 * Ported from PilotwingsResortVR recomp/runtime/vr_xr.h (commit 07683f2a4cd443b47a79cc9eed28b72a856f7268, GPL-3.0); see vr_xr.c.
 * Everything here is inert unless the environment variable PWR_ALBW_VR is 1 or more. */
#ifndef ALBW_VR_XR_H
#define ALBW_VR_XR_H
#include <vulkan/vulkan.h>

int vr_xr_enabled(void);   /* PWR_ALBW_VR >= 1 */
int vr_xr_init(void);      /* load the runtime, instance, system, requirements, views, blend modes; 0 = ok */
VkResult vr_xr_create_vk_instance(const VkInstanceCreateInfo *ci, VkInstance *out);   /* xrCreateVulkanInstanceKHR; VK_SUCCESS = ok */
VkPhysicalDevice vr_xr_graphics_device(VkInstance inst);   /* xrGetVulkanGraphicsDevice2KHR; NULL on failure */
VkResult vr_xr_create_vk_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *out);   /* xrCreateVulkanDeviceKHR */
void vr_xr_note_fence_wait(double ms, int timed_out);   /* the main thread's wait for the submit's fence before xrReleaseSwapchainImage */
/* session, spaces, XR thread. The session uses queue index 1 of family qfam, which nothing else of ours touches. */
void vr_xr_start(VkInstance inst, VkPhysicalDevice phys, VkDevice dev, uint32_t qfam, uint32_t family_queues);
void vr_xr_abort(void);    /* give up before the session exists: destroy the XrInstance, stay flat */
void vr_xr_shutdown(void); /* stop the thread, destroy session and instance (before the device goes away) */

/* The game's top-screen eye images on quad layers. The MAIN (presenting) thread owns the swapchains (video_frame, inside the
   scan-out lock window); the XR thread only reads their state under the XR queue lock when it builds the layers. */
enum { VR_SKIP_NO_HIRES_L, VR_SKIP_NO_HIRES_R, VR_SKIP_WAIT_TIMEOUT, VR_SKIP_ACQUIRE_FAIL, VR_SKIP_SIZE, VR_SKIP_N };
int vr_xr_pic_enabled(void);   /* picture path alive and the session running (cheap) */
void vr_xr_pic_note_source(int eye, uint32_t addr, uint32_t w, uint32_t h);   /* logs a change of an eye's source; w == 0: no hi-res image */
void vr_xr_pic_skip(int reason);   /* count a skipped frame (VR_SKIP_*) */
/* creates/recreates the swapchains for w x h, acquires and waits (100 ms) for one image of each; 0 = ok, out[eye] are the images to
   copy into (transition from UNDEFINED, leave in COLOR_ATTACHMENT_OPTIMAL). Non-zero: skipped (counted) or picture path disabled. */
int vr_xr_pic_acquire(uint32_t w, uint32_t h, VkImage out[2]);
void vr_xr_pic_release(void);  /* after the vkQueueSubmit that recorded the copies and the fence wait: xrReleaseSwapchainImage for each image */
#endif
