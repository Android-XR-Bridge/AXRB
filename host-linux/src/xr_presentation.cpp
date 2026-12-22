// Presentation: upload received RGBA pixel layers into OpenXR swapchains and
// describe them as native composition layers. Counterpart of the pixel path in
// host/src/presentation.cpp (upload_android_frame / update_projection_layers).
#include "xr_host.h"
#include "perf_stats.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace axrb::linux_host {

namespace {

constexpr float kAppProjectionHalfFovRadians = 0.95f;

// Swapchain array slices a layer occupies (each slot swapchain has two).
uint32_t slices_for(const ReceivedLayer& layer)
{
    const auto& projection = layer.projection;
    if (projection.is_equirect()) return 1;
    if (const uint32_t quads = projection.quad_count()) return quads;
    return 2; // Stereo projection, or a legacy untagged image shown to both eyes.
}

XrCompositionLayerColorScaleBiasKHR color_struct(const protocol::LayerColor& color)
{
    XrCompositionLayerColorScaleBiasKHR out{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
    out.colorScale = {color.scale[0], color.scale[1], color.scale[2], color.scale[3]};
    out.colorBias = {color.bias[0], color.bias[1], color.bias[2], color.bias[3]};
    return out;
}

uint32_t round_up(uint32_t value, uint32_t step) { return (value + step - 1) / step * step; }

} // namespace

bool XrHost::choose_swapchain_format()
{
    uint32_t count = 0;
    XrResult result = enumerateSwapchainFormats_(session_, 0, &count, nullptr);
    if (result != XR_SUCCESS || count == 0) {
        std::fprintf(stderr, "AXRB OpenXR: xrEnumerateSwapchainFormats failed: %s (%d)\n", xr_result_name(result), result);
        return false;
    }
    std::vector<int64_t> formats(count);
    result = enumerateSwapchainFormats_(session_, count, &count, formats.data());
    if (result != XR_SUCCESS) return false;
    std::fprintf(stderr, "AXRB OpenXR: supported swapchain formats:");
    for (int64_t format : formats) std::fprintf(stderr, " %lld", static_cast<long long>(format));
    std::fprintf(stderr, "\n");
    // Received pixels are sRGB-encoded RGBA8: an sRGB swapchain displays them
    // unchanged, exactly as the Windows host's DXGI_FORMAT_R8G8B8A8_UNORM_SRGB.
    constexpr int64_t preferred[] = {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB,
                                     VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM};
    for (int64_t want : preferred) {
        if (std::find(formats.begin(), formats.end(), want) != formats.end()) {
            swapchainFormat_ = want;
            swizzleBgra_ = want == VK_FORMAT_B8G8R8A8_SRGB || want == VK_FORMAT_B8G8R8A8_UNORM;
            std::fprintf(stderr, "AXRB OpenXR: swapchain format %lld%s\n", static_cast<long long>(want),
                swizzleBgra_ ? " (BGRA; channels swapped on upload)" : "");
            return true;
        }
    }
    std::fprintf(stderr, "AXRB OpenXR: the runtime offers no 8-bit RGBA/BGRA swapchain format\n");
    return false;
}

void XrHost::destroy_slot(LayerSlot& slot)
{
    if (slot.swapchain && destroySwapchain_) destroySwapchain_(slot.swapchain);
    slot.swapchain = XR_NULL_HANDLE;
    slot.images.clear();
    slot.staging.destroy(vulkan_);
    slot.readback.destroy(vulkan_);
    slot.width = slot.height = 0;
    slot.uploadedId = 0;
}

bool XrHost::ensure_slot(uint32_t index, uint32_t width, uint32_t height)
{
    while (slots_.size() <= index) slots_.push_back(std::make_unique<LayerSlot>());
    LayerSlot& slot = *slots_[index];
    if (slot.swapchain && width <= slot.width && height <= slot.height) return true;
    if (slot.swapchain) {
        // Growing replaces the swapchain; its content is uploaded again below.
        vulkan_.wait_upload();
        destroySwapchain_(slot.swapchain);
        slot.swapchain = XR_NULL_HANDLE;
        slot.images.clear();
        slot.uploadedId = 0;
    }
    // Slot 0 normally carries the game's projection at the recommended
    // extent; other layers reserve in 256-pixel steps and never shrink, so
    // animated panels do not repeatedly reallocate.
    uint32_t newWidth = std::max(slot.width, index == 0 ? std::max(width, projectionWidth_) : round_up(width, 256));
    uint32_t newHeight = std::max(slot.height, index == 0 ? std::max(height, projectionHeight_) : round_up(height, 256));
    newWidth = std::min(newWidth, maxImageWidth_);
    newHeight = std::min(newHeight, maxImageHeight_);
    if (width > newWidth || height > newHeight) return false;

    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT |
        XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    info.format = swapchainFormat_;
    info.sampleCount = 1;
    info.width = newWidth;
    info.height = newHeight;
    info.faceCount = 1;
    info.arraySize = 2;
    info.mipCount = 1;
    XrResult result = createSwapchain_(session_, &info, &slot.swapchain);
    if (result != XR_SUCCESS) {
        std::fprintf(stderr, "AXRB OpenXR: xrCreateSwapchain %ux%u failed: %s (%d)\n", newWidth, newHeight,
            xr_result_name(result), result);
        slot.swapchain = XR_NULL_HANDLE;
        return false;
    }
    uint32_t imageCount = 0;
    result = enumerateSwapchainImages_(slot.swapchain, 0, &imageCount, nullptr);
    if (result != XR_SUCCESS || imageCount == 0) {
        destroySwapchain_(slot.swapchain);
        slot.swapchain = XR_NULL_HANDLE;
        return false;
    }
    slot.images.assign(imageCount, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    result = enumerateSwapchainImages_(slot.swapchain, imageCount, &imageCount,
        reinterpret_cast<XrSwapchainImageBaseHeader*>(slot.images.data()));
    if (result != XR_SUCCESS) {
        destroySwapchain_(slot.swapchain);
        slot.swapchain = XR_NULL_HANDLE;
        slot.images.clear();
        return false;
    }
    slot.width = newWidth;
    slot.height = newHeight;
    std::fprintf(stderr, "AXRB OpenXR: layer %u swapchain ready %ux%u x2 slices, images=%u\n", index, newWidth, newHeight, imageCount);
    return true;
}

// Copies the wire image into the staging buffer, flipping rows: the wire
// carries OpenGL's bottom-up rows, swapchain row 0 is the top. Then records
// the buffer-to-image copy for each slice.
bool XrHost::stage_layer(LayerSlot& slot, const ReceivedLayer& layer, VkCommandBuffer cmd, bool verify)
{
    const auto& header = layer.header;
    const uint32_t width = header.width, height = header.height;
    const uint32_t slices = slices_for(layer);
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    const size_t sliceBytes = rowBytes * height;
    if (!slot.staging.ensure(vulkan_, sliceBytes * slices, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
        std::fprintf(stderr, "AXRB Vulkan: cannot allocate a %zu-byte staging buffer\n", sliceBytes * slices);
        return false;
    }
    const auto& pixels = *layer.pixels;
    auto* staging = static_cast<uint8_t*>(slot.staging.mapped);
    for (uint32_t slice = 0; slice < slices; ++slice) {
        // Legacy multi-image frames map target slices onto the images sent.
        const uint32_t source = header.layers > 1 ? slice % header.layers : 0;
        const uint8_t* sourceSlice = pixels.data() + static_cast<size_t>(source) * sliceBytes;
        uint8_t* target = staging + static_cast<size_t>(slice) * sliceBytes;
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* row = sourceSlice + static_cast<size_t>(height - 1 - y) * rowBytes;
            uint8_t* out = target + static_cast<size_t>(y) * rowBytes;
            if (!swizzleBgra_) {
                std::memcpy(out, row, rowBytes);
            } else {
                for (size_t x = 0; x < rowBytes; x += 4) {
                    out[x + 0] = row[x + 2];
                    out[x + 1] = row[x + 1];
                    out[x + 2] = row[x + 0];
                    out[x + 3] = row[x + 3];
                }
            }
        }
    }

    const VkImage image = slot.images[slot.acquiredIndex].image;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
    // OpenXR hands acquired Vulkan color images over in COLOR_ATTACHMENT_OPTIMAL
    // and expects them back in that layout at release.
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy regions[2]{};
    for (uint32_t slice = 0; slice < slices; ++slice) {
        auto& region = regions[slice];
        region.bufferOffset = static_cast<VkDeviceSize>(slice) * sliceBytes;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, slice, 1};
        region.imageExtent = {width, height, 1};
    }
    vkCmdCopyBufferToImage(cmd, slot.staging.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, slices, regions);

    VkImageLayout current = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (verify && slot.readback.ensure(vulkan_, 4 * 4 * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        // Debug: read back the top-left and bottom-left texel of every slice.
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            0, nullptr, 0, nullptr, 1, &barrier);
        VkBufferImageCopy probes[4]{};
        for (uint32_t i = 0; i < slices * 2; ++i) {
            auto& probe = probes[i];
            probe.bufferOffset = i * 4;
            probe.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, i / 2, 1};
            probe.imageOffset = {0, static_cast<int32_t>(i % 2 ? height - 1 : 0), 0};
            probe.imageExtent = {1, 1, 1};
        }
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.readback.buffer, slices * 2, probes);
        current = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        slot.pendingVerify = true;
    }
    barrier.oldLayout = current;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcAccessMask = current == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
        0, nullptr, 0, nullptr, 1, &barrier);
    slot.pendingSlices = slices;
    slot.pendingWidth = width;
    slot.pendingHeight = height;
    return true;
}

