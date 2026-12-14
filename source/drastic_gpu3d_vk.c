/* The GPU's 3D with Vulkan. */
#include "drastic_gpu3d_vk.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define GPU3D_SHADERS_VK
#include "gpu3d_shaders.h"

enum {
  TEXTURE_MEMORY, PALETTE_MEMORY, PICTURE, LAYERS_A, LAYERS_B, /* uploaded */
  SCENE_COLOR, SCENE_ATTRIBUTES, SCENE_DEPTH, CAPTURED, SCREEN_TOP, SCREEN_BOTTOM,
  IMAGES
};
enum { PIPELINE_OPAQUE, PIPELINE_FIRST, PIPELINE_BLEND, PIPELINE_MASK, SCENE_PIPELINES,
       PIPELINE_STENCIL_CLEAR = SCENE_PIPELINES, PIPELINE_SCREEN };
enum { TEXTURE_BINDING = 2, SCREEN_TEXTURES = 7, SETS = 1 + 3, PASS_BYTES = 256 };

typedef struct {
  VkImage image;
  VkDeviceMemory memory;
  VkImageView view;
  VkFormat format;
  VkImageAspectFlags aspect;
  uint32_t width, height, layers;
  bool fresh; /* has no layout yet */
} Image;

static struct {
  VkPhysicalDevice physical;
  VkDevice device;
  uint8_t *frames;            /* the core's side of both frames */
  VkBuffer buffer;            /* per slot a copy of what its frame uses, then its passes */
  VkDeviceMemory memory;
  uint8_t *mapped;
  size_t frame_bytes, slot_bytes;
  unsigned slots, slot;
  bool coherent;
  VkSampler sampler;
  VkDescriptorSetLayout set_layout;
  VkDescriptorPool pool;
  VkDescriptorSet sets[GPU3D_VK_SLOTS][SETS];
  VkPipelineLayout layout;
  VkRenderPass scene_pass, picture_pass;
  VkPipeline scene[SCENE_PIPELINES][2]; /* triangles and lines */
  VkPipeline stencil_clear, screen;
  Image images[IMAGES];
  VkImageView captured_layers[GPU3D_CAPTURES], depth_attachment;
  VkFramebuffer scene_framebuffer, framebuffers[GPU3D_TARGET_CAPTURE + GPU3D_CAPTURES];
  unsigned scale, bytes_per_pixel;
  Gpu3dCaptures captures;
  PFN_vkCmdSetDepthWriteEnableEXT set_depth_write;
  PFN_vkCmdSetDepthCompareOpEXT set_depth_compare;
  PFN_vkCmdSetStencilOpEXT set_stencil_op;
} v;

static uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
  VkPhysicalDeviceMemoryProperties properties;
  vkGetPhysicalDeviceMemoryProperties(v.physical, &properties);
  uint32_t found = UINT32_MAX;
  for (uint32_t i = properties.memoryTypeCount; i-- > 0;) {
    const VkMemoryPropertyFlags flags = properties.memoryTypes[i].propertyFlags;
    if (!(allowed >> i & 1u) || (flags & required) != required) continue;
    if (found == UINT32_MAX || (flags & preferred) == preferred) found = i;
  }
  return found;
}

static void destroy_image(Image *image) {
  vkDestroyImageView(v.device, image->view, NULL);
  vkDestroyImage(v.device, image->image, NULL);
  vkFreeMemory(v.device, image->memory, NULL);
  memset(image, 0, sizeof(*image));
}

static VkImageView create_view(const Image *image, VkImageViewType type, uint32_t first, uint32_t count) {
  const VkImageViewCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
    .image = image->image,
    .viewType = type,
    .format = image->format,
    .subresourceRange = {image->aspect, 0, 1, first, count},
  };
  VkImageView view = VK_NULL_HANDLE;
  vkCreateImageView(v.device, &info, NULL, &view);
  return view;
}

static bool create_image(unsigned index, VkFormat format, uint32_t width, uint32_t height, uint32_t layers,
                         VkImageUsageFlags usage) {
  Image *image = &v.images[index];
  destroy_image(image);
  image->format = format;
  image->width = width;
  image->height = height;
  image->layers = layers;
  image->aspect = index == SCENE_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
  image->fresh = true;
  const VkImageCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    .imageType = VK_IMAGE_TYPE_2D,
    .format = format,
    .extent = {width, height, 1},
    .mipLevels = 1,
    .arrayLayers = layers,
    .samples = VK_SAMPLE_COUNT_1_BIT,
    .tiling = VK_IMAGE_TILING_OPTIMAL,
    .usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
  };
  if (vkCreateImage(v.device, &info, NULL, &image->image) != VK_SUCCESS) return false;
  VkMemoryRequirements needs;
  vkGetImageMemoryRequirements(v.device, image->image, &needs);
  const VkMemoryAllocateInfo allocation = {
    .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
    .allocationSize = needs.size,
    .memoryTypeIndex = memory_type(needs.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
  };
  if (allocation.memoryTypeIndex == UINT32_MAX ||
      vkAllocateMemory(v.device, &allocation, NULL, &image->memory) != VK_SUCCESS ||
      vkBindImageMemory(v.device, image->image, image->memory, 0) != VK_SUCCESS) return false;
  image->view = create_view(image, layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, 0, layers);
  return image->view != VK_NULL_HANDLE;
}

