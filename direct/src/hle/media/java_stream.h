#pragma once
// An android.media.MediaDataSource as what the demuxer reads.

#include "../../media_types.h"

#include <jni.h>

#include <memory>

namespace axrb::hle {

// Null (with the source's exception pending, if it threw one) when it cannot
// be read.
std::shared_ptr<media::ByteSource> java_stream(JNIEnv* env, jobject source);

}  // namespace axrb::hle