void XrHost::report_verification(uint32_t index, LayerSlot& slot, const ReceivedLayer& layer)
{
    if (!slot.pendingVerify) return;
    slot.pendingVerify = false;
    if (!vulkan_.wait_upload()) return;
    const auto* texels = static_cast<const uint8_t*>(slot.readback.mapped);
    auto hex = [&](uint32_t i) {
        uint8_t t[4];
        std::memcpy(t, texels + i * 4, 4);
        if (swizzleBgra_) std::swap(t[0], t[2]); // Report in RGBA order.
        return (uint32_t(t[0]) << 24) | (uint32_t(t[1]) << 16) | (uint32_t(t[2]) << 8) | t[3];
    };
    for (uint32_t slice = 0; slice < slot.pendingSlices; ++slice) {
        std::fprintf(stderr, "AXRB Debug upload: layer=%u slice=%u seq=%llu version=%u %ux%u top=%08x bottom=%08x runtime_color=%d\n",
            index, slice, static_cast<unsigned long long>(layer.header.sequence), layer.header.version,
            slot.pendingWidth, slot.pendingHeight, hex(slice * 2), hex(slice * 2 + 1), layer.runtimeColor ? 1 : 0);
    }
}

bool XrHost::build_layers(XrTime displayTime, XrDuration displayPeriod, Submission& submission)
{
    static protocol::PerfStats stats("host-projection");
    protocol::PerfScope scope(stats);
    submission.layers.clear();
    submission.hasGameLayer = false;

    // A relaunched game restarts its sequences; do not wait for it to pass
    // the previous game's last frame number.
    if (const uint64_t stream = frames_.stream(); stream != frameStream_) {
        frameStream_ = stream;
        submittedGameFrames_ = {};
    }
    std::shared_ptr<const Composition> composition = frames_.snapshot();
    if (!composition || composition->empty) return false;

    // Pick up a frame that is about to arrive rather than repeating the last
    // one, within a budget against the display deadline (Windows parity).
    if (submittedGameFrames_.initialized && frames_.needs_newer(submittedGameFrames_.lastSequence)) {
        const XrTime hostNow = current_xr_time();
        if (hostNow) {
            const int64_t lead = displayTime - hostNow;
            const auto requestedUs = fixedFreshFrameWait_ ? freshFrameWaitUs_ : pickupBudget_.microseconds();
            const auto budget = host::detail::fresh_wait_budget_ns(requestedUs, lead, displayPeriod);
            if (budget > 0) {
                static protocol::PerfStats waitStats("host-fresh-image-wait");
                protocol::PerfScope waitScope(waitStats);
                frames_.wait_for_newer(submittedGameFrames_.lastSequence, std::chrono::nanoseconds(budget));
                composition = frames_.snapshot();
                if (!composition || composition->empty) return false;
            }
        }
    }
    {
        static protocol::PerfStats ageStats("host-selected-frame-age");
        ageStats.record(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - composition->receivedAt).count());
    }

    const auto& layers = composition->layers;
    uint32_t count = static_cast<uint32_t>(layers.size());
    if (count > maxLayerCount_) {
        if (!reportedLayerLimit_) {
            std::fprintf(stderr, "AXRB compositor: %u layers exceed the runtime's limit of %u; the topmost are dropped\n",
                count, maxLayerCount_);
            reportedLayerLimit_ = true;
        }
        count = maxLayerCount_;
    }

    // Pass 1: acquire and upload every layer whose content changed since the
    // slot's last released image. Unchanged layers resubmit that image.
    std::vector<bool> usable(count, false);
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<uint32_t> acquired;
    {
        static protocol::PerfStats uploadStats("host-texture-upload");
        protocol::PerfScope uploadScope(uploadStats);
        for (uint32_t i = 0; i < count; ++i) {
            const auto& layer = layers[i];
            if (layer.projection.is_equirect() && !equirectEnabled_) {
                if (!reportedEquirectSkip_) {
                    std::fprintf(stderr, "AXRB compositor: the runtime lacks %s; equirect layers are not shown\n",
                        XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME);
                    reportedEquirectSkip_ = true;
                }
                continue;
            }
            const uint32_t width = layer.header.width, height = layer.header.height;
            if (width > maxImageWidth_ || height > maxImageHeight_ || !ensure_slot(i, width, height)) {
                if (!reportedOversize_) {
                    std::fprintf(stderr, "AXRB OpenXR: layer %u (%ux%u) does not fit a swapchain (max %ux%u); skipped\n",
                        i, width, height, maxImageWidth_, maxImageHeight_);
                    reportedOversize_ = true;
                }
                continue;
            }
            LayerSlot& slot = *slots_[i];
            if (slot.uploadedId == layer.id) {
                usable[i] = true;
                continue;
            }
            XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            XrResult result = acquireSwapchainImage_(slot.swapchain, &acquireInfo, &slot.acquiredIndex);
            if (result != XR_SUCCESS || slot.acquiredIndex >= slot.images.size()) {
                std::fprintf(stderr, "AXRB OpenXR: xrAcquireSwapchainImage failed: %s (%d)\n", xr_result_name(result), result);
                continue;
            }
            slot.acquired = true;
            acquired.push_back(i);
            XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            waitInfo.timeout = XR_INFINITE_DURATION;
            {
                static protocol::PerfStats waitStats("host-swapchain-wait");
                protocol::PerfScope waitScope(waitStats);
                result = waitSwapchainImage_(slot.swapchain, &waitInfo);
            }
            if (result != XR_SUCCESS) {
                std::fprintf(stderr, "AXRB OpenXR: xrWaitSwapchainImage failed: %s (%d)\n", xr_result_name(result), result);
                continue;
            }
            if (!cmd) cmd = vulkan_.begin_upload(); // Also waits until staging buffers are free.
            if (!cmd) continue;
            const bool verify = verifyUploads_ == 2 || (verifyUploads_ && (slot.uploads < 3 || slot.uploads % 100 == 0));
            if (!stage_layer(slot, layer, cmd, verify)) continue;
            slot.pendingId = layer.id;
            usable[i] = true;
        }
        const bool submitted = cmd && vulkan_.submit_upload();
        // Release after submission: the runtime orders its use of the image
        // after our queue work. Images that failed to upload are released too.
        for (uint32_t i : acquired) {
            LayerSlot& slot = *slots_[i];
            XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            releaseSwapchainImage_(slot.swapchain, &releaseInfo);
            slot.acquired = false;
            if (submitted && slot.pendingId) {
                slot.uploadedId = slot.pendingId;
                ++slot.uploads;
                report_verification(i, slot, layers[i]);
            } else {
                slot.uploadedId = 0; // The released image holds no valid content.
                usable[i] = false;
            }
            slot.pendingId = 0;
        }
    }

    // Pass 2: describe the stack in application order.
    submission.composition = composition;
    submission.projectionViews.resize(count);
    submission.projections.resize(count);
    submission.quads.resize(count * 2);
    submission.spheres.resize(count);
    submission.colors.resize(count * 2);
    submission.layers.reserve(count * 2);
    uint32_t projectionIndex = 0, quadIndex = 0, sphereIndex = 0, colorIndex = 0;
    std::array<XrView, 2> locatedViews{{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}}};
    bool locatedViewsValid = false;
    auto attach_color = [&](const ReceivedLayer& layer, uint32_t which) -> const void* {
        const auto& color = layer.projection.colors[which];
        if (!layer.runtimeColor || color.identity()) return nullptr;
        auto& out = submission.colors[colorIndex++];
        out = color_struct(color);
        return &out;
    };

    for (uint32_t i = 0; i < count; ++i) {
        if (!usable[i]) continue;
        const auto& layer = layers[i];
        const auto& metadata = layer.projection;
        const LayerSlot& slot = *slots_[i];
        const XrExtent2Di extent{static_cast<int32_t>(layer.header.width), static_cast<int32_t>(layer.header.height)};

        if (metadata.is_equirect()) {
            const auto& source = metadata.equirect;
            auto& sphere = submission.spheres[sphereIndex++];
            sphere = {XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
            sphere.next = attach_color(layer, 0);
            sphere.space = localSpace_;
            sphere.layerFlags = source.layer_flags;
            sphere.eyeVisibility = static_cast<XrEyeVisibility>(source.eye_visibility);
            sphere.pose = to_xr_pose(source.pose);
            sphere.radius = source.radius;
            sphere.centralHorizontalAngle = source.horizontal_angle;
            sphere.upperVerticalAngle = source.upper_angle;
            sphere.lowerVerticalAngle = source.lower_angle;
            sphere.subImage.swapchain = slot.swapchain;
            sphere.subImage.imageArrayIndex = 0;
            sphere.subImage.imageRect.extent = extent;
            submission.layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&sphere));
            submission.hasGameLayer = true;
            continue;
        }

        if (const uint32_t packedQuads = metadata.quad_count()) {
            for (uint32_t q = 0; q < packedQuads; ++q) {
                const auto& source = metadata.quads[q];
                auto& quad = submission.quads[quadIndex++];
                quad = {XR_TYPE_COMPOSITION_LAYER_QUAD};
                quad.next = attach_color(layer, q);
                quad.space = localSpace_;
                quad.layerFlags = source.layer_flags;
                quad.eyeVisibility = static_cast<XrEyeVisibility>(source.eye_visibility);
                quad.pose = to_xr_pose(source.pose);
                quad.size = {source.width, source.height};
                quad.subImage.swapchain = slot.swapchain;
                quad.subImage.imageArrayIndex = q;
                quad.subImage.imageRect.extent = extent;
                submission.layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad));
            }
            submission.hasGameLayer = true;
            continue;
        }

        auto& views = submission.projectionViews[projectionIndex];
        auto& projectionLayer = submission.projections[projectionIndex++];
        if (metadata.view_count != 2 && !locatedViewsValid) {
            // Legacy untagged images: the host's own views with a fixed FOV.
            XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
            locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locateInfo.displayTime = displayTime;
            locateInfo.space = localSpace_;
            XrViewState viewState{XR_TYPE_VIEW_STATE};
            uint32_t viewCount = 0;
            locatedViewsValid = locateViews_(session_, &locateInfo, &viewState, 2, &viewCount, locatedViews.data()) == XR_SUCCESS &&
                viewCount == 2;
            if (!locatedViewsValid) continue;
        }
        for (uint32_t eye = 0; eye < 2; ++eye) {
            auto& view = views[eye];
            view = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            if (metadata.view_count == 2) {
                // The game's own render cameras: the runtime reprojects from
                // the pose each eye was actually rendered with.
                const auto& source = metadata.views[eye];
                view.pose = to_xr_pose(source.pose);
                view.fov = {source.angle_left, source.angle_right, source.angle_up, source.angle_down};
            } else {
                view.pose = locatedViews[eye].pose;
                view.fov = {-kAppProjectionHalfFovRadians, kAppProjectionHalfFovRadians,
                            kAppProjectionHalfFovRadians, -kAppProjectionHalfFovRadians};
            }
            view.subImage.swapchain = slot.swapchain;
            view.subImage.imageArrayIndex = eye;
            view.subImage.imageRect.extent = extent;
        }
        projectionLayer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        projectionLayer.next = attach_color(layer, 0);
        projectionLayer.space = metadata.is_view_space() ? viewSpace_ : localSpace_;
        projectionLayer.layerFlags = metadata.layer_flags & protocol::kCompositionLayerFlagsMask;
        projectionLayer.viewCount = 2;
        projectionLayer.views = views.data();
        submission.layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projectionLayer));
        submission.hasGameLayer = true;
        if (!reportedProjectionSubmit_) {
            std::fprintf(stderr, "AXRB OpenXR: submitting projection layer to runtime\n");
            reportedProjectionSubmit_ = true;
        }
        if (metadata.view_count == 2 && !reportedStereo_) {
            const auto& l = metadata.views[0];
            const auto& r = metadata.views[1];
            const float dx = r.pose.x - l.pose.x, dy = r.pose.y - l.pose.y, dz = r.pose.z - l.pose.z;
            std::fprintf(stderr, "AXRB OpenXR: stereo render metadata active; camera separation=%.1fmm left FOV=(%.3f %.3f %.3f %.3f)\n",
                std::sqrt(dx * dx + dy * dy + dz * dz) * 1000, l.angle_left, l.angle_right, l.angle_up, l.angle_down);
            reportedStereo_ = true;
        }
    }

    if (!submission.layers.empty()) {
        const auto& first = layers.front().header;
        submission.gameSequence = composition->sequence;
        submission.gameWidth = first.width;
        submission.gameHeight = first.height;
        if (!reportedImageSubmit_) {
            std::fprintf(stderr, "AXRB OpenXR: submitting Android image frames to the runtime (%ux%u layers=%u, %zu composition layers)\n",
                first.width, first.height, first.layers, submission.layers.size());
            reportedImageSubmit_ = true;
        }
    }
    return !submission.layers.empty();
}

} // namespace axrb::linux_host