static bool create_buffer(void) {
  v.frame_bytes = drastic_gpu3d_memory_bytes() / 2;
  v.slot_bytes = v.frame_bytes + 4096; /* (more than any alignment of the device) */
  const VkBufferCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
    .size = v.slots * v.slot_bytes,
    .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
             VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
  };
  if (vkCreateBuffer(v.device, &info, NULL, &v.buffer) != VK_SUCCESS) return false;
  VkMemoryRequirements needs;
  vkGetBufferMemoryRequirements(v.device, v.buffer, &needs);
  const VkMemoryAllocateInfo allocation = {
    .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
    .allocationSize = needs.size,
    .memoryTypeIndex = memory_type(needs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT),
  };
  if (allocation.memoryTypeIndex == UINT32_MAX ||
      vkAllocateMemory(v.device, &allocation, NULL, &v.memory) != VK_SUCCESS ||
      vkBindBufferMemory(v.device, v.buffer, v.memory, 0) != VK_SUCCESS ||
      vkMapMemory(v.device, v.memory, 0, VK_WHOLE_SIZE, 0, (void **)&v.mapped) != VK_SUCCESS) return false;
  VkPhysicalDeviceMemoryProperties properties;
  vkGetPhysicalDeviceMemoryProperties(v.physical, &properties);
  v.coherent = properties.memoryTypes[allocation.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  return true;
}

static bool create_sets(void) {
  const VkSamplerCreateInfo sampler = {
    .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
    .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
  };
  if (vkCreateSampler(v.device, &sampler, NULL, &v.sampler) != VK_SUCCESS) return false;
  VkDescriptorSetLayoutBinding bindings[TEXTURE_BINDING + SCREEN_TEXTURES];
  for (uint32_t i = 0; i < TEXTURE_BINDING + SCREEN_TEXTURES; i++)
    bindings[i] = (VkDescriptorSetLayoutBinding){
      .binding = i,
      .descriptorType = i < TEXTURE_BINDING ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
  const VkDescriptorSetLayoutCreateInfo layout = {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
    .bindingCount = TEXTURE_BINDING + SCREEN_TEXTURES,
    .pBindings = bindings,
  };
  if (vkCreateDescriptorSetLayout(v.device, &layout, NULL, &v.set_layout) != VK_SUCCESS) return false;
  const VkPipelineLayoutCreateInfo pipeline_layout = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
    .setLayoutCount = 1,
    .pSetLayouts = &v.set_layout,
  };
  if (vkCreatePipelineLayout(v.device, &pipeline_layout, NULL, &v.layout) != VK_SUCCESS) return false;
  enum { COUNT = GPU3D_VK_SLOTS * SETS };
  const VkDescriptorPoolSize sizes[] = {
    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, COUNT * TEXTURE_BINDING},
    {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, COUNT * SCREEN_TEXTURES},
  };
  const VkDescriptorPoolCreateInfo pool = {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
    .maxSets = COUNT,
    .poolSizeCount = 2,
    .pPoolSizes = sizes,
  };
  if (vkCreateDescriptorPool(v.device, &pool, NULL, &v.pool) != VK_SUCCESS) return false;
  VkDescriptorSetLayout layouts[COUNT];
  for (unsigned i = 0; i < COUNT; i++) layouts[i] = v.set_layout;
  const VkDescriptorSetAllocateInfo sets = {
    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
    .descriptorPool = v.pool,
    .descriptorSetCount = COUNT,
    .pSetLayouts = layouts,
  };
  return vkAllocateDescriptorSets(v.device, &sets, &v.sets[0][0]) == VK_SUCCESS;
}

