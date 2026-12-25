/* A request over HTTPS on Android, through the system's own classes (ZoharActivity.httpSend): Android has no
 * libcurl for programs. For the update check (update/update.cpp) and the achievements module, which is a library
 * of its own: so the code is in this header and needs only the platform library, which both are linked with. */
#ifndef ZOHAR_APP_ANDROID_HTTP_H
#define ZOHAR_APP_ANDROID_HTTP_H
#if defined(__ANDROID__)

#include <SDL3/SDL_system.h>

#include <jni.h>

#include <cstddef>
#include <string>

namespace android_http {

/* The activity and the environment of the calling thread, which may be any. */
struct Call {
    JNIEnv *env = static_cast<JNIEnv *>(SDL_GetAndroidJNIEnv());
    jobject activity = env ? static_cast<jobject>(SDL_GetAndroidActivity()) : nullptr;
    jclass cls = activity ? env->GetObjectClass(activity) : nullptr;
    Call() = default;
    Call(const Call &) = delete;
    Call &operator=(const Call &) = delete;
    ~Call() {
        if (cls)
            env->DeleteLocalRef(cls);
        if (activity)
            env->DeleteLocalRef(activity);
    }
    jmethodID method(const char *name, const char *signature) {
        jmethodID id = cls ? env->GetMethodID(cls, name, signature) : nullptr;
        if (env && env->ExceptionCheck()) {
            env->ExceptionClear();
            return nullptr;
        }
        return id;
    }
};

inline jbyteArray bytes(JNIEnv *env, const std::string &text) {
    const jsize size = static_cast<jsize>(text.size());
    jbyteArray array = env->NewByteArray(size);
    if (array && size)
        env->SetByteArrayRegion(array, 0, size, reinterpret_cast<const jbyte *>(text.data()));
    return array;
}

/* Sends a GET, or a POST when post is not empty, and waits for the answer. Only https:// addresses are taken. The
 * HTTP status with the answer's body, or 0 when no answer came, it was larger than most, or it was cancelled. */
inline int send(const std::string &url, const std::string &post, const std::string &content_type,
                const std::string &user_agent, size_t most, std::string &body) {
    body.clear();
    Call call;
    jmethodID id = call.method("httpSend", "([B[B[B[BI)[B");
    if (!id)
        return 0;
    JNIEnv *env = call.env;
    jbyteArray parts[4] = {bytes(env, url), bytes(env, post), bytes(env, content_type), bytes(env, user_agent)};
    jbyteArray answer = nullptr;
    if (parts[0] && parts[1] && parts[2] && parts[3])
        answer = static_cast<jbyteArray>(env->CallObjectMethod(call.activity, id, parts[0], parts[1], parts[2],
                                                               parts[3], static_cast<jint>(most)));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        answer = nullptr;
    }
    int status = 0;
    if (answer) {
        /* The status in the first two bytes, then the body. */
        const jsize size = env->GetArrayLength(answer);
        if (size >= 2) {
            jbyte head[2];
            env->GetByteArrayRegion(answer, 0, 2, head);
            status = (static_cast<unsigned char>(head[0]) << 8) | static_cast<unsigned char>(head[1]);
            body.resize(static_cast<size_t>(size - 2));
            if (size > 2)
                env->GetByteArrayRegion(answer, 2, size - 2, reinterpret_cast<jbyte *>(&body[0]));
        }
        env->DeleteLocalRef(answer);
    }
    for (jbyteArray part : parts)
        if (part)
            env->DeleteLocalRef(part);
    return status;
}

/* Ends the requests with this User-Agent that are on their way, from any thread. */
inline void cancel(const std::string &user_agent) {
    Call call;
    jmethodID id = call.method("httpCancel", "([B)V");
    if (!id)
        return;
    if (jbyteArray agent = bytes(call.env, user_agent)) {
        call.env->CallVoidMethod(call.activity, id, agent);
        call.env->DeleteLocalRef(agent);
    }
    if (call.env->ExceptionCheck())
        call.env->ExceptionClear();
}

} // namespace android_http

#endif
#endif
