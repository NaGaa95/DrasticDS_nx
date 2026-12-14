#ifndef DRASTIC_NX_GPU3D_VK_H
#define DRASTIC_NX_GPU3D_VK_H

#include <vulkan/vulkan.h>

#include "drastic_gpu3d.h"

/* The frames that can be on their way to the GPU at the same time. */
#define GPU3D_VK_SLOTS 3u

/* The device has to be created with independentBlend and
 * VK_EXT_extended_dynamic_state. */
bool drastic_gpu3d_vk_init(VkPhysicalDevice physical, VkDevice device, unsigned slots);
/* While the device is idle. */
void drastic_gpu3d_vk_shutdown(void);

/* Outside of a render pass. The slot's earlier commands are done. base: the
 * core's pictures of both screens. screens: the finished ones, ready for
 * fragment shaders, or none where the core's is to be shown. Whenever the scale
 * changes the device has to be idle, and the screens are other ones from then
 * on. The frame isn't needed any more afterwards. */
bool drastic_gpu3d_vk_draw(VkCommandBuffer command, unsigned slot, const Gpu3dFrame *frame,
                           const VkImageView base[2], unsigned scale, VkImageView screens[2]);

#endif
