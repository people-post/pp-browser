#include "foundation/platform/ScreenKeyboard.h"

#include <SDL3/SDL_system.h>
#include <jni.h>

namespace pbr {

// Android publishes the keyboard through the safe area, so there is nothing to watch or measure here.
bool WatchScreenKeyboard(std::function<void()> /*on_change*/) {
  return false;
}

int ScreenKeyboardHeight() {
  return 0;
}

/** MainActivity.isSoftKeyboardShowing(): the keyboard height the safe-area publisher last measured reaches 120 dp. */
bool SoftKeyboardShowing() {
  JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
  if (env == nullptr) {
    return false;
  }
  jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
  if (activity == nullptr) {
    return false;
  }
  bool showing = false;
  if (jclass cls = env->GetObjectClass(activity); cls != nullptr) {
    if (jmethodID mid = env->GetMethodID(cls, "isSoftKeyboardShowing", "()Z"); mid != nullptr) {
      showing = env->CallBooleanMethod(activity, mid) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        showing = false;
      }
    } else {
      env->ExceptionClear();
    }
    env->DeleteLocalRef(cls);
  }
  env->DeleteLocalRef(activity);
  return showing;
}

std::string TakeScreenKeyboardEvents() {
  return {};
}

std::string DescribeScreenKeyboard() {
  return {};
}

} // namespace pbr