static bool create_render_passes(void) {
  const VkImageLayout shader_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const VkAttachmentDescription attachments[3] = {
    {
      .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = shader_layout,
    },
    {
      .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = shader_layout,
    },
    {
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT, .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = shader_layout,
    },
  };
  const VkAttachmentReference colors[2] = {
    {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, {1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
  };
  const VkAttachmentReference depth = {2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  const VkSubpassDescription scene_subpass = {
    .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
    .colorAttachmentCount = 2,
    .pColorAttachments = colors,
    .pDepthStencilAttachment = &depth,
  };
  const VkPipelineStageFlags attachment_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
      VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  const VkAccessFlags attachment_writes =
      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  const VkSubpassDependency dependencies[2] = {
    {
      .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
      .srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | attachment_stages, .dstStageMask = attachment_stages,
      .srcAccessMask = attachment_writes,
      .dstAccessMask = attachment_writes | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
    },
    {
      .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
      .srcStageMask = attachment_stages, .dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
      .srcAccessMask = attachment_writes, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
    },
  };
  VkRenderPassCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
    .attachmentCount = 3,
    .pAttachments = attachments,
    .subpassCount = 1,
    .pSubpasses = &scene_subpass,
    .dependencyCount = 2,
    .pDependencies = dependencies,
  };
  if (vkCreateRenderPass(v.device, &info, NULL, &v.scene_pass) != VK_SUCCESS) return false;
  VkAttachmentDescription picture = attachments[0];
  picture.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  const VkSubpassDescription picture_subpass = {
    .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
    .colorAttachmentCount = 1,
    .pColorAttachments = colors,
  };
  info.attachmentCount = 1;
  info.pAttachments = &picture;
  info.pSubpasses = &picture_subpass;
  return vkCreateRenderPass(v.device, &info, NULL, &v.picture_pass) == VK_SUCCESS;
}

static VkShaderModule shader(const uint32_t *code, size_t bytes) {
  const VkShaderModuleCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
    .codeSize = bytes,
    .pCode = code,
  };
  VkShaderModule module = VK_NULL_HANDLE;
  vkCreateShaderModule(v.device, &info, NULL, &module);
  return module;
}

static VkPipeline create_pipeline(VkShaderModule vertex, VkShaderModule fragment, int kind, bool lines) {
  const bool scene = kind != PIPELINE_SCREEN;
  const bool polygons = kind < SCENE_PIPELINES, color = kind != PIPELINE_MASK && kind != PIPELINE_STENCIL_CLEAR;
  const VkPipelineShaderStageCreateInfo stages[2] = {
    {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex, .pName = "main",
    },
    {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main",
    },
  };
  const VkVertexInputBindingDescription binding = {0, sizeof(Gpu3dVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  const VkVertexInputAttributeDescription attributes[5] = {
    {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Gpu3dVertex, x)},
    {1, 0, VK_FORMAT_R32_UINT, offsetof(Gpu3dVertex, color)},
    {2, 0, VK_FORMAT_R16G16_SINT, offsetof(Gpu3dVertex, s)},
    {3, 0, VK_FORMAT_R32_UINT, offsetof(Gpu3dVertex, texture)},
    {4, 0, VK_FORMAT_R32_UINT, offsetof(Gpu3dVertex, attributes)},
  };
  const VkPipelineVertexInputStateCreateInfo vertex_input = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    .vertexBindingDescriptionCount = polygons ? 1 : 0,
    .pVertexBindingDescriptions = &binding,
    .vertexAttributeDescriptionCount = polygons ? 5 : 0,
    .pVertexAttributeDescriptions = attributes,
  };
  const VkPipelineInputAssemblyStateCreateInfo assembly = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
    .topology = lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
  };
  const VkPipelineViewportStateCreateInfo viewport = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
    .viewportCount = 1,
    .scissorCount = 1,
  };
  const VkPipelineRasterizationStateCreateInfo raster = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
    .polygonMode = VK_POLYGON_MODE_FILL,
    .cullMode = VK_CULL_MODE_NONE,
    .depthBiasEnable = scene,
    .lineWidth = 1.f,
  };
  const VkPipelineMultisampleStateCreateInfo samples = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
    .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
  };
  const VkPipelineDepthStencilStateCreateInfo depth = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
    .depthTestEnable = scene,
    .stencilTestEnable = scene,
  };
  const VkColorComponentFlags all = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  /* The colour's alpha is the largest one; translucent pixels keep the
   * attributes but for the fog, which needs both to have it. */
  const bool blend = kind == PIPELINE_BLEND;
  const VkPipelineColorBlendAttachmentState targets[2] = {
    {
      .blendEnable = scene,
      .srcColorBlendFactor = blend ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE,
      .dstColorBlendFactor = blend ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ZERO,
      .colorBlendOp = VK_BLEND_OP_ADD,
      .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
      .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
      .alphaBlendOp = VK_BLEND_OP_MAX,
      .colorWriteMask = color ? all : 0,
    },
    {
      .blendEnable = kind != PIPELINE_OPAQUE,
      .srcColorBlendFactor = VK_BLEND_FACTOR_ZERO,
      .dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR,
      .colorBlendOp = VK_BLEND_OP_ADD,
      .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
      .dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
      .alphaBlendOp = VK_BLEND_OP_ADD,
      .colorWriteMask = color ? all : 0,
    },
  };
  const VkPipelineColorBlendStateCreateInfo blending = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
    .attachmentCount = scene ? 2 : 1,
    .pAttachments = targets,
  };
  static const VkDynamicState states[] = {
    VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
    VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
    VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT,
    VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT, VK_DYNAMIC_STATE_STENCIL_OP_EXT,
  };
  const VkPipelineDynamicStateCreateInfo dynamic = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
    .dynamicStateCount = scene ? sizeof(states) / sizeof(*states) : 2,
    .pDynamicStates = states,
  };
  const VkGraphicsPipelineCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
    .stageCount = fragment ? 2 : 1,
    .pStages = stages,
    .pVertexInputState = &vertex_input,
    .pInputAssemblyState = &assembly,
    .pViewportState = &viewport,
    .pRasterizationState = &raster,
    .pMultisampleState = &samples,
    .pDepthStencilState = &depth,
    .pColorBlendState = &blending,
    .pDynamicState = &dynamic,
    .layout = v.layout,
    .renderPass = scene ? v.scene_pass : v.picture_pass,
  };
  VkPipeline pipeline = VK_NULL_HANDLE;
  vkCreateGraphicsPipelines(v.device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline);
  return pipeline;
}

