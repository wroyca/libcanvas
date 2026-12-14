#include <libcanvas/renderer.hxx>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef _WIN32
#  include <wayland-client.h>

#  define VK_USE_PLATFORM_WAYLAND_KHR
#else
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

#  define VK_USE_PLATFORM_WIN32_KHR
#endif

#include <vulkan/vulkan.h>

#include <libcanvas/contract.hxx>

#include <libcanvas/style.hxx>
#include <libcanvas/camera.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    // The compiled shaders, each a SPIR-V module defined as an array of
    // words (see the buildfile).
    //
    // We compile them into the library because these two programs are part
    // of this renderer in much the same way as the code below is. In
    // particular, opening a renderer should not introduce another run-time
    // dependency on finding files that were present when the library was
    // built.
    //
#include <libcanvas/quad-vert-spv.hxx>
#include <libcanvas/quad-frag-spv.hxx>
#include <libcanvas/solid-vert-spv.hxx>
#include <libcanvas/solid-frag-spv.hxx>

    // How many frames may be in flight.
    //
    // Two lets us fill the next frame while the device is still drawing the
    // current one. There is little work here that benefits from making the
    // queue any deeper, and every additional frame would also be another
    // frame of input latency.
    //
    constexpr uint32_t in_flight (2);

    // The instances one frame may hold. Keep this fixed so filling a frame
    // never has to replace a buffer that the device may still be reading.
    //
    // A frame larger than this is consequently truncated at the renderer
    // boundary. The command stream is truncated to the same point below.
    //
    constexpr uint32_t instance_capacity (1u << 18);

    // The depth solids are tested against (see solid_instance). Every
    // desktop device can attach it.
    //
    constexpr VkFormat depth_format (VK_FORMAT_D32_SFLOAT);

    // What a solid's draw pushes, as solid.vert declares it.
    //
    struct solid_push
    {
      float    transform[16];
      float    light[4];
      uint32_t color;
      uint32_t blend;
      float    cutoff;
    };

    // The solids' pipelines, one for each solid_blend.
    //
    constexpr uint32_t solid_blends (4);

    bool
    fail (const char* what, VkResult r) noexcept
    {
      // Keep this usable from the failure paths where there may be very
      // little renderer state left to rely on. The operation name normally
      // tells us enough to find the failed call and the numeric result is
      // what we need to look up the Vulkan reason.
      //
      fprintf (stderr, "canvas: %s failed with %d\n", what,
               static_cast<int> (r));

      return false;
    }
  }

  // An image on the device that is sampled: a glyph atlas, or a solid's
  // texture.
  //
  // It stays mapped. It uses linear host coherent memory, and new glyphs
  // are written into atlas space before a submitted frame can refer to
  // those texels.
  //
  struct mapped_image
  {
    VkImage        image;
    VkDeviceMemory memory;
    VkImageView    view;

    uint8_t* mapped;
    uint64_t offset;
    uint64_t pitch;
    uint32_t width;
    uint32_t height;
  };

  // A solid's texture on the device: its levels, in device memory, which
  // only a copy (when it is set) writes.
  //
  struct texture_image
  {
    VkImage        image;
    VkDeviceMemory memory;
    VkImageView    view;
  };

  // Return the format of an atlas of a kind on the device.
  //
  inline VkFormat
  atlas_format (atlas_kind k) noexcept
  {
    return k == atlas_kind::color
      ? VK_FORMAT_B8G8R8A8_UNORM
      : VK_FORMAT_R8_UNORM;
  }

  // A mesh on the device: its positions, then its normals, then its
  // texture coordinates (zeros if it has none), and then its indices, in
  // one buffer.
  //
  struct mesh_buffer
  {
    VkBuffer       buffer;
    VkDeviceMemory memory;

    VkDeviceSize normal;
    VkDeviceSize uv;
    VkDeviceSize index;

    uint32_t index_count;
  };

  struct renderer
  {
    VkInstance       instance;
    VkPhysicalDevice physical;
    VkDevice         device;
    VkQueue          queue;
    uint32_t         family;

    VkSurfaceKHR   surface;
    VkSwapchainKHR swapchain;
    VkFormat       format;
    VkExtent2D     extent;

    uint32_t      image_count;
    VkImage       images[8];
    VkImageView   views[8];
    VkFramebuffer framebuffers[8];

    // One depth image is enough for every swapchain image: the render pass
    // orders one frame's depth after the last's.
    //
    VkImage        depth;
    VkDeviceMemory depth_memory;
    VkImageView    depth_view;

    VkRenderPass     pass;
    VkPipelineLayout layout;
    VkPipeline       pipeline;

    VkPipelineLayout solid_layout;
    VkPipeline       solid_pipelines[solid_blends];

    mesh_buffer meshes[renderer_mesh_capacity];

    // The solids' textures (see renderer_set_texture()), each its own
    // descriptor set, and after them a white pixel, which is what a solid
    // without one is drawn with. They are sampled as repeating.
    //
    VkDescriptorSetLayout texture_layout;
    VkDescriptorPool      texture_pool;
    VkSampler             texture_sampler;

    texture_image   textures[renderer_texture_capacity + 1];
    VkDescriptorSet texture_sets[renderer_texture_capacity + 1];

    VkDescriptorSetLayout set_layout;
    VkDescriptorPool      set_pool;
    VkDescriptorSet       set;

    // The atlases, by atlas_kind, each bound at its index.
    //
    mapped_image atlases[atlas_kinds];

    VkSampler sampler;

    VkCommandPool   command_pool;
    VkCommandBuffer commands[in_flight];

    VkSemaphore acquired[in_flight];
    VkFence     idle[in_flight];

    // Signaled when the image it names has been drawn.
    //
    // Note that this follows swapchain images, not frame slots. Presentation
    // keeps hold of the semaphore until it is finished with that image and
    // the compositor is free to return images in an order unrelated to our
    // two-slot frame ring.
    //
    VkSemaphore drawn[8];

    // Instance storage follows the frame slots. Once idle[i] is signaled we
    // own buffer[i] again and can fill its persistent mapping for the next
    // use of that slot.
    //
    VkBuffer       buffer[in_flight];
    VkDeviceMemory buffer_memory[in_flight];
    void*          buffer_mapped[in_flight];

    uint32_t frame;
    uint32_t stale;

    // Where the scene is looked at from. The default is chosen below so the
    // ordinary two-dimensional case takes this same rendering path.
    //
    camera camera_;
  };

  namespace
  {
    uint32_t
    memory_type (renderer* r,
                 uint32_t bits,
                 VkMemoryPropertyFlags want) noexcept
    {
      VkPhysicalDeviceMemoryProperties p;

      vkGetPhysicalDeviceMemoryProperties (r->physical, &p);

      // bits is the set of memory types this particular resource may use.
      // Find the first member of that set with all the properties requested
      // by the caller. At present both callers ask for memory that can stay
      // mapped and needs no explicit host cache flush.
      //
      for (uint32_t i (0); i != p.memoryTypeCount; ++i)
        if ((bits & (1u << i)) != 0 &&
            (p.memoryTypes[i].propertyFlags & want) == want)
          return i;

      // UINT32_MAX cannot be a memory type index, which makes it convenient
      // for the caller to fold this case into its allocation failure path.
      //
      return UINT32_MAX;
    }

    void
    destroy_swapchain (renderer* r) noexcept
    {
      // The images themselves belong to the swapchain. The views and
      // framebuffers were made by us from those images and therefore have to
      // go before the swapchain handle is destroyed.
      //
      // Note that this function leaves r->swapchain alone. make_swapchain()
      // needs the old handle alive while creating its replacement.
      //
      for (uint32_t i (0); i != r->image_count; ++i)
      {
        if (r->framebuffers[i] != VK_NULL_HANDLE)
          vkDestroyFramebuffer (r->device, r->framebuffers[i], nullptr);

        if (r->views[i] != VK_NULL_HANDLE)
          vkDestroyImageView (r->device, r->views[i], nullptr);

        // Keep cleanup idempotent enough for the partially constructed cases
        // that can reach renderer_close().
        //
        r->framebuffers[i] = VK_NULL_HANDLE;
        r->views[i]        = VK_NULL_HANDLE;
      }

      r->image_count = 0;

      if (r->depth_view != VK_NULL_HANDLE)
        vkDestroyImageView (r->device, r->depth_view, nullptr);

      if (r->depth != VK_NULL_HANDLE)
        vkDestroyImage (r->device, r->depth, nullptr);

      if (r->depth_memory != VK_NULL_HANDLE)
        vkFreeMemory (r->device, r->depth_memory, nullptr);

      r->depth_view   = VK_NULL_HANDLE;
      r->depth        = VK_NULL_HANDLE;
      r->depth_memory = VK_NULL_HANDLE;
    }

    // Make the depth image for an extent.
    //
    bool
    make_depth (renderer* r, VkExtent2D e) noexcept
    {
      VkImageCreateInfo ii {};

      ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      ii.imageType     = VK_IMAGE_TYPE_2D;
      ii.format        = depth_format;
      ii.extent        = VkExtent3D {e.width, e.height, 1};
      ii.mipLevels     = 1;
      ii.arrayLayers   = 1;
      ii.samples       = VK_SAMPLE_COUNT_1_BIT;
      ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
      ii.usage         = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
      ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
      ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (VkResult res = vkCreateImage (r->device, &ii, nullptr, &r->depth);
          res != VK_SUCCESS)
        return fail ("vkCreateImage", res);

      VkMemoryRequirements mr;

      vkGetImageMemoryRequirements (r->device, r->depth, &mr);

      VkMemoryAllocateInfo ma {};

      ma.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ma.allocationSize  = mr.size;
      ma.memoryTypeIndex = memory_type (r,
                                        mr.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      if (ma.memoryTypeIndex == UINT32_MAX ||
          vkAllocateMemory (r->device, &ma, nullptr, &r->depth_memory) !=
          VK_SUCCESS)
      {
        fprintf (stderr, "canvas: no device memory for depth\n");
        return false;
      }

      vkBindImageMemory (r->device, r->depth, r->depth_memory, 0);

      VkImageViewCreateInfo vi {};

      vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      vi.image    = r->depth;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format   = depth_format;

      vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      vi.subresourceRange.levelCount = 1;
      vi.subresourceRange.layerCount = 1;

      return vkCreateImageView (r->device, &vi, nullptr, &r->depth_view) ==
             VK_SUCCESS;
    }

    bool
    make_swapchain (renderer* r, uint32_t w, uint32_t h) noexcept
    {
      // Surface capabilities can change as part of the resize that caused us
      // to arrive here, so ask again for every generation.
      //
      VkSurfaceCapabilitiesKHR caps;

      if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR (r->physical, r->surface,
                                                     &caps) != VK_SUCCESS)
        return false;

      // Normally w and h are the size from the configure that asked us to
      // rebuild. A surface with a fixed currentExtent has already made that
      // choice for us, so use the value Vulkan reports in that case.
      //
      VkExtent2D e {w, h};

      if (caps.currentExtent.width != UINT32_MAX)
        e = caps.currentExtent;

      // Zero is a transient and useful size for a surface, for example while
      // it is hidden. There is no useful swapchain to make for it. Bail out
      // and let a later configure or frame try again when the surface has an
      // area.
      //
      if (e.width == 0 || e.height == 0)
        return false;

      // One image beyond the minimum normally gives us an image to render
      // into while the compositor still owns the previous one. Respect an
      // explicit maximum where the implementation supplies one.
      //
      uint32_t want (caps.minImageCount + 1);

      if (caps.maxImageCount != 0 && want > caps.maxImageCount)
        want = caps.maxImageCount;

      // Keep the old generation alive through vkCreateSwapchainKHR(). Apart
      // from satisfying oldSwapchain, this gives the implementation the
      // information it needs to carry presentation state into the
      // replacement.
      //
      VkSwapchainKHR old (r->swapchain);

      VkSwapchainCreateInfoKHR ci {};

      ci.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
      ci.surface          = r->surface;
      ci.minImageCount    = want;
      ci.imageFormat      = r->format;
      ci.imageColorSpace  = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      ci.imageExtent      = e;
      ci.imageArrayLayers = 1;
      ci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
      ci.preTransform     = caps.currentTransform;
      ci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;

      // Opaque is the normal case. If this surface does not offer it, use one
      // of the alpha conventions it does advertise. Canvas itself does not
      // attach any additional meaning to the choice here.
      //
      if ((caps.supportedCompositeAlpha &
           VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0)
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
      else if ((caps.supportedCompositeAlpha &
                VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) != 0)
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
      else if ((caps.supportedCompositeAlpha &
                VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) != 0)
        ci.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;

      // FIFO is always available. It also makes an interactive resize proceed
      // at the rate at which the display consumes frames, which is quite
      // visible when configure events are arriving faster than that.
      //
      // Prefer mailbox when it is available. A completed frame can then
      // supersede an older queued frame without tearing, which lets the
      // visible surface keep up with the most recent configure.
      //
      // On Windows prefer immediate before that, which is presenting with
      // no vertical sync at all: a frame is shown as soon as it is done,
      // at the cost of tearing. Where the driver offers mailbox but not
      // immediate it is the next best, and FIFO (synchronized) is the last
      // resort there as everywhere.
      //
      {
        uint32_t pn (0);

        vkGetPhysicalDeviceSurfacePresentModesKHR (r->physical,
                                                   r->surface,
                                                   &pn,
                                                   nullptr);

        // We only need to know whether the modes we prefer occur in the
        // returned set. Keep discovery bounded like the other small Vulkan
        // arrays in this renderer.
        //
        if (pn > 8)
          pn = 8;

        VkPresentModeKHR pm[8];

        vkGetPhysicalDeviceSurfacePresentModesKHR (r->physical,
                                                   r->surface,
                                                   &pn,
                                                   pm);

        // The modes in the order we prefer them, best first.
        //
        static const VkPresentModeKHR preferred[] {
#ifdef _WIN32
          VK_PRESENT_MODE_IMMEDIATE_KHR,
#endif
          VK_PRESENT_MODE_MAILBOX_KHR};

        ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;

        for (VkPresentModeKHR m: preferred)
        {
          bool offered (false);
          for (uint32_t i (0); i != pn && !offered; ++i)
            offered = pm[i] == m;

          if (offered)
          {
            ci.presentMode = m;
            break;
          }
        }

        // This is useful when chasing resize latency, though swapchain
        // creation is normal enough that printing it unconditionally would be
        // noisy.
        //
        if (getenv ("CANVAS_TIMING") != nullptr)
          fprintf (stderr, "canvas: present mode %s, %ux%u, %u images\n",
                   ci.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR
                     ? "immediate"
                     : ci.presentMode == VK_PRESENT_MODE_MAILBOX_KHR
                     ? "mailbox" : "fifo",
                   e.width, e.height, want);
      }

      ci.clipped      = VK_TRUE;
      ci.oldSwapchain = old;

      VkResult res (vkCreateSwapchainKHR (r->device, &ci, nullptr,
                                          &r->swapchain));

      // The views and framebuffers still refer to images from old. Dispose of
      // those before disposing of the old swapchain itself. Note that this
      // comes after vkCreateSwapchainKHR(), since oldSwapchain has to remain
      // valid through that call.
      //
      if (old != VK_NULL_HANDLE)
      {
        destroy_swapchain (r);

        vkDestroySwapchainKHR (r->device, old, nullptr);
      }

      if (res != VK_SUCCESS)
        return fail ("vkCreateSwapchainKHR", res);

      r->extent = e;

      // The swapchain owns its images and gives us their handles. There is no
      // useful reason to allocate here for the small image counts expected of
      // a presentation swapchain, so keep the same fixed bound as renderer.
      //
      uint32_t n (0);

      vkGetSwapchainImagesKHR (r->device, r->swapchain, &n, nullptr);

      if (n > 8)
        n = 8;

      vkGetSwapchainImagesKHR (r->device, r->swapchain, &n, r->images);

      r->image_count = n;

      if (!make_depth (r, e))
        return false;

      // Everything below is our part of this swapchain generation. Each image
      // gets a view and a framebuffer for the attachments expected by the
      // render pass: its own color, and the depth they share.
      //
      for (uint32_t i (0); i != n; ++i)
      {
        VkImageViewCreateInfo vi {};

        vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image    = r->images[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format   = r->format;

        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;

        if (vkCreateImageView (r->device, &vi, nullptr, r->views + i) !=
            VK_SUCCESS)
          return false;

        const VkImageView at[2] {r->views[i], r->depth_view};

        VkFramebufferCreateInfo fi {};

        fi.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fi.renderPass      = r->pass;
        fi.attachmentCount = 2;
        fi.pAttachments    = at;
        fi.width           = e.width;
        fi.height          = e.height;
        fi.layers          = 1;

        if (vkCreateFramebuffer (r->device, &fi, nullptr,
                                 r->framebuffers + i) != VK_SUCCESS)
          return false;
      }

      return true;
    }

    VkShaderModule
    make_module (renderer* r, const uint32_t* p, size_t n) noexcept
    {
      VkShaderModuleCreateInfo ci {};

      ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      ci.codeSize = n;
      ci.pCode    = p;

      VkShaderModule m (VK_NULL_HANDLE);

      // Returning a null handle keeps the error handling in make_pipeline()
      // simple, and there is no half-made module for anybody else to clean
      // up.
      //
      vkCreateShaderModule (r->device, &ci, nullptr, &m);

      return m;
    }

    bool
    make_pipeline (renderer* r) noexcept
    {
      // These modules only exist long enough to create the pipeline. Once
      // that has happened Vulkan no longer needs the module handles, so keep
      // their lifetime local to this function.
      //
      VkShaderModule v (make_module (r, quad_vert, sizeof (quad_vert)));
      VkShaderModule f (make_module (r, quad_frag, sizeof (quad_frag)));

      if (v == VK_NULL_HANDLE || f == VK_NULL_HANDLE)
        return false;

      VkPipelineShaderStageCreateInfo stages[2] {};

      stages[0].sType  =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;

      stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
      stages[0].module = v;
      stages[0].pName  = "main";

      stages[1].sType  =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;

      stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
      stages[1].module = f;
      stages[1].pName  = "main";

      // quad.vert manufactures the four corners from the vertex index. The
      // buffer consequently contains one record per quad and advances once
      // per instance.
      //
      VkVertexInputBindingDescription bind {};

      bind.binding   = 0;
      bind.stride    = sizeof (quad_instance);
      bind.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

      // This table is the interface between quad_instance and quad.vert. Keep
      // the offsets expressed in terms of the C++ record so changing its
      // layout cannot silently leave numeric offsets behind.
      //
      // Note also that the count is taken from the array itself. Adding an
      // attribute then means stating it in one place here.
      //
      VkVertexInputAttributeDescription attr[7] {};

      attr[0].location = 0;
      attr[0].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
      attr[0].offset   = offsetof (quad_instance, x0);

      attr[1].location = 1;
      attr[1].format   = VK_FORMAT_R32G32B32_SFLOAT;
      attr[1].offset   = offsetof (quad_instance, px);

      attr[2].location = 2;
      attr[2].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
      attr[2].offset   = offsetof (quad_instance, qx);

      attr[3].location = 3;
      attr[3].format   = VK_FORMAT_R32_SFLOAT;
      attr[3].offset   = offsetof (quad_instance, scale);

      attr[4].location = 4;
      attr[4].format   = VK_FORMAT_R32G32B32A32_UINT;
      attr[4].offset   = offsetof (quad_instance, color);

      attr[5].location = 5;
      attr[5].format   = VK_FORMAT_R32_SFLOAT;
      attr[5].offset   = offsetof (quad_instance, border_width);

      attr[6].location = 6;
      attr[6].format   = VK_FORMAT_R32_UINT;
      attr[6].offset   = offsetof (quad_instance, flags);

      VkPipelineVertexInputStateCreateInfo vin {};

      vin.sType =
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

      vin.vertexBindingDescriptionCount   = 1;
      vin.pVertexBindingDescriptions      = &bind;
      vin.vertexAttributeDescriptionCount =
        sizeof (attr) / sizeof (attr[0]);
      vin.pVertexAttributeDescriptions    = attr;

      // Four generated vertices make the quad as one strip. Every draw starts
      // the strip at vertex zero, so there is no restart state involved.
      //
      VkPipelineInputAssemblyStateCreateInfo ia {};

      ia.sType =
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;

      ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

      // The viewport follows the swapchain extent and the scissor follows the
      // compiled draw command. Both are dynamic below, though the pipeline
      // still needs their counts here.
      //
      VkPipelineViewportStateCreateInfo vp {};

      vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;

      vp.viewportCount = 1;
      vp.scissorCount  = 1;

      // A spatial quad can be viewed from either side as it turns, so there
      // is no face to cull at this level.
      //
      VkPipelineRasterizationStateCreateInfo rs {};

      rs.sType =
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;

      rs.polygonMode = VK_POLYGON_MODE_FILL;
      rs.cullMode    = VK_CULL_MODE_NONE;
      rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
      rs.lineWidth   = 1.0f;

      VkPipelineMultisampleStateCreateInfo ms {};

      ms.sType =
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;

      ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

      // The fragment shader produces straight alpha, so use the same "over"
      // operation as the software rasterizer. The equation has to stay
      // identical since the software path is also the reference for what a
      // compiled frame means.
      //
      VkPipelineColorBlendAttachmentState cb {};

      cb.blendEnable         = VK_TRUE;
      cb.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      cb.colorBlendOp        = VK_BLEND_OP_ADD;

      cb.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      cb.alphaBlendOp        = VK_BLEND_OP_ADD;

      cb.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                          VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT;

      VkPipelineColorBlendStateCreateInfo bl {};

      bl.sType =
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;

      bl.attachmentCount = 1;
      bl.pAttachments    = &cb;

      VkDynamicState dyn[2] {VK_DYNAMIC_STATE_VIEWPORT,
                             VK_DYNAMIC_STATE_SCISSOR};

      VkPipelineDynamicStateCreateInfo ds {};

      ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;

      ds.dynamicStateCount = 2;
      ds.pDynamicStates    = dyn;

      // Quads are drawn in painter's order, so they neither test nor write
      // the depth that solids use.
      //
      VkPipelineDepthStencilStateCreateInfo dp {};

      dp.sType =
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

      // At this point all state that describes the interpretation of one
      // quad_instance is fixed. A frame changes the camera through push
      // constants and changes clipping through the dynamic scissor.
      //
      VkGraphicsPipelineCreateInfo pi {};

      pi.sType               =
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;

      pi.stageCount          = 2;
      pi.pStages             = stages;
      pi.pVertexInputState   = &vin;
      pi.pInputAssemblyState = &ia;
      pi.pViewportState      = &vp;
      pi.pRasterizationState = &rs;
      pi.pMultisampleState   = &ms;
      pi.pColorBlendState    = &bl;
      pi.pDepthStencilState  = &dp;
      pi.pDynamicState       = &ds;
      pi.layout              = r->layout;
      pi.renderPass          = r->pass;

      VkResult res (
        vkCreateGraphicsPipelines (r->device, VK_NULL_HANDLE, 1,
                                   &pi, nullptr, &r->pipeline));

      // Pipeline creation has finished with the modules on either outcome.
      //
      vkDestroyShaderModule (r->device, v, nullptr);
      vkDestroyShaderModule (r->device, f, nullptr);

      if (res != VK_SUCCESS)
        return fail ("vkCreateGraphicsPipelines", res);

      // The solids' program, which differs from the quads' in what it draws
      // from (a mesh's vertices, a stream each, and its indices), that it
      // tests depth, and how it blends.
      //
      v = make_module (r, solid_vert, sizeof (solid_vert));
      f = make_module (r, solid_frag, sizeof (solid_frag));

      if (v == VK_NULL_HANDLE || f == VK_NULL_HANDLE)
        return false;

      stages[0].module = v;
      stages[1].module = f;

      VkVertexInputBindingDescription   sb[3] {};
      VkVertexInputAttributeDescription sa[3] {};

      for (uint32_t i (0); i != 3; ++i)
      {
        sb[i].binding   = i;
        sb[i].stride    = sizeof (float) * (i != 2 ? 3 : 2);
        sb[i].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

        sa[i].location = i;
        sa[i].binding  = i;
        sa[i].format   = i != 2
                         ? VK_FORMAT_R32G32B32_SFLOAT
                         : VK_FORMAT_R32G32_SFLOAT;
      }

      vin.vertexBindingDescriptionCount   = 3;
      vin.pVertexBindingDescriptions      = sb;
      vin.vertexAttributeDescriptionCount = 3;
      vin.pVertexAttributeDescriptions    = sa;

      ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

      dp.depthTestEnable  = VK_TRUE;
      dp.depthCompareOp   = VK_COMPARE_OP_LESS;

      pi.layout = r->solid_layout;

      // One that covers writes depth and doesn't blend, and the rest blend
      // (as the rasterizer does, see fill_triangle()) and don't.
      //
      for (uint32_t b (0); b != solid_blends && res == VK_SUCCESS; ++b)
      {
        const solid_blend sb (static_cast<solid_blend> (b));

        cb.blendEnable      = sb != solid_blend::opaque;
        dp.depthWriteEnable = sb == solid_blend::opaque;

        cb.srcColorBlendFactor = sb == solid_blend::alpha
                                 ? VK_BLEND_FACTOR_SRC_ALPHA
                                 : VK_BLEND_FACTOR_ONE;
        cb.dstColorBlendFactor = sb == solid_blend::add
                                 ? VK_BLEND_FACTOR_ONE
                                 : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cb.srcAlphaBlendFactor = sb == solid_blend::add
                                 ? VK_BLEND_FACTOR_ZERO
                                 : VK_BLEND_FACTOR_ONE;
        cb.dstAlphaBlendFactor = sb == solid_blend::add
                                 ? VK_BLEND_FACTOR_ONE
                                 : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

        res = vkCreateGraphicsPipelines (r->device, VK_NULL_HANDLE, 1,
                                         &pi, nullptr,
                                         r->solid_pipelines + b);
      }

      vkDestroyShaderModule (r->device, v, nullptr);
      vkDestroyShaderModule (r->device, f, nullptr);

      return res == VK_SUCCESS
        ? true
        : fail ("vkCreateGraphicsPipelines", res);
    }
  }

  namespace
  {
    // Destroy an image. It is empty afterwards.
    //
    void
    destroy_image (renderer* r, mapped_image& a) noexcept
    {
      if (a.view != VK_NULL_HANDLE)
        vkDestroyImageView (r->device, a.view, nullptr);

      if (a.image != VK_NULL_HANDLE)
        vkDestroyImage (r->device, a.image, nullptr);

      if (a.memory != VK_NULL_HANDLE)
      {
        if (a.mapped != nullptr)
          vkUnmapMemory (r->device, a.memory);

        vkFreeMemory (r->device, a.memory, nullptr);
      }

      a = mapped_image {};
    }

    // Destroy a texture. It is empty afterwards.
    //
    void
    destroy_texture (renderer* r, texture_image& t) noexcept
    {
      if (t.view != VK_NULL_HANDLE)
        vkDestroyImageView (r->device, t.view, nullptr);

      if (t.image != VK_NULL_HANDLE)
        vkDestroyImage (r->device, t.image, nullptr);

      if (t.memory != VK_NULL_HANDLE)
        vkFreeMemory (r->device, t.memory, nullptr);

      t = texture_image {};
    }

    bool
    set_texture (renderer*, uint32_t, const texture_data&) noexcept;

    // Destroy a mesh's buffer. It is empty afterwards.
    //
    void
    destroy_mesh (renderer* r, mesh_buffer& m) noexcept
    {
      if (m.buffer != VK_NULL_HANDLE)
        vkDestroyBuffer (r->device, m.buffer, nullptr);

      if (m.memory != VK_NULL_HANDLE)
        vkFreeMemory (r->device, m.memory, nullptr);

      m = mesh_buffer {};
    }
  }

  renderer*
  renderer_open (const renderer_config& c) noexcept
  {
    // Zero initialization is useful here because opening the renderer is a
    // long sequence of Vulkan objects whose lifetimes nest. Any failure can
    // hand the partially constructed object to renderer_close(), where an
    // untouched slot must look like an absent object.
    //
    renderer* r (
      static_cast<renderer*> (calloc (1, sizeof (renderer))));

    if (r == nullptr)
      return nullptr;

    // Start with only the instance extensions required to make a presentation
    // surface of the window system's (Wayland's, or Win32's on Windows).
    // There is no instance extension discovery policy in the renderer beyond
    // that.
    //
    const char* exts[2] {VK_KHR_SURFACE_EXTENSION_NAME,
#ifndef _WIN32
                         VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME
#else
                         VK_KHR_WIN32_SURFACE_EXTENSION_NAME
#endif
                        };

    const char* layers[1] {"VK_LAYER_KHRONOS_validation"};

    VkApplicationInfo ai {};

    ai.sType       = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pEngineName = "canvas";
    ai.apiVersion  = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ii {};

    ii.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ii.pApplicationInfo        = &ai;
    ii.enabledExtensionCount   = 2;
    ii.ppEnabledExtensionNames = exts;

    if (c.validate)
    {
      ii.enabledLayerCount   = 1;
      ii.ppEnabledLayerNames = layers;
    }

    if (vkCreateInstance (&ii, nullptr, &r->instance) != VK_SUCCESS)
    {
      // Validation is requested by the application as a development aid. A
      // machine without the validation layer can still be perfectly capable
      // of running the renderer, so retry once without the optional layer.
      //
      ii.enabledLayerCount = 0;

      if (vkCreateInstance (&ii, nullptr, &r->instance) != VK_SUCCESS)
      {
        fprintf (stderr, "canvas: no Vulkan instance\n");

        free (r);

        return nullptr;
      }
    }

    // The window system's objects remain owned by the window side. Vulkan
    // only needs their handles to establish the presentation surface
    // associated with this renderer: Wayland's display and surface, or the
    // module instance and the window on Windows (see window.hxx).
    //
#ifndef _WIN32
    VkWaylandSurfaceCreateInfoKHR si {};

    si.sType   = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
    si.display = static_cast<wl_display*> (c.native_display);
    si.surface = static_cast<wl_surface*> (c.native_surface);

    const VkResult made (
      vkCreateWaylandSurfaceKHR (r->instance, &si, nullptr, &r->surface));
#else
    VkWin32SurfaceCreateInfoKHR si {};

    si.sType     = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    si.hinstance = static_cast<HINSTANCE> (c.native_display);
    si.hwnd      = static_cast<HWND> (c.native_surface);

    const VkResult made (
      vkCreateWin32SurfaceKHR (r->instance, &si, nullptr, &r->surface));
#endif

    if (made != VK_SUCCESS)
    {
      fprintf (stderr, "canvas: unable to present to this surface\n");

      renderer_close (r);

      return nullptr;
    }

    // Find one queue family that can carry the frame all the way through
    // graphics and presentation. With a single family the swapchain images
    // never need queue-family ownership transfers, which is the assumption
    // the rest of this renderer makes.
    //
    // We otherwise have no device preference here. Take the first physical
    // device that satisfies that requirement.
    //
    uint32_t n (0);

    vkEnumeratePhysicalDevices (r->instance, &n, nullptr);

    if (n > 8)
      n = 8;

    VkPhysicalDevice devices[8];

    vkEnumeratePhysicalDevices (r->instance, &n, devices);

    r->family = UINT32_MAX;

    for (uint32_t i (0); i != n && r->family == UINT32_MAX; ++i)
    {
      uint32_t fn (0);

      vkGetPhysicalDeviceQueueFamilyProperties (devices[i], &fn, nullptr);

      if (fn > 16)
        fn = 16;

      VkQueueFamilyProperties fp[16];

      vkGetPhysicalDeviceQueueFamilyProperties (devices[i], &fn, fp);

      for (uint32_t q (0); q != fn; ++q)
      {
        VkBool32 present (VK_FALSE);

        vkGetPhysicalDeviceSurfaceSupportKHR (devices[i], q, r->surface,
                                              &present);

        if ((fp[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 &&
            present == VK_TRUE)
        {
          r->physical = devices[i];
          r->family   = q;
          break;
        }
      }
    }

    // Bail out if no queue satisfies the assumption above. Splitting
    // rendering and presentation across queue families would require a
    // different image ownership scheme throughout the frame path.
    //
    if (r->family == UINT32_MAX)
    {
      fprintf (stderr, "canvas: no device can draw and present here\n");

      renderer_close (r);

      return nullptr;
    }

    // One queue is sufficient since all work submitted by this renderer is
    // ordered through the same queue.
    //
    float priority (1.0f);

    VkDeviceQueueCreateInfo qi {};

    qi.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = r->family;
    qi.queueCount       = 1;
    qi.pQueuePriorities = &priority;

    const char* dexts[1] {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkDeviceCreateInfo di {};

    di.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    di.queueCreateInfoCount    = 1;
    di.pQueueCreateInfos       = &qi;
    di.enabledExtensionCount   = 1;
    di.ppEnabledExtensionNames = dexts;

    if (vkCreateDevice (r->physical, &di, nullptr, &r->device) != VK_SUCCESS)
    {
      fprintf (stderr, "canvas: unable to open the device\n");

      renderer_close (r);

      return nullptr;
    }

    vkGetDeviceQueue (r->device, r->family, 0, &r->queue);

    // Pick the attachment format before creating the render pass, since the
    // pass and the pipeline will live across swapchain resizes. BGRA8 is the
    // representation we expect for an ordinary desktop surface, and the first
    // advertised format is a suitable fallback.
    //
    uint32_t fn (0);

    vkGetPhysicalDeviceSurfaceFormatsKHR (r->physical, r->surface, &fn,
                                          nullptr);

    if (fn > 32)
      fn = 32;

    VkSurfaceFormatKHR formats[32];

    vkGetPhysicalDeviceSurfaceFormatsKHR (r->physical, r->surface, &fn,
                                          formats);

    r->format = fn != 0 ? formats[0].format : VK_FORMAT_B8G8R8A8_UNORM;

    for (uint32_t i (0); i != fn; ++i)
      if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM)
      {
        r->format = formats[i].format;
        break;
      }

    // The pass has one attachment and owns the useful lifetime of a swapchain
    // image for one frame. We never need its previous contents, so
    // acquisition starts with an undefined image and the pass leaves it ready
    // for presentation.
    //
    VkAttachmentDescription at {};

    at.format         = r->format;
    at.samples        = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    at.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    at.finalLayout    = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference ar {};

    ar.attachment = 0;
    ar.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    // The depth solids are tested against starts each frame cleared and
    // isn't kept past it.
    //
    VkAttachmentDescription dt {};

    dt.format         = depth_format;
    dt.samples        = VK_SAMPLE_COUNT_1_BIT;
    dt.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    dt.storeOp        = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    dt.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    dt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    dt.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    dt.finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    const VkAttachmentDescription ats[2] {at, dt};

    VkAttachmentReference dr {};

    dr.attachment = 1;
    dr.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription sp {};

    sp.pipelineBindPoint       = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount    = 1;
    sp.pColorAttachments       = &ar;
    sp.pDepthStencilAttachment = &dr;

    // Acquisition is wired to the submission with a semaphore below. This
    // dependency describes the attachment side of the pass and makes its
    // writes begin at the color output stage.
    //
    // The depth image is shared by the frames in flight, so it also orders
    // this frame's clearing it after the last frame's tests of it.
    //
    VkSubpassDependency dep {};

    dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo ri {};

    ri.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ri.attachmentCount = 2;
    ri.pAttachments    = ats;
    ri.subpassCount    = 1;
    ri.pSubpasses      = &sp;
    ri.dependencyCount = 1;
    ri.pDependencies   = &dep;

    if (vkCreateRenderPass (r->device, &ri, nullptr, &r->pass) != VK_SUCCESS)
    {
      renderer_close (r);

      return nullptr;
    }

    // The fragment stage sees one persistent binding for each atlas (see
    // atlas_kind). Frames with no text still use this same descriptor set,
    // which is why renderer_open() installs a one-texel atlas of each kind
    // before returning.
    //
    VkDescriptorSetLayoutBinding db[atlas_kinds] {};

    for (uint32_t k (0); k != atlas_kinds; ++k)
    {
      db[k].binding         = k;
      db[k].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      db[k].descriptorCount = 1;
      db[k].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dl {};

    dl.sType        =
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;

    dl.bindingCount = atlas_kinds;
    dl.pBindings    = db;

    vkCreateDescriptorSetLayout (r->device, &dl, nullptr, &r->set_layout);

    // There is one descriptor set for the renderer and a descriptor for each
    // atlas in it, so make the pool match that lifetime.
    //
    VkDescriptorPoolSize ps {};

    ps.type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    ps.descriptorCount = atlas_kinds;

    VkDescriptorPoolCreateInfo dp {};

    dp.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp.maxSets       = 1;
    dp.poolSizeCount = 1;
    dp.pPoolSizes    = &ps;

    vkCreateDescriptorPool (r->device, &dp, nullptr, &r->set_pool);

    VkDescriptorSetAllocateInfo da {};

    da.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    da.descriptorPool     = r->set_pool;
    da.descriptorSetCount = 1;
    da.pSetLayouts        = &r->set_layout;

    vkAllocateDescriptorSets (r->device, &da, &r->set);

    // The camera is the only value shared by all instances that changes from
    // frame to frame. Passing its matrix directly keeps that state out of
    // another buffer.
    //
    VkPushConstantRange pr {};

    pr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pr.size       = sizeof (float) * 16;

    VkPipelineLayoutCreateInfo pl {};

    pl.sType =
      VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;

    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &r->set_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &pr;

    vkCreatePipelineLayout (r->device, &pl, nullptr, &r->layout);

    // A solid samples its texture, a set each (see renderer::textures), and
    // everything else it needs that isn't its mesh's is pushed with its
    // draw.
    //
    {
      VkDescriptorSetLayoutBinding tb {};

      tb.binding         = 0;
      tb.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      tb.descriptorCount = 1;
      tb.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

      VkDescriptorSetLayoutCreateInfo tl {};

      tl.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      tl.bindingCount = 1;
      tl.pBindings    = &tb;

      vkCreateDescriptorSetLayout (r->device, &tl, nullptr,
                                   &r->texture_layout);

      constexpr uint32_t n (renderer_texture_capacity + 1);

      VkDescriptorPoolSize tp {};

      tp.type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      tp.descriptorCount = n;

      VkDescriptorPoolCreateInfo tc {};

      tc.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      tc.maxSets       = n;
      tc.poolSizeCount = 1;
      tc.pPoolSizes    = &tp;

      vkCreateDescriptorPool (r->device, &tc, nullptr, &r->texture_pool);

      VkDescriptorSetLayout ls[n];

      for (VkDescriptorSetLayout& l: ls)
        l = r->texture_layout;

      VkDescriptorSetAllocateInfo ta {};

      ta.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      ta.descriptorPool     = r->texture_pool;
      ta.descriptorSetCount = n;
      ta.pSetLayouts        = ls;

      vkAllocateDescriptorSets (r->device, &ta, r->texture_sets);
    }

    VkPushConstantRange sr {};

    sr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
                    VK_SHADER_STAGE_FRAGMENT_BIT;
    sr.size       = sizeof (solid_push);

    VkPipelineLayoutCreateInfo sl {};

    sl.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    sl.setLayoutCount         = 1;
    sl.pSetLayouts            = &r->texture_layout;
    sl.pushConstantRangeCount = 1;
    sl.pPushConstantRanges    = &sr;

    vkCreatePipelineLayout (r->device, &sl, nullptr, &r->solid_layout);

    // Start with the camera that maps the surface onto itself. So an
    // application that never mentions spatial rendering keeps the exact
    // two-dimensional result it would get without a camera.
    //
    r->camera_ = camera_default (static_cast<float> (c.width),
                                 static_cast<float> (c.height));

    // The pipeline needs the render pass and pipeline layout above. The
    // swapchain needs the render pass for its framebuffers. At this point
    // both can be made and the permanent rendering shape is established.
    //
    if (!make_pipeline (r) || !make_swapchain (r, c.width, c.height))
    {
      renderer_close (r);

      return nullptr;
    }

    // Command buffers follow the two frame slots. They are individually reset
    // once the corresponding fence has returned the slot to the processor.
    //
    VkCommandPoolCreateInfo ci {};

    ci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    ci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = r->family;

    vkCreateCommandPool (r->device, &ci, nullptr, &r->command_pool);

    VkCommandBufferAllocateInfo ca {};

    ca.sType              =
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;

    ca.commandPool        = r->command_pool;
    ca.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = in_flight;

    vkAllocateCommandBuffers (r->device, &ca, r->commands);

    // Presentation completion belongs to the swapchain image. Allocate the
    // fixed set up front so whichever image acquire returns already has the
    // semaphore that presentation will wait on.
    //
    for (uint32_t i (0); i != 8; ++i)
    {
      VkSemaphoreCreateInfo se {};

      se.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

      vkCreateSemaphore (r->device, &se, nullptr, r->drawn + i);
    }

    for (uint32_t i (0); i != in_flight; ++i)
    {
      // Acquisition belongs to the frame slot because this semaphore is only
      // used to gate the submission being assembled in that slot.
      //
      VkSemaphoreCreateInfo se {};

      se.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

      vkCreateSemaphore (r->device, &se, nullptr, r->acquired + i);

      // Start the fence signaled. There has been no submission for this slot
      // yet, so its command buffer and instance memory are already ours. This
      // also lets the first frame follow the ordinary reuse path.
      //
      VkFenceCreateInfo fe {};

      fe.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fe.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      vkCreateFence (r->device, &fe, nullptr, r->idle + i);

      // Give each frame slot its own instance buffer. The device may continue
      // consuming slot zero while the processor fills slot one, and the fence
      // prevents a slot from being overwritten when the ring comes around.
      //
      VkBufferCreateInfo bi {};

      bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;

      bi.size = static_cast<VkDeviceSize> (instance_capacity) *
                sizeof (quad_instance);

      bi.usage       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
      bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

      if (vkCreateBuffer (r->device, &bi, nullptr, r->buffer + i) !=
          VK_SUCCESS)
      {
        renderer_close (r);

        return nullptr;
      }

      VkMemoryRequirements mr;

      vkGetBufferMemoryRequirements (r->device, r->buffer[i], &mr);

      // Filling the buffer is on the frame path, so require memory for which
      // a memcpy is the complete host-side publication operation. The fence
      // supplies the ownership boundary and coherence supplies visibility.
      //
      VkMemoryAllocateInfo ma {};

      ma.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ma.allocationSize = mr.size;

      ma.memoryTypeIndex =
        memory_type (r,
                     mr.memoryTypeBits,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

      if (ma.memoryTypeIndex == UINT32_MAX ||
          vkAllocateMemory (r->device, &ma, nullptr,
                            r->buffer_memory + i) != VK_SUCCESS)
      {
        fprintf (stderr, "canvas: no host visible memory for instances\n");

        renderer_close (r);

        return nullptr;
      }

      vkBindBufferMemory (r->device, r->buffer[i], r->buffer_memory[i], 0);

      // Keep the mapping for the buffer lifetime. Which side may touch it is
      // already decided by idle[i], so mapping and unmapping it every frame
      // would add no useful ownership information.
      //
      vkMapMemory (r->device, r->buffer_memory[i], 0, mr.size, 0,
                   r->buffer_mapped + i);
    }

    // The atlas stores coverage and is sampled continuously across texels.
    // Clamp at its edge so filtering a glyph at the atlas boundary cannot
    // sample from the opposite edge.
    //
    VkSamplerCreateInfo sa {};

    sa.sType     = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sa.magFilter = VK_FILTER_LINEAR;
    sa.minFilter = VK_FILTER_LINEAR;

    sa.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sa.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sa.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

    vkCreateSampler (r->device, &sa, nullptr, &r->sampler);

    // A texture repeats past its edges, as texture coordinates expect, and
    // is sampled between its two levels nearest its size where it is drawn.
    //
    sa.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sa.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sa.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sa.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sa.maxLod       = VK_LOD_CLAMP_NONE;

    vkCreateSampler (r->device, &sa, nullptr, &r->texture_sampler);

    // The descriptor set is part of every draw, including a frame that
    // happens to contain no text. Install a valid texel of each kind now so
    // that case does not need a second binding path.
    //
    static const uint8_t one (255);
    static const uint8_t none[4] {0, 0, 0, 0};

    renderer_set_atlas (r, atlas_kind::coverage, &one, 1, 1);
    renderer_set_atlas (r, atlas_kind::color, none, 1, 1);

    static const uint8_t white[4] {255, 255, 255, 255};

    if (!set_texture (r, renderer_texture_capacity,
                      texture_data {white, 1, 1, 1}))
    {
      renderer_close (r);

      return nullptr;
    }

    return r;
  }

  void
  renderer_close (renderer* r) noexcept
  {
    if (r == nullptr)
      return;

    if (r->device != VK_NULL_HANDLE)
    {
      // Anything below may still be named by submitted command buffers. This
      // is shutdown, so make the device idle once and then tear the ownership
      // tree down without carrying synchronization through every individual
      // destroy call.
      //
      vkDeviceWaitIdle (r->device);

      // These objects follow a frame slot and may only be partly initialized
      // if renderer_open() failed in the middle of its loop. The
      // zero-initialized renderer makes each individual test sufficient.
      //
      for (uint32_t i (0); i != in_flight; ++i)
      {
        if (r->buffer_mapped[i] != nullptr)
          vkUnmapMemory (r->device, r->buffer_memory[i]);

        if (r->buffer[i] != VK_NULL_HANDLE)
          vkDestroyBuffer (r->device, r->buffer[i], nullptr);

        if (r->buffer_memory[i] != VK_NULL_HANDLE)
          vkFreeMemory (r->device, r->buffer_memory[i], nullptr);

        if (r->acquired[i] != VK_NULL_HANDLE)
          vkDestroySemaphore (r->device, r->acquired[i], nullptr);

        if (r->idle[i] != VK_NULL_HANDLE)
          vkDestroyFence (r->device, r->idle[i], nullptr);
      }

      for (uint32_t i (0); i != 8; ++i)
        if (r->drawn[i] != VK_NULL_HANDLE)
          vkDestroySemaphore (r->device, r->drawn[i], nullptr);

      // The view refers to the atlas image and the image is bound to the
      // allocation. Keep that dependency order visible here since this same
      // sequence also appears when replacing an atlas.
      //
      for (mapped_image& a: r->atlases)
        destroy_image (r, a);

      for (mesh_buffer& m: r->meshes)
        destroy_mesh (r, m);

      for (texture_image& t: r->textures)
        destroy_texture (r, t);

      if (r->texture_sampler != VK_NULL_HANDLE)
        vkDestroySampler (r->device, r->texture_sampler, nullptr);

      // The sets are the pool's, and go with it.
      //
      if (r->texture_pool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool (r->device, r->texture_pool, nullptr);

      if (r->texture_layout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout (r->device, r->texture_layout,
                                      nullptr);

      if (r->sampler != VK_NULL_HANDLE)
        vkDestroySampler (r->device, r->sampler, nullptr);

      // Command buffers are owned by the pool, so destroying the pool
      // disposes of them as well.
      //
      if (r->command_pool != VK_NULL_HANDLE)
        vkDestroyCommandPool (r->device, r->command_pool, nullptr);

      // destroy_swapchain() disposes of the objects we created from the
      // swapchain images. The swapchain itself remains ours to destroy next.
      //
      destroy_swapchain (r);

      if (r->swapchain != VK_NULL_HANDLE)
        vkDestroySwapchainKHR (r->device, r->swapchain, nullptr);

      if (r->pipeline != VK_NULL_HANDLE)
        vkDestroyPipeline (r->device, r->pipeline, nullptr);

      if (r->layout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout (r->device, r->layout, nullptr);

      for (VkPipeline p: r->solid_pipelines)
        if (p != VK_NULL_HANDLE)
          vkDestroyPipeline (r->device, p, nullptr);

      if (r->solid_layout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout (r->device, r->solid_layout, nullptr);

      // The descriptor set belongs to its pool and disappears with it.
      //
      if (r->set_pool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool (r->device, r->set_pool, nullptr);

      if (r->set_layout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout (r->device, r->set_layout, nullptr);

      if (r->pass != VK_NULL_HANDLE)
        vkDestroyRenderPass (r->device, r->pass, nullptr);

      vkDestroyDevice (r->device, nullptr);
    }

    // The surface belongs to the instance, so keep the instance alive until
    // the surface has gone. This ordering also covers a renderer that failed
    // before it managed to create a device.
    //
    if (r->surface != VK_NULL_HANDLE)
      vkDestroySurfaceKHR (r->instance, r->surface, nullptr);

    if (r->instance != VK_NULL_HANDLE)
      vkDestroyInstance (r->instance, nullptr);

    free (r);
  }

  void
  renderer_resize (renderer* r, uint32_t w, uint32_t h) noexcept
  {
    // A configure (or a resize) does not necessarily mean the pixel extent
    // changed. Avoid rebuilding in that common case since replacing the
    // swapchain below requires waiting for every outstanding use of its
    // framebuffers.
    //
    // stale overrides the comparison. Vulkan can tell us that the swapchain
    // no longer matches the surface even when the two numeric extents happen
    // to compare equal.
    //
    if (r->stale == 0 && r->extent.width == w && r->extent.height == h)
      return;

    // make_swapchain() destroys the old views and framebuffers, so no
    // submitted command buffer may still refer to them when we enter it.
    //
    vkDeviceWaitIdle (r->device);

    make_swapchain (r, w, h);

    r->stale = 0;
  }

  void
  renderer_set_camera (renderer* r, const camera& c) noexcept
  {
    // There is no device object corresponding to a camera. renderer_frame()
    // turns this value into the matrix pushed for the next frame.
    //
    r->camera_ = c;
  }

  namespace
  {
    // Begin cb, a command buffer submitted once (by once_end()). Return
    // false if there is none.
    //
    // Replacing an image or a texture is outside the asynchronous frame
    // path, so a small one-time command buffer followed by a queue wait
    // keeps it self-contained.
    //
    bool
    once_begin (renderer* r, VkCommandBuffer& cb) noexcept
    {
      VkCommandBufferAllocateInfo ca {};

      ca.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      ca.commandPool        = r->command_pool;
      ca.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      ca.commandBufferCount = 1;

      if (VkResult res = vkAllocateCommandBuffers (r->device, &ca, &cb);
          res != VK_SUCCESS)
        return fail ("vkAllocateCommandBuffers", res);

      VkCommandBufferBeginInfo bi {};

      bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkBeginCommandBuffer (cb, &bi);

      return true;
    }

    // End cb, submit it, and wait until the queue has finished with it
    // (it is freed right after).
    //
    void
    once_end (renderer* r, VkCommandBuffer cb) noexcept
    {
      vkEndCommandBuffer (cb);

      VkSubmitInfo su {};

      su.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      su.commandBufferCount = 1;
      su.pCommandBuffers    = &cb;

      vkQueueSubmit (r->queue, 1, &su, VK_NULL_HANDLE);
      vkQueueWaitIdle (r->queue);

      vkFreeCommandBuffers (r->device, r->command_pool, 1, &cb);
    }

    // Make a, which is empty, a w by h image of the format, of texels (bytes
    // each, a row after another), sampled where the fragment stage samples
    // it. Return false if it can't be made, in which case what was made is
    // left for destroy_image().
    //
    bool
    make_image (renderer* r,
                mapped_image& a,
                VkFormat format,
                const uint8_t* texels,
                uint32_t w,
                uint32_t h,
                uint32_t bytes) noexcept
    {
      // Keep the image in linear host-visible memory. New glyphs can then be
      // copied directly into their final texels by renderer_update_atlas(),
      // since meeting a glyph after the first frame is a normal operation.
      //
      // A coverage image is only that: color remains instance data and is
      // applied by the fragment shader. A color one is premultiplied BGRA.
      //
      VkImageCreateInfo ii {};

      ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      ii.imageType     = VK_IMAGE_TYPE_2D;
      ii.format        = format;
      ii.extent        = {w, h, 1};
      ii.mipLevels     = 1;
      ii.arrayLayers   = 1;
      ii.samples       = VK_SAMPLE_COUNT_1_BIT;
      ii.tiling        = VK_IMAGE_TILING_LINEAR;
      ii.usage         = VK_IMAGE_USAGE_SAMPLED_BIT;
      ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
      ii.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;

      if (vkCreateImage (r->device, &ii, nullptr, &a.image) != VK_SUCCESS)
        return false;

      VkMemoryRequirements mr;

      vkGetImageMemoryRequirements (r->device, a.image, &mr);

      VkMemoryAllocateInfo ma {};

      ma.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ma.allocationSize = mr.size;

      // The mapping is retained for future glyph updates. Coherent memory
      // keeps those writes on the same simple path as the persistently mapped
      // instance buffers.
      //
      ma.memoryTypeIndex =
        memory_type (r,
                     mr.memoryTypeBits,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

      if (ma.memoryTypeIndex == UINT32_MAX ||
          vkAllocateMemory (r->device, &ma, nullptr, &a.memory) != VK_SUCCESS)
        return false;

      vkBindImageMemory (r->device, a.image, a.memory, 0);

      // A linear image is directly addressable, though its rows still have
      // the layout chosen by the implementation. Query that once and keep the
      // result because renderer_update_atlas() has to use the same
      // addressing.
      //
      VkImageSubresource sr {};

      sr.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;

      VkSubresourceLayout sl;

      vkGetImageSubresourceLayout (r->device, a.image, &sr, &sl);

      void* p (nullptr);

      vkMapMemory (r->device, a.memory, 0, mr.size, 0, &p);

      // The source passed here is tightly packed. The destination need not
      // be: sl.offset tells us where the image begins and sl.rowPitch tells
      // us where each following row begins.
      //
      for (uint32_t y (0); y != h; ++y)
        memcpy (static_cast<uint8_t*> (p) + sl.offset + sl.rowPitch * y,
                texels + static_cast<size_t> (w) * bytes * y,
                static_cast<size_t> (w) * bytes);

      a.mapped = static_cast<uint8_t*> (p);
      a.offset = sl.offset;
      a.pitch  = sl.rowPitch;
      a.width  = w;
      a.height = h;

      // The image has been host-written in PREINITIALIZED and will remain in
      // GENERAL while the renderer uses it. Do that transition once now and
      // make the initial writes visible to the fragment stage before
      // publishing the image through the descriptor.
      //
      {
        VkCommandBuffer cb;

        if (!once_begin (r, cb))
          return false;

        VkImageMemoryBarrier mb {};

        mb.sType         = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        mb.oldLayout     = VK_IMAGE_LAYOUT_PREINITIALIZED;
        mb.newLayout     = VK_IMAGE_LAYOUT_GENERAL;

        // The image stays on the one queue family selected at open time.
        // These ignored family indices make this solely a visibility/layout
        // operation.
        //
        mb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

        mb.image = a.image;

        mb.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        mb.subresourceRange.levelCount = 1;
        mb.subresourceRange.layerCount = 1;

        vkCmdPipelineBarrier (cb,
                              VK_PIPELINE_STAGE_HOST_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                              0,
                              0, nullptr,
                              0, nullptr,
                              1, &mb);

        once_end (r, cb);
      }

      VkImageViewCreateInfo vi {};

      vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      vi.image    = a.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format   = format;

      vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      vi.subresourceRange.levelCount = 1;
      vi.subresourceRange.layerCount = 1;

      if (vkCreateImageView (r->device, &vi, nullptr, &a.view) != VK_SUCCESS)
        return false;

      return true;
    }
  }

  bool
  renderer_set_atlas (renderer* r,
                      atlas_kind k,
                      const uint8_t* texels,
                      uint32_t w,
                      uint32_t h) noexcept
  {
    mapped_image&  a (r->atlases[static_cast<uint32_t> (k)]);
    const VkFormat format (atlas_format (k));
    const uint32_t bytes (atlas_bytes (k));

    // Replacing the image invalidates the view currently bound by the
    // descriptor set. This happens when establishing a new atlas and is not a
    // frame operation, so make the lifetime boundary explicit and wait until
    // no submitted frame can still sample the old image.
    //
    vkDeviceWaitIdle (r->device);

    // Clear the old handles before starting the new image. A failure from
    // this point can then go through renderer_close() without any stale
    // ownership left from the previous atlas.
    //
    destroy_image (r, a);

    if (!make_image (r, a, format, texels, w, h, bytes))
      return false;

    // The set itself persists for the renderer lifetime. Replacing an atlas
    // only changes what its binding names, so subsequent frames continue
    // binding the same descriptor set.
    //
    VkDescriptorImageInfo di {};

    di.sampler     = r->sampler;
    di.imageView   = a.view;
    di.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    VkWriteDescriptorSet wr {};

    wr.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wr.dstSet          = r->set;
    wr.dstBinding      = static_cast<uint32_t> (k);
    wr.descriptorCount = 1;
    wr.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo      = &di;

    vkUpdateDescriptorSets (r->device, 1, &wr, 0, nullptr);

    return true;
  }

  void
  renderer_update_atlas (renderer* r,
                         atlas_kind k,
                         const uint8_t* texels,
                         uint32_t pitch,
                         uint32_t x0,
                         uint32_t y0,
                         uint32_t x1,
                         uint32_t y1) noexcept
  {
    const mapped_image& a (r->atlases[static_cast<uint32_t> (k)]);
    const uint32_t     bytes (atlas_bytes (k));

    // There is nothing to update before an atlas has been installed. Empty
    // dirty regions are normal as well, so make both cases disappear here.
    //
    if (a.mapped == nullptr || x1 <= x0 || y1 <= y0)
      return;

    // The dirty rectangle is expected to be in atlas coordinates, though
    // clipping its far edge here keeps an oversized notification from walking
    // beyond the mapped image.
    //
    if (x1 > a.width)
      x1 = a.width;

    if (y1 > a.height)
      y1 = a.height;

    // Copy the dirty run of each row. The two images don't share a row
    // pitch: pitch is the source's, as the font side supplies it, and
    // a.pitch is the layout that Vulkan chose for the atlas.
    //
    // Note that there is no device wait here. Atlas allocation gives a new
    // glyph texels that no earlier frame refers to, and this memory is host
    // coherent. By the time a later frame carries the glyph instance, its
    // coverage has already been written into those texels.
    //
    for (uint32_t y (y0); y != y1; ++y)
      memcpy (a.mapped + a.offset + a.pitch * y + x0 * bytes,
              texels + static_cast<size_t> (pitch) * y + x0 * bytes,
              static_cast<size_t> (x1 - x0) * bytes);
  }

  namespace
  {
    // Record solid o's draw, clipped to c, into cb. Return false if there
    // was nothing to draw (and so nothing was bound).
    //
    bool
    draw_solid (renderer* r,
                VkCommandBuffer cb,
                const solid_instance& o,
                const rect& c) noexcept
    {
      if (o.mesh >= renderer_mesh_capacity)
        return false;

      const mesh_buffer& m (r->meshes[o.mesh]);

      if (m.buffer == VK_NULL_HANDLE || o.x1 <= o.x0 || o.y1 <= o.y0 ||
          o.first > m.index_count || o.count > m.index_count - o.first)
        return false;

      // Its texture, or white if it has none.
      //
      const uint32_t t (o.texture < renderer_texture_capacity &&
                        r->textures[o.texture].view != VK_NULL_HANDLE
                        ? o.texture
                        : renderer_texture_capacity);

      // Its pixels are those of the rectangle in the clip, rounded out as
      // the software rasterizer rounds them, and in the surface.
      //
      const float w (static_cast<float> (r->extent.width));
      const float h (static_cast<float> (r->extent.height));

      const float x0 (floorf (fmaxf (fmaxf (o.x0, c.x0), 0.0f)));
      const float y0 (floorf (fmaxf (fmaxf (o.y0, c.y0), 0.0f)));
      const float x1 (ceilf (fminf (fminf (o.x1, c.x1), w)));
      const float y1 (ceilf (fminf (fminf (o.y1, c.y1), h)));

      if (x1 <= x0 || y1 <= y0)
        return false;

      VkRect2D sc {};

      sc.offset.x      = static_cast<int32_t> (x0);
      sc.offset.y      = static_cast<int32_t> (y0);
      sc.extent.width  = static_cast<uint32_t> (x1 - x0);
      sc.extent.height = static_cast<uint32_t> (y1 - y0);

      // The rectangle is the viewport, so that its clip space is the
      // rectangle's, as solid_instance has it.
      //
      VkViewport vp {};

      vp.x        = o.x0;
      vp.y        = o.y0;
      vp.width    = o.x1 - o.x0;
      vp.height   = o.y1 - o.y0;
      vp.maxDepth = 1.0f;

      LIBCANVAS_ASSERT (static_cast<uint32_t> (o.blend) < solid_blends);

      vkCmdBindPipeline (cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                         r->solid_pipelines[static_cast<uint32_t> (o.blend)]);

      vkCmdSetViewport (cb, 0, 1, &vp);
      vkCmdSetScissor (cb, 0, 1, &sc);

      if ((o.flags & solid_clear) != 0)
      {
        VkClearAttachment ca {};

        ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;

        ca.clearValue.depthStencil.depth = 1.0f;

        VkClearRect cr {};

        cr.rect       = sc;
        cr.layerCount = 1;

        vkCmdClearAttachments (cb, 1, &ca, 1, &cr);
      }

      const VkBuffer     bs[3] {m.buffer, m.buffer, m.buffer};
      const VkDeviceSize os[3] {0, m.normal, m.uv};

      vkCmdBindVertexBuffers (cb, 0, 3, bs, os);

      vkCmdBindDescriptorSets (cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                               r->solid_layout, 0, 1, r->texture_sets + t,
                               0, nullptr);
      vkCmdBindIndexBuffer (cb, m.buffer, m.index, VK_INDEX_TYPE_UINT32);

      solid_push p {};

      memcpy (p.transform, o.transform, sizeof (p.transform));

      p.light[0] = o.lx;
      p.light[1] = o.ly;
      p.light[2] = o.lz;
      p.color    = o.color;
      p.blend    = static_cast<uint32_t> (o.blend);
      p.cutoff   = static_cast<float> (o.cutoff);

      vkCmdPushConstants (cb, r->solid_layout,
                          VK_SHADER_STAGE_VERTEX_BIT |
                          VK_SHADER_STAGE_FRAGMENT_BIT,
                          0, sizeof (solid_push), &p);

      vkCmdDrawIndexed (cb, o.count, 1, o.first, 0, 0);

      return true;
    }
  }

  namespace
  {
    // Make t, which is empty, the texture d, its levels copied into it from a
    // buffer it is first written to. Return false if it can't be made, in
    // which case what was made is left for destroy_texture().
    //
    bool
    make_texture (renderer* r,
                  texture_image& t,
                  const texture_data& d) noexcept
    {
      uint32_t           lw, lh;
      const VkDeviceSize size (
        texture_level (d, d.levels - 1, lw, lh) + VkDeviceSize (lw) * lh * 4);

      // The buffer the levels are written to, which lasts only until they
      // are copied.
      //
      VkBuffer       sb (VK_NULL_HANDLE);
      VkDeviceMemory sm (VK_NULL_HANDLE);

      auto done = [r, &sb, &sm] (bool ok) noexcept
      {
        if (sb != VK_NULL_HANDLE)
          vkDestroyBuffer (r->device, sb, nullptr);

        if (sm != VK_NULL_HANDLE)
          vkFreeMemory (r->device, sm, nullptr);

        return ok;
      };

      {
        VkBufferCreateInfo bi {};

        bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size        = size;
        bi.usage       = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (VkResult res = vkCreateBuffer (r->device, &bi, nullptr, &sb);
            res != VK_SUCCESS)
          return done (fail ("vkCreateBuffer", res));

        VkMemoryRequirements mr;

        vkGetBufferMemoryRequirements (r->device, sb, &mr);

        VkMemoryAllocateInfo ma {};

        ma.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ma.allocationSize  = mr.size;
        ma.memoryTypeIndex =
          memory_type (r,
                       mr.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

        void* p (nullptr);

        if (ma.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory (r->device, &ma, nullptr, &sm) != VK_SUCCESS ||
            vkBindBufferMemory (r->device, sb, sm, 0) != VK_SUCCESS ||
            vkMapMemory (r->device, sm, 0, size, 0, &p) != VK_SUCCESS)
        {
          fprintf (stderr, "canvas: no host visible memory for a texture\n");
          return done (false);
        }

        memcpy (p, d.rgba, static_cast<size_t> (size));
        vkUnmapMemory (r->device, sm);
      }

      VkImageCreateInfo ii {};

      ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      ii.imageType     = VK_IMAGE_TYPE_2D;
      ii.format        = VK_FORMAT_R8G8B8A8_UNORM;
      ii.extent        = {d.width, d.height, 1};
      ii.mipLevels     = d.levels;
      ii.arrayLayers   = 1;
      ii.samples       = VK_SAMPLE_COUNT_1_BIT;
      ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
      ii.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                         VK_IMAGE_USAGE_SAMPLED_BIT;
      ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
      ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (VkResult res = vkCreateImage (r->device, &ii, nullptr, &t.image);
          res != VK_SUCCESS)
        return done (fail ("vkCreateImage", res));

      {
        VkMemoryRequirements mr;

        vkGetImageMemoryRequirements (r->device, t.image, &mr);

        VkMemoryAllocateInfo ma {};

        ma.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ma.allocationSize  = mr.size;
        ma.memoryTypeIndex =
          memory_type (r,
                       mr.memoryTypeBits,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

        if (ma.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory (r->device, &ma, nullptr, &t.memory) !=
            VK_SUCCESS ||
            vkBindImageMemory (r->device, t.image, t.memory, 0) !=
            VK_SUCCESS)
        {
          fprintf (stderr, "canvas: no device memory for a texture\n");
          return done (false);
        }
      }

      VkCommandBuffer cb;

      if (!once_begin (r, cb))
        return done (false);

      // Into where it is copied to, then the copy of each level, and then
      // into where the fragment stage samples it, after the copy.
      //
      VkImageMemoryBarrier mb {};

      mb.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      mb.srcAccessMask       = 0;
      mb.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
      mb.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      mb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      mb.image               = t.image;

      mb.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      mb.subresourceRange.levelCount = d.levels;
      mb.subresourceRange.layerCount = 1;

      vkCmdPipelineBarrier (cb,
                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0,
                            0, nullptr,
                            0, nullptr,
                            1, &mb);

      VkBufferImageCopy cs[32] {};

      LIBCANVAS_ASSERT (d.levels <= 32);

      for (uint32_t l (0); l != d.levels; ++l)
      {
        VkBufferImageCopy& c (cs[l]);

        c.bufferOffset = texture_level (d, l, lw, lh);

        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.mipLevel   = l;
        c.imageSubresource.layerCount = 1;

        c.imageExtent = {lw, lh, 1};
      }

      vkCmdCopyBufferToImage (cb,
                              sb,
                              t.image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              d.levels,
                              cs);

      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      mb.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      mb.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      vkCmdPipelineBarrier (cb,
                            VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            0,
                            0, nullptr,
                            0, nullptr,
                            1, &mb);

      once_end (r, cb);

      VkImageViewCreateInfo vi {};

      vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      vi.image    = t.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format   = VK_FORMAT_R8G8B8A8_UNORM;

      vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      vi.subresourceRange.levelCount = d.levels;
      vi.subresourceRange.layerCount = 1;

      if (VkResult res = vkCreateImageView (r->device, &vi, nullptr, &t.view);
          res != VK_SUCCESS)
        return done (fail ("vkCreateImageView", res));

      return done (true);
    }

    // Give texture n (or, as renderer_texture_capacity, the white one)
    // the texture d, replacing what it was. Note that the white one is
    // set before there is a frame to wait for.
    //
    bool
    set_texture (renderer* r, uint32_t n, const texture_data& d) noexcept
    {
      LIBCANVAS_PRE (n <= renderer_texture_capacity);

      texture_image& t (r->textures[n]);

      if (t.image != VK_NULL_HANDLE)
      {
        vkDeviceWaitIdle (r->device);
        destroy_texture (r, t);
      }

      if (d.width == 0 || d.height == 0)
        return true;

      LIBCANVAS_PRE (d.levels != 0);

      if (!make_texture (r, t, d))
      {
        destroy_texture (r, t);
        return false;
      }

      VkDescriptorImageInfo di {};

      di.sampler     = r->texture_sampler;
      di.imageView   = t.view;
      di.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      VkWriteDescriptorSet wr {};

      wr.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      wr.dstSet          = r->texture_sets[n];
      wr.dstBinding      = 0;
      wr.descriptorCount = 1;
      wr.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      wr.pImageInfo      = &di;

      vkUpdateDescriptorSets (r->device, 1, &wr, 0, nullptr);

      return true;
    }
  }

  bool
  renderer_set_texture (renderer* r,
                        uint32_t n,
                        const texture_data& d) noexcept
  {
    LIBCANVAS_PRE (n < renderer_texture_capacity);

    return set_texture (r, n, d);
  }

  bool
  renderer_set_mesh (renderer* r, uint32_t n, const mesh_data& d) noexcept
  {
    LIBCANVAS_PRE (n < renderer_mesh_capacity);
    LIBCANVAS_PRE (d.index_count % 3 == 0);

    mesh_buffer& m (r->meshes[n]);

    // A frame in flight may be drawing the mesh we are replacing. This isn't
    // the frame path, so wait for the device rather than carry the old
    // buffer until its frames are done.
    //
    if (m.buffer != VK_NULL_HANDLE)
    {
      vkDeviceWaitIdle (r->device);
      destroy_mesh (r, m);
    }

    if (d.index_count == 0)
      return true;

#if LIBCANVAS_CONTRACT >= LIBCANVAS_CONTRACT_AUDIT
    for (uint32_t i (0); i != d.index_count; ++i)
      LIBCANVAS_ASSERT (d.index[i] < d.vertex_count);
#endif

    const VkDeviceSize vs (static_cast<VkDeviceSize> (d.vertex_count) *
                           sizeof (float) * 3);
    const VkDeviceSize us (static_cast<VkDeviceSize> (d.vertex_count) *
                           sizeof (float) * 2);
    const VkDeviceSize is (static_cast<VkDeviceSize> (d.index_count) *
                           sizeof (uint32_t));

    VkBufferCreateInfo bi {};

    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = vs * 2 + us + is;
    bi.usage       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (VkResult res = vkCreateBuffer (r->device, &bi, nullptr, &m.buffer);
        res != VK_SUCCESS)
    {
      m = mesh_buffer {};
      return fail ("vkCreateBuffer", res);
    }

    VkMemoryRequirements mr;

    vkGetBufferMemoryRequirements (r->device, m.buffer, &mr);

    // As an instance buffer, so that filling it is a copy. A mesh is drawn
    // every frame it is in view, which device local memory would draw
    // faster, though not so much faster that a staging copy is worth it
    // yet.
    //
    VkMemoryAllocateInfo ma {};

    ma.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ma.allocationSize  = mr.size;
    ma.memoryTypeIndex = memory_type (r,
                                      mr.memoryTypeBits,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    void* p (nullptr);

    if (ma.memoryTypeIndex == UINT32_MAX ||
        vkAllocateMemory (r->device, &ma, nullptr, &m.memory) !=
        VK_SUCCESS ||
        vkBindBufferMemory (r->device, m.buffer, m.memory, 0) !=
        VK_SUCCESS ||
        vkMapMemory (r->device, m.memory, 0, bi.size, 0, &p) != VK_SUCCESS)
    {
      fprintf (stderr, "canvas: no host visible memory for a mesh\n");

      destroy_mesh (r, m);
      return false;
    }

    uint8_t* b (static_cast<uint8_t*> (p));

    memcpy (b, d.position, static_cast<size_t> (vs));
    memcpy (b + vs, d.normal, static_cast<size_t> (vs));

    if (d.uv != nullptr)
      memcpy (b + vs * 2, d.uv, static_cast<size_t> (us));
    else
      memset (b + vs * 2, 0, static_cast<size_t> (us));

    memcpy (b + vs * 2 + us, d.index, static_cast<size_t> (is));

    vkUnmapMemory (r->device, m.memory);

    m.normal      = vs;
    m.uv          = vs * 2;
    m.index       = vs * 2 + us;
    m.index_count = d.index_count;

    return true;
  }

  bool
  renderer_frame (renderer* r, const draw_data& d, uint32_t clear) noexcept
  {
    // A stale swapchain can be discovered from either side of the window.
    // renderer_resize() learns about it from a configure, while acquire and
    // present can learn that the compositor has moved on before that
    // configure reaches us.
    //
    // Handle the condition here because a frame dropped at this point is the
    // most visible. If acquire says the swapchain is old during a resize,
    // rebuild it and acquire again as part of the same frame.
    //
    uint32_t f (r->frame);
    uint32_t image (0);

    for (uint32_t attempt (0);; ++attempt)
    {
      if (r->stale != 0)
      {
        // Rebuilding replaces framebuffers that may still be recorded in work
        // already submitted to the queue. This path is exceptional, so make
        // the ownership boundary simple and wait for the device.
        //
        vkDeviceWaitIdle (r->device);

        // make_swapchain() asks the surface for currentExtent again. The
        // extent passed here is therefore a useful fallback for a surface
        // that leaves the choice to us, not an assumption that the remembered
        // size is still current.
        //
        if (!make_swapchain (r, r->extent.width, r->extent.height))
          return false;

        r->stale = 0;
      }

      f = r->frame;

      // idle[f] owns this frame slot. Once signaled, no queued command still
      // reads its command buffer or instance buffer, so both are ours to
      // rewrite below.
      //
      vkWaitForFences (r->device, 1, r->idle + f, VK_TRUE, UINT64_MAX);

      VkResult res (
        vkAcquireNextImageKHR (r->device,
                               r->swapchain,
                               UINT64_MAX,
                               r->acquired[f],
                               VK_NULL_HANDLE,
                               &image));

      if (res == VK_SUCCESS)
        break;

      // No image to draw into yet, which a wait without a timeout
      // shouldn't say but Wine's swapchain does (presenting immediately,
      // at least). Nothing was acquired and nothing will be signaled, so
      // try again, and then skip the frame rather than fail it.
      //
      if (res == VK_NOT_READY || res == VK_TIMEOUT)
      {
        if (attempt == 1)
          return false;

        continue;
      }

      // These two results describe a swapchain generation that no longer
      // quite describes the surface. Rebuilding is meaningful for them. Any
      // other error belongs to the acquire operation itself and is returned
      // to the caller.
      //
      if (res != VK_ERROR_OUT_OF_DATE_KHR &&
          res != VK_SUBOPTIMAL_KHR)
        return fail ("vkAcquireNextImageKHR", res);

      r->stale = 1;

      // One rebuild is enough to catch the ordinary race between resize and
      // acquire. Bail out if the replacement is immediately rejected as well;
      // looping inside one frame would only chase a surface that is still
      // changing.
      //
      if (attempt == 1)
        return false;
    }

    // The fence still carries the signaled state from the previous use of
    // this slot. Reset it immediately before creating the submission that
    // will own and eventually signal it again.
    //
    vkResetFences (r->device, 1, r->idle + f);

    // Keep the same boundary for the copied instances and the command runs
    // below. If a compiled frame is larger than our fixed buffer, the visible
    // result is its prefix and no draw is allowed to address beyond that
    // prefix.
    //
    uint32_t n (d.instance_count < instance_capacity
                  ? d.instance_count
                  : instance_capacity);

    if (n != 0)
    {
      // The fence above returned this mapping to us. Since the allocation is
      // host coherent, filling it is the complete processor-side preparation
      // for this submission.
      //
      memcpy (r->buffer_mapped[f], d.instances,
              static_cast<size_t> (n) * sizeof (quad_instance));
    }

    // The command buffer belongs to the same frame slot and has also been
    // returned by the fence. Record the frame afresh; there is no useful
    // state carried from its previous use.
    //
    VkCommandBuffer cb (r->commands[f]);

    vkResetCommandBuffer (cb, 0);

    VkCommandBufferBeginInfo bi {};

    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    vkBeginCommandBuffer (cb, &bi);

    VkClearValue cv[2] {};

    cv[0].color.float32[0] =
      static_cast<float> (color_red (clear)) / 255.0f;

    cv[0].color.float32[1] =
      static_cast<float> (color_green (clear)) / 255.0f;

    cv[0].color.float32[2] =
      static_cast<float> (color_blue (clear)) / 255.0f;

    cv[0].color.float32[3] =
      static_cast<float> (color_alpha (clear)) / 255.0f;

    cv[1].depthStencil.depth = 1.0f;

    // image is the one returned by acquire above, so select the framebuffer
    // belonging to that swapchain image. The render pass clears it on entry
    // and performs the transition required for presentation on exit.
    //
    VkRenderPassBeginInfo rp {};

    rp.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass        = r->pass;
    rp.framebuffer       = r->framebuffers[image];
    rp.renderArea.extent = r->extent;
    rp.clearValueCount   = 2;
    rp.pClearValues      = cv;

    vkCmdBeginRenderPass (cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

    // The viewport follows the swapchain and is dynamic specifically so
    // changing the surface extent does not also require another graphics
    // pipeline.
    //
    VkViewport vp {};

    vp.width    = static_cast<float> (r->extent.width);
    vp.height   = static_cast<float> (r->extent.height);
    vp.maxDepth = 1.0f;

    // Compute one matrix for the frame and let every instance pass through
    // it. The default camera was chosen so this same path is also the
    // ordinary two-dimensional renderer: a scene that has not been placed in
    // space remains where layout put it.
    //
    mat4 camera_matrix (
      camera_view_projection (
        r->camera_,
        static_cast<float> (r->extent.width),
        static_cast<float> (r->extent.height)));

    // Whether the quads' state is bound, which a solid replaces and the
    // next quads then bind again.
    //
    bool quads (false);

    // A draw command names a consecutive run of instances with one clipping
    // rectangle. There is no other state to recover from it here, so each
    // command becomes a scissor followed by one instanced draw.
    //
    for (uint32_t i (0); i != d.command_count; ++i)
    {
      const draw_command& c (d.commands[i]);

      if (c.solid != UINT32_MAX)
      {
        if (draw_solid (r, cb, d.solids[c.solid], c.clip))
          quads = false;

        continue;
      }

      // Commands are emitted in instance order. Once the first instance of a
      // command lies beyond n, every command after it lies beyond the copied
      // prefix as well.
      //
      if (c.first >= n)
        break;

      uint32_t count (c.count);

      // The capacity limit can cut through the final command. Shorten that
      // run to the instances that were actually copied into this frame slot.
      //
      if (c.first + count > n)
        count = n - c.first;

      if (count == 0)
        continue;

      // Layout clips are allowed to extend beyond the surface. Vulkan
      // scissors have to describe a region inside the framebuffer, so
      // intersect the clip with the current extent here where that device
      // requirement becomes relevant.
      //
      float x0 (c.clip.x0 < 0.0f ? 0.0f : c.clip.x0);
      float y0 (c.clip.y0 < 0.0f ? 0.0f : c.clip.y0);

      float x1 (
        c.clip.x1 > static_cast<float> (r->extent.width)
          ? static_cast<float> (r->extent.width)
          : c.clip.x1);

      float y1 (
        c.clip.y1 > static_cast<float> (r->extent.height)
          ? static_cast<float> (r->extent.height)
          : c.clip.y1);

      // Bail out of this run if the intersection is empty. Besides avoiding a
      // useless draw, the conversion to the unsigned VkRect2D extent below
      // then stays well-defined.
      //
      if (x1 <= x0 || y1 <= y0)
        continue;

      VkRect2D sc {};

      sc.offset.x      = static_cast<int32_t> (x0);
      sc.offset.y      = static_cast<int32_t> (y0);
      sc.extent.width  = static_cast<uint32_t> (x1 - x0);
      sc.extent.height = static_cast<uint32_t> (y1 - y0);

      // These remain the same for every run of quads. The compiler has
      // already reduced the remaining state change between runs to the
      // clip rectangle.
      //
      if (!quads)
      {
        vkCmdSetViewport (cb, 0, 1, &vp);

        vkCmdBindPipeline (cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                           r->pipeline);

        vkCmdBindDescriptorSets (cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 r->layout, 0, 1, &r->set, 0, nullptr);

        vkCmdPushConstants (cb, r->layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                            sizeof (mat4), &camera_matrix);

        VkDeviceSize offset (0);

        vkCmdBindVertexBuffers (cb, 0, 1, r->buffer + f, &offset);

        quads = true;
      }

      vkCmdSetScissor (cb, 0, 1, &sc);

      // Four vertices produce the strip for every instance. c.first selects
      // the first quad_instance in the buffer and count determines how many
      // such quads are produced.
      //
      vkCmdDraw (cb, 4, count, 0, c.first);
    }

    vkCmdEndRenderPass (cb);

    vkEndCommandBuffer (cb);

    // The acquired image is first needed at color attachment output. Waiting
    // at that stage lets any earlier work in the command buffer proceed
    // without unnecessarily depending on presentation.
    //
    VkPipelineStageFlags wait (
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkSubmitInfo su {};

    su.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    su.waitSemaphoreCount   = 1;
    su.pWaitSemaphores      = r->acquired + f;
    su.pWaitDstStageMask    = &wait;
    su.commandBufferCount   = 1;
    su.pCommandBuffers      = &cb;
    su.signalSemaphoreCount = 1;

    // Completion for presentation follows the swapchain image, so the
    // semaphore indexed here is image and not f.
    //
    su.pSignalSemaphores = r->drawn + image;

    // idle[f] is what returns this entire frame slot to the processor. Once
    // submission succeeds the command buffer and mapped instance data are
    // owned by the queued work until that fence is signaled.
    //
    // A failed submission has produced no frame to present. Bail out here and
    // leave the frame index unchanged so the caller does not mistake this
    // slot for work that entered the queue.
    //
    if (VkResult res = vkQueueSubmit (r->queue, 1, &su, r->idle[f]);

        res != VK_SUCCESS)
    {
      vkResetFences (r->device, 1, r->idle + f);

      return fail ("vkQueueSubmit", res);
    }

    // Presentation waits for the semaphore belonging to this image, which is
    // signaled by the submission above once drawing has completed.
    //
    VkPresentInfoKHR pi {};

    pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores    = r->drawn + image;
    pi.swapchainCount     = 1;
    pi.pSwapchains        = &r->swapchain;
    pi.pImageIndices      = &image;

    VkResult res (vkQueuePresentKHR (r->queue, &pi));

    // OUT_OF_DATE and SUBOPTIMAL arrive after this frame has already been
    // submitted. Remember the condition and rebuild at the beginning of the
    // next frame, where the old framebuffers can be retired safely.
    //
    if (res == VK_ERROR_OUT_OF_DATE_KHR ||
        res == VK_SUBOPTIMAL_KHR)
      r->stale = 1;

    // The submission above now owns f. Move to the other processor slot and
    // let its fence decide when that slot is available.
    //
    r->frame = (f + 1) % in_flight;

    return true;
  }
}
