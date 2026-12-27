// Whether the device is hot, or asked to save its battery (heat.hpp).
#include "qilin/host/heat.hpp"

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <android/thermal.h>
#include <jni.h>
#elif defined(QILIN_IOS)
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace qilin::host {

int thermal_status() {
#if defined(__ANDROID__)
    static AThermalManager* const manager = AThermal_acquireManager();  // (kept: for as long as the program runs)
    const int status = manager ? static_cast<int>(AThermal_getCurrentThermalStatus(manager)) : 0;
    return status > 0 ? status : 0;
#elif defined(QILIN_IOS)
    // [NSProcessInfo.processInfo thermalState]: 0 nominal, 1 fair, 2 serious, 3 critical.
    static const id info = [] {
        const auto type = objc_getClass("NSProcessInfo");
        return type ? reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(type, sel_registerName("processInfo")) : id{};
    }();
    if (!info) return 0;
    const long state = reinterpret_cast<long (*)(id, SEL)>(objc_msgSend)(info, sel_registerName("thermalState"));
    return state <= 1 ? static_cast<int>(state > 0 ? state : 0) : static_cast<int>(state) + 1;  // serious: Android's severe
#else
    return 0;
#endif
}

bool power_saving() {
#if defined(__ANDROID__)
    // GameActivity.java's savesPower().
    auto* const env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    auto* const activity = static_cast<jobject>(SDL_GetAndroidActivity());
    if (!env || !activity) return false;
    bool saving = false;
    jclass type = env->GetObjectClass(activity);
    if (const jmethodID asked = env->GetMethodID(type, "savesPower", "()Z")) saving = env->CallBooleanMethod(activity, asked) == JNI_TRUE;
    if (env->ExceptionCheck()) env->ExceptionClear(), saving = false;
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(activity);
    return saving;
#elif defined(QILIN_IOS)
    const auto type = objc_getClass("NSProcessInfo");
    const id info = type ? reinterpret_cast<id (*)(Class, SEL)>(objc_msgSend)(type, sel_registerName("processInfo")) : id{};
    return info && reinterpret_cast<BOOL (*)(id, SEL)>(objc_msgSend)(info, sel_registerName("isLowPowerModeEnabled"));
#else
    return false;
#endif
}

}  // namespace qilin::host
