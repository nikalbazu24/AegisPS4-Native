// SPDX-License-Identifier: GPL-2.0-or-later

#if defined(__ANDROID__)

#include "aegis_platform_compat.h"
#include "aegis_game_manifest.h"
#include "aegis_vk_device.h"

#include <android/native_window_jni.h>
#include <jni.h>
#include <stdint.h>
#include <string.h>

extern void aegis_pad_update_sticks_buttons(
    uint32_t buttons, uint8_t lx, uint8_t ly, uint8_t rx, uint8_t ry, uint8_t l2, uint8_t r2);
extern void aegis_pad_update_touchpad(int down, int tx, int ty, uint32_t extra_button_mask);

typedef struct JniLogState {
    JavaVM *vm;
    jobject listener;
    jmethodID on_log;
} JniLogState;

static void jni_log_forwarder(const char *line, void *user) {
    JniLogState *st = (JniLogState *)user;
    if (!st || !st->vm || !st->listener || !st->on_log) return;

    JNIEnv *env = NULL;
    int detach = 0;
    if ((*st->vm)->GetEnv(st->vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) {
        if ((*st->vm)->AttachCurrentThread(st->vm, &env, NULL) != JNI_OK) return;
        detach = 1;
    }
    jstring jline = (*env)->NewStringUTF(env, line);
    if (jline) {
        (*env)->CallVoidMethod(env, st->listener, st->on_log, jline);
        (*env)->DeleteLocalRef(env, jline);
    }
    if (detach) {
        (*st->vm)->DetachCurrentThread(st->vm);
    }
}

JNIEXPORT void JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeSetSurface(
    JNIEnv *env, jclass clazz, jobject surface
) {
    (void)clazz;
    if (!surface) {
        aegis_vk_detach_window();
        return;
    }
    ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
    if (win) {
        aegis_vk_attach_window(win);
        aegis_vk_present_solid_color(0.04f, 0.06f, 0.11f, 1.0f);
        ANativeWindow_release(win);
    }
}

JNIEXPORT void JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeSetCustomDriver(
    JNIEnv *env, jclass clazz, jstring driverPath
) {
    (void)clazz;
    if (!driverPath) {
        aegis_vk_set_custom_driver(NULL);
        return;
    }
    const char *cpath = (*env)->GetStringUTFChars(env, driverPath, NULL);
    aegis_vk_set_custom_driver(cpath);
    (*env)->ReleaseStringUTFChars(env, driverPath, cpath);
}

JNIEXPORT jint JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeLaunchGame(
    JNIEnv *env, jclass clazz,
    jstring buildDir, jstring appDir, jstring progName, jobject logListener
) {
    (void)clazz;
    const char *cbuild = (*env)->GetStringUTFChars(env, buildDir, NULL);
    const char *capp = appDir ? (*env)->GetStringUTFChars(env, appDir, NULL) : NULL;
    const char *cprog = progName ? (*env)->GetStringUTFChars(env, progName, NULL) : "/app0/eboot.bin";

    JniLogState st = {0};
    if (logListener) {
        (*env)->GetJavaVM(env, &st.vm);
        st.listener = (*env)->NewGlobalRef(env, logListener);
        jclass cls = (*env)->GetObjectClass(env, logListener);
        st.on_log = (*env)->GetMethodID(env, cls, "onRuntimeLog", "(Ljava/lang/String;)V");
        (*env)->DeleteLocalRef(env, cls);
    }

    int rc = aegis_launch_recompiled_game(
        cbuild, capp ? capp : cbuild, cprog,
        st.listener ? jni_log_forwarder : NULL,
        st.listener ? &st : NULL
    );

    if (st.listener) {
        (*env)->DeleteGlobalRef(env, st.listener);
    }
    (*env)->ReleaseStringUTFChars(env, buildDir, cbuild);
    if (appDir && capp) (*env)->ReleaseStringUTFChars(env, appDir, capp);
    if (progName && cprog) (*env)->ReleaseStringUTFChars(env, progName, cprog);
    return (jint)rc;
}

JNIEXPORT void JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeRequestStop(
    JNIEnv *env, jclass clazz
) {
    (void)env;
    (void)clazz;
    aegis_request_stop_game();
}

JNIEXPORT void JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeUpdatePad(
    JNIEnv *env, jclass clazz,
    jint buttons, jint lx, jint ly, jint rx, jint ry, jint l2, jint r2
) {
    (void)env;
    (void)clazz;
    aegis_pad_update_sticks_buttons(
        (uint32_t)buttons,
        (uint8_t)lx, (uint8_t)ly,
        (uint8_t)rx, (uint8_t)ry,
        (uint8_t)l2, (uint8_t)r2
    );
}

JNIEXPORT void JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeUpdateTouchpad(
    JNIEnv *env, jclass clazz,
    jboolean down, jint tx, jint ty, jint extraButtons
) {
    (void)env;
    (void)clazz;
    aegis_pad_update_touchpad(down ? 1 : 0, (int)tx, (int)ty, (uint32_t)extraButtons);
}

JNIEXPORT jint JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetFps(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return (jint)aegis_vk_get_fps();
}

JNIEXPORT jlong JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetFrameCount(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return (jlong)aegis_vk_get_frame_count();
}

JNIEXPORT jstring JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetGpuDriverName(JNIEnv *env, jclass clazz) {
    (void)clazz;
    return (*env)->NewStringUTF(env, aegis_vk_get_driver_name());
}

JNIEXPORT jint JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetShadersCompiled(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return (jint)aegis_gnm_get_shaders_compiled();
}

JNIEXPORT jint JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetPipelinesCached(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return (jint)aegis_gnm_get_pipelines_cached();
}

JNIEXPORT jlong JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetDrawCalls(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return (jlong)aegis_gnm_get_draw_calls();
}

JNIEXPORT jlong JNICALL
Java_com_aegisps4_nativeapp_runtime_AegisNativeBridge_nativeGetComputeDispatches(JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    return (jlong)aegis_gnm_get_compute_dispatches();
}

#endif // __ANDROID__