static bool create_pipelines(void) {
  const VkShaderModule polygon = shader(gpu3d_vk_polygon_vertex, sizeof(gpu3d_vk_polygon_vertex));
  const VkShaderModule solid = shader(gpu3d_vk_solid_fragment, sizeof(gpu3d_vk_solid_fragment));
  const VkShaderModule blend = shader(gpu3d_vk_blend_fragment, sizeof(gpu3d_vk_blend_fragment));
  const VkShaderModule screen_vertex = shader(gpu3d_vk_screen_vertex, sizeof(gpu3d_vk_screen_vertex));
  const VkShaderModule screen = shader(gpu3d_vk_screen_fragment, sizeof(gpu3d_vk_screen_fragment));
  bool created = polygon && solid && blend && screen_vertex && screen;
  for (int kind = 0; kind < SCENE_PIPELINES && created; kind++)
    for (unsigned lines = 0; lines < 2 && created; lines++) {
      v.scene[kind][lines] = create_pipeline(polygon, kind == PIPELINE_OPAQUE ? solid : blend, kind, lines);
      created = v.scene[kind][lines] != VK_NULL_HANDLE;
    }
  if (created) v.stencil_clear = create_pipeline(screen_vertex, VK_NULL_HANDLE, PIPELINE_STENCIL_CLEAR, false);
  if (created) v.screen = create_pipeline(screen_vertex, screen, PIPELINE_SCREEN, false);
  vkDestroyShaderModule(v.device, polygon, NULL);
  vkDestroyShaderModule(v.device, solid, NULL);
  vkDestroyShaderModule(v.device, blend, NULL);
  vkDestroyShaderModule(v.device, screen_vertex, NULL);
  vkDestroyShaderModule(v.device, screen, NULL);
  return created && v.stencil_clear && v.screen;
}

bool drastic_gpu3d_vk_init(VkPhysicalDevice physical, VkDevice device, unsigned slots) {
  memset(&v, 0, sizeof(v));
  v.physical = physical;
  v.device = device;
  v.slots = slots;
  v.frames = slots <= GPU3D_VK_SLOTS ? calloc(1, drastic_gpu3d_memory_bytes()) : NULL;
  v.set_depth_write = (PFN_vkCmdSetDepthWriteEnableEXT)vkGetDeviceProcAddr(device, "vkCmdSetDepthWriteEnableEXT");
  v.set_depth_compare = (PFN_vkCmdSetDepthCompareOpEXT)vkGetDeviceProcAddr(device, "vkCmdSetDepthCompareOpEXT");
  v.set_stencil_op = (PFN_vkCmdSetStencilOpEXT)vkGetDeviceProcAddr(device, "vkCmdSetStencilOpEXT");
  const VkImageUsageFlags uploaded = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (!v.frames || !v.set_depth_write || !v.set_depth_compare || !v.set_stencil_op ||
      !create_buffer() || !create_sets() || !create_render_passes() || !create_pipelines() ||
      !create_image(TEXTURE_MEMORY, VK_FORMAT_R32_UINT, 512, 256, 1, uploaded) ||
      !create_image(PALETTE_MEMORY, VK_FORMAT_R32_UINT, 512, 48, 1, uploaded) ||
      !create_image(PICTURE, VK_FORMAT_R16_UINT, GPU3D_WIDTH, GPU3D_LINES, 1, uploaded)) {
    drastic_gpu3d_vk_shutdown();
    return false;
  }
  drastic_gpu3d_set_memory(v.frames);
  return true;
}

