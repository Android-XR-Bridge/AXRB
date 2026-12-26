#include "surface_queue.h"

#include "../display.h"

#include <chrono>
#include <map>
#include <vector>

namespace axrb::hle {

namespace {
std::mutex g_lock;
std::map<uint64_t, std::shared_ptr<PictureQueue>>& queues() {
    static auto& map = *new std::map<uint64_t, std::shared_ptr<PictureQueue>>();
    return map;
}
}  // namespace

void PictureQueue::push(media::PicturePtr picture) {
    display_keep_pace();
    {
        std::unique_lock<std::mutex> held(lock_);
        room_.wait_for(held, std::chrono::milliseconds(100), [&] { return closed_ || pictures_.size() < capacity_; });
        if (closed_) return;
        if (pictures_.size() >= capacity_) pictures_.pop_front();
        pictures_.push_back(std::move(picture));
    }
    std::lock_guard<std::recursive_mutex> call(calling_);
    if (listener_) listener_();
}

media::PicturePtr PictureQueue::next() {
    std::lock_guard<std::mutex> held(lock_);
    if (pictures_.empty()) return nullptr;
    auto picture = std::move(pictures_.front());
    pictures_.pop_front();
    room_.notify_all();
    return picture;
}

media::PicturePtr PictureQueue::latest(int64_t now_ns) {
    // A time far ahead is not one of this clock: such a picture is shown at
    // once, as SurfaceFlinger does.
    constexpr int64_t kFar = 1000000000;
    std::lock_guard<std::mutex> held(lock_);
    media::PicturePtr found;
    while (!pictures_.empty()) {
        const int64_t at = pictures_.front()->show_at_ns;
        if (at > now_ns && at - now_ns < kFar) break;
        found = std::move(pictures_.front());
        pictures_.pop_front();
    }
    if (found) room_.notify_all();
    return found;
}

size_t PictureQueue::waiting() const {
    std::lock_guard<std::mutex> held(lock_);
    return pictures_.size();
}

void PictureQueue::clear() {
    std::lock_guard<std::mutex> held(lock_);
    pictures_.clear();
    room_.notify_all();
}

void PictureQueue::set_listener(std::function<void()> listener) {
    std::lock_guard<std::recursive_mutex> call(calling_);
    listener_ = std::move(listener);
}

void PictureQueue::close() {
    std::lock_guard<std::mutex> held(lock_);
    closed_ = true;
    pictures_.clear();
    room_.notify_all();
}

void surface_set_queue(uint64_t surface, std::shared_ptr<PictureQueue> queue) {
    std::lock_guard<std::mutex> held(g_lock);
    if (queue) queues()[surface] = std::move(queue);
    else queues().erase(surface);
}

std::shared_ptr<PictureQueue> surface_queue(uint64_t surface) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = queues().find(surface);
    return it == queues().end() ? nullptr : it->second;
}

jobject surface_new(JNIEnv* env, const char* name, int width, int height) {
    static const jclass cls = static_cast<jclass>(env->NewGlobalRef(env->FindClass("android/view/Surface")));
    static const jmethodID make = env->GetStaticMethodID(cls, "forConsumer", "(Ljava/lang/String;II)Landroid/view/Surface;");
    jstring text = env->NewStringUTF(name);
    jobject surface = env->CallStaticObjectMethod(cls, make, text, static_cast<jint>(width), static_cast<jint>(height));
    env->DeleteLocalRef(text);
    return surface;
}

uint64_t surface_handle(JNIEnv* env, jobject surface) {
    static const jfieldID field = env->GetFieldID(env->FindClass("android/view/Surface"), "mNativeObject", "J");
    return surface ? static_cast<uint64_t>(env->GetLongField(surface, field)) : 0;
}

void surface_free(JNIEnv* env, jobject surface) {
    static const jmethodID release = env->GetMethodID(env->FindClass("android/view/Surface"), "release", "()V");
    env->CallVoidMethod(surface, release);
}

void surface_present(uint64_t surface, media::PicturePtr picture) {
    if (!surface || !picture || !picture->valid()) return;
    if (const auto queue = surface_queue(surface)) return queue->push(std::move(picture));
    std::vector<uint32_t> argb(size_t{picture->crop_width} * picture->crop_height);
    media::picture_to_rgba(*picture, reinterpret_cast<uint8_t*>(argb.data()), size_t{picture->crop_width} * 4, true);
    surface_post(surface, argb.data(), static_cast<int>(picture->crop_width), static_cast<int>(picture->crop_height), static_cast<int>(picture->crop_width));
}

}  // namespace axrb::hle
