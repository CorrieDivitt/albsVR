/* OpenXR host for A Link Between Screens (VR stages 0, 1, 2a and 2b): the game's own two eye pictures on world-locked quads (stage 1) or on a
 * projection layer drawn for the headset's own views, head pose fixed (stage 2a).
 * Ported from PilotwingsResortVR recomp/runtime/vr_xr.h (commit 07683f2a4cd443b47a79cc9eed28b72a856f7268, GPL-3.0); see vr_xr.c.
 * Everything here is inert unless the environment variable PWR_ALBW_VR is 1 or more. */
#ifndef ALBW_VR_XR_H
#define ALBW_VR_XR_H
#include <vulkan/vulkan.h>

int vr_xr_enabled(void);   /* PWR_ALBW_VR >= 1 and not PWR_ALBW_VR_FAKEPOSE=1 (the OpenXR host runs) */
int vr_xr_stage(void);     /* PWR_ALBW_VR: 0, 1 (quads), 2 (projection layer, fixed head pose, table mode), 3 (the same with the live head pose, stage 2b) */
int vr_xr_live(void);      /* PWR_ALBW_VR=3: every game frame is drawn for a recent head pose and its layer is submitted with that pose (the made-up head of PWR_ALBW_VR_FAKEPOSE=1 without OpenXR) */
int vr_xr_fake(void);      /* PWR_ALBW_VR_FAKEPOSE=1: stage 2's maths with a made-up head pose, no OpenXR */
int vr_xr_world(void);     /* the VR presentation is forced (3DS view, game stereo on): enabled or fake */
int vr_xr_focus(void);     /* the OpenXR session: -1 none (never made, or closed), 0 without the focus, 1 focused (MERGEFX) */

/* Stage 2a: the head pose and fields of view the game is drawn for and the layer is submitted with. Fixed once (the first valid
   xrLocateViews after the session has focus, or the made-up pose of PWR_ALBW_VR_FAKEPOSE) and never changed afterwards. Tracking space = the
   LOCAL reference space (metres, x right, y up, -z forward). Tangents: index 0 left (negative), 1 right, 2 up, 3 down (negative). */
typedef struct {
    int fake;
    float eye_pos[2][3], eye_q[2][4];   /* eye to tracking space, quaternion x y z w; eye 0 = left */
    float tan_hmd[2][4];                /* the headset's own field of view per eye */
    float tan_render[2][4];             /* the field the game renders: the image's 5:3, fills the headset vertically, overscan sideways */
    float centre_pos[3], centre_rot[9]; /* the middle of the two eyes; its orientation, row-major, columns = right, up, back in tracking space */
    float ipd, cant_deg;                /* eye distance (m); angle between the two eyes' orientations (deg) */
} vr_fixed_t;
/* Stage 2b (PWR_ALBW_VR=3): the pose ring. The game thread takes the newest predicted head pose at P1 (vr_xr_pose_take), which gives it an id (1, 2, ...) and a
   place in the ring. The id travels: P1 sets the "current" id; each GX command is tagged with it when the game queues it (gsp.c); the display transfer into a
   top-screen framebuffer notes the tag of its command for that address (pica_vk.c, under its scan lock, with the image); the presenter reads the labels of
   the two eyes' framebuffers, copies the pair only if they agree, and the release of the swapchain images notes the id; the XR thread builds the projection layer
   from the ring entry of the last released id, never from the current pose. */
typedef struct { uint32_t id; double wall_sample, wall_p1; long long xr_time; vr_fixed_t p; } vr_pose_t;   /* wall_*: monotonic seconds when the pose was located / taken at P1; xr_time: the XrTime it was predicted for (ns, 0 in FAKEPOSE) */
uint32_t vr_xr_pose_take(vr_pose_t *out);   /* game thread at P1: the newest sample into the ring; its id (0: no pose yet) */
int vr_xr_pose_of_cmd(vr_pose_t *out);      /* the GX command running now: the pose of the id it was tagged with (its P1's); 0 = none / out of the ring (pica_vk.c, the HUD's world panel) */
void vr_xr_trace(const char *what);          /* PWR_ALBW_VR_TRACE=1: one line of the order trace (the first ~600 events) */
uint32_t vr_label_current(void);            /* the id of the last P1 (0: none) */
uint32_t vr_label_enqueue(uint32_t type, int top_transfer, uint32_t cur);   /* gsp.c, when the game queues a GX command (cur: the id current when the hook was entered): the tag for its queue slot; counters and the PWR_ALBW_VR_TRACE trace */
void vr_label_note_transfer(uint32_t out_addr);   /* pica_vk.c, in the display transfer into a top-screen framebuffer (scan lock held): the label of that address = the tag of the command running */
int vr_xr_label_pair(uint32_t addr_l, uint32_t addr_r);   /* the presenter (scan lock held): both eyes' framebuffers labelled alike? 1 = go on (copy), 0 = skip (counted) */
int vr_xr_fixed(vr_fixed_t *out);       /* 1 and the values once they exist (any thread), else 0 */
int vr_xr_fake_angles(double *yaw, double *pitch);   /* the made-up head's angles at the last P1 (0: not fake) */
int vr_xr_recentre_poll(unsigned *seen, vr_fixed_t *out);   /* RECENTER1: 1 and the head's new reference pose when the runtime re-centred our space since *seen (game thread); PWR_ALBW_VR_FOLLOW_RECENTER=0 or not stage 3: never */
void vr_xr_fake_latch(void);            /* PWR_ALBW_VR_FAKEPOSE: publish the made-up pose (once) */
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
enum { VR_SKIP_NO_HIRES_L, VR_SKIP_NO_HIRES_R, VR_SKIP_WAIT_TIMEOUT, VR_SKIP_ACQUIRE_FAIL, VR_SKIP_SIZE, VR_SKIP_LABEL, VR_SKIP_N };
int vr_xr_pic_enabled(void);   /* picture path alive and the session running (cheap) */
void vr_xr_pic_note_source(int eye, uint32_t addr, uint32_t w, uint32_t h);   /* logs a change of an eye's source; w == 0: no hi-res image */
void vr_xr_pic_skip(int reason);   /* count a skipped frame (VR_SKIP_*) */
/* creates/recreates the swapchains for w x h, acquires and waits (100 ms) for one image of each; 0 = ok, out[eye] are the images to
   copy into (transition from UNDEFINED, leave in COLOR_ATTACHMENT_OPTIMAL). Non-zero: skipped (counted) or picture path disabled. */
int vr_xr_pic_acquire(uint32_t w, uint32_t h, VkImage out[2]);
/* PWR_ALBW_VR_CAPTURE (a test, off unless set): 1 when the pair just copied is to be read back too (its capture number, its number in the capture, its pose label, the folder) */
int vr_xr_capture_begin(uint32_t *idx, uint32_t *serial, uint32_t *label, const char **dir, uint32_t *count);
int vr_xr_lower_acquire(uint32_t w, uint32_t h, VkImage *out); void vr_xr_lower_release(void);
void vr_xr_lower_prepare(uint32_t w, uint32_t h); void vr_xr_lower_show(int on, uint32_t uh, const float size[2], const float pos[3], const float q[4]);   /* LOWER1 */
void vr_xr_pic_release(void);  /* after the vkQueueSubmit that recorded the copies and the fence wait: xrReleaseSwapchainImage for each image */
#endif