static void destroy_framebuffers(void) {
  vkDestroyFramebuffer(v.device, v.scene_framebuffer, NULL);
  v.scene_framebuffer = VK_NULL_HANDLE;
  for (unsigned i = 0; i < GPU3D_TARGET_CAPTURE + GPU3D_CAPTURES; i++) {
    vkDestroyFramebuffer(v.device, v.framebuffers[i], NULL);
    v.framebuffers[i] = VK_NULL_HANDLE;
  }
  for (unsigned i = 0; i < GPU3D_CAPTURES; i++) {
    vkDestroyImageView(v.device, v.captured_layers[i], NULL);
    v.captured_layers[i] = VK_NULL_HANDLE;
  }
  vkDestroyImageView(v.device, v.depth_attachment, NULL);
  v.depth_attachment = VK_NULL_HANDLE;
}

void drastic_gpu3d_vk_shutdown(void) {
  if (!v.device) return;
  drastic_gpu3d_set_memory(NULL);
  destroy_framebuffers();
  for (unsigned i = 0; i < IMAGES; i++) destroy_image(&v.images[i]);
  for (unsigned i = 0; i < SCENE_PIPELINES; i++)
    for (unsigned lines = 0; lines < 2; lines++) vkDestroyPipeline(v.device, v.scene[i][lines], NULL);
  vkDestroyPipeline(v.device, v.stencil_clear, NULL);
  vkDestroyPipeline(v.device, v.screen, NULL);
  vkDestroyRenderPass(v.device, v.scene_pass, NULL);
  vkDestroyRenderPass(v.device, v.picture_pass, NULL);
  vkDestroyPipelineLayout(v.device, v.layout, NULL);
  vkDestroyDescriptorPool(v.device, v.pool, NULL);
  vkDestroyDescriptorSetLayout(v.device, v.set_layout, NULL);
  vkDestroySampler(v.device, v.sampler, NULL);
  if (v.mapped) vkUnmapMemory(v.device, v.memory);
  vkDestroyBuffer(v.device, v.buffer, NULL);
  vkFreeMemory(v.device, v.memory, NULL);
  free(v.frames);
  memset(&v, 0, sizeof(v));
}

static bool create_framebuffer(VkFramebuffer *framebuffer, VkRenderPass pass, const VkImageView *views, uint32_t count) {
  const VkFramebufferCreateInfo info = {
    .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
    .renderPass = pass,
    .attachmentCount = count,
    .pAttachments = views,
    .width = GPU3D_WIDTH * v.scale,
    .height = GPU3D_LINES * v.scale,
    .layers = 1,
  };
  return vkCreateFramebuffer(v.device, &info, NULL, framebuffer) == VK_SUCCESS;
}

static bool set_scale(unsigned scale) {
  if (v.scale == scale) return true;
  destroy_framebuffers();
  v.scale = scale;
  drastic_gpu3d_reset_captures(&v.captures);
  const uint32_t width = GPU3D_WIDTH * scale, height = GPU3D_LINES * scale;
  const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  bool created = create_image(SCENE_COLOR, VK_FORMAT_R8G8B8A8_UNORM, width, height, 1, color) &&
      create_image(SCENE_ATTRIBUTES, VK_FORMAT_R8G8B8A8_UNORM, width, height, 1, color) &&
      create_image(SCENE_DEPTH, VK_FORMAT_D32_SFLOAT_S8_UINT, width, height, 1, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
      create_image(CAPTURED, VK_FORMAT_R8G8B8A8_UNORM, width, height, GPU3D_CAPTURES, color) &&
      create_image(SCREEN_TOP, VK_FORMAT_R8G8B8A8_UNORM, width, height, 1, color) &&
      create_image(SCREEN_BOTTOM, VK_FORMAT_R8G8B8A8_UNORM, width, height, 1, color);
  if (created) {
    /* The attachment has both aspects, the shaders' view the depth. */
    Image depth = v.images[SCENE_DEPTH];
    depth.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    v.depth_attachment = create_view(&depth, VK_IMAGE_VIEW_TYPE_2D, 0, 1);
    const VkImageView views[3] = {v.images[SCENE_COLOR].view, v.images[SCENE_ATTRIBUTES].view, v.depth_attachment};
    created = views[2] && create_framebuffer(&v.scene_framebuffer, v.scene_pass, views, 3);
  }
  return created;
}

static void transition(VkCommandBuffer command, Image *image, bool to_transfer) {
  const VkImageLayout shader_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  const VkImageMemoryBarrier barrier = {
    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
    .srcAccessMask = to_transfer || image->fresh ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT,
    .dstAccessMask = to_transfer ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT,
    .oldLayout = image->fresh ? VK_IMAGE_LAYOUT_UNDEFINED
                              : to_transfer ? shader_layout : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    .newLayout = to_transfer ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : shader_layout,
    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    .image = image->image,
    .subresourceRange = {
      image->aspect | (image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), 0, 1, 0, image->layers,
    },
  };
  vkCmdPipelineBarrier(command,
                       to_transfer || image->fresh ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                       to_transfer ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                       0, 0, NULL, 0, NULL, 1, &barrier);
  image->fresh = false;
}

/* Where the slot's copy of a frame has something. (The constants come first.) */
static VkDeviceSize offset_of(const Gpu3dFrame *frame, const void *at) {
  return v.slot * v.slot_bytes + (VkDeviceSize)((const uint8_t *)at - (const uint8_t *)frame->constants);
}

static void copy(const Gpu3dFrame *frame, const void *from, size_t bytes) {
  memcpy(v.mapped + offset_of(frame, from), from, bytes);
}

/* Copies the used ones of an image's equal parts, one below the other. */
static void upload_parts(VkCommandBuffer command, const Gpu3dFrame *frame, unsigned index, const uint8_t *data,
                         uint32_t used, uint32_t rows, uint32_t row_length, uint32_t part_bytes) {
  if (!used) return;
  Image *image = &v.images[index];
  VkBufferImageCopy copies[8];
  uint32_t count = 0;
  for (uint32_t part = 0; part < 8 && used >> part; part++) {
    if (!(used >> part & 1u)) continue;
    copy(frame, data + part * part_bytes, part_bytes);
    copies[count++] = (VkBufferImageCopy){
      .bufferOffset = offset_of(frame, data + part * part_bytes),
      .bufferRowLength = row_length,
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageOffset = {0, (int32_t)(part * rows), 0},
      .imageExtent = {image->width, rows, 1},
    };
  }
  transition(command, image, true);
  vkCmdCopyBufferToImage(command, v.buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, copies);
  transition(command, image, false);
}

static bool upload(VkCommandBuffer command, const Gpu3dFrame *frame) {
  if (v.bytes_per_pixel != frame->bytes_per_pixel) {
    const VkFormat format = frame->bytes_per_pixel == 2 ? VK_FORMAT_R5G6B5_UNORM_PACK16 : VK_FORMAT_R8G8B8A8_UNORM;
    for (unsigned i = LAYERS_A; i <= LAYERS_B; i++)
      if (!create_image(i, format, GPU3D_WIDTH, GPU3D_LINES * GPU3D_LAYERS, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    v.bytes_per_pixel = frame->bytes_per_pixel;
  }
  copy(frame, frame->constants, sizeof(*frame->constants));
  if (frame->scene) {
    copy(frame, frame->vertices, frame->vertex_count * sizeof(*frame->vertices));
    copy(frame, frame->indices, frame->index_count * sizeof(*frame->indices));
    upload_parts(command, frame, TEXTURE_MEMORY, frame->textures, frame->texture_slots, 64, 0, 0x20000);
    upload_parts(command, frame, PALETTE_MEMORY, frame->palettes, frame->palette_slots, 8, 0, 0x4000);
  }
  for (unsigned engine = 0; engine < 2; engine++)
    upload_parts(command, frame, LAYERS_A + engine, frame->layers[engine], frame->layer_mask[engine], GPU3D_LINES,
                 GPU3D_WIDTH * 4 / frame->bytes_per_pixel, GPU3D_LINES * GPU3D_WIDTH * 4);
  if (frame->capture.from_picture)
    upload_parts(command, frame, PICTURE, frame->picture, 1, GPU3D_LINES, 0, GPU3D_LINES * GPU3D_WIDTH * 2);
  for (unsigned i = 0; i < IMAGES; i++)
    if (v.images[i].fresh) transition(command, &v.images[i], false);
  return true;
}

static void write_set(VkDescriptorSet set, const Gpu3dFrame *frame, VkDeviceSize pass_offset,
                      const VkImageView *views, uint32_t view_count) {
  const VkDescriptorBufferInfo buffers[2] = {
    {v.buffer, offset_of(frame, frame->constants), sizeof(Gpu3dConstants)},
    {v.buffer, pass_offset, sizeof(Gpu3dPass)},
  };
  VkDescriptorImageInfo images[SCREEN_TEXTURES];
  VkWriteDescriptorSet writes[TEXTURE_BINDING + SCREEN_TEXTURES];
  for (uint32_t i = 0; i < TEXTURE_BINDING; i++)
    writes[i] = (VkWriteDescriptorSet){
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set, .dstBinding = i, .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &buffers[i],
    };
  for (uint32_t i = 0; i < view_count; i++) {
    images[i] = (VkDescriptorImageInfo){v.sampler, views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    writes[TEXTURE_BINDING + i] = (VkWriteDescriptorSet){
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set, .dstBinding = TEXTURE_BINDING + i, .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &images[i],
    };
  }
  vkUpdateDescriptorSets(v.device, TEXTURE_BINDING + view_count, writes, 0, NULL);
}

static void begin_pass(VkCommandBuffer command, VkRenderPass pass, VkFramebuffer framebuffer,
                       const VkClearValue *clear, uint32_t clear_count, VkDescriptorSet set) {
  const VkExtent2D size = {GPU3D_WIDTH * v.scale, GPU3D_LINES * v.scale};
  const VkRenderPassBeginInfo begin = {
    .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
    .renderPass = pass,
    .framebuffer = framebuffer,
    .renderArea = {{0, 0}, size},
    .clearValueCount = clear_count,
    .pClearValues = clear,
  };
  vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
  const VkViewport viewport = {0, 0, (float)size.width, (float)size.height, 0, 1};
  const VkRect2D scissor = {{0, 0}, size};
  vkCmdSetViewport(command, 0, 1, &viewport);
  vkCmdSetScissor(command, 0, 1, &scissor);
  vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, v.layout, 0, 1, &set, 0, NULL);
}

/* Vulkan's own clears ignore the write mask. */
static void clear_stencil(VkCommandBuffer command, uint8_t mask) {
  const VkStencilFaceFlags faces = VK_STENCIL_FACE_FRONT_AND_BACK;
  vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, v.stencil_clear);
  v.set_depth_write(command, VK_FALSE);
  v.set_depth_compare(command, VK_COMPARE_OP_ALWAYS);
  v.set_stencil_op(command, faces, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_ZERO, VK_COMPARE_OP_ALWAYS);
  vkCmdSetDepthBias(command, 0.f, 0.f, 0.f);
  vkCmdSetStencilCompareMask(command, faces, 0xff);
  vkCmdSetStencilWriteMask(command, faces, mask);
  vkCmdSetStencilReference(command, faces, 0);
  vkCmdDraw(command, 3, 1, 0, 0);
}

static void set_draw_state(VkCommandBuffer command, const Gpu3dDraw *draw) {
  static const uint8_t pipelines[] = {
    [GPU3D_DRAW_OPAQUE] = PIPELINE_OPAQUE,
    [GPU3D_DRAW_FIRST] = PIPELINE_FIRST,
    [GPU3D_DRAW_TRANSLUCENT] = PIPELINE_BLEND,
    [GPU3D_DRAW_SHADOW_CLEAR] = PIPELINE_MASK,
    [GPU3D_DRAW_SHADOW_MASK] = PIPELINE_MASK,
    [GPU3D_DRAW_SHADOW_SELF] = PIPELINE_MASK,
    [GPU3D_DRAW_SHADOW] = PIPELINE_BLEND,
  };
  static const VkCompareOp depth_tests[] = {VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_EQUAL};
  const VkStencilFaceFlags faces = VK_STENCIL_FACE_FRONT_AND_BACK;
  vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, v.scene[pipelines[draw->kind]][draw->lines ? 1 : 0]);
  v.set_depth_write(command, draw->depth_write);
  v.set_depth_compare(command, draw->kind == GPU3D_DRAW_SHADOW_SELF ? VK_COMPARE_OP_ALWAYS : depth_tests[draw->depth_equal]);
  vkCmdSetDepthBias(command, draw->depth_equal == 1 ? 8.f : 0.f, 0.f, 0.f);
  VkStencilOp pass = VK_STENCIL_OP_REPLACE, depth_fail = VK_STENCIL_OP_KEEP;
  VkCompareOp compare = VK_COMPARE_OP_NOT_EQUAL;
  switch (draw->kind) {
  case GPU3D_DRAW_OPAQUE:
    compare = VK_COMPARE_OP_ALWAYS;
    break;
  case GPU3D_DRAW_SHADOW_MASK:
    compare = VK_COMPARE_OP_ALWAYS;
    pass = VK_STENCIL_OP_KEEP;
    depth_fail = VK_STENCIL_OP_REPLACE;
    break;
  case GPU3D_DRAW_SHADOW_SELF:
  case GPU3D_DRAW_SHADOW:
    compare = VK_COMPARE_OP_EQUAL;
    pass = VK_STENCIL_OP_ZERO;
    break;
  }
  v.set_stencil_op(command, faces, VK_STENCIL_OP_KEEP, pass, depth_fail, compare);
  vkCmdSetStencilCompareMask(command, faces, draw->stencil_test);
  vkCmdSetStencilWriteMask(command, faces, draw->stencil_write);
  vkCmdSetStencilReference(command, faces, draw->stencil);
}

static void draw_scene(VkCommandBuffer command, const Gpu3dFrame *frame, VkDescriptorSet set) {
  const VkClearValue clear[3] = {
    {.color = {{frame->clear_color[0], frame->clear_color[1], frame->clear_color[2], frame->clear_color[3]}}},
    {.color = {{(float)frame->clear_id / 255.f, 0, frame->clear_fog ? 1.f : 0.f, 1}}},
    {.depthStencil = {frame->clear_depth, frame->clear_stencil}},
  };
  begin_pass(command, v.scene_pass, v.scene_framebuffer, clear, 3, set);
  const VkDeviceSize vertices = offset_of(frame, frame->vertices);
  vkCmdBindVertexBuffers(command, 0, 1, &v.buffer, &vertices);
  vkCmdBindIndexBuffer(command, v.buffer, offset_of(frame, frame->indices), VK_INDEX_TYPE_UINT16);
  for (uint32_t i = 0; i < frame->draw_count; i++) {
    const Gpu3dDraw *draw = &frame->draws[i];
    if (draw->kind == GPU3D_DRAW_SHADOW_CLEAR) {
      clear_stencil(command, draw->stencil_write);
      continue;
    }
    set_draw_state(command, draw);
    vkCmdDrawIndexed(command, draw->count, 1, draw->first, 0, 0);
  }
  vkCmdEndRenderPass(command);
}

/* The target's framebuffer, made when it is first needed. */
static VkFramebuffer target_framebuffer(unsigned target) {
  VkFramebuffer *framebuffer = &v.framebuffers[target];
  if (*framebuffer) return *framebuffer;
  VkImageView view;
  if (target < GPU3D_TARGET_CAPTURE) {
    view = v.images[SCREEN_TOP + target].view;
  } else {
    const unsigned layer = target - GPU3D_TARGET_CAPTURE;
    view = v.captured_layers[layer] = create_view(&v.images[CAPTURED], VK_IMAGE_VIEW_TYPE_2D, layer, 1);
  }
  create_framebuffer(framebuffer, v.picture_pass, &view, 1);
  return *framebuffer;
}

static void flush(void) {
  if (v.coherent) return;
  const VkMappedMemoryRange range = {
    .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
    .memory = v.memory,
    .size = VK_WHOLE_SIZE,
  };
  vkFlushMappedMemoryRanges(v.device, 1, &range);
}

bool drastic_gpu3d_vk_draw(VkCommandBuffer command, unsigned slot, const Gpu3dFrame *frame,
                           const VkImageView base[2], unsigned scale, VkImageView screens[2]) {
  screens[0] = screens[1] = VK_NULL_HANDLE;
  if (!v.device || slot >= v.slots || !set_scale(scale)) return false;
  v.slot = slot;
  Gpu3dPicture pictures[3];
  const unsigned count = drastic_gpu3d_plan(frame, scale, &v.captures, pictures);
  if (!upload(command, frame)) return false;
  const VkDeviceSize passes = slot * v.slot_bytes + v.frame_bytes;
  for (unsigned i = 0; i < count; i++)
    memcpy(v.mapped + passes + i * PASS_BYTES, &pictures[i].pass, sizeof(pictures[i].pass));
  flush();
  if (frame->scene) {
    const VkImageView views[2] = {v.images[TEXTURE_MEMORY].view, v.images[PALETTE_MEMORY].view};
    write_set(v.sets[slot][0], frame, passes, views, 2);
    draw_scene(command, frame, v.sets[slot][0]);
  }
  for (unsigned i = 0; i < count; i++) {
    const Gpu3dPicture *picture = &pictures[i];
    const VkDescriptorSet set = v.sets[slot][1 + i];
    const VkImageView views[SCREEN_TEXTURES] = {
      v.images[SCENE_COLOR].view, v.images[SCENE_ATTRIBUTES].view, v.images[SCENE_DEPTH].view, base[picture->base],
      v.images[LAYERS_A + picture->pass.engine].view, v.images[CAPTURED].view, v.images[PICTURE].view,
    };
    const VkFramebuffer framebuffer = target_framebuffer(picture->target);
    if (!framebuffer) return false;
    write_set(set, frame, passes + i * PASS_BYTES, views, SCREEN_TEXTURES);
    begin_pass(command, v.picture_pass, framebuffer, NULL, 0, set);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, v.screen);
    vkCmdDraw(command, 3, 1, 0, 0);
    vkCmdEndRenderPass(command);
    if (picture->target < GPU3D_TARGET_CAPTURE) screens[picture->target] = v.images[SCREEN_TOP + picture->target].view;
  }
  return true;
}
